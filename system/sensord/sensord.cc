#include "android/sensor_ndk.hpp"

#include <jni.h>
#include <android/log.h>
#include "selfdrive/sensord/sensors/constants.h"
#include <mutex>
#include <thread>

namespace lp {
void ImuChannel::observe(const ASensorEvent &sample) {
  switch (sample.type) {
    case ASENSOR_TYPE_ACCELEROMETER: accel = sample.timestamp; break;
    case ASENSOR_TYPE_GYROSCOPE: gyro = sample.timestamp; break;
    case ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED: uncal = sample.timestamp; break;
    case ASENSOR_TYPE_MAGNETIC_FIELD: mag = sample.timestamp; break;
    case ASENSOR_TYPE_AMBIENT_TEMPERATURE: temp = sample.timestamp; break;
  }
}

void ImuChannel::publish(const ImuSensorMsg &msg) {
  // Each timestamp belongs to the latest value of that sensor only. Never
  // refresh a missing sensor just because another sensor triggered a snapshot.
  auto send = [&](int64_t &timestamp, const char *topic, int id, int type, auto init) {
    if (timestamp <= 0) return;
    MessageBuilder packet;
    auto sensor = init(packet.initEvent());
    sensor.setSource(cereal::SensorEventData::SensorSource::ANDROID);
    sensor.setSensor(id);
    sensor.setType(type);
    sensor.setTimestamp(timestamp);
    pm.send(topic, packet);
    timestamp = 0;
  };
  auto fill = [](auto vec, const Vec3d &xyz) {
    auto v = vec.initV(3);
    for (unsigned i = 0; i < 3; ++i) v.set(i, xyz[i]);
  };
  send(accel, "accelerometer", SENSOR_ACCELEROMETER, ASENSOR_TYPE_ACCELEROMETER, [&](auto event) {
    auto s = event.initAccelerometer();
    fill(s.initAcceleration(), msg.accel_m_s2);
    return s;
  });
  send(uncal, "gyroscope", SENSOR_GYRO_UNCALIBRATED, ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED, [&](auto event) {
    auto s = event.initGyroscope();
    auto v = s.initGyroUncalibrated().initV(6);
    for (unsigned i = 0; i < 3; ++i) {
      v.set(i, msg.gyro_uncal_rad_s[i]);
      v.set(i + 3, msg.gyro_bias_rad_s[i]);
    }
    return s;
  });
  send(gyro, "gyroscope2", SENSOR_GYRO, ASENSOR_TYPE_GYROSCOPE, [&](auto event) {
    auto s = event.initGyroscope2();
    fill(s.initGyro(), msg.gyro_rad_s);
    return s;
  });
  send(mag, "magnetometer", SENSOR_MAGNETOMETER, ASENSOR_TYPE_MAGNETIC_FIELD, [&](auto event) {
    auto s = event.initMagnetometer();
    fill(s.initMagnetic(), msg.mag_uT);
    return s;
  });
  send(temp, "temperatureSensor", 13, ASENSOR_TYPE_AMBIENT_TEMPERATURE, [&](auto event) {
    auto s = event.initTemperatureSensor();
    s.setTemperature(msg.temp_c);
    return s;
  });
}
}  // namespace lp

namespace {
std::mutex lifecycle;
std::atomic<bool> running{false};
std::thread worker;
std::atomic<int64_t> heartbeat{0};
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_setSensordRunning(JNIEnv *, jclass, jboolean onroad) {
  std::lock_guard<std::mutex> lock(lifecycle);
  if (onroad && running.load()) {
    if (lp::monotonic_time_ns() - heartbeat.load() < 4000000000LL) return;
    __android_log_print(ANDROID_LOG_WARN, "LP_SENS", "sensord heartbeat overdue");
    // A blocked NDK call must not stall camera/model supervision or start a second publisher.
    return;
  }
  running = false;
  if (worker.joinable()) worker.join();
  if (!onroad) return;
  heartbeat = lp::monotonic_time_ns();
  running = true;
  worker = std::thread([] {
    lp::ServiceBus bus;
    lp::SensorNdk sensor;
    sensor.run_loop(running, [] { heartbeat = lp::monotonic_time_ns(); }, bus);
    running = false;
  });
}
