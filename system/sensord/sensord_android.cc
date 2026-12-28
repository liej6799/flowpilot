#include <android/log.h>
#include <android/looper.h>
#include <android/sensor.h>
#include <jni.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cereal/messaging/messaging.h"
#include "common/timing.h"
#include "system/sensord/sensors/constants.h"

#define SENS_TAG "FlowpilotSensord"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, SENS_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, SENS_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, SENS_TAG, __VA_ARGS__)

namespace {

constexpr int32_t IMU_PERIOD_US = 10000;      // 100 Hz (matches LegacyPilot sensors_qcom.cc)
constexpr int32_t MAG_PERIOD_US = 50000;      // 20 Hz
constexpr int64_t IMU_MIN_INTERVAL_NS = 9000000LL;   // cap bursts at ~100 Hz
constexpr int64_t MAG_MIN_INTERVAL_NS = 45000000LL;  // cap at ~20 Hz
constexpr int64_t MAX_TS_SKEW_NS = 80000000LL;       // locationd rejects >100ms skew
constexpr int LOOPER_ID_SENSOR = 1;

std::mutex g_mtx;
std::atomic<bool> g_running{false};
std::atomic<int> g_display_rotation{1};  // 1 = ROTATION_90 (standard landscape), 3 = ROTATION_270 (flipped)
std::thread g_worker;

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
        ALOGI("Pinned sensord thread to %d LITTLE cores (min_freq=%ld kHz)", count, min_freq);
      }
    }
  }
  setpriority(PRIO_PROCESS, 0, 5);
}

inline int64_t sanitize_sensor_ts(int64_t raw_ts_ns, int64_t now_ns) {
  if (raw_ts_ns <= 0 || std::llabs(now_ns - raw_ts_ns) > MAX_TS_SKEW_NS) {
    return now_ns;
  }
  return raw_ts_ns;
}

