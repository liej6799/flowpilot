# Flowpilot migration to LegacyPilot service logic

## Target and baselines

Migrate the complete Flowpilot service stack to the behavior of the original LegacyPilot `master` at `e49b27f918e204476948597a5917db7f6554a269`. Keep the Flowpilot Android app as the integration target. Use LegacyPilot `native-android` at `455510ec0fc739d29e08f58e421cac889c6d77bb` for Android integration examples, test harnesses, and platform equivalents. The local native checkout has additional edits. Record a reviewed snapshot or individual diffs before using any of them.

The Flowpilot baseline is `3694bc5a68a748fa5dc0b2da5748ee2ccb4aad37` plus the working portable F3 THNEED asset in the working tree. The installed GPU-fix APK is `/mnt/data/flowpilot-0.2.3-gpu-arm64-v8a.apk`. Record both checksums before implementation and keep the signed APK available for rollback. The current Flowpilot model has two image tensors and 6,504 float outputs. The LegacyPilot Android driving model has one image tensor and 6,472 float outputs, with a different recurrent state. Treat each model, parser, calibration, and planner contract as a unit.

Sources for the inventory are the [original service registry](/root/legacypilot/selfdrive/manager/process_config.py:44), [native Android registry](/root/legacypilot/android_native/cpp/android/pipeline.cpp:95), [native service inventory](/root/legacypilot/android_native/MANAGER_INVENTORY.md), [Flowpilot manager registry](/root/flowpilot/selfdrive/manager/process_config.py:20), and [Flowpilot Android service declarations](/root/flowpilot/flowy/buildozer.spec:64).

## Previous implementation checkpoint

The service changes from this checkpoint were reverted on this branch. The checklist remains open.

- Flowpilot’s Android Python launcher packages the LegacyPilot lateral and longitudinal planner paths, longitudinal controller state machine, radar fusion, and shared calibration logic. The Android calibration reset remains connected. The port also reinstates control settings used by the migrated longitudinal path, adds the Android `clocksd` entry point, and applies LegacyPilot’s oversized-message handling to Android logging.
- Host fixtures compared six longitudinal state transitions, radar fusion, seven frames through both native MPC solvers, and 550 calibration samples with the original Python implementations. The fixtures use the same compiled solver models on both sides. Vehicle interfaces, car-specific CAN commands, and other rows below still need their own evidence.
- The first Android checkpoint uses the last working Flowpilot F3 GPU asset with SHA-256 `a05f19356e1e9a1f4eb22529c1b42a879c73069e3f191fd1d6203e43a98be1c9`. End-to-end parity with the original LegacyPilot model and full-service deployment remain open.

## Implementation order

1. **Pin the comparison and capture fixtures.** Create an implementation branch from the working Flowpilot baseline. Record the stock LegacyPilot `cereal` (`1b1ff66`), `opendbc` (`7371fdf`), and Panda (`30b661d`) revisions, the vehicle profiles, and the selected value of `dp_0813`. Capture synchronized camera frames, messages, and Params for an offline replay. Prefer fixtures with recorded CAN for each vehicle profile under review. Save reference outputs from the original LegacyPilot services and record the input fixture and exact source revision for each run.
2. **Integrate schemas, shared libraries, and the supervisor.** Compare Cap’n Proto field ordinals, types, defaults, and enums, then regenerate Python, C++, and Java bindings. Check service ports, frequencies, validity, timestamps, and producer ownership. Port the Params keys and lifecycle policies used by the selected LegacyPilot services. Add explicit old-to-new migrations for persisted Params and calibration where required. Connect the supervisor to Android lifecycle and permission handling. Resolve ZeroMQ/Python packaging, native ABI, DBC lookup, and parameter-directory compatibility before porting dependent services.
3. **Bring up data producers in replay.** Wire camera, sensors, clocks, USB Panda receive, vehicle identification, and board state. Compare decoded car state and health against the original on recorded data. Integrate the verified GPU path first for a camera and inference regression check, then run the selected LegacyPilot model/parser/calibration bundle for end-to-end parity. Verify frame IDs, camera intrinsics, tensor dimensions, timestamps, pose, and calibration messages before proceeding to planning.
4. **Port the driving services as a coordinated change.** Start with `locationd`, `paramsd`, `torqued`, and `radard`, then port both planners and `controlsd` with their helper modules. Integrate the matching vehicle interfaces and controllers. Compare lateral and longitudinal targets, controller state transitions, actuator requests, and alerts against the original on identical fixtures. Cover standstill and restart, driver override, engagement and disengagement, invalid messages, and stale inputs. Compare generated CAN output offline with transmission disabled and check firmware safety tests against the pinned revision.
5. **Integrate the remaining services.** Add driver monitoring, system services, logging and video, and platform adapters in the order listed below. Validate startup, scheduling, shutdown, and duplicate-worker prevention. Resolve the missing endpoints and disabled declarations explicitly, including prerequisites for any Android implementation. Verify logs against the schema expected by replay tools and validate that uploader or updater tests use local fixtures or test endpoints.
6. **Verify the merge and create the Android artifact.** Run the stock/native parity tools plus Android packaging and bench tests before moving the integration branch to a release candidate. Compare the final service registry against all source registries. Use the existing signing key for the upgrade test, verify the APK contents, and exercise the rollback on a bench device. This migration plan ends with replay and bench validation using `NoOutput`; live vehicle validation is a separate task.

