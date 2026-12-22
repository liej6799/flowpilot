#pragma once

#include <string>

#include "system/hardware/base.h"
#include "common/util.h"

#if QCOM2
#include "system/hardware/tici/hardware.h"
#define Hardware HardwareTici
#elif QCOM
#include "system/hardware/eon/hardware.h"
#define Hardware HardwareEon
#else
#include "system/hardware/pc/hardware.h"
#define Hardware HardwarePC
#endif

namespace Path {
inline std::string log_root() {
  if (const char *env = getenv("LOG_ROOT")) {
    return env;
  }
#ifdef __ANDROID__
  return "/data/data/ai.flow.android/files/app/.comma/media/0/realdata";
#else
  return Hardware::PC() ? util::getenv("HOME") + "/.comma/media/0/realdata" : "/data/media/0/realdata";
#endif
}
inline std::string params() {
#ifdef __ANDROID__
  return util::getenv("PARAMS_ROOT", "/data/data/ai.flow.android/files/app/.comma/params");
#else
  return Hardware::PC() ? util::getenv("PARAMS_ROOT", util::getenv("HOME") + "/.comma/params") : "/data/params";
#endif
}
inline std::string rsa_file() {
#ifdef __ANDROID__
  return "/data/data/ai.flow.android/files/app/.comma/persist/comma/id_rsa";
#else
  return Hardware::PC() ? util::getenv("HOME") + "/.comma/persist/comma/id_rsa" : "/persist/comma/id_rsa";
#endif
}
}  // namespace Path
