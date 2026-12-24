# Android locationd

The app builds the existing LegacyPilot C++ Localizer and LiveKalman into
`liblocationd.so`. The five generated files under `models/android_kf/` come
from LegacyPilot 455510ec0fc739d29e08f58e421cac889c6d77bb under
`android_native/cpp/generated/rednose/`. See ../../system/sensord/LICENSE.legacypilot.
The Android-specific worker replaces the standalone executable's main loop.

AndroidLauncher starts the worker alongside sensord on-road. It consumes
accelerometer, gyroscope, carState, liveCalibration and cameraOdometry. Once
these inputs are healthy, camera odometry drives liveLocationKalman. The
manager watches this topic for paramsd and torqued. Existing controls and UI
subscribers also receive it.

## Parameter and torque learning

The Python services paramsd and torqued and the car_kf.py model match LegacyPilot
e49b27f918e204476948597a5917db7f6554a269. SCons builds the Rednose Cython
extension with the generated car model linked into it. Buildozer includes it
under rednose/helpers in the Python archive. Rebuild the Python archive after
changing the extension.

Both services run on-road after CarParams becomes available. The manager
monitors liveParameters (20 Hz) and liveTorqueParameters (4 Hz) and checks for
upstream localization before restarting a stalled learner. Controls now checks
all three streams for validity, freshness and frequency. Missing IMU or
localization data can therefore prevent engagement. The initial model uses
the configured steering ratio and unit stiffness until estimates arrive.

LegacyPilot limits torque adaptation to torque-tuned toyota and hyundai
interfaces. A healthy publisher does not imply that a new fit is ready.
The original useParams, liveValid, filter bounds and per-car cache logic apply.

Run `bash selfdrive/locationd/test/run_learners.sh` in the build environment
for a synthetic host replay with in-memory transport and storage. It exercises
the native car filter, real cereal messages, invalid and stale data, steering
override, fit eligibility and cache reuse. It does not run the Android process
supervisor or validate any vehicle's calibration.

## Phone GPS

The C++ adapter in `android_gps.cc` uses JNI to register and unregister
Android's GPS provider and read each Location. AndroidLauncher handles the
permission dialog and lifecycle and declares the native LocationListener
callback. Both subscription changes and callbacks run on the main looper.
Only the newest pending fix crosses into the locationd worker.

Grant precise location while using the app to enable the phone's GPS provider.
The listener runs only while the activity is visible and on-road. Denial,
approximate-only permission and missing GPS are supported. No background
permission or u-blox receiver is required. Phone fixes go directly to the
worker. The Android worker does not write LastGPSPosition. The location
publisher binds to loopback, which prevents LAN subscription but does not
isolate the data from other processes on the phone.

The adapter requires altitude, speed, course and their reported accuracies.
It rejects mock, incomplete, nonfinite, out-of-order, future and older-than-750-ms
fixes. Missing course can prevent a fix at rest. Horizontal speed and true
bearing give north/east velocity. Down velocity is approximated as zero.
The error model includes course uncertainty and a 1 m/s velocity noise floor.
These are engineering assumptions awaiting device validation. GPS freshness
expires after two seconds. Motion can continue without a valid absolute position.

Native sensor and GPS time use elapsed realtime. The worker converts Python
carState and liveCalibration timestamps from monotonic time, and reports
liveLocationKalman on the Python clock for torqued interpolation.

## Verification

Run `bash selfdrive/locationd/test/run_phone_replay.sh` with clang++, Cap'n Proto
compiler and development headers, and ZeroMQ headers. The synthetic host replay
uses the real estimator, generated model, IMU and odometry messages. It does
not exercise Android permissions, USB, or actual phone mounting.

Before vehicle use, bench test with actuation disabled. Check sensor axes in the
intended landscape orientation, gravity and gyro signs, timestamp alignment,
fix quality and dropout/recovery, calibration, stale streams and repeated
on-road transitions. Compare recorded output with an independent reference.
