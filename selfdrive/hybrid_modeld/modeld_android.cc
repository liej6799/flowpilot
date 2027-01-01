#include <jni.h>
#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include <eigen3/Eigen/Dense>

#include "cereal/messaging/messaging.h"
#include "common/clutil.h"
#include "common/params.h"
#include "common/timing.h"
#include "common/transformations/orientation.hpp"
#include "common/util.h"
#include "selfdrive/hybrid_modeld/models/driving.h"
#include "selfdrive/hybrid_modeld/models/nav.h"

#define LOG_TAG "hybrid_modeld"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

mat3 update_calibration_android(Eigen::Vector3d device_from_calib_euler,
                                const Eigen::Matrix<float, 3, 3, Eigen::RowMajor> &cam_intrinsics,
                                bool bigmodel_frame) {
  static const auto calib_from_medmodel = (Eigen::Matrix<float, 3, 3>() <<
     0.00000000e+00, 0.00000000e+00, 1.00000000e+00,
     1.09890110e-03, 0.00000000e+00, -2.81318681e-01,
    -2.25466395e-20, 1.09890110e-03, -5.23076923e-02).finished();

  static const auto calib_from_sbigmodel = (Eigen::Matrix<float, 3, 3>() <<
     0.00000000e+00,  7.31372216e-19,  1.00000000e+00,
     2.19780220e-03,  4.11497335e-19, -5.62637363e-01,
    -6.66298828e-20,  2.19780220e-03, -3.33626374e-01).finished();

  static const auto view_from_device = (Eigen::Matrix<float, 3, 3>() <<
     0.0,  1.0,  0.0,
     0.0,  0.0,  1.0,
     1.0,  0.0,  0.0).finished();

  Eigen::Matrix<float, 3, 3, Eigen::RowMajor> device_from_calib = euler2rot(device_from_calib_euler).cast<float>();
  auto calib_from_model = bigmodel_frame ? calib_from_sbigmodel : calib_from_medmodel;
  auto camera_from_calib = cam_intrinsics * view_from_device * device_from_calib;
  auto warp_matrix = camera_from_calib * calib_from_model;

  mat3 transform = {};
  for (int i = 0; i < 9; i++) {
    transform.v[i] = warp_matrix(i / 3, i % 3);
  }
  static const mat3 yuv_transform = get_model_yuv_transform();
  return matmul3(yuv_transform, transform);
}

struct AndroidModelContext {
  cl_device_id device_id = nullptr;
  cl_context context = nullptr;
  cl_command_queue queue = nullptr;
  cl_mem yuv_cl = nullptr;
  int yuv_width = 0;
  int yuv_height = 0;
  std::vector<uint8_t> i420_scratch;

  ModelState model = {};
  std::unique_ptr<PubMaster> pm;
  std::unique_ptr<SubMaster> sm;

  Eigen::Matrix<float, 3, 3, Eigen::RowMajor> cam_intrinsics;
  Eigen::Vector3d last_rpy_calib{0.0, 0.0, 0.0};
  mat3 model_transform_main = {};
  mat3 model_transform_extra = {};
  bool live_calib_seen = false;
  bool is_rhd = false;

  FirstOrderFilter frame_dropped_filter{0., 10., 1. / MODEL_FREQ};
  uint32_t last_frame_id = 0;
  uint32_t run_count = 0;
  int desire = 0;
  float driving_style[DRIVING_STYLE_LEN] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
  float nav_features[NAV_FEATURE_LEN] = {0};
};

std::mutex g_mutex;
std::unique_ptr<AndroidModelContext> g_ctx;
bool g_has_override_intrinsics = false;
float g_override_fx = 930.0f;
float g_override_fy = 930.0f;
float g_override_cx = 640.0f;
float g_override_cy = 360.0f;