## Checklist for the 32 original LegacyPilot services

Each row needs a recorded source revision, implementation or platform disposition, and passing acceptance evidence before checking it off. Phases reference the implementation order above.

| Done | Service | Phase | Work and acceptance |
| --- | --- | --- | --- |
| [ ] | `camerad` | 3 | Adapt Android capture to the chosen LegacyPilot road-camera contract. Verify metadata, intrinsics, resolution, stride, frame IDs, and driver-camera coexistence. |
| [ ] | `clocksd` | 3 | Port clock publications and establish monotonic timestamp alignment across CAN, cameras, and model output. |
| [ ] | `logcatd` | 5 | Use Android app-scoped log capture. Check conversion to the expected log event and rotation. |
| [ ] | `proclogd` | 5 | Port CPU and process telemetry using Android-accessible data. Verify results when process fields are unavailable. |
| [ ] | `logmessaged` | 5 | Map existing Flowpilot diagnostics to LegacyPilot message formats and retention. Verify normal and error events. |
| [ ] | `manage_athenad` | 5 | Specify the equivalent registration and remote-service lifecycle. Keep the entry pending until the deployment endpoint and account setup are available. Test against a mock server. |
| [ ] | `dmonitoringmodeld` | 5 | Port the original driver model and front-camera preprocessing. Validate inference and concurrent capture with the road camera. |
| [ ] | `loggerd` | 5 | Add route segmentation, `rlog`/`qlog`, message selection, and boot logs. Confirm that LegacyPilot tools can replay the result. |
| [ ] | `modeld` | 3 | Keep the GPU-fixed F3 model as a baseline, then integrate the selected LegacyPilot inference path with its own parser and state. Verify raw outputs and `modelV2` on the same clips. |
| [ ] | `sensord` | 3 | Use Android sensor APIs and preserve expected units, axes, timestamps, and stale-data behavior. |
| [ ] | `ui` | 5 | Adapt Flowpilot UI subscriptions to the new schema and supervisor. Verify engagement, alerts, calibration, and unavailable-service states. |
| [ ] | `soundd` | 5 | Map alert priority, sound selection, repetition, and Android audio focus. |
| [ ] | `locationd` | 4 | Port pose estimation and source validity handling. Verify prerecorded IMU, model odometry, and GPS sequences. |
| [ ] | `boardd` | 3 | Preserve the original disabled standalone scheduling entry. Verify board-I/O responsibilities through the single Android `pandad` owner. |
| [ ] | `calibrationd` | 3 | Replace the Android-specific Flowpilot calibration logic with the selected LegacyPilot behavior, with a separate camera adapter where needed. Check warm starts, invalid calibration, and reset. |
| [ ] | `torqued` | 4 | Port learning inputs, saturation and validity handling, and persisted state. Compare `liveTorqueParameters` in replay. |
| [ ] | `controlsd` | 4 | Port LegacyPilot engagement, actuation state, event and alert logic, lateral controllers, longitudinal state machine, and vehicle-model helpers together. Compare state transitions and actuator requests in replay. |
| [ ] | `deleter` | 5 | Implement route storage limits and protection for active recordings. Test with temporary fixtures. |
| [ ] | `dmonitoringd` | 5 | Port the original driver-monitoring policy. Verify fresh-result handling, alerts, and unavailable-camera behavior. |
| [ ] | `pandad` | 3–4 | Use Android USB permissions and the pinned Panda protocol. Compare receive, health, and reconnect behavior. Verify `NoOutput` throughout the replay and bench cutover. |
| [ ] | `paramsd` | 4 | Port vehicle-parameter estimation with per-vehicle persistence and invalid-sample handling. |
| [ ] | `ubloxd` | 5 | Add the receiver path where hardware is available. Replay UBX fixtures and verify Android location fallback. |
| [ ] | `plannerd` | 4 | Port both planners and their matching acados bindings, MPC, limits, and model time indices as a unit. Compare plans and plan validity against reference output. |
| [ ] | `radard` | 4 | Port LegacyPilot radar tracking and lead fusion with the car-specific radar interface. Verify fixtures both with radar points and with vision only. |
| [ ] | `thermald` | 5 | Connect original thermal and device-state logic to Android sensors and power APIs. Verify the state consumed by the supervisor. |
| [ ] | `tombstoned` | 5 | Use app-scoped Android crash artifacts. Check collection and restart behavior on test crashes. |
| [ ] | `updated` | 5 | Define the Android signed-package update equivalent and its off-road scheduling. Verify version and signing validation in a test environment. |
| [ ] | `uploader` | 5 | Port off-road queueing and upload policy. Check closed route files, retry, and resume against a test destination. |
| [ ] | `bridge` | 2, 5 | Specify any live topic bridge and implement the offline replay adapter. Verify serialization, validity, and producer ownership at both ends. |
| [ ] | `rtshield` | 5 | Record the EON-specific scheduler duty and verify the Android equivalent where the OS exposes it. Record unsupported operations in the platform matrix. |
| [ ] | `shutdownd` | 5 | Translate EON shutdown behavior to Android lifecycle and power handling. Verify orderly shutdown of app services. |
| [ ] | `androidd` | 5 | Map EON system hooks to supported Android app lifecycle and device-state APIs. Verify required callbacks and document hardware-specific gaps. |

