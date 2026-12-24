#pragma once
#include <cmath>
#include "locationd.h"

struct PhoneFix {
  int64_t elapsed_ns, utc_ms;
  double lat, lon, altitude, speed, bearing, horizontal_std, vertical_std, speed_std, bearing_std;

  bool usable(int64_t now, int64_t previous) const {
    // Stay inside Rednose's 800 ms rewind window. Reject missing/zero uncertainties.
    return elapsed_ns > previous && elapsed_ns <= now && now - elapsed_ns <= 750000000 &&
           utc_ms > 0 && std::abs(lat) <= 90 && std::abs(lon) <= 180 && std::abs(altitude) <= 10000 &&
           speed >= 0 && speed < 200 && bearing >= 0 && bearing < 360 &&
           horizontal_std > 0 && horizontal_std <= 50 && vertical_std > 0 && vertical_std <= 100 &&
           speed_std > 0 && speed_std <= 10 && bearing_std > 0 && bearing_std <= 90;
  }

  void apply(Localizer &filter, int64_t now) const {
    MessageBuilder packet;
    auto gps = packet.initEvent().initGpsLocation();
    gps.setFlags(1);
    gps.setSource(cereal::GpsLocationData::SensorSource::ANDROID);
    gps.setUnixTimestampMillis(utc_ms);
    gps.setLatitude(lat);
    gps.setLongitude(lon);
    gps.setAltitude(altitude);
    gps.setSpeed(speed);
    gps.setBearingDeg(bearing);
    gps.setAccuracy(horizontal_std);
    gps.setVerticalAccuracy(vertical_std);
    gps.setBearingAccuracyDeg(bearing_std);
    const double heading = bearing * M_PI / 180.;
    // Android reports horizontal ground speed. Include course uncertainty and
    // allow for the missing vertical velocity in the filter's isotropic noise.
    gps.setSpeedAccuracy(std::max(1., std::hypot(speed_std, speed * bearing_std * M_PI / 180.)));
    gps.setVNED({float(speed * std::cos(heading)), float(speed * std::sin(heading)), 0.f});
    filter.handle_gps(now * 1e-9, gps.asReader(), (now - elapsed_ns) * 1e-9);
    filter.finite_check(now * 1e-9);
  }
};

void submit_phone_fix(const PhoneFix &fix);