void ensure_yuv_cl(AndroidModelContext &ctx, int width, int height) {
  if (ctx.yuv_cl != nullptr && ctx.yuv_width == width && ctx.yuv_height == height) {
    return;
  }
  if (ctx.yuv_cl != nullptr) {
    CL_CHECK(clReleaseMemObject(ctx.yuv_cl));
    ctx.yuv_cl = nullptr;
  }
  const size_t yuv_bytes = (size_t)width * (size_t)height * 3 / 2;
  ctx.yuv_cl = CL_CHECK_ERR(clCreateBuffer(ctx.context, CL_MEM_READ_ONLY, yuv_bytes, nullptr, &err));
  ctx.yuv_width = width;
  ctx.yuv_height = height;
  ctx.i420_scratch.resize(yuv_bytes);
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_ai_flow_android_vision_NativeModelExecutor_nativeInit(
    JNIEnv *env, jclass, jstring j_model_dir,
    jfloat focal_x, jfloat focal_y, jfloat cx, jfloat cy) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_ctx != nullptr) {
    return JNI_TRUE;
  }

  const char *model_dir = env->GetStringUTFChars(j_model_dir, nullptr);
  if (model_dir == nullptr) {
    ALOGE("model_dir is null");
    return JNI_FALSE;
  }
  setenv("MODELD_DIR", model_dir, 1);
  ALOGI("Initializing C++ LegacyPilot hybrid_modeld from %s", model_dir);
  env->ReleaseStringUTFChars(j_model_dir, model_dir);

  auto ctx = std::make_unique<AndroidModelContext>();

  const float fx = g_has_override_intrinsics ? g_override_fx : focal_x;
  const float fy = g_has_override_intrinsics ? g_override_fy : focal_y;
  const float cx_use = g_has_override_intrinsics ? g_override_cx : cx;
  const float cy_use = g_has_override_intrinsics ? g_override_cy : cy;
  ctx->cam_intrinsics <<
    fx, 0.0f, cx_use,
    0.0f, fy, cy_use,
    0.0f, 0.0f, 1.0f;
  ALOGI("hybrid_modeld cam_intrinsics: fx=%.1f fy=%.1f cx=%.1f cy=%.1f", fx, fy, cx_use, cy_use);

  cl_uint num_platforms = 0;
  cl_device_id gpu_dev = nullptr;
  if (clGetPlatformIDs(0, nullptr, &num_platforms) == CL_SUCCESS && num_platforms > 0) {
    std::vector<cl_platform_id> platforms(num_platforms);
    if (clGetPlatformIDs(num_platforms, platforms.data(), nullptr) == CL_SUCCESS) {
      for (cl_platform_id plat : platforms) {
        if (clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, 1, &gpu_dev, nullptr) == CL_SUCCESS && gpu_dev != nullptr) {
          break;
        }
      }
    }
  }
  ctx->device_id = (gpu_dev != nullptr) ? gpu_dev : cl_get_device_id(CL_DEVICE_TYPE_DEFAULT);

  char dev_name[256] = {0};
  char dev_vendor[256] = {0};
  cl_device_type dev_type = 0;
  clGetDeviceInfo(ctx->device_id, CL_DEVICE_NAME, sizeof(dev_name) - 1, dev_name, nullptr);
  clGetDeviceInfo(ctx->device_id, CL_DEVICE_VENDOR, sizeof(dev_vendor) - 1, dev_vendor, nullptr);
  clGetDeviceInfo(ctx->device_id, CL_DEVICE_TYPE, sizeof(dev_type), &dev_type, nullptr);
  ALOGI("OpenCL device: %s (%s) type=0x%llx (GPU=%d)",
        dev_name, dev_vendor, (unsigned long long)dev_type, (dev_type & CL_DEVICE_TYPE_GPU) ? 1 : 0);

  ctx->context = CL_CHECK_ERR(clCreateContext(nullptr, 1, &ctx->device_id, nullptr, nullptr, &err));
  ctx->queue = CL_CHECK_ERR(clCreateCommandQueue(ctx->context, ctx->device_id, 0, &err));

  model_init(&ctx->model, ctx->device_id, ctx->context);

  ctx->pm = std::make_unique<PubMaster>(std::vector<const char*>{"modelV2", "cameraOdometry"});
  ctx->sm = std::make_unique<SubMaster>(std::vector<const char*>{"lateralPlan", "liveCalibration"});

  Eigen::Vector3d zero_euler(0.0, 0.0, 0.0);
  ctx->model_transform_main = update_calibration_android(zero_euler, ctx->cam_intrinsics, false);
  ctx->model_transform_extra = update_calibration_android(zero_euler, ctx->cam_intrinsics, true);

  Params params;
  ctx->is_rhd = params.getBool("IsRhdDetected");
  params.putBool("ModelDReady", true);

  g_ctx = std::move(ctx);
  ALOGI("C++ LegacyPilot hybrid_modeld initialized (NET_OUTPUT_SIZE=%d)", NET_OUTPUT_SIZE);
  return JNI_TRUE;
}

