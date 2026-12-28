#include <android/log.h>
#include <jni.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cereal/messaging/messaging.h"
#include "common/timing.h"
#include "common/util.h"
#include "selfdrive/loggerd/loggerd.h"
#include "system/proclogd/proclog.h"

#define LOGD_TAG "FlowpilotLoggerd"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOGD_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOGD_TAG, __VA_ARGS__)

extern ExitHandler do_exit;
extern void loggerd_thread();

namespace {

std::mutex g_logger_mtx;
std::atomic<bool> g_logger_running{false};
std::thread g_logger_worker;

std::mutex g_proclog_mtx;
std::atomic<bool> g_proclog_running{false};
std::atomic<bool> g_proclog_exit{false};
std::thread g_proclog_worker;

std::mutex g_logcat_mtx;
std::unique_ptr<PubMaster> g_logcat_pm;

std::mutex g_errwatch_mtx;
std::atomic<bool> g_errwatch_running{false};
std::atomic<bool> g_errwatch_exit{false};
std::thread g_errwatch_worker;
JavaVM *g_jvm = nullptr;
jclass g_uploader_cls = nullptr;
jmethodID g_on_python_err_mid = nullptr;

void pin_current_thread_to_little_cores(const char *name) {
  long ncpus = sysconf(_SC_NPROCESSORS_CONF);
  if (ncpus > 1 && ncpus <= CPU_SETSIZE) {
    std::vector<long> max_freqs(ncpus, 0);
    long min_freq = LONG_MAX;
    long max_freq = 0;
    for (long i = 0; i < ncpus; i++) {
      std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/cpuinfo_max_freq");
      long freq = 0;
      if (f >> freq && freq > 0) {
        max_freqs[i] = freq;
        if (freq < min_freq) min_freq = freq;
        if (freq > max_freq) max_freq = freq;
      }
    }
    if (max_freq > min_freq && min_freq > 0) {
      cpu_set_t set;
      CPU_ZERO(&set);
      int count = 0;
      for (long i = 0; i < ncpus; i++) {
        if (max_freqs[i] == min_freq) {
          CPU_SET((int)i, &set);
          count++;
        }
      }
      if (count > 0 && sched_setaffinity(0, sizeof(set), &set) == 0) {
        ALOGI("Pinned %s thread to %d LITTLE cores (min_freq=%ld kHz)", name, count, min_freq);
      }
    }
  }
  // Low background priority so logging never competes with controlsd/modeld/UI.
  setpriority(PRIO_PROCESS, 0, 10);
}

void proclogd_thread() {
  pin_current_thread_to_little_cores("proclogd");
  ALOGI("Starting LegacyPilot proclogd thread (0.5 Hz)");
  try {
    PubMaster publisher({"procLog"});
    while (!g_proclog_exit.load()) {
      MessageBuilder msg;
      buildProcLogMessage(msg);
      publisher.send("procLog", msg);

      // 0.5 Hz (2.0 s interval), checked in 100 ms slices for fast clean shutdown.
      for (int i = 0; i < 20 && !g_proclog_exit.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
  } catch (const std::exception &e) {
    ALOGE("proclogd_thread exception: %s", e.what());
  } catch (...) {
    ALOGE("proclogd_thread unknown exception");
  }
  g_proclog_running.store(false);
  ALOGI("LegacyPilot proclogd thread stopped");
}

void error_log_watcher_thread() {
  pin_current_thread_to_little_cores("errwatch");
  ALOGI("Starting Python errorLogMessage -> Crashlytics watcher");
  JNIEnv *env = nullptr;
  bool attached = false;
  if (g_jvm != nullptr) {
    if (g_jvm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
      if (g_jvm->AttachCurrentThread(&env, nullptr) == JNI_OK) {
        attached = true;
      }
    }
  }
  try {
    std::unique_ptr<Context> ctx(Context::create());
    std::unique_ptr<SubSocket> sock(SubSocket::create(ctx.get(), "errorLogMessage"));
    while (!g_errwatch_exit.load() && sock) {
      Message *msg = nullptr;
      int drained = 0;
      while (!g_errwatch_exit.load() && drained < 20 && (msg = sock->receive(true)) != nullptr) {
        drained++;
        try {
          AlignedBuffer buf;
          capnp::FlatArrayMessageReader reader(buf.align(msg));
          auto event = reader.getRoot<cereal::Event>();
          if (event.isErrorLogMessage()) {
            std::string json = event.getErrorLogMessage().cStr();
            if (env != nullptr && g_uploader_cls != nullptr && g_on_python_err_mid != nullptr && !json.empty()) {
              jstring jjson = env->NewStringUTF(json.c_str());
              if (jjson != nullptr) {
                env->CallStaticVoidMethod(g_uploader_cls, g_on_python_err_mid, jjson);
                env->DeleteLocalRef(jjson);
              }
              if (env->ExceptionCheck()) {
                env->ExceptionClear();
              }
            }
          }
        } catch (...) {
        }
        delete msg;
      }
      // 2 Hz non-blocking poll (500 ms in 100 ms slices) -> zero futex wakeups on producers
      for (int i = 0; i < 5 && !g_errwatch_exit.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
  } catch (const std::exception &e) {
    ALOGE("error_log_watcher_thread exception: %s", e.what());
  } catch (...) {
    ALOGE("error_log_watcher_thread unknown exception");
  }
  if (attached && g_jvm != nullptr) {
    g_jvm->DetachCurrentThread();
  }
  g_errwatch_running.store(false);
  ALOGI("Python errorLogMessage -> Crashlytics watcher stopped");
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStartLoggerd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_logger_mtx);
  if (g_logger_running.load()) {
    return;
  }
  do_exit = false;
  g_logger_running.store(true);
  g_logger_worker = std::thread([]() {
    pin_current_thread_to_little_cores("loggerd");
    ALOGI("Starting LegacyPilot loggerd_thread() -> %s", LOG_ROOT.c_str());
    try {
      loggerd_thread();
    } catch (const std::exception &e) {
      ALOGE("loggerd_thread exception: %s", e.what());
    } catch (...) {
      ALOGE("loggerd_thread unknown exception");
    }
    g_logger_running.store(false);
    ALOGI("LegacyPilot loggerd_thread() stopped");
  });
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStopLoggerd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_logger_mtx);
  do_exit = true;
  if (g_logger_worker.joinable()) {
    g_logger_worker.join();
  }
  g_logger_running.store(false);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStartProclogd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_proclog_mtx);
  if (g_proclog_running.load()) {
    return;
  }
  g_proclog_exit.store(false);
  g_proclog_running.store(true);
  g_proclog_worker = std::thread(proclogd_thread);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStopProclogd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_proclog_mtx);
  g_proclog_exit.store(true);
  if (g_proclog_worker.joinable()) {
    g_proclog_worker.join();
  }
  g_proclog_running.store(false);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativePublishAndroidLog(
    JNIEnv *env, jclass,
    jint id, jlong tsNs, jint priority, jint pid, jint tid,
    jstring jtag, jstring jmessage) {
  std::string tag;
  std::string message;
  if (jtag != nullptr) {
    const char *c_tag = env->GetStringUTFChars(jtag, nullptr);
    if (c_tag != nullptr) {
      tag.assign(c_tag);
      env->ReleaseStringUTFChars(jtag, c_tag);
    }
  }
  if (jmessage != nullptr) {
    const char *c_msg = env->GetStringUTFChars(jmessage, nullptr);
    if (c_msg != nullptr) {
      message.assign(c_msg);
      env->ReleaseStringUTFChars(jmessage, c_msg);
    }
  }

  std::lock_guard<std::mutex> lk(g_logcat_mtx);
  if (!g_logcat_pm) {
    g_logcat_pm = std::make_unique<PubMaster>(std::vector<const char *>{"androidLog"});
  }
  MessageBuilder msg;
  auto androidEntry = msg.initEvent().initAndroidLog();
  androidEntry.setId((uint8_t)id);
  androidEntry.setTs((uint64_t)tsNs);
  androidEntry.setPriority((uint8_t)priority);
  androidEntry.setPid((int32_t)pid);
  androidEntry.setTid((int32_t)tid);
  androidEntry.setTag(tag);
  androidEntry.setMessage(message);
  g_logcat_pm->send("androidLog", msg);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeResetLogcatPublisher(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_logcat_mtx);
  g_logcat_pm.reset();
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStartErrorLogWatcher(JNIEnv *env, jclass) {
  std::lock_guard<std::mutex> lk(g_errwatch_mtx);
  if (g_errwatch_running.load()) {
    return;
  }
  if (g_jvm == nullptr) {
    env->GetJavaVM(&g_jvm);
  }
  if (g_uploader_cls == nullptr) {
    jclass localCls = env->FindClass("ai/flow/android/sensor/FirebaseLogUploader");
    if (localCls != nullptr) {
      g_uploader_cls = reinterpret_cast<jclass>(env->NewGlobalRef(localCls));
      g_on_python_err_mid = env->GetStaticMethodID(g_uploader_cls, "onPythonErrorLog", "(Ljava/lang/String;)V");
      env->DeleteLocalRef(localCls);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
  }
  g_errwatch_exit.store(false);
  g_errwatch_running.store(true);
  g_errwatch_worker = std::thread(error_log_watcher_thread);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStopErrorLogWatcher(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_errwatch_mtx);
  g_errwatch_exit.store(true);
  if (g_errwatch_worker.joinable()) {
    g_errwatch_worker.join();
  }
  g_errwatch_running.store(false);
}
