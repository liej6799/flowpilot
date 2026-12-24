#!/usr/bin/env bash
# Run after SCons has generated android/sensor_flowpilot.cpp.
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
gen="$tmp/cereal/gen/cpp"
mkdir -p "$gen" "$tmp/android"
capnp compile -oc++:"$gen" --src-prefix=cereal cereal/{car,log,custom,legacy}.capnp
jdk=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")
cat > "$tmp/android/log.h" <<'HEADER'
#define ANDROID_LOG_WARN 5
#define ANDROID_LOG_INFO 4
inline int __android_log_print(int, const char*, const char*, ...) { return 0; }
HEADER
cat > "$tmp/android/looper.h" <<'HEADER'
struct ALooper {};
enum { ALOOPER_PREPARE_ALLOW_NON_CALLBACKS = 1 };
inline ALooper* ALooper_prepare(int) { static ALooper l; return &l; }
int ALooper_pollOnce(int, int*, int*, void**);
HEADER
cat > "$tmp/android/sensor.h" <<'HEADER'
#pragma once
#include <cstdint>
#include <sys/types.h>
struct ALooper;
struct ASensorManager {};
struct ASensorEventQueue {};
struct ASensor { int type; };
enum { ASENSOR_TYPE_ACCELEROMETER=1, ASENSOR_TYPE_MAGNETIC_FIELD=2, ASENSOR_TYPE_GYROSCOPE=4,
       ASENSOR_TYPE_AMBIENT_TEMPERATURE=13, ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED=16 };
struct ASensorEvent {
  int type;
  int64_t timestamp;
  float data[3], temperature;
  struct { float x_uncalib, y_uncalib, z_uncalib, x_bias, y_bias, z_bias; } uncalibrated_gyro;
};
ASensorManager* ASensorManager_getInstanceForPackage(const char*);
const ASensor* ASensorManager_getDefaultSensor(ASensorManager*, int);
ASensorEventQueue* ASensorManager_createEventQueue(ASensorManager*, ALooper*, int, void*, void*);
int ASensorEventQueue_enableSensor(ASensorEventQueue*, const ASensor*);
int ASensorEventQueue_setEventRate(ASensorEventQueue*, const ASensor*, int);
ssize_t ASensorEventQueue_getEvents(ASensorEventQueue*, ASensorEvent*, size_t);
int ASensorEventQueue_disableSensor(ASensorEventQueue*, const ASensor*);
int ASensorManager_destroyEventQueue(ASensorManager*, ASensorEventQueue*);
HEADER
g++ -std=c++17 -pthread -I"$tmp" -I. -I"$jdk/include" -I"$jdk/include/linux" \
  system/sensord/{android/sensor_flowpilot.cpp,sensord.cc,tests/reader_test.cc} \
  "$gen"/*.c++ -lcapnp -lkj -o "$tmp/test"
timeout 10 "$tmp/test"
