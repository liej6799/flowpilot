# Android sensord

The files in android/sensor_ndk.{cpp,hpp} are unmodified copies from LegacyPilot
455510ec0fc739d29e08f58e421cac889c6d77bb, under android_native/cpp/android.
See LICENSE.legacypilot. The clock helper and IMU message in core/service_bus.hpp
come from that revision's android_native/cpp/core/service_bus.hpp.

SCons builds a generated reader with two integration changes. It supplies the
ai.flow.android package and observes each NDK event's timestamp before the reader
updates its snapshot. The snapshot rate limit and sensor requests are unchanged.
The adapter publishes only sensors updated since the last snapshot. Multiple
readings of one sensor in a batch collapse to the latest one. This is not a
lossless sample stream.

AndroidLauncher starts one native worker when IsOnroad is true and stops it
off-road or at activity teardown. The Python manager's standalone sensord stays
disabled on Android. The worker heartbeat monitors the poll loop, not sensor
availability. Check LP_SENS in logcat for hardware discovery and shutdown.

| cereal topic | NDK input | Requested Hz |
| --- | --- | --- |
| accelerometer | acceleration including gravity in m/s² | 100 |
| gyroscope | uncalibrated angular rate and bias in rad/s | 100 |
| gyroscope2 | calibrated angular rate in rad/s | 100 |
| magnetometer | magnetic field in µT | 50 |
| temperatureSensor | ambient temperature in °C | 5 |

Timestamps are Android event nanoseconds. Axes are raw device axes. Missing
sensors stay silent. In particular, a calibrated gyro does not substitute for an
unavailable uncalibrated gyro. The existing cereal nominal rates differ from
these requests. Measure actual rates and gaps on hardware before enabling any
estimator. This port leaves locationd, paramsd, planning and controls unchanged.

## Checks

Run the repository full build, then run `bash system/sensord/tests/run_host.sh`
with a host JDK, g++, capnp and matching development libraries. This uses the
generated reader with simulated NDK events and real cereal serialization.

On a bench device with vehicle output disabled, check on/off-road transitions,
sensor availability, timestamps, device orientation, missing samples and
temperature under sustained load. Verify that publication stops off-road and
that repeated starts create only one publisher per topic.
