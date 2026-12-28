#include <android/log.h>
#include <jni.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <climits>
#include <cmath>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cereal/messaging/messaging.h"
#include "common/timing.h"
#include "common/util.h"
#include "selfdrive/locationd/locationd.h"

#define LOC_TAG "FlowpilotLocationd"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOC_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOC_TAG, __VA_ARGS__)

extern ExitHandler do_exit;

namespace {

std::mutex g_loc_mtx;
std::atomic<bool> g_loc_running{false};
std::thread g_loc_worker;

std::mutex g_gps_mtx;
std::unique_ptr<PubMaster> g_gps_pm;

void pin_current_thread_to_little_cores() {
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
        ALOGI("Pinned locationd thread to %d LITTLE cores (min_freq=%ld kHz)", count, min_freq);
      }
    }
  }
  setpriority(PRIO_PROCESS, 0, 5);
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStartLocationd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_loc_mtx);
  if (g_loc_running.load()) {
    return;
  }
  do_exit = false;
  g_loc_running.store(true);
  g_loc_worker = std::thread([]() {
    pin_current_thread_to_little_cores();
    ALOGI("Starting LegacyPilot Localizer::locationd_thread()");
    try {
      Localizer localizer;
      localizer.locationd_thread();
    } catch (const std::exception &e) {
      ALOGE("locationd_thread exception: %s", e.what());
    } catch (...) {
      ALOGE("locationd_thread unknown exception");
    }
    g_loc_running.store(false);
    ALOGI("LegacyPilot Localizer::locationd_thread() stopped");
  });
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStopLocationd(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_loc_mtx);
  do_exit = true;
  if (g_loc_worker.joinable()) {
    g_loc_worker.join();
  }
  g_loc_running.store(false);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativePublishGps(
    JNIEnv *, jclass,
    jdouble lat, jdouble lon, jdouble alt,
    jfloat speed, jfloat bearingDeg,
    jfloat accuracy, jfloat verticalAccuracy,
    jfloat speedAccuracy, jfloat bearingAccuracyDeg,
    jlong unixTimestampMillis) {
  std::lock_guard<std::mutex> lk(g_gps_mtx);
  if (!g_gps_pm) {
    g_gps_pm = std::make_unique<PubMaster>(std::vector<const char *>{"gpsLocationExternal"});
  }
  MessageBuilder msg;
  auto evt = msg.initEvent();
  evt.setValid(true);
  auto gps = evt.initGpsLocationExternal();
  gps.setFlags(1);
  gps.setLatitude(lat);
  gps.setLongitude(lon);
  gps.setAltitude(alt);
  gps.setSpeed(speed);
  gps.setBearingDeg(bearingDeg);
  gps.setAccuracy(accuracy > 0.0f ? accuracy : 5.0f);
  gps.setVerticalAccuracy(verticalAccuracy > 0.0f ? verticalAccuracy : 10.0f);
  gps.setSpeedAccuracy(speedAccuracy > 0.0f ? speedAccuracy : 1.0f);
  gps.setBearingAccuracyDeg(bearingAccuracyDeg > 0.0f ? bearingAccuracyDeg : 10.0f);
  gps.setUnixTimestampMillis(unixTimestampMillis);
  gps.setSource(cereal::GpsLocationData::SensorSource::ANDROID);

  const float bearing_rad = bearingDeg * (float)(M_PI / 180.0);
  float vned[3] = {
    speed * std::cos(bearing_rad),
    speed * std::sin(bearing_rad),
    0.0f,
  };
  gps.setVNED(vned);
  g_gps_pm->send("gpsLocationExternal", msg);
}
