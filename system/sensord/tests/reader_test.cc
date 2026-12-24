#include "system/sensord/android/sensor_ndk.hpp"
#include <cassert>
#include <chrono>
#include <thread>

namespace {
std::atomic<bool> active{true};
int round_id = 0, enabled = 0, sent = 0;
bool drained = false;
}

ASensorManager* ASensorManager_getInstanceForPackage(const char* package) {
  assert(std::string(package) == "ai.flow.android");
  static ASensorManager manager;
  return &manager;
}
const ASensor* ASensorManager_getDefaultSensor(ASensorManager*, int type) {
  static ASensor sensors[17];
  sensors[type].type = type;
  return &sensors[type];
}
ASensorEventQueue* ASensorManager_createEventQueue(ASensorManager*, ALooper*, int, void*, void*) {
  static ASensorEventQueue q;
  return &q;
}
int ASensorEventQueue_enableSensor(ASensorEventQueue*, const ASensor*) { return ++enabled; }
int ASensorEventQueue_disableSensor(ASensorEventQueue*, const ASensor*) { return --enabled; }
int ASensorManager_destroyEventQueue(ASensorManager*, ASensorEventQueue*) { assert(enabled == 0); return 0; }
int ASensorEventQueue_setEventRate(ASensorEventQueue*, const ASensor* sensor, int period) {
  assert(period == (sensor->type == 13 ? 200000 : sensor->type == 2 ? 20000 : 10000));
  return 0;
}
int ALooper_pollOnce(int, int*, int*, void**) {
  std::this_thread::sleep_for(std::chrono::milliseconds(12));
  drained = false;
  ++round_id;
  return 7;
}
ssize_t ASensorEventQueue_getEvents(ASensorEventQueue*, ASensorEvent* e, size_t n) {
  if (drained) return 0;
  drained = true;
  assert(n >= 5);
  e[0] = {16, 100 + round_id, {}, 0, {1,2,3,4,5,6}};
  if (round_id == 2) return 1;
  e[1] = {1, 80, {7,8,9}};
  e[2] = {4, 81, {10,11,12}};
  e[3] = {2, 82, {13,14,15}};
  e[4] = {13, 83, {}, 26};
  return 5;
}

PubMaster::PubMaster(const std::vector<const char*>& topics) { assert(topics.size() == 5); }
PubMaster::~PubMaster() = default;
int PubMaster::send(const char* name, MessageBuilder& packet) {
  auto words = capnp::messageToFlatArray(packet);
  capnp::FlatArrayMessageReader reader(words);
  auto event = reader.getRoot<cereal::Event>();
  assert(event.getValid());
  std::string topic(name);
  if (round_id == 2) assert(topic == "gyroscope");
  if (topic == "gyroscope") {
    auto g = event.getGyroscope();
    assert(g.getTimestamp() == 100 + round_id && g.getSensor() == 5 && g.getType() == 16);
    auto v = g.getGyroUncalibrated().getV();
    assert(v.size() == 6 && v[0] == 1 && v[5] == 6);
  } else if (topic == "accelerometer") {
    auto a = event.getAccelerometer();
    assert(a.getTimestamp() == 80 && a.getAcceleration().getV()[2] == 9);
  } else if (topic == "gyroscope2") {
    assert(event.getGyroscope2().getGyro().getV()[0] == 10);
  } else if (topic == "magnetometer") {
    assert(event.getMagnetometer().getMagnetic().getV()[1] == 14);
  } else {
    assert(topic == "temperatureSensor" && event.getTemperatureSensor().getTemperature() == 26);
  }
  return ++sent;
}

int main() {
  lp::ServiceBus bus;
  lp::SensorNdk sensor;
  sensor.run_loop(active, [] { if (round_id == 2) active = false; }, bus);
  assert(sent == 6 && enabled == 0);
}
