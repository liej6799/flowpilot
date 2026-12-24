#pragma once

#include <android/sensor.h>
#include <array>
#include <cstdint>
#include <ctime>
#include "cereal/messaging/messaging.h"

namespace lp {
using Vec3d = std::array<double, 3>;
inline int64_t monotonic_time_ns() noexcept {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}
struct ImuSensorMsg {
  Vec3d gyro_rad_s{};
  Vec3d gyro_uncal_rad_s{};
  Vec3d gyro_bias_rad_s{};
  Vec3d accel_m_s2{};
  Vec3d mag_uT{};
  double temp_c = 25.0;
  int64_t sensor_ts_ns = 0;
  int64_t mono_ts_ns = 0;
  bool has_gyro_uncal = false;
  bool has_mag = false;
  bool has_temp = false;
  bool valid = false;
};

// Only the sensor thread accesses this adapter and its publisher sockets.
struct ImuChannel {
  void observe(const ASensorEvent &sample);
  void publish(const ImuSensorMsg &msg);

  PubMaster pm{{"accelerometer", "gyroscope", "gyroscope2", "magnetometer", "temperatureSensor"}};
  int64_t accel = 0, gyro = 0, uncal = 0, mag = 0, temp = 0;
};

struct ServiceBus {
  ImuChannel imu_sensor;
};
}  // namespace lp
