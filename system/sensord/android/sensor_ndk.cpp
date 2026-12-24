#include "sensor_ndk.hpp"

#include <android/log.h>
#include <android/looper.h>
#include <android/sensor.h>

#include <chrono>
#include <thread>

#define LP_SENS_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "LP_SENS", __VA_ARGS__)
#define LP_SENS_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "LP_SENS", __VA_ARGS__)

namespace lp {

void SensorNdk::run_loop(const std::atomic<bool>& running,
                         const std::function<void()>& heartbeat,
                         ServiceBus& bus) {
  ASensorManager* mgr = ASensorManager_getInstanceForPackage("com.legacypilot.nativeapp");
  if (!mgr) {
    LP_SENS_LOGW("ASensorManager unavailable; sensord running idle heartbeat");
    while (running.load(std::memory_order_acquire)) {
      heartbeat();
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return;
  }

  ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  constexpr int kLooperId = 7;
  ASensorEventQueue* queue = ASensorManager_createEventQueue(mgr, looper, kLooperId, nullptr, nullptr);
  if (!queue) {
    LP_SENS_LOGW("ASensorManager_createEventQueue failed");
    return;
  }

  const ASensor* gyro = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GYROSCOPE);
  const ASensor* gyro_uncal = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED);
  const ASensor* accel = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_ACCELEROMETER);
  const ASensor* mag = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_MAGNETIC_FIELD);
  const ASensor* temp = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_AMBIENT_TEMPERATURE);
  constexpr int32_t kPeriodUs = 10000;  // 100 Hz

  if (gyro) {
    ASensorEventQueue_enableSensor(queue, gyro);
    ASensorEventQueue_setEventRate(queue, gyro, kPeriodUs);
  }
  if (gyro_uncal) {
    ASensorEventQueue_enableSensor(queue, gyro_uncal);
    ASensorEventQueue_setEventRate(queue, gyro_uncal, kPeriodUs);
  }
  if (accel) {
    ASensorEventQueue_enableSensor(queue, accel);
    ASensorEventQueue_setEventRate(queue, accel, kPeriodUs);
  }
  if (mag) {
    ASensorEventQueue_enableSensor(queue, mag);
    ASensorEventQueue_setEventRate(queue, mag, 20000);  // 50 Hz magnetometer
  }
  if (temp) {
    ASensorEventQueue_enableSensor(queue, temp);
    ASensorEventQueue_setEventRate(queue, temp, 200000);  // 5 Hz temperature
  }
  LP_SENS_LOGI("sensord NDK IMU started (gyro=%d uncal=%d accel=%d mag=%d temp=%d @ 100Hz)",
               gyro != nullptr, gyro_uncal != nullptr, accel != nullptr, mag != nullptr, temp != nullptr);

  ImuSensorMsg msg{};
  ASensorEvent events[16];
  int64_t last_hb_ns = 0;
  while (running.load(std::memory_order_acquire)) {
    int out_events = 0;
    void* out_data = nullptr;
    ALooper_pollOnce(10, nullptr, &out_events, &out_data);

    bool updated = false;
    ssize_t n = 0;
    while ((n = ASensorEventQueue_getEvents(queue, events, 16)) > 0) {
      for (ssize_t i = 0; i < n; ++i) {
        if (events[i].type == ASENSOR_TYPE_GYROSCOPE) {
          msg.gyro_rad_s = {{events[i].data[0], events[i].data[1], events[i].data[2]}};
          msg.sensor_ts_ns = events[i].timestamp;
          msg.valid = true;
          updated = true;
        } else if (events[i].type == ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED) {
          msg.gyro_uncal_rad_s = {{events[i].uncalibrated_gyro.x_uncalib,
                                   events[i].uncalibrated_gyro.y_uncalib,
                                   events[i].uncalibrated_gyro.z_uncalib}};
          msg.gyro_bias_rad_s = {{events[i].uncalibrated_gyro.x_bias,
                                  events[i].uncalibrated_gyro.y_bias,
                                  events[i].uncalibrated_gyro.z_bias}};
          msg.has_gyro_uncal = true;
          msg.sensor_ts_ns = events[i].timestamp;
          msg.valid = true;
          updated = true;
        } else if (events[i].type == ASENSOR_TYPE_ACCELEROMETER) {
          msg.accel_m_s2 = {{events[i].data[0], events[i].data[1], events[i].data[2]}};
          msg.sensor_ts_ns = events[i].timestamp;
          msg.valid = true;
          updated = true;
        } else if (events[i].type == ASENSOR_TYPE_MAGNETIC_FIELD) {
          msg.mag_uT = {{events[i].data[0], events[i].data[1], events[i].data[2]}};
          msg.has_mag = true;
          updated = true;
        } else if (events[i].type == ASENSOR_TYPE_AMBIENT_TEMPERATURE) {
          msg.temp_c = events[i].temperature;
          msg.has_temp = true;
          updated = true;
        }
      }
    }
    const int64_t now_ns = monotonic_time_ns();
    if (updated && (now_ns - last_hb_ns) >= 9500000LL) {  // Throttle publish & heartbeat to ~100 Hz
      msg.mono_ts_ns = now_ns;
      bus.imu_sensor.publish(msg);
      heartbeat();
      last_hb_ns = now_ns;
    } else if ((now_ns - last_hb_ns) >= 20000000LL) {  // Idle watchdog heartbeat @ 50 Hz
      heartbeat();
      last_hb_ns = now_ns;
    }
  }

  if (gyro) ASensorEventQueue_disableSensor(queue, gyro);
  if (gyro_uncal) ASensorEventQueue_disableSensor(queue, gyro_uncal);
  if (accel) ASensorEventQueue_disableSensor(queue, accel);
  if (mag) ASensorEventQueue_disableSensor(queue, mag);
  if (temp) ASensorEventQueue_disableSensor(queue, temp);
  ASensorManager_destroyEventQueue(mgr, queue);
  LP_SENS_LOGI("sensord NDK IMU stopped cleanly");
}

}  // namespace lp