__attribute__((visibility("default")))
void android_modeld_set_intrinsics(float fx, float fy, float cx, float cy) {
  if (fx <= 0.0f || fy <= 0.0f || cx <= 0.0f || cy <= 0.0f) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_has_override_intrinsics = true;
  g_override_fx = fx;
  g_override_fy = fy;
  g_override_cx = cx;
  g_override_cy = cy;
  if (g_ctx != nullptr) {
    g_ctx->cam_intrinsics <<
      fx, 0.0f, cx,
      0.0f, fy, cy,
      0.0f, 0.0f, 1.0f;
    g_ctx->model_transform_main = update_calibration_android(g_ctx->last_rpy_calib, g_ctx->cam_intrinsics, false);
    g_ctx->model_transform_extra = update_calibration_android(g_ctx->last_rpy_calib, g_ctx->cam_intrinsics, true);
    ALOGI("Updated hybrid_modeld cam_intrinsics: fx=%.1f fy=%.1f cx=%.1f cy=%.1f", fx, fy, cx, cy);
  }
}

__attribute__((visibility("default")))
float android_modeld_eval_planes(
    const uint8_t *y, const uint8_t *u, const uint8_t *v,
    int width, int height,
    int y_row_stride, int uv_row_stride, int uv_pixel_stride,
    uint32_t frame_id, uint64_t timestamp_eof_ns) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_ctx == nullptr || y == nullptr || u == nullptr || v == nullptr || width <= 0 || height <= 0) {
    return -1.0f;
  }

  auto &ctx = *g_ctx;
  ensure_yuv_cl(ctx, width, height);

  const size_t y_size = (size_t)width * (size_t)height;
  const size_t uv_size = y_size / 4;
  const size_t yuv_bytes = y_size + 2 * uv_size;
  const int uv_width = width / 2;
  const int uv_height = height / 2;

  // Fast path: camera_ndk.cc already packs tightly-contiguous I420; skip redundant 1.38 MB CPU copy
  const bool contiguous_i420 =
      (y_row_stride == width) &&
      (uv_pixel_stride == 1) &&
      (uv_row_stride == uv_width) &&
      (u == y + y_size) &&
      (v == u + uv_size);

  const uint8_t *upload_ptr = y;
  if (!contiguous_i420) {
    uint8_t *dst_y = ctx.i420_scratch.data();
    uint8_t *dst_u = dst_y + y_size;
    uint8_t *dst_v = dst_u + uv_size;

    if (y_row_stride == width) {
      std::memcpy(dst_y, y, y_size);
    } else {
      for (int r = 0; r < height; r++) {
        std::memcpy(dst_y + (size_t)r * width, y + (size_t)r * y_row_stride, width);
      }
    }

    if (uv_pixel_stride == 1 && uv_row_stride == uv_width) {
      std::memcpy(dst_u, u, uv_size);
      std::memcpy(dst_v, v, uv_size);
    } else {
      for (int r = 0; r < uv_height; r++) {
        const uint8_t *su = u + (size_t)r * uv_row_stride;
        const uint8_t *sv = v + (size_t)r * uv_row_stride;
        uint8_t *du = dst_u + (size_t)r * uv_width;
        uint8_t *dv = dst_v + (size_t)r * uv_width;
        for (int c = 0; c < uv_width; c++) {
          const size_t idx = (size_t)c * (size_t)uv_pixel_stride;
          du[c] = su[idx];
          dv[c] = sv[idx];
        }
      }
    }
    upload_ptr = dst_y;
  }

  CL_CHECK(clEnqueueWriteBuffer(ctx.queue, ctx.yuv_cl, CL_TRUE, 0, yuv_bytes, upload_ptr, 0, nullptr, nullptr));

  ctx.sm->update(0);
  if (ctx.sm->updated("lateralPlan")) {
    ctx.desire = (int)(*ctx.sm)["lateralPlan"].getLateralPlan().getDesire();
  }
  if (ctx.sm->updated("liveCalibration")) {
    auto rpy_calib = (*ctx.sm)["liveCalibration"].getLiveCalibration().getRpyCalib();
    if (rpy_calib.size() == 3) {
      ctx.last_rpy_calib = Eigen::Vector3d(rpy_calib[0], rpy_calib[1], rpy_calib[2]);
      ctx.model_transform_main = update_calibration_android(ctx.last_rpy_calib, ctx.cam_intrinsics, false);
      ctx.model_transform_extra = update_calibration_android(ctx.last_rpy_calib, ctx.cam_intrinsics, true);
      ctx.live_calib_seen = true;
    }
  }

  float vec_desire[DESIRE_LEN] = {0};
  if (ctx.desire >= 0 && ctx.desire < DESIRE_LEN) {
    vec_desire[ctx.desire] = 1.0f;
  }

  uint32_t dropped_frames = (ctx.run_count > 0 && frame_id > ctx.last_frame_id) ? (frame_id - ctx.last_frame_id - 1) : 0;
  float frames_dropped = ctx.frame_dropped_filter.update((float)std::min(dropped_frames, 10U));
  if (ctx.run_count < 10) {
    ctx.frame_dropped_filter.reset(0);
    frames_dropped = 0.0f;
  }
  ctx.run_count++;

  float frame_drop_ratio = frames_dropped / (1.0f + frames_dropped);

  VisionBuf buf = {ctx.yuv_cl, (size_t)width, (size_t)height};

  double mt1 = millis_since_boot();
  ModelOutput *model_output = model_eval_frame(
      &ctx.model, &buf, &buf,
      ctx.model_transform_main, ctx.model_transform_extra,
      vec_desire, ctx.is_rhd, ctx.driving_style, ctx.nav_features, false);
  double mt2 = millis_since_boot();
  float exec_ms = (float)(mt2 - mt1);
  float exec_sec = exec_ms / 1000.0f;

  if (model_output != nullptr) {
    uint64_t ts_eof = (timestamp_eof_ns > 0) ? timestamp_eof_ns : nanos_since_boot();
    model_publish(*ctx.pm, frame_id, frame_id, frame_id, frame_drop_ratio, *model_output,
                  ts_eof, exec_sec,
                  kj::ArrayPtr<const float>(ctx.model.output.data(), ctx.model.output.size()),
                  ctx.live_calib_seen || true);
    posenet_publish(*ctx.pm, frame_id, dropped_frames, *model_output, ts_eof, ctx.live_calib_seen || true);
  }

  if (frame_id == 0 || frame_id == 10 || (frame_id % 50) == 0) {
    ALOGI("hybrid_modeld GPU (NDK) frame=%u exec=%.1fms (%dx%d)", frame_id, exec_ms, width, height);
  }

  ctx.last_frame_id = frame_id;
  return exec_ms;
}

