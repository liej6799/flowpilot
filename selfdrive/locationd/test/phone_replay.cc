#include "selfdrive/locationd/phone_gps.h"
#include <cassert>
#include <iostream>

void cloudlog_e(int, const char*, int, const char*, const char*, ...) {}

int main() {
  Localizer filter(PHONE);
  constexpr int64_t start = 100000000000LL;
  PhoneFix fix{start, 1700000000000LL, 37.4, -122.1, 20, 8, 90, 4, 6, 0.5, 5};
  assert(fix.usable(start + 200000000, 0));
  assert(!fix.usable(start - 1, 0));
  assert(!fix.usable(start + 800000000, 0));
  assert(!fix.usable(start, start));
  auto bad = fix;
  bad.lat = NAN;
  assert(!bad.usable(start, 0));
  bad = fix;
  bad.speed_std = 0;
  assert(!bad.usable(start, 0));
  for (int i = -50; i <= 300; ++i) {
    int64_t now = start + i * 10000000LL;
    MessageBuilder gyro;
    auto event = gyro.initEvent();
    event.setLogMonoTime(now);
    auto g = event.initGyroscope();
    g.setTimestamp(now);
    g.setSensor(SENSOR_GYRO_UNCALIBRATED);
    g.setType(SENSOR_TYPE_GYROSCOPE_UNCALIBRATED);
    g.initGyroUncalibrated().setV({0, 0, 0});
    filter.handle_msg(event.asReader());
    MessageBuilder accel;
    auto a = accel.initEvent();
    a.setLogMonoTime(now);
    auto sensor = a.initAccelerometer();
    sensor.setSensor(SENSOR_ACCELEROMETER);
    sensor.setType(SENSOR_TYPE_ACCELEROMETER);
    sensor.setTimestamp(now);
    sensor.initAcceleration().setV({9.81f, 0, 0});
    filter.handle_msg(a.asReader());
    if (i % 5 == 0) {
      MessageBuilder camera;
      auto e = camera.initEvent();
      e.setLogMonoTime(now);
      auto o = e.initCameraOdometry();
      o.setRot({0,0,0});
      o.setTrans({8,0,0});
      o.setRotStd({0.01f,0.01f,0.01f});
      o.setTransStd({0.2f,0.2f,0.2f});
      filter.handle_msg(e.asReader());
    }
    if (i == 0) assert(!filter.is_gps_ok());
    if (i == 20) {
      fix.apply(filter, now);
      assert(filter.is_gps_ok());
      assert(std::abs(filter.get_position_geodetic()[0] - fix.lat) < 0.001);
      MessageBuilder packet;
      filter.get_message_bytes(packet, true, true, true, true);
      auto output = packet.getRoot<cereal::Event>().getLiveLocationKalman();
      assert(output.getVelocityNED().getValue()[1] > 7);
      assert(output.getPositionGeodetic().getValid());
    }
    assert(filter.get_state().allFinite());
    assert(filter.get_stdev().allFinite());
  }
  assert(!filter.is_gps_ok());
  filter.determine_gps_mode(103);
  MessageBuilder packet;
  filter.get_message_bytes(packet, true, true, false, true);
  auto output = packet.getRoot<cereal::Event>().getLiveLocationKalman();
  assert(!output.getPositionGeodetic().getValid());
  assert(output.getAngularVelocityDevice().getValid());
  // Reacquire after dropout without reusing the expired fix.
  auto next = fix;
  next.elapsed_ns += 3100000000LL;
  next.utc_ms += 3100;
  next.lon += 0.00028;
  assert(next.usable(next.elapsed_ns, fix.elapsed_ns));
  next.apply(filter, next.elapsed_ns);
  assert(filter.is_gps_ok() && filter.get_state().allFinite());
  std::cout << "Phone GPS replay passed with missing, delayed and expired fixes\n";
}
