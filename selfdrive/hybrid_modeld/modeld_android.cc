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

  setenv("ZMQ", "1", 1);

  const char *model_dir = env->GetStringUTFChars(j_model_dir, nullptr);
  if (model_dir == nullptr) {
    ALOGE("model_dir is null");
    return JNI_FALSE;
  }
  setenv("MODELD_DIR", model_dir, 1);
  ALOGI("Initializing C++ LegacyPilot hybrid_modeld from %s", model_dir);
  env->ReleaseStringUTFChars(j_model_dir, model_dir);

  auto ctx = std::make_unique<AndroidModelContext>();

  ctx->cam_intrinsics <<
    focal_x, 0.0f, cx,
    0.0f, focal_y, cy,
    0.0f, 0.0f, 1.0f;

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

JNIEXPORT jfloat JNICALL
Java_ai_flow_android_vision_NativeModelExecutor_nativeEvalFrame(
    JNIEnv *env, jclass,
    jobject j_yuv_buf,
    jint width, jint height,
    jint y_row_stride, jint uv_pixel_stride,
    jint u_offset, jint v_offset,
    jint frame_id, jlong timestamp_eof_ns) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_ctx == nullptr || j_yuv_buf == nullptr) {
    return -1.0f;
  }

  const uint8_t *src = static_cast<const uint8_t *>(env->GetDirectBufferAddress(j_yuv_buf));
  const jlong buf_cap = env->GetDirectBufferCapacity(j_yuv_buf);
  const size_t y_size = (size_t)width * (size_t)height;
  const size_t uv_size = y_size / 4;
  const size_t yuv_bytes = y_size + 2 * uv_size;
  if (src == nullptr || buf_cap < (jlong)(y_size + uv_size)) {
    ALOGE("Invalid YUV direct buffer: ptr=%p cap=%lld expected>=%zu", src, (long long)buf_cap, yuv_bytes);
    return -1.0f;
  }

  auto &ctx = *g_ctx;
  ensure_yuv_cl(ctx, width, height);

  const uint8_t *upload_ptr = src;
  if (uv_pixel_stride != 1 || y_row_stride != width || (size_t)u_offset != y_size || (size_t)v_offset != y_size + uv_size) {
    uint8_t *dst_y = ctx.i420_scratch.data();
    uint8_t *dst_u = dst_y + y_size;
    uint8_t *dst_v = dst_u + uv_size;

    if (y_row_stride == width) {
      std::memcpy(dst_y, src, y_size);
    } else {
      for (int r = 0; r < height; r++) {
        std::memcpy(dst_y + (size_t)r * width, src + (size_t)r * y_row_stride, width);
      }
    }

    if (uv_pixel_stride == 2) {
      // Interleaved chroma (NV21/NV12): u_offset and v_offset point to first U and V byte
      const size_t max_u = (buf_cap > u_offset) ? (size_t)(buf_cap - u_offset) : 0;
      const size_t max_v = (buf_cap > v_offset) ? (size_t)(buf_cap - v_offset) : 0;
      const uint8_t *su = src + u_offset;
      const uint8_t *sv = src + v_offset;
      for (size_t i = 0; i < uv_size; i++) {
        const size_t idx = i * 2;
        dst_u[i] = (idx < max_u) ? su[idx] : 128;
        dst_v[i] = (idx < max_v) ? sv[idx] : 128;
      }
    } else {
      std::memcpy(dst_u, src + u_offset, uv_size);
      std::memcpy(dst_v, src + v_offset, uv_size);
    }
    upload_ptr = ctx.i420_scratch.data();
  }

  CL_CHECK(clEnqueueWriteBuffer(ctx.queue, ctx.yuv_cl, CL_TRUE, 0, yuv_bytes, upload_ptr, 0, nullptr, nullptr));

  ctx.sm->update(0);
  if (ctx.sm->updated("lateralPlan")) {
    ctx.desire = (int)(*ctx.sm)["lateralPlan"].getLateralPlan().getDesire();
  }
  if (ctx.sm->updated("liveCalibration")) {
    auto rpy_calib = (*ctx.sm)["liveCalibration"].getLiveCalibration().getRpyCalib();
    Eigen::Vector3d device_from_calib_euler(rpy_calib[0], rpy_calib[1], rpy_calib[2]);
    ctx.model_transform_main = update_calibration_android(device_from_calib_euler, ctx.cam_intrinsics, false);
    ctx.model_transform_extra = update_calibration_android(device_from_calib_euler, ctx.cam_intrinsics, true);
    ctx.live_calib_seen = true;
  }

  float vec_desire[DESIRE_LEN] = {0};
  if (ctx.desire >= 0 && ctx.desire < DESIRE_LEN) {
    vec_desire[ctx.desire] = 1.0f;
  }

  uint32_t u_frame_id = (uint32_t)frame_id;
  uint32_t dropped_frames = (ctx.run_count > 0 && u_frame_id > ctx.last_frame_id) ? (u_frame_id - ctx.last_frame_id - 1) : 0;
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
    uint64_t ts_eof = (timestamp_eof_ns > 0) ? (uint64_t)timestamp_eof_ns : nanos_since_boot();
    model_publish(*ctx.pm, u_frame_id, u_frame_id, u_frame_id, frame_drop_ratio, *model_output,
                  ts_eof, exec_sec,
                  kj::ArrayPtr<const float>(ctx.model.output.data(), ctx.model.output.size()),
                  ctx.live_calib_seen || true);
    posenet_publish(*ctx.pm, u_frame_id, dropped_frames, *model_output, ts_eof, ctx.live_calib_seen || true);
  }

  ctx.last_frame_id = u_frame_id;
  return exec_ms;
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