JNIEXPORT void JNICALL
Java_ai_flow_android_vision_NativeModelExecutor_nativeReset(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_ctx == nullptr) {
    return;
  }
  g_ctx->model.output.fill(0.0f);
#ifdef DESIRE
  std::memset(g_ctx->model.prev_desire, 0, sizeof(g_ctx->model.prev_desire));
  std::memset(g_ctx->model.pulse_desire, 0, sizeof(g_ctx->model.pulse_desire));
#endif
  g_ctx->frame_dropped_filter.reset(0.0f);
  g_ctx->last_frame_id = 0;
  g_ctx->run_count = 0;
  g_ctx->desire = 0;
  ALOGI("Reset C++ LegacyPilot hybrid_modeld recurrent/frame-drop state for new trip");
}

JNIEXPORT void JNICALL
Java_ai_flow_android_vision_NativeModelExecutor_nativeDispose(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_ctx == nullptr) {
    return;
  }
  model_free(&g_ctx->model);
  if (g_ctx->yuv_cl != nullptr) {
    CL_CHECK(clReleaseMemObject(g_ctx->yuv_cl));
  }
  if (g_ctx->queue != nullptr) {
    CL_CHECK(clReleaseCommandQueue(g_ctx->queue));
  }
  if (g_ctx->context != nullptr) {
    CL_CHECK(clReleaseContext(g_ctx->context));
  }
  g_ctx.reset();
  ALOGI("C++ LegacyPilot hybrid_modeld disposed");
}

}  // extern "C"
