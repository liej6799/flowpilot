#!/bin/bash
set -euo pipefail

source "$HOME/.venv/bin/activate"

NDK_DIR="${FLOWPILOT_NDK_DIR:-$HOME/.buildozer/android/platform/android-ndk-r28c}"
NDK_BIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin"
QT_ROOT="${QT_ANDROID_ROOT:-/opt/qt/5.15.2/android}"
JOBS="${BUILD_JOBS:-$(nproc)}"

generate_build_info() {
  echo "Generating common/build_info.json..."
  python3 - <<'PY'
import json
import os
import subprocess

def git(args, default=""):
  try:
    return subprocess.check_output(["git"] + args, encoding="utf-8").strip()
  except Exception:
    return default

with open("common/version.h", "r", encoding="utf-8") as f:
  version = f.read().split('"')[1].strip()

commit = os.environ.get("GITHUB_SHA") or git(["rev-parse", "HEAD"])
branch = os.environ.get("RELEASE_BRANCH") or os.environ.get("GITHUB_REF_NAME") or git(["rev-parse", "--abbrev-ref", "HEAD"]) or "release-legacy"
commit_date = git(["show", "--no-patch", "--format=%ct %ci", "HEAD"])
repo = os.environ.get("RELEASE_REPO") or os.environ.get("GITHUB_REPOSITORY") or "liej6799/flowpilot"
release_tag = os.environ.get("RELEASE_TAG") or ""
notes = git(["log", "-1", "--pretty=%s"])

info = {
  "version": version,
  "branch": branch,
  "commit": commit,
  "commit_date": commit_date,
  "repo": repo,
  "release_tag": release_tag,
  "notes": notes,
}
with open("common/build_info.json", "w", encoding="utf-8") as f:
  json.dump(info, f, indent=2)
print(json.dumps(info, indent=2))
PY
}

copy_qt_libs() {
  echo "Copying Qt5 Android arm64-v8a libraries from $QT_ROOT..."
  mkdir -p android/libs/arm64-v8a
  for lib in \
    libQt5AndroidExtras_arm64-v8a.so \
    libQt5Concurrent_arm64-v8a.so \
    libQt5Core_arm64-v8a.so \
    libQt5Gui_arm64-v8a.so \
    libQt5Location_arm64-v8a.so \
    libQt5Multimedia_arm64-v8a.so \
    libQt5Network_arm64-v8a.so \
    libQt5OpenGL_arm64-v8a.so \
    libQt5Positioning_arm64-v8a.so \
    libQt5PositioningQuick_arm64-v8a.so \
    libQt5Qml_arm64-v8a.so \
    libQt5QmlModels_arm64-v8a.so \
    libQt5Quick_arm64-v8a.so \
    libQt5Sql_arm64-v8a.so \
    libQt5Svg_arm64-v8a.so \
    libQt5Widgets_arm64-v8a.so \
    libQt5Xml_arm64-v8a.so; do
    cp -f "$QT_ROOT/lib/$lib" android/libs/arm64-v8a/
  done

  for plugin in \
    plugins/audio/libplugins_audio_qtaudio_opensles_arm64-v8a.so \
    plugins/bearer/libplugins_bearer_qandroidbearer_arm64-v8a.so \
    plugins/geoservices/libplugins_geoservices_qtgeoservices_mapboxgl_arm64-v8a.so \
    plugins/iconengines/libplugins_iconengines_qsvgicon_arm64-v8a.so \
    plugins/imageformats/libplugins_imageformats_qgif_arm64-v8a.so \
    plugins/imageformats/libplugins_imageformats_qjpeg_arm64-v8a.so \
    plugins/imageformats/libplugins_imageformats_qsvg_arm64-v8a.so \
    plugins/imageformats/libplugins_imageformats_qwebp_arm64-v8a.so \
    plugins/platforms/libplugins_platforms_qtforandroid_arm64-v8a.so \
    plugins/sqldrivers/libplugins_sqldrivers_qsqlite_arm64-v8a.so \
    plugins/styles/libplugins_styles_qandroidstyle_arm64-v8a.so; do
    cp -f "$QT_ROOT/$plugin" android/libs/arm64-v8a/
  done
}

