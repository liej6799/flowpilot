#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
gen="$build/cereal/gen/cpp"
mkdir -p "$gen"
capnp compile -oc++:"$gen" --src-prefix=cereal cereal/{car,log,custom,legacy}.capnp
clang++ -std=c++17 -DFLOWPILOT_LOCATION -I"$build" -I. -Ithird_party -Icereal \
  selfdrive/locationd/{locationd.cc,models/live_kf.cc,models/android_kf/live.cpp,test/phone_replay.cc} \
  rednose/helpers/{common_ekf,ekf_sym}.cc common/transformations/{orientation,coordinates}.cc \
  "$gen"/*.c++ -lcapnp -lkj -o "$build/replay"
"$build/replay"
