#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
headers=$(python -c 'import sysconfig; print(sysconfig.get_path("include"))')
if [[ ! -f "$headers/Python.h" ]]; then
  headers="$HOME/.buildozer/android/platform/android-ndk-r28c/toolchains/llvm/prebuilt/linux-x86_64/python3/include/python3.11"
fi
cython --cplus -3 rednose/helpers/ekf_sym_pyx.pyx -o "$build/ekf_sym_pyx.cpp"
clang++ -std=c++17 -shared -fPIC -I. -Ithird_party -Irednose -I"$headers" \
  -I"$(python -c 'import numpy; print(numpy.get_include())')" "$build/ekf_sym_pyx.cpp" \
  rednose/helpers/{common_ekf,ekf_sym}.cc selfdrive/locationd/models/android_kf/car.cpp \
  -o "$build/ekf_sym_pyx.so"
PYTHONPATH=. python selfdrive/locationd/test/learner_replay.py "$build"
