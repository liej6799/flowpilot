#include "phone_gps.h"

#include <android/log.h>
#include <jni.h>

namespace {
// All entry points here run on the main looper. Keep only a weak reference so
// a stopped activity cannot retain the UI or unregister its replacement.
jweak listener = nullptr;

bool failed(JNIEnv *env) {
  if (!env->ExceptionCheck()) return false;
  env->ExceptionClear();
  __android_log_print(ANDROID_LOG_WARN, "PhoneGps", "Location API unavailable or permission revoked");
  return true;
}

void unsubscribe(JNIEnv *env, jobject manager, jclass cls) {
  jobject old = env->NewLocalRef(listener);
  env->DeleteWeakGlobalRef(listener);
  listener = nullptr;
  if (!old || failed(env)) return;
  auto remove = env->GetMethodID(cls, "removeUpdates", "(Landroid/location/LocationListener;)V");
  if (!failed(env)) {
    env->CallVoidMethod(manager, remove, old);
    failed(env);
  }
}
}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_setGpsEnabled(JNIEnv *env, jobject activity, jboolean enable) {
  bool owner = listener && env->IsSameObject(activity, listener);
  if (owner == bool(enable)) return;

  auto cls = env->GetObjectClass(activity);
  auto service = env->GetMethodID(cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
  if (failed(env)) return;
  auto location = env->NewStringUTF("location");
  if (failed(env)) return;
  auto manager = env->CallObjectMethod(activity, service, location);
  if (failed(env) || !manager) return;
  auto manager_cls = env->GetObjectClass(manager);
  if (listener) unsubscribe(env, manager, manager_cls);
  if (!enable) return;

  // A null Looper selects this thread's looper. The activity is the listener.
  auto request = env->GetMethodID(manager_cls, "requestLocationUpdates",
      "(Ljava/lang/String;JFLandroid/location/LocationListener;Landroid/os/Looper;)V");
  if (failed(env)) return;
  auto provider = env->NewStringUTF("gps");
  if (failed(env)) return;
  listener = env->NewWeakGlobalRef(activity);
  if (failed(env) || !listener) return;
  env->CallVoidMethod(manager, request, provider, jlong{1000}, 0.0, activity, nullptr);
  if (failed(env)) {
    env->DeleteWeakGlobalRef(listener);
    listener = nullptr;
  }
}

extern "C" JNIEXPORT void JNICALL
Java_ai_flow_android_AndroidLauncher_onLocationChanged(JNIEnv *env, jobject activity, jobject location) {
  if (!listener || !env->IsSameObject(listener, activity) || !location) return;

  auto cls = env->GetObjectClass(location);
  auto method = [&](const char *name, const char *signature) {
    return env->GetMethodID(cls, name, signature);
  };
  for (auto name : {"hasAltitude", "hasSpeed", "hasBearing", "hasAccuracy",
                    "hasVerticalAccuracy", "hasSpeedAccuracy", "hasBearingAccuracy"}) {
    auto id = method(name, "()Z");
    if (failed(env)) return;
    bool present = env->CallBooleanMethod(location, id);
    if (failed(env) || !present) return;
  }
  auto mock = method("isFromMockProvider", "()Z");
  if (failed(env)) return;
  bool simulated = env->CallBooleanMethod(location, mock);
  if (failed(env) || simulated) return;

  PhoneFix fix{};
  auto read = [&](const char *name, auto &value, const char *signature, auto call) {
    auto id = method(name, signature);
    if (failed(env)) return false;
    value = (env->*call)(location, id);
    return !failed(env);
  };
  if (read("getElapsedRealtimeNanos", fix.elapsed_ns, "()J", &JNIEnv::CallLongMethod) &&
      read("getTime", fix.utc_ms, "()J", &JNIEnv::CallLongMethod) &&
      read("getLatitude", fix.lat, "()D", &JNIEnv::CallDoubleMethod) &&
      read("getLongitude", fix.lon, "()D", &JNIEnv::CallDoubleMethod) &&
      read("getAltitude", fix.altitude, "()D", &JNIEnv::CallDoubleMethod) &&
      read("getSpeed", fix.speed, "()F", &JNIEnv::CallFloatMethod) &&
      read("getBearing", fix.bearing, "()F", &JNIEnv::CallFloatMethod) &&
      read("getAccuracy", fix.horizontal_std, "()F", &JNIEnv::CallFloatMethod) &&
      read("getVerticalAccuracyMeters", fix.vertical_std, "()F", &JNIEnv::CallFloatMethod) &&
      read("getSpeedAccuracyMetersPerSecond", fix.speed_std, "()F", &JNIEnv::CallFloatMethod) &&
      read("getBearingAccuracyDegrees", fix.bearing_std, "()F", &JNIEnv::CallFloatMethod)) {
    submit_phone_fix(fix);
  }
}