# Function to build flowy
build_flowy() {
  echo "Building flowy..."
  generate_build_info
  (
    unset ANDROID_SDK_ROOT ANDROID_NDK_HOME ANDROID_NDK_ROOT ANDROID_NDK_LATEST_HOME
    export ANDROID_HOME="$HOME/.buildozer/android/platform/android-sdk"
    cd flowy
    CI=1 buildozer android debug
  )

  mkdir -p android/libs
  cp -f flowy/bin/openpilot-0.1-arm64-v8a-debug.aar android/libs/
}

# Function to build with scons
build_scons() {
  echo "Building native libs and openpilot with scons..."
  mkdir -p android/libs/arm64-v8a

  ## libusb
  "$NDK_DIR/ndk-build" -C third_party/libusb/android/jni USE_PC_NAME=1 -j"$JOBS"

  ## libjson11
  "$NDK_BIN/aarch64-linux-android30-clang++" -shared third_party/json11/json11.cpp -fPIC -O3 -o third_party/json11/libjson11.so

  ## liblmdb
  (
    cd third_party/lmdb
    make CC="$NDK_BIN/clang --target=aarch64-linux-android31" AR="$NDK_BIN/llvm-ar" liblmdb.so
  )

  # Build openpilot (native libs, Cython extensions, Qt UI, Panda firmware)
  QT_ANDROID_ROOT="$QT_ROOT" scons -j"$JOBS" .

  # Copy native & Qt libs into android/libs/arm64-v8a
  cp -f third_party/libusb/android/libs/arm64-v8a/libusb-1.0.so android/libs/arm64-v8a/
  cp -f third_party/lmdb/liblmdb.so android/libs/arm64-v8a/
  cp -f third_party/json11/libjson11.so android/libs/arm64-v8a/
  cp -f wrappers/libpandaflash.so android/libs/arm64-v8a/
  cp -f cereal/libmessaging.so android/libs/arm64-v8a/
  cp -f system/camerad/libcamerad.so android/libs/arm64-v8a/
  cp -f system/sensord/libsensord.so android/libs/arm64-v8a/
  cp -f selfdrive/locationd/liblocationd.so android/libs/arm64-v8a/
  cp -f selfdrive/loggerd/libloggerd.so android/libs/arm64-v8a/
  cp -f selfdrive/hybrid_modeld/libhybrid_modeld.so android/libs/arm64-v8a/
  cp -f selfdrive/ui/libflowpilot_ui_arm64-v8a.so android/libs/arm64-v8a/
  cp -f third_party/snpe/arm64-v8a/libSNPE.so android/libs/arm64-v8a/
  cp -f selfdrive/boardd/libpandad.so android/libs/arm64-v8a/
  copy_qt_libs
}

# Function to build the app
build_app() {
  echo "Building the Android release APK..."
  (
    unset ANDROID_SDK_ROOT
    export ANDROID_HOME="${FLOWPILOT_ANDROID_HOME:-$HOME/.buildozer/android/platform/android-sdk}"
    export QT_ANDROID_ROOT="$QT_ROOT"
    ./gradlew :android:assembleRelease \
      -x lintVitalRelease \
      -x lintVitalAnalyzeRelease \
      -x lintVitalReportRelease
  )
}

# Function to build everything
build_full() {
  echo "Building everything..."

  # On a clean checkout, bootstrap p4a recipes first so SCons has NDK + capnp/zmq/python3/acados/openssl headers & libs
  if [ ! -d "flowy/.buildozer/android/platform/build-arm64-v8a/build/libs_collections/openpilot/arm64-v8a" ]; then
    build_flowy
  fi

  build_scons
  build_flowy
  build_app
}

run() {
  "$@"
}

build_target="${1:-}"
if [ -z "$build_target" ]; then
  echo "Usage: $0 {full|scons|flowy|app|run}"
  exit 1
fi
shift

case "$build_target" in
  full)
    build_full
    ;;
  scons)
    build_scons
    ;;
  flowy)
    build_flowy
    ;;
  app)
    build_app
    ;;
  run)
    run "$@"
    ;;
  *)
    echo "Invalid argument: $build_target"
    echo "Usage: $0 {full|scons|flowy|app|run}"
    exit 1
    ;;
esac

echo "Build complete!"
