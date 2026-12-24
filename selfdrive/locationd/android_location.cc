#include "phone_gps.h"
#include <atomic>
#include <jni.h>
#include <mutex>
#include <optional>
#include <thread>

namespace {
std::atomic<bool> running{false};
std::thread worker;
std::mutex fix_lock;
std::optional<PhoneFix> pending;

void run_locationd() {
  Localizer filter(LocalizerGnssSource::PHONE);
  const std::vector<const char *> sources = {"liveCalibration", "carState", "accelerometer", "gyroscope", "cameraOdometry"};
  SubMaster sm(sources);
  PubMaster pm({"liveLocationKalman"});
  int64_t last_fix = 0;
  bool initialized = false;
  while (running) {
    sm.update(50);
    for (const char *source : sources) {
      if (sm.updated(source) && sm.valid(source)) filter.handle_msg(sm[source]);
    }
    const int64_t now = nanos_since_boot();
    std::optional<PhoneFix> fix;
    {
      std::lock_guard<std::mutex> lock(fix_lock);
      fix.swap(pending);
    }
    if (fix && fix->usable(now, last_fix) && filter.is_timestamp_valid(fix->elapsed_ns * 1e-9)) {
      fix->apply(filter, now);
      last_fix = fix->elapsed_ns;
    }
    if (!sm.updated("cameraOdometry")) continue;
    const bool gps_ok = last_fix > 0 && now - last_fix < 2000000000LL && filter.is_gps_ok();
    const bool sensors_ok = sm.allAliveAndValid({"accelerometer", "gyroscope"});
    const bool inputs_ok = sm.allAliveAndValid() && filter.are_inputs_ok();
    initialized |= inputs_ok;
    if (!gps_ok) filter.determine_gps_mode(now * 1e-9);
    if (initialized) {
      MessageBuilder packet;
      auto bytes = filter.get_message_bytes(packet, inputs_ok, sensors_ok, gps_ok, inputs_ok);
      pm.send("liveLocationKalman", bytes.begin(), bytes.size());
    }
    filter.observation_timings_invalid_reset();
  }
}
}  // namespace

// Serialized by AndroidLauncher together with sensord ownership changes.
extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_setLocationdRunning(JNIEnv *, jclass, jboolean onroad) {
  if (running.exchange(onroad) == bool(onroad)) return;
  if (onroad) {
    worker = std::thread(run_locationd);
  } else {
    worker.join();
    std::lock_guard<std::mutex> lock(fix_lock);
    pending.reset();
  }
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_PhoneGps_submit(JNIEnv *, jclass, jlong elapsed, jlong utc, jdouble lat, jdouble lon,
                                    jdouble altitude, jfloat speed, jfloat bearing, jfloat hacc,
                                    jfloat vacc, jfloat sacc, jfloat bacc) {
  std::lock_guard<std::mutex> lock(fix_lock);
  if (running && (!pending || elapsed > pending->elapsed_ns)) {
    pending = PhoneFix{elapsed, utc, lat, lon, altitude, speed, bearing, hacc, vacc, sacc, bacc};
  }
}