## Additional declarations and Flowpilot entry points

These rows cover all 12 commented-out declarations from the original registry, including the three that LegacyPilot Android already runs. Review them individually before closing the migration.

| Done | Service or entry point | Work and acceptance |
| --- | --- | --- |
| [ ] | `encoderd` | Integrate Android MediaCodec and verify frame timestamps, segment boundaries, and encode-index alignment with `loggerd`. |
| [ ] | `pigeond` | Add Grey Panda UART GPS support where the receiver exists. Verify delivery to `ubloxd`. |
| [ ] | `statsd` | Integrate platform metrics and validate the output consumed by diagnostics and logs. |
| [ ] | `micd` | Record microphone support and permissions. Preserve the original disabled state until an Android use case is selected. |
| [ ] | `timezoned` | Record the Android OS timezone equivalent and the original disabled state. |
| [ ] | `stream_encoderd` | Evaluate separately from route encoding. Preserve the original disabled state. |
| [ ] | `mapsd` | Record map renderer requirements and the original disabled state. |
| [ ] | `navmodeld` | Record the navigation model and schema requirements and the original disabled state. |
| [ ] | `laikad` | Inventory the GNSS inputs and available receiver paths. Resolve the disabled declaration in both registries. |
| [ ] | `rawgpsd` | Document Android position fixes and raw GNSS as separate capabilities. Verify availability per device. |
| [ ] | `navd` | Record routing and instruction dependencies and the original disabled state. |
| [ ] | `webjoystick` | Inventory the existing debug/bench equivalent. Keep the original disabled declaration explicit. |
| [ ] | `manager`, `LoadingActivity`, `OnroadManager`, Android manifest, Buildozer service list | Map registration, start policy, owner, and lifecycle for every worker. Verify `managerState`, `IsOnroad`/`IsOffroad`, driver view, ignition changes, watchdog recovery, and shutdown. |
| [ ] | `CarInterface`, `CarState`, `CarController`, vehicle fingerprints, CAN parser/packer, DBCs, Panda safety hooks | Track separately from the process registry. Inventory all supported controller families, compare each selected controller on versioned vehicle fixtures, and record the actual source revision. The current LegacyPilot references do not provide a production Wuling controller. Pin and verify a separate Wuling source if Wuling parity is part of the merge. Treat the native Wuling shadow controller as a reference for proposals and replay. |
| [ ] | `keyvald`, `flowreset` | Preserve Android Params access and reset behavior through the new supervisor. Test migration, first launch, and restart. |
| [ ] | `debugd`, `remote_logger` and `service.py` | Map existing debugging entry points to the new diagnostics. Verify input schemas and routing. |
| [ ] | `modelparsed`, Java/JNI model publication | Give the selected model/parser path one publisher for `modelV2` and `cameraOdometry`. Verify the F3 rollback path and legacy parser together. |
| [ ] | `thermald_`, `flowpilot` desktop launcher | Map the Flowpilot manager alias and desktop-only entry. Verify platform selection and desktop launch if it remains supported. |

## Merge and release checks

- [ ] Each registry entry above has a reviewable source reference, owner, run policy, topics or Params, dependency revisions, and test evidence. Generate a registry comparison from the actual source declarations and check for unmapped services and duplicate publishers.
- [ ] Exercise cold start, warm start, on-road and off-road scheduling in replay, driver view, USB disconnect, camera loss, invalid and stale data, service crash and restart, and app upgrade with existing Params.
- [ ] Run the available LegacyPilot service, controls and torque, MPC, localization and Params, Panda, driver monitoring and system, and route-replay parity suites. Record numeric tolerances, intentional platform differences, and fixture hashes. Compare message contents and rates as well as process startup.
- [ ] Run SCons, Buildozer, and Gradle from a fresh build environment. Document or pin the existing Libtool and Python packaging compatibility fixes so the APK can be reproduced. Verify signing, architecture, packaged models, Python and native dependency completeness, and bench installation.
- [ ] Produce a per-service sign-off and a rollback record covering the previous signed APK and persisted Params. Keep replay and Android bench evidence separate from any future vehicle validation.