void sensord_loop() {
  pin_current_thread_to_little_cores();

  ALooper *looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  ASensorManager *mgr = ASensorManager_getInstance();
  if (!mgr) {
    ALOGE("ASensorManager_getInstance failed");
    return;
  }

  ASensorEventQueue *queue = ASensorManager_createEventQueue(mgr, looper, LOOPER_ID_SENSOR, nullptr, nullptr);
  if (!queue) {
    ALOGE("ASensorManager_createEventQueue failed");
    return;
  }

  const ASensor *accel = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_ACCELEROMETER);
  const ASensor *gyro_uncal = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED);
  const ASensor *gyro_cal = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GYROSCOPE);
  const ASensor *mag = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_MAGNETIC_FIELD);

  auto enable_sensor = [&](const ASensor *s, int32_t period_us, const char *name) {
    if (!s) {
      ALOGW("Sensor %s unavailable", name);
      return;
    }
    int32_t min_delay = ASensor_getMinDelay(s);
    int32_t target = (min_delay > period_us) ? min_delay : period_us;
    if (ASensorEventQueue_enableSensor(queue, s) == 0) {
      ASensorEventQueue_setEventRate(queue, s, target);
      ALOGI("Enabled %s (%s) at %d us", name, ASensor_getName(s), target);
    } else {
      ALOGW("Failed to enable %s", name);
    }
  };

  enable_sensor(accel, IMU_PERIOD_US, "accelerometer");
  enable_sensor(gyro_uncal, IMU_PERIOD_US, "gyroscope_uncal");
  enable_sensor(gyro_cal, IMU_PERIOD_US, "gyroscope");
  enable_sensor(mag, MAG_PERIOD_US, "magnetometer");

  const bool fallback_cal_as_uncal = (gyro_uncal == nullptr && gyro_cal != nullptr);
  PubMaster pm({"accelerometer", "gyroscope", "gyroscope2", "magnetometer"});

  int64_t last_accel_ns = 0;
  int64_t last_gyro_uncal_ns = 0;
  int64_t last_gyro_cal_ns = 0;
  int64_t last_mag_ns = 0;

  ASensorEvent events[32];
  ALOGI("sensord NDK loop started (rotation=%d)", g_display_rotation.load());

  while (g_running.load(std::memory_order_relaxed)) {
    int ident = ALooper_pollOnce(20, nullptr, nullptr, nullptr);
    if (ident != LOOPER_ID_SENSOR) {
      continue;
    }

    // Standard landscape (ROTATION_90, USB on right) matches EON/C2 portrait-native axes.
    // Inverted landscape (ROTATION_270, USB on left) rotates X and Y by 180 degrees around Z.
    const float xy_sign = (g_display_rotation.load(std::memory_order_relaxed) == 3) ? -1.0f : 1.0f;

    ssize_t n;
    while ((n = ASensorEventQueue_getEvents(queue, events, 32)) > 0) {
      const int64_t now_ns = (int64_t)nanos_since_boot();
      for (ssize_t i = 0; i < n; i++) {
        const ASensorEvent &ev = events[i];
        const int64_t ts_ns = sanitize_sensor_ts(ev.timestamp, now_ns);

        if (ev.type == ASENSOR_TYPE_ACCELEROMETER) {
          if (ts_ns - last_accel_ns < IMU_MIN_INTERVAL_NS) continue;
          last_accel_ns = ts_ns;

          MessageBuilder msg;
          auto evt = msg.initEvent();
          evt.setValid(true);
          auto s = evt.initAccelerometer();
          s.setSource(cereal::SensorEventData::SensorSource::ANDROID);
          s.setVersion(1);
          s.setSensor(SENSOR_ACCELEROMETER);
          s.setType(SENSOR_TYPE_ACCELEROMETER);
          s.setTimestamp(ts_ns);
          float xyz[3] = {
            xy_sign * ev.acceleration.x,
            xy_sign * ev.acceleration.y,
            ev.acceleration.z,
          };
          auto acc = s.initAcceleration();
          acc.setV(xyz);
          acc.setStatus(ev.acceleration.status);
          pm.send("accelerometer", msg);

        } else if (ev.type == ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED) {
          if (ts_ns - last_gyro_uncal_ns < IMU_MIN_INTERVAL_NS) continue;
          last_gyro_uncal_ns = ts_ns;

          MessageBuilder msg;
          auto evt = msg.initEvent();
          evt.setValid(true);
          auto s = evt.initGyroscope();
          s.setSource(cereal::SensorEventData::SensorSource::ANDROID);
          s.setVersion(2);
          s.setSensor(SENSOR_GYRO_UNCALIBRATED);
          s.setType(SENSOR_TYPE_GYROSCOPE_UNCALIBRATED);
          s.setTimestamp(ts_ns);
          float v6[6] = {
            xy_sign * ev.uncalibrated_gyro.x_uncalib,
            xy_sign * ev.uncalibrated_gyro.y_uncalib,
            ev.uncalibrated_gyro.z_uncalib,
            xy_sign * ev.uncalibrated_gyro.x_bias,
            xy_sign * ev.uncalibrated_gyro.y_bias,
            ev.uncalibrated_gyro.z_bias,
          };
          auto g = s.initGyroUncalibrated();
          g.setV(v6);
          g.setStatus(true);
          pm.send("gyroscope", msg);

        } else if (ev.type == ASENSOR_TYPE_GYROSCOPE) {
          if (ts_ns - last_gyro_cal_ns < IMU_MIN_INTERVAL_NS) continue;
          last_gyro_cal_ns = ts_ns;

          float xyz[3] = {
            xy_sign * ev.vector.x,
            xy_sign * ev.vector.y,
            ev.vector.z,
          };

          if (fallback_cal_as_uncal) {
            MessageBuilder msg;
            auto evt = msg.initEvent();
            evt.setValid(true);
            auto s = evt.initGyroscope();
            s.setSource(cereal::SensorEventData::SensorSource::ANDROID);
            s.setVersion(2);
            s.setSensor(SENSOR_GYRO_UNCALIBRATED);
            s.setType(SENSOR_TYPE_GYROSCOPE_UNCALIBRATED);
            s.setTimestamp(ts_ns);
            float v6[6] = {xyz[0], xyz[1], xyz[2], 0.0f, 0.0f, 0.0f};
            auto g = s.initGyroUncalibrated();
            g.setV(v6);
            g.setStatus(true);
            pm.send("gyroscope", msg);
          }

          MessageBuilder msg2;
          auto evt2 = msg2.initEvent();
          evt2.setValid(true);
          auto s2 = evt2.initGyroscope2();
          s2.setSource(cereal::SensorEventData::SensorSource::ANDROID);
          s2.setVersion(1);
          s2.setSensor(SENSOR_GYRO);
          s2.setType(SENSOR_TYPE_GYROSCOPE);
          s2.setTimestamp(ts_ns);
          auto g2 = s2.initGyro();
          g2.setV(xyz);
          g2.setStatus(ev.vector.status);
          pm.send("gyroscope2", msg2);

        } else if (ev.type == ASENSOR_TYPE_MAGNETIC_FIELD) {
          if (ts_ns - last_mag_ns < MAG_MIN_INTERVAL_NS) continue;
          last_mag_ns = ts_ns;

          MessageBuilder msg;
          auto evt = msg.initEvent();
          evt.setValid(true);
          auto s = evt.initMagnetometer();
          s.setSource(cereal::SensorEventData::SensorSource::ANDROID);
          s.setVersion(1);
          s.setSensor(SENSOR_MAGNETOMETER);
          s.setType(SENSOR_TYPE_MAGNETIC_FIELD);
          s.setTimestamp(ts_ns);
          float xyz[3] = {
            xy_sign * ev.magnetic.x,
            xy_sign * ev.magnetic.y,
            ev.magnetic.z,
          };
          auto m = s.initMagnetic();
          m.setV(xyz);
          m.setStatus(ev.magnetic.status);
          pm.send("magnetometer", msg);
        }
      }
    }
  }

  if (accel) ASensorEventQueue_disableSensor(queue, accel);
  if (gyro_uncal) ASensorEventQueue_disableSensor(queue, gyro_uncal);
  if (gyro_cal) ASensorEventQueue_disableSensor(queue, gyro_cal);
  if (mag) ASensorEventQueue_disableSensor(queue, mag);
  ASensorManager_destroyEventQueue(mgr, queue);
  ALOGI("sensord NDK loop stopped");
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStartSensord(JNIEnv *, jclass, jint rotation) {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_display_rotation.store(rotation, std::memory_order_relaxed);
  if (g_running.load()) {
    return;
  }
  g_running.store(true);
  g_worker = std::thread(sensord_loop);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeSetDisplayRotation(JNIEnv *, jclass, jint rotation) {
  g_display_rotation.store(rotation, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_nativeStopSensord(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lk(g_mtx);
  if (!g_running.load()) {
    return;
  }
  g_running.store(false);
  if (g_worker.joinable()) {
    g_worker.join();
  }
}
