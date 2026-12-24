#pragma once

#include <atomic>
#include <functional>

#include "../core/service_bus.hpp"

namespace lp {

// 100% Native Android NDK IMU reader (ASensorManager via libandroid.so — ZERO Java!)
// Streams 100 Hz Gyroscope + Accelerometer into ServiceBus::imu_sensor.
class SensorNdk {
 public:
  SensorNdk() = default;
  ~SensorNdk() = default;

  SensorNdk(const SensorNdk&) = delete;
  SensorNdk& operator=(const SensorNdk&) = delete;

  // Blocking loop meant to run inside the managed 'sensord' thread until running() becomes false.
  void run_loop(const std::atomic<bool>& running,
                const std::function<void()>& heartbeat,
                ServiceBus& bus);
};

}  // namespace lp
