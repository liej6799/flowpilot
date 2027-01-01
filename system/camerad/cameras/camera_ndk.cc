#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraError.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCaptureRequest.h>
#include <dlfcn.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include "cereal/messaging/messaging.h"
#include "common/timing.h"

#define LOG_TAG "camerad_ndk"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

using VisionPushPlanesFn = void (*)(
    const uint8_t *y, const uint8_t *u, const uint8_t *v,
    int width, int height,
    int y_row_stride, int uv_row_stride, int uv_pixel_stride,
    uint32_t frame_id, uint64_t timestamp_eof_ns);

using SetIntrinsicsFn = void (*)(float fx, float fy, float cx, float cy);

using ModelEvalPlanesFn = float (*)(
    const uint8_t *y, const uint8_t *u, const uint8_t *v,
    int width, int height,
    int y_row_stride, int uv_row_stride, int uv_pixel_stride,
    uint32_t frame_id, uint64_t timestamp_eof_ns);

template <typename Fn>
Fn resolve_symbol(const char *lib_name, const char *sym_name, bool &logged) {
  void *sym = nullptr;
  void *handle = dlopen(lib_name, RTLD_NOLOAD | RTLD_LAZY);
  if (handle != nullptr) {
    sym = dlsym(handle, sym_name);
    dlclose(handle);
  }
  if (sym == nullptr) {
    sym = dlsym(RTLD_DEFAULT, sym_name);
  }
  if (sym != nullptr && !logged) {
    logged = true;
    ALOGI("Resolved %s from %s", sym_name, lib_name);
  }
  return reinterpret_cast<Fn>(sym);
}

struct PendingModelFrame {
  std::vector<uint8_t> i420;
  int width = 0;
  int height = 0;
  uint32_t frame_id = 0;
  uint64_t timestamp_eof_ns = 0;
  bool ready = false;
};

class NdkCamera {
public:
  bool start(const std::string &requested_id, int width, int height, int target_fps) {
    std::lock_guard<std::mutex> lock(lifecycle_mtx_);
    if (running_) {
      if (is_running()) {
        return true;
      }
      ALOGW("NDK Camera2 lost or stalled; cleaning up before restart");
      stopping_.store(true, std::memory_order_release);
      cleanup_locked();
      stop_model_worker_locked();
      running_ = false;
      running_atomic_.store(false, std::memory_order_release);
    }

    device_lost_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);

    if (!pm_) {
      pm_ = std::make_unique<PubMaster>(std::vector<const char *>{"wideRoadCameraState"});
    }

    manager_ = ACameraManager_create();
    if (!manager_) {
      ALOGE("ACameraManager_create failed");
      return false;
    }

    std::string camera_id = choose_camera_id(requested_id);
    if (camera_id.empty()) {
      ALOGE("No usable camera found");
      cleanup_locked();
      return false;
    }

    int32_t fps_min = target_fps;
    int32_t fps_max = target_fps;
    bool has_fps_range = false;
    bool supports_af_off = false;
    bool supports_af_continuous_video = false;
    float min_focus_distance = 0.0f;
    query_characteristics(camera_id, width, height, target_fps,
                          fps_min, fps_max, has_fps_range,
                          supports_af_off, supports_af_continuous_video, min_focus_distance);

    // Push measured real lens intrinsics to UI and modeld
    vision_intrinsics_pushed_ = false;
    model_intrinsics_pushed_ = false;
    push_intrinsics_if_available();

    media_status_t mstatus = AImageReader_new(width, height, AIMAGE_FORMAT_YUV_420_888, 5, &reader_);
    if (mstatus != AMEDIA_OK || !reader_) {
      ALOGE("AImageReader_new(%dx%d) failed: %d", width, height, (int)mstatus);
      cleanup_locked();
      return false;
    }

    image_listener_.context = this;
    image_listener_.onImageAvailable = &NdkCamera::on_image_available_cb;
    mstatus = AImageReader_setImageListener(reader_, &image_listener_);
    if (mstatus != AMEDIA_OK) {
      ALOGE("AImageReader_setImageListener failed: %d", (int)mstatus);
      cleanup_locked();
      return false;
    }

    mstatus = AImageReader_getWindow(reader_, &window_);
    if (mstatus != AMEDIA_OK || !window_) {
      ALOGE("AImageReader_getWindow failed: %d", (int)mstatus);
      cleanup_locked();
      return false;
    }

    device_callbacks_.context = this;
    device_callbacks_.onDisconnected = &NdkCamera::on_device_disconnected_cb;
    device_callbacks_.onError = &NdkCamera::on_device_error_cb;

    camera_status_t cstatus = ACameraManager_openCamera(
        manager_, camera_id.c_str(), &device_callbacks_, &device_);
    if (cstatus != ACAMERA_OK || !device_) {
      ALOGE("ACameraManager_openCamera(%s) failed: %d", camera_id.c_str(), (int)cstatus);
      cleanup_locked();
      return false;
    }

    cstatus = ACaptureSessionOutputContainer_create(&output_container_);
    if (cstatus != ACAMERA_OK || !output_container_) {
      ALOGE("ACaptureSessionOutputContainer_create failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    cstatus = ACaptureSessionOutput_create(window_, &session_output_);
    if (cstatus != ACAMERA_OK || !session_output_) {
      ALOGE("ACaptureSessionOutput_create failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    cstatus = ACaptureSessionOutputContainer_add(output_container_, session_output_);
    if (cstatus != ACAMERA_OK) {
      ALOGE("ACaptureSessionOutputContainer_add failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    session_callbacks_.context = this;
    session_callbacks_.onClosed = &NdkCamera::on_session_closed_cb;
    session_callbacks_.onReady = &NdkCamera::on_session_ready_cb;
    session_callbacks_.onActive = &NdkCamera::on_session_active_cb;

    cstatus = ACameraDevice_createCaptureSession(
        device_, output_container_, &session_callbacks_, &session_);
    if (cstatus != ACAMERA_OK || !session_) {
      ALOGE("ACameraDevice_createCaptureSession failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    cstatus = ACameraDevice_createCaptureRequest(device_, TEMPLATE_PREVIEW, &request_);
    if (cstatus != ACAMERA_OK || !request_) {
      ALOGW("TEMPLATE_PREVIEW failed (%d), falling back to TEMPLATE_RECORD", (int)cstatus);
      cstatus = ACameraDevice_createCaptureRequest(device_, TEMPLATE_RECORD, &request_);
      if (cstatus != ACAMERA_OK || !request_) {
        ALOGE("ACameraDevice_createCaptureRequest failed: %d", (int)cstatus);
        cleanup_locked();
        return false;
      }
    }

    cstatus = ACameraOutputTarget_create(window_, &output_target_);
    if (cstatus != ACAMERA_OK || !output_target_) {
      ALOGE("ACameraOutputTarget_create failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    cstatus = ACaptureRequest_addTarget(request_, output_target_);
    if (cstatus != ACAMERA_OK) {
      ALOGE("ACaptureRequest_addTarget failed: %d", (int)cstatus);
      cleanup_locked();
      return false;
    }

    if (has_fps_range) {
      int32_t fps_range[2] = {fps_min, fps_max};
      ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, fps_range);
      ALOGI("Selected NDK camera %s FPS range: [%d, %d]", camera_id.c_str(), fps_min, fps_max);
    }

    // Lock focus at optical infinity (0 diopters) to prevent AF hunting/focus-breathing
    // from shifting camera geometry and triggering calibrationd recalibrations while driving.
    if (supports_af_off) {
      uint8_t af_mode = ACAMERA_CONTROL_AF_MODE_OFF;
      ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_MODE, 1, &af_mode);
      if (min_focus_distance > 0.0f) {
        float focus_infinity = 0.0f;
        ACaptureRequest_setEntry_float(request_, ACAMERA_LENS_FOCUS_DISTANCE, 1, &focus_infinity);
      }
      ALOGI("Locked NDK camera %s focus to infinity (AF_MODE_OFF, min_focus_dist=%.2f)",
            camera_id.c_str(), min_focus_distance);
    } else if (supports_af_continuous_video) {
      uint8_t af_mode = ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
      ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_MODE, 1, &af_mode);
      uint8_t af_trigger = ACAMERA_CONTROL_AF_TRIGGER_CANCEL;
      ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_TRIGGER, 1, &af_trigger);
    }

    // Disable heavy Camera HAL ISP CPU post-processing (MFNR, sharpening, EIS, OIS, face detect)
    // to cut vendor.qti.camera.provider CPU and keep camera geometry stable for calibrationd.
    uint8_t nr_off = ACAMERA_NOISE_REDUCTION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_NOISE_REDUCTION_MODE, 1, &nr_off);
    uint8_t edge_off = ACAMERA_EDGE_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_EDGE_MODE, 1, &edge_off);
    uint8_t vs_off = ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, 1, &vs_off);
    uint8_t ois_off = ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, 1, &ois_off);
    uint8_t hp_off = ACAMERA_HOT_PIXEL_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_HOT_PIXEL_MODE, 1, &hp_off);
    uint8_t fd_off = ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_STATISTICS_FACE_DETECT_MODE, 1, &fd_off);
    uint8_t dc_off = ACAMERA_DISTORTION_CORRECTION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_DISTORTION_CORRECTION_MODE, 1, &dc_off);

    start_model_worker_locked();

    cstatus = ACameraCaptureSession_setRepeatingRequest(session_, nullptr, 1, &request_, nullptr);
    if (cstatus != ACAMERA_OK) {
      ALOGE("ACameraCaptureSession_setRepeatingRequest failed: %d", (int)cstatus);
      stop_model_worker_locked();
      cleanup_locked();
      return false;
    }

    cam_fps_t0_ms_ = millis_since_boot();
    cam_fps_frames_ = 0;
    target_fps_ = (target_fps > 0) ? target_fps : 20;
    next_emit_ns_ = 0;
    start_time_ms_.store((int64_t)cam_fps_t0_ms_, std::memory_order_relaxed);
    last_frame_ms_.store(0, std::memory_order_relaxed);
    running_ = true;
    running_atomic_.store(true, std::memory_order_release);
    ALOGI("NDK Camera2 started: id=%s %dx%d target=%dfps fx=%.1f fy=%.1f cx=%.1f cy=%.1f",
          camera_id.c_str(), width, height, target_fps, cam_fx_, cam_fy_, cam_cx_, cam_cy_);
    return true;
  }

  bool is_running() const {
    if (!running_atomic_.load(std::memory_order_acquire) ||
        device_lost_.load(std::memory_order_acquire)) {
      return false;
    }
    int64_t ref_ms = last_frame_ms_.load(std::memory_order_relaxed);
    if (ref_ms == 0) {
      ref_ms = start_time_ms_.load(std::memory_order_relaxed);
    }
    if (ref_ms > 0) {
      int64_t now_ms = (int64_t)millis_since_boot();
      if (now_ms - ref_ms > 5000) {
        return false;
      }
    }
    return true;
  }

  void stop() {
    std::lock_guard<std::mutex> lock(lifecycle_mtx_);
    stopping_.store(true, std::memory_order_release);
    running_atomic_.store(false, std::memory_order_release);
    device_lost_.store(false, std::memory_order_release);
    cleanup_locked();
    stop_model_worker_locked();
    running_ = false;
    last_frame_ms_.store(0, std::memory_order_relaxed);
    start_time_ms_.store(0, std::memory_order_relaxed);
    ALOGI("NDK Camera2 stopped");
  }

  void set_model_enabled(bool enabled) {
    model_enabled_.store(enabled, std::memory_order_release);
    if (enabled) {
      model_intrinsics_pushed_ = false;
      push_intrinsics_if_available();
    } else {
      model_fn_ = nullptr;
      model_logged_ = false;
      model_intrinsics_pushed_ = false;
    }
  }

  void set_display_rotation(int rotation) {
    int prev = display_rotation_.exchange(rotation, std::memory_order_relaxed);
    if (prev != rotation) {
      int display_deg = (rotation == 3) ? 270 : 90;
      bool rot180 = (((sensor_orientation_.load(std::memory_order_relaxed) - display_deg + 360) % 360) == 180);
      ALOGI("Updated camera display rotation=%d (sensor_orientation=%d -> rotate_180=%d)",
            rotation, sensor_orientation_.load(std::memory_order_relaxed), rot180 ? 1 : 0);
    }
  }

  void dispose() {
    stop();
    std::lock_guard<std::mutex> lock(lifecycle_mtx_);
    std::lock_guard<std::mutex> flock(frame_mtx_);
    pm_.reset();
    vision_fn_ = nullptr;
    model_fn_ = nullptr;
    vision_logged_ = false;
    model_logged_ = false;
  }

private:
  void push_intrinsics_if_available() {
    if (!vision_intrinsics_pushed_) {
      bool dummy = false;
      auto fn = resolve_symbol<SetIntrinsicsFn>(
          "libflowpilot_ui_arm64-v8a.so", "android_visionipc_set_intrinsics", dummy);
      if (fn) {
        fn(cam_fx_, cam_fy_, cam_cx_, cam_cy_);
        vision_intrinsics_pushed_ = true;
        ALOGI("Pushed intrinsics to Qt UI: fx=%.1f fy=%.1f cx=%.1f cy=%.1f",
              cam_fx_, cam_fy_, cam_cx_, cam_cy_);
      }
    }
    if (model_enabled_.load(std::memory_order_acquire) && !model_intrinsics_pushed_) {
      bool dummy = false;
      auto fn = resolve_symbol<SetIntrinsicsFn>(
          "libhybrid_modeld.so", "android_modeld_set_intrinsics", dummy);
      if (fn) {
        fn(cam_fx_, cam_fy_, cam_cx_, cam_cy_);
        model_intrinsics_pushed_ = true;
        ALOGI("Pushed intrinsics to hybrid_modeld: fx=%.1f fy=%.1f cx=%.1f cy=%.1f",
              cam_fx_, cam_fy_, cam_cx_, cam_cy_);
      }
    }
  }

  void start_model_worker_locked() {
    if (model_worker_.joinable()) {
      return;
    }
    model_worker_stop_.store(false, std::memory_order_release);
    model_worker_ = std::thread(&NdkCamera::model_worker_loop, this);
  }

  void stop_model_worker_locked() {
    model_worker_stop_.store(true, std::memory_order_release);
    model_cv_.notify_all();
    if (model_worker_.joinable()) {
      model_worker_.join();
    }
    std::lock_guard<std::mutex> lk(model_mtx_);
    pending_frame_.ready = false;
  }

  void pin_current_thread_to_big_cores() {
    long ncpus = sysconf(_SC_NPROCESSORS_CONF);
    if (ncpus <= 1 || ncpus > CPU_SETSIZE) {
      return;
    }
    std::vector<long> max_freqs(ncpus, 0);
    long min_freq = LONG_MAX;
    long max_freq = 0;
    for (long i = 0; i < ncpus; i++) {
      std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/cpuinfo_max_freq";
      std::ifstream f(path);
      long val = 0;
      if (f >> val && val > 0) {
        max_freqs[i] = val;
        if (val < min_freq) min_freq = val;
        if (val > max_freq) max_freq = val;
      }
    }
    if (max_freq > min_freq && min_freq > 0) {
      cpu_set_t set;
      CPU_ZERO(&set);
      int count = 0;
      for (long i = 0; i < ncpus; i++) {
        if (max_freqs[i] > min_freq) {
          CPU_SET((int)i, &set);
          count++;
        }
      }
      if (count > 0 && sched_setaffinity(0, sizeof(set), &set) == 0) {
        ALOGI("Pinned model_worker thread to %d BIG cores (max_freq=%ld kHz)", count, max_freq);
      }
    }
    setpriority(PRIO_PROCESS, 0, -4);
  }

  void model_worker_loop() {
    pin_current_thread_to_big_cores();
    std::vector<uint8_t> work_i420;
    double fps_t0_ms = millis_since_boot();
    int eval_count = 0;
    double exec_sum_ms = 0.0;

    while (!model_worker_stop_.load(std::memory_order_acquire)) {
      int width = 0, height = 0;
      uint32_t fid = 0;
      uint64_t ts_eof = 0;

      {
        std::unique_lock<std::mutex> lk(model_mtx_);
        model_cv_.wait(lk, [&] {
          return model_worker_stop_.load(std::memory_order_acquire) || pending_frame_.ready;
        });
        if (model_worker_stop_.load(std::memory_order_acquire)) {
          break;
        }
        work_i420.swap(pending_frame_.i420);
        width = pending_frame_.width;
        height = pending_frame_.height;
        fid = pending_frame_.frame_id;
        ts_eof = pending_frame_.timestamp_eof_ns;
        pending_frame_.ready = false;
      }

      if (!model_enabled_.load(std::memory_order_acquire) || width <= 0 || height <= 0) {
        continue;
      }

      if (!model_intrinsics_pushed_) {
        push_intrinsics_if_available();
      }
      if (!model_fn_) {
        model_fn_ = resolve_symbol<ModelEvalPlanesFn>(
            "libhybrid_modeld.so", "android_modeld_eval_planes", model_logged_);
      }
      if (!model_fn_) {
        continue;
      }

      const size_t y_size = (size_t)width * (size_t)height;
      const size_t uv_size = y_size / 4;
      if (work_i420.size() < y_size + 2 * uv_size) {
        continue;
      }

      const uint8_t *y = work_i420.data();
      const uint8_t *u = y + y_size;
      const uint8_t *v = u + uv_size;
      float exec_ms = model_fn_(y, u, v, width, height, width, width / 2, 1, fid, ts_eof);
      if (exec_ms >= 0.0f) {
        eval_count++;
        exec_sum_ms += exec_ms;
        if (eval_count >= 100) {
          double now_ms = millis_since_boot();
          double dt_s = std::max(0.001, (now_ms - fps_t0_ms) / 1000.0);
          ALOGI("Model worker stats: %.1f FPS, avg_exec=%.1f ms (last=%.1f ms, frame=%u)",
                eval_count / dt_s, exec_sum_ms / eval_count, exec_ms, fid);
          fps_t0_ms = now_ms;
          eval_count = 0;
          exec_sum_ms = 0.0;
        }
      }
    }
  }

  std::string choose_camera_id(const std::string &requested_id) {
    ACameraIdList *id_list = nullptr;
    if (ACameraManager_getCameraIdList(manager_, &id_list) != ACAMERA_OK || !id_list) {
      return requested_id;
    }

    std::string chosen;
    if (!requested_id.empty()) {
      for (int i = 0; i < id_list->numCameras; i++) {
        if (requested_id == id_list->cameraIds[i]) {
          chosen = requested_id;
          break;
        }
      }
    }

    if (chosen.empty()) {
      for (int i = 0; i < id_list->numCameras; i++) {
        const char *id = id_list->cameraIds[i];
        ACameraMetadata *chars = nullptr;
        if (ACameraManager_getCameraCharacteristics(manager_, id, &chars) == ACAMERA_OK && chars) {
          ACameraMetadata_const_entry entry;
          if (ACameraMetadata_getConstEntry(chars, ACAMERA_LENS_FACING, &entry) == ACAMERA_OK &&
              entry.count > 0 && entry.data.u8[0] == ACAMERA_LENS_FACING_BACK) {
            chosen = id;
            ACameraMetadata_free(chars);
            break;
          }
          ACameraMetadata_free(chars);
        }
      }
    }

    if (chosen.empty() && id_list->numCameras > 0) {
      chosen = id_list->cameraIds[0];
    }

    ACameraManager_deleteCameraIdList(id_list);
    return chosen;
  }

  void query_characteristics(const std::string &camera_id, int width, int height, int target_fps,
                             int32_t &best_min, int32_t &best_max,
                             bool &has_fps_range, bool &supports_af_off,
                             bool &supports_af_video, float &min_focus_distance) {
    cam_fx_ = 930.0f;
    cam_fy_ = 930.0f;
    cam_cx_ = width * 0.5f;
    cam_cy_ = height * 0.5f;

    ACameraMetadata *chars = nullptr;
    if (ACameraManager_getCameraCharacteristics(manager_, camera_id.c_str(), &chars) != ACAMERA_OK || !chars) {
      return;
    }

    // Read real camera focal length & sensor physical size for exact geometry across any Android phone
    bool intrinsics_found = false;
    ACameraMetadata_const_entry intrinsic_entry;
    ACameraMetadata_const_entry active_entry;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_LENS_INTRINSIC_CALIBRATION, &intrinsic_entry) == ACAMERA_OK &&
        intrinsic_entry.count >= 4 &&
        ACameraMetadata_getConstEntry(chars, ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &active_entry) == ACAMERA_OK &&
        active_entry.count >= 4) {
      float raw_fx = intrinsic_entry.data.f[0];
      float raw_fy = intrinsic_entry.data.f[1];
      int32_t active_w = active_entry.data.i32[2] - active_entry.data.i32[0];
      int32_t active_h = active_entry.data.i32[3] - active_entry.data.i32[1];
      if (raw_fx > 10.0f && raw_fy > 10.0f && active_w > 0 && active_h > 0) {
        // 16:9 video capture center-crops vertically from the 4:3 sensor, preserving horizontal scale
        float scale = (float)width / (float)active_w;
        cam_fx_ = raw_fx * scale;
        cam_fy_ = raw_fy * scale;
        cam_cx_ = width * 0.5f;
        cam_cy_ = height * 0.5f;
        intrinsics_found = true;
        ALOGI("NDK camera %s intrinsic calibration: raw_f=(%.1f,%.1f) active=%dx%d -> scaled f=(%.1f,%.1f) @ %dx%d",
              camera_id.c_str(), raw_fx, raw_fy, active_w, active_h, cam_fx_, cam_fy_, width, height);
      }
    }

    if (!intrinsics_found) {
      ACameraMetadata_const_entry focal_entry;
      ACameraMetadata_const_entry sensor_entry;
      if (ACameraMetadata_getConstEntry(chars, ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &focal_entry) == ACAMERA_OK &&
          focal_entry.count >= 1 &&
          ACameraMetadata_getConstEntry(chars, ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, &sensor_entry) == ACAMERA_OK &&
          sensor_entry.count >= 2) {
        float focal_mm = focal_entry.data.f[0];
        float sensor_w_mm = sensor_entry.data.f[0];
        float sensor_h_mm = sensor_entry.data.f[1];
        if (focal_mm > 0.5f && sensor_w_mm > 1.0f) {
          float f_px = focal_mm * (float)width / sensor_w_mm;
          cam_fx_ = f_px;
          cam_fy_ = f_px;
          cam_cx_ = width * 0.5f;
          cam_cy_ = height * 0.5f;
          intrinsics_found = true;
          ALOGI("NDK camera %s physical optics: focal=%.2fmm sensor=%.2fx%.2fmm -> f=%.1fpx @ %dx%d",
                camera_id.c_str(), focal_mm, sensor_w_mm, sensor_h_mm, f_px, width, height);
        }
      }
    }

    ACameraMetadata_const_entry fps_entry;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &fps_entry) == ACAMERA_OK &&
        fps_entry.count >= 2) {
      std::string ranges_str;
      int best_score = INT_MAX;
      for (uint32_t i = 0; i + 1 < fps_entry.count; i += 2) {
        int32_t lo = fps_entry.data.i32[i];
        int32_t hi = fps_entry.data.i32[i + 1];
        ranges_str += "[" + std::to_string(lo) + "," + std::to_string(hi) + "] ";
        if (lo == target_fps && hi == target_fps) {
          best_min = lo;
          best_max = hi;
          has_fps_range = true;
          best_score = -1;
          continue;
        }
        if (best_score == -1 || hi < target_fps) {
          continue;
        }
        // Strongly prefer fixed/high-floor ranges (lo >= target_fps) so dark scenes don't drop to 12.5 FPS
        int span = hi - lo;
        int upper_dist = std::abs(hi - target_fps);
        int low_floor_penalty = (lo < target_fps) ? (target_fps - lo) * 20 : 0;
        int score = upper_dist * 10 + span * 2 + low_floor_penalty;
        if (score < best_score) {
          best_score = score;
          best_min = lo;
          best_max = hi;
          has_fps_range = true;
        }
      }
      if (!has_fps_range) {
        best_min = fps_entry.data.i32[0];
        best_max = fps_entry.data.i32[1];
        has_fps_range = true;
      }
      ALOGI("NDK camera %s available FPS ranges: %s-> picked [%d,%d]",
            camera_id.c_str(), ranges_str.c_str(), best_min, best_max);
    }

    ACameraMetadata_const_entry af_entry;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_CONTROL_AF_AVAILABLE_MODES, &af_entry) == ACAMERA_OK) {
      for (uint32_t i = 0; i < af_entry.count; i++) {
        if (af_entry.data.u8[i] == ACAMERA_CONTROL_AF_MODE_OFF) {
          supports_af_off = true;
        } else if (af_entry.data.u8[i] == ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO) {
          supports_af_video = true;
        }
      }
    }

    ACameraMetadata_const_entry min_focus_entry;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &min_focus_entry) == ACAMERA_OK &&
        min_focus_entry.count >= 1) {
      min_focus_distance = min_focus_entry.data.f[0];
    }

    ACameraMetadata_const_entry orient_entry;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_SENSOR_ORIENTATION, &orient_entry) == ACAMERA_OK &&
        orient_entry.count >= 1) {
      sensor_orientation_.store(orient_entry.data.i32[0], std::memory_order_relaxed);
      ALOGI("NDK camera %s sensor orientation: %d deg", camera_id.c_str(), orient_entry.data.i32[0]);
    }

    ACameraMetadata_free(chars);
  }

  void cleanup_locked() {
    if (session_) {
      ACameraCaptureSession_stopRepeating(session_);
      ACameraCaptureSession_close(session_);
      session_ = nullptr;
    }
    if (device_) {
      ACameraDevice_close(device_);
      device_ = nullptr;
    }
    if (reader_) {
      AImageReader_setImageListener(reader_, nullptr);
    }

    // Wait for any in-flight onImageAvailable callback before deleting AImageReader
    {
      std::lock_guard<std::mutex> flock(frame_mtx_);
      if (request_) {
        if (output_target_) {
          ACaptureRequest_removeTarget(request_, output_target_);
        }
        ACaptureRequest_free(request_);
        request_ = nullptr;
      }
      if (output_target_) {
        ACameraOutputTarget_free(output_target_);
        output_target_ = nullptr;
      }
      if (output_container_) {
        if (session_output_) {
          ACaptureSessionOutputContainer_remove(output_container_, session_output_);
        }
        ACaptureSessionOutputContainer_free(output_container_);
        output_container_ = nullptr;
      }
      if (session_output_) {
        ACaptureSessionOutput_free(session_output_);
        session_output_ = nullptr;
      }
      if (reader_) {
        AImageReader_delete(reader_);
        reader_ = nullptr;
      }
      window_ = nullptr;
    }

    if (manager_) {
      ACameraManager_delete(manager_);
      manager_ = nullptr;
    }
  }

  static void on_device_disconnected_cb(void *context, ACameraDevice *) {
    ALOGW("NDK camera device disconnected (evicted by Android/other app)");
    auto *self = static_cast<NdkCamera *>(context);
    if (self && !self->stopping_.load(std::memory_order_acquire)) {
      self->device_lost_.store(true, std::memory_order_release);
      self->stopping_.store(true, std::memory_order_release);
    }
  }

  static void on_device_error_cb(void *context, ACameraDevice *, int error) {
    ALOGE("NDK camera device error: %d", error);
    auto *self = static_cast<NdkCamera *>(context);
    if (self && !self->stopping_.load(std::memory_order_acquire)) {
      self->device_lost_.store(true, std::memory_order_release);
      self->stopping_.store(true, std::memory_order_release);
    }
  }

  static void on_session_closed_cb(void *, ACameraCaptureSession *) {}
  static void on_session_ready_cb(void *, ACameraCaptureSession *) {}
  static void on_session_active_cb(void *, ACameraCaptureSession *) {}

  static void on_image_available_cb(void *context, AImageReader *reader) {
    auto *self = static_cast<NdkCamera *>(context);
    if (self) {
      self->handle_image(reader);
    }
  }

  void handle_image(AImageReader *reader) {
    if (stopping_.load(std::memory_order_acquire)) {
      return;
    }

    std::lock_guard<std::mutex> flock(frame_mtx_);
    if (stopping_.load(std::memory_order_acquire) || reader != reader_) {
      return;
    }

    AImage *image = nullptr;
    media_status_t st = AImageReader_acquireLatestImage(reader, &image);
    if (st != AMEDIA_OK || !image) {
      return;
    }

    int32_t width = 0;
    int32_t height = 0;
    int64_t timestamp_ns = 0;
    AImage_getWidth(image, &width);
    AImage_getHeight(image, &height);
    AImage_getTimestamp(image, &timestamp_ns);

    // Pace delivery to target_fps_ (20 Hz) before YUV copy, Qt UI push, and model handoff.
    // Prevents 24-30 FPS camera sensors from wasting CPU/memory bandwidth and falsely
    // inflating modelV2.frameDropPerc (>20% -> "Driving Model Lagging").
    if (target_fps_ > 0) {
      const uint64_t now_ns = nanos_since_boot();
      const uint64_t period_ns = 1000000000ULL / (uint64_t)target_fps_;
      const uint64_t tolerance_ns = period_ns / 4;
      if (next_emit_ns_ == 0) {
        next_emit_ns_ = now_ns + period_ns;
      } else if (now_ns + tolerance_ns < next_emit_ns_) {
        AImage_delete(image);
        return;
      } else {
        next_emit_ns_ += period_ns;
        if (next_emit_ns_ + period_ns < now_ns) {
          next_emit_ns_ = now_ns + period_ns;
        }
      }
    }

    uint8_t *y_data = nullptr;
    uint8_t *u_data = nullptr;
    uint8_t *v_data = nullptr;
    int y_len = 0, u_len = 0, v_len = 0;
    int32_t y_row_stride = 0, u_row_stride = 0, u_pixel_stride = 0;

    bool planes_ok =
        AImage_getPlaneData(image, 0, &y_data, &y_len) == AMEDIA_OK &&
        AImage_getPlaneData(image, 1, &u_data, &u_len) == AMEDIA_OK &&
        AImage_getPlaneData(image, 2, &v_data, &v_len) == AMEDIA_OK &&
        AImage_getPlaneRowStride(image, 0, &y_row_stride) == AMEDIA_OK &&
        AImage_getPlaneRowStride(image, 1, &u_row_stride) == AMEDIA_OK &&
        AImage_getPlanePixelStride(image, 1, &u_pixel_stride) == AMEDIA_OK &&
        y_data != nullptr && u_data != nullptr && v_data != nullptr &&
        width > 0 && height > 0;

    if (planes_ok) {
      uint32_t fid = frame_id_++;
      uint64_t ts_eof = (timestamp_ns > 0) ? (uint64_t)timestamp_ns : nanos_since_boot();

      if (!vision_intrinsics_pushed_) {
        push_intrinsics_if_available();
      }

      const int disp_rot = display_rotation_.load(std::memory_order_relaxed);
      const int disp_deg = (disp_rot == 3) ? 270 : 90;
      const bool rotate_180 =
          (((sensor_orientation_.load(std::memory_order_relaxed) - disp_deg + 360) % 360) == 180);

      auto pack_i420_180 = [&](uint8_t *dst_y, uint8_t *dst_u, uint8_t *dst_v) {
        const int uv_width = width / 2;
        const int uv_height = height / 2;

        // Rotate Y plane 180 degrees (reverse rows and reverse pixels in each row)
        for (int r = 0; r < height; r++) {
          const uint8_t *src = y_data + (size_t)r * y_row_stride;
          uint8_t *dst = dst_y + (size_t)(height - 1 - r) * width;
          int c = 0;
#ifdef __ARM_NEON
          for (; c + 16 <= width; c += 16) {
            uint8x16_t v = vld1q_u8(src + c);
            uint8x16_t rev64 = vrev64q_u8(v);
            uint8x16_t rev = vextq_u8(rev64, rev64, 8);
            vst1q_u8(dst + (width - c - 16), rev);
          }
#endif
          for (; c < width; c++) {
            dst[width - 1 - c] = src[c];
          }
        }

        // Rotate U and V planes 180 degrees
        if (u_pixel_stride == 2 && (u_data == v_data + 1 || v_data == u_data + 1)) {
          const bool is_nv21 = (u_data == v_data + 1);
          const uint8_t *base = is_nv21 ? v_data : u_data;
          for (int r = 0; r < uv_height; r++) {
            const uint8_t *src = base + (size_t)r * u_row_stride;
            uint8_t *du = dst_u + (size_t)(uv_height - 1 - r) * uv_width;
            uint8_t *dv = dst_v + (size_t)(uv_height - 1 - r) * uv_width;
            int c = 0;
#ifdef __ARM_NEON
            for (; c + 16 <= uv_width; c += 16) {
              uint8x16x2_t uv = vld2q_u8(src + c * 2);
              uint8x16_t u_rev64 = vrev64q_u8(is_nv21 ? uv.val[1] : uv.val[0]);
              uint8x16_t v_rev64 = vrev64q_u8(is_nv21 ? uv.val[0] : uv.val[1]);
              vst1q_u8(du + (uv_width - c - 16), vextq_u8(u_rev64, u_rev64, 8));
              vst1q_u8(dv + (uv_width - c - 16), vextq_u8(v_rev64, v_rev64, 8));
            }
#endif
            for (; c < uv_width; c++) {
              const int dc = uv_width - 1 - c;
              if (is_nv21) {
                dv[dc] = src[c * 2];
                du[dc] = src[c * 2 + 1];
              } else {
                du[dc] = src[c * 2];
                dv[dc] = src[c * 2 + 1];
              }
            }
          }
        } else {
          for (int r = 0; r < uv_height; r++) {
            const uint8_t *su = u_data + (size_t)r * u_row_stride;
            const uint8_t *sv = v_data + (size_t)r * u_row_stride;
            uint8_t *du = dst_u + (size_t)(uv_height - 1 - r) * uv_width;
            uint8_t *dv = dst_v + (size_t)(uv_height - 1 - r) * uv_width;
            for (int c = 0; c < uv_width; c++) {
              const size_t idx = (size_t)c * (size_t)u_pixel_stride;
              const int dc = uv_width - 1 - c;
              du[dc] = su[idx];
              dv[dc] = sv[idx];
            }
          }
        }
      };

      if (!vision_fn_) {
        vision_fn_ = resolve_symbol<VisionPushPlanesFn>(
            "libflowpilot_ui_arm64-v8a.so", "android_visionipc_push_planes", vision_logged_);
      }

      if (rotate_180) {
        const size_t y_size = (size_t)width * (size_t)height;
        const size_t uv_size = y_size / 4;
        const size_t yuv_bytes = y_size + 2 * uv_size;
        const int uv_width = width / 2;

        if (staging_i420_.size() != yuv_bytes) {
          staging_i420_.resize(yuv_bytes);
        }
        uint8_t *dst_y = staging_i420_.data();
        uint8_t *dst_u = dst_y + y_size;
        uint8_t *dst_v = dst_u + uv_size;
        pack_i420_180(dst_y, dst_u, dst_v);

        if (vision_fn_) {
          vision_fn_(dst_y, dst_u, dst_v, width, height, width, uv_width, 1, fid, ts_eof);
        }

        if (model_enabled_.load(std::memory_order_acquire)) {
          {
            std::lock_guard<std::mutex> lk(model_mtx_);
            pending_frame_.i420.swap(staging_i420_);
            pending_frame_.width = width;
            pending_frame_.height = height;
            pending_frame_.frame_id = fid;
            pending_frame_.timestamp_eof_ns = ts_eof;
            pending_frame_.ready = true;
          }
          model_cv_.notify_one();
        }
      } else {
        // 1. Feed Qt UI CameraWidget VisionIPC ring buffer directly (~1ms)
        if (vision_fn_) {
          vision_fn_(y_data, u_data, v_data, width, height,
                     y_row_stride, u_row_stride, u_pixel_stride, fid, ts_eof);
        }

        // 2. Pack latest I420 frame and hand off to async SNPE GPU worker thread (~1ms, never blocks camera!)
        if (model_enabled_.load(std::memory_order_acquire)) {
          const size_t y_size = (size_t)width * (size_t)height;
          const size_t uv_size = y_size / 4;
          const size_t yuv_bytes = y_size + 2 * uv_size;
          const int uv_width = width / 2;
          const int uv_height = height / 2;

          if (staging_i420_.size() != yuv_bytes) {
            staging_i420_.resize(yuv_bytes);
          }
          uint8_t *dst_y = staging_i420_.data();
          uint8_t *dst_u = dst_y + y_size;
          uint8_t *dst_v = dst_u + uv_size;

          if (y_row_stride == width) {
            std::memcpy(dst_y, y_data, y_size);
          } else {
            for (int r = 0; r < height; r++) {
              std::memcpy(dst_y + (size_t)r * width, y_data + (size_t)r * y_row_stride, width);
            }
          }

          if (u_pixel_stride == 1 && u_row_stride == uv_width) {
            std::memcpy(dst_u, u_data, uv_size);
            std::memcpy(dst_v, v_data, uv_size);
          } else if (u_pixel_stride == 2 && (u_data == v_data + 1 || v_data == u_data + 1)) {
            const bool is_nv21 = (u_data == v_data + 1);
            const uint8_t *base = is_nv21 ? v_data : u_data;
            for (int r = 0; r < uv_height; r++) {
              const uint8_t *src = base + (size_t)r * u_row_stride;
              uint8_t *du = dst_u + (size_t)r * uv_width;
              uint8_t *dv = dst_v + (size_t)r * uv_width;
              int c = 0;
#ifdef __ARM_NEON
              for (; c + 16 <= uv_width; c += 16) {
                uint8x16x2_t uv = vld2q_u8(src + c * 2);
                if (is_nv21) {
                  vst1q_u8(dv + c, uv.val[0]);
                  vst1q_u8(du + c, uv.val[1]);
                } else {
                  vst1q_u8(du + c, uv.val[0]);
                  vst1q_u8(dv + c, uv.val[1]);
                }
              }
#endif
              for (; c < uv_width; c++) {
                if (is_nv21) {
                  dv[c] = src[c * 2];
                  du[c] = src[c * 2 + 1];
                } else {
                  du[c] = src[c * 2];
                  dv[c] = src[c * 2 + 1];
                }
              }
            }
          } else {
            for (int r = 0; r < uv_height; r++) {
              const uint8_t *su = u_data + (size_t)r * u_row_stride;
              const uint8_t *sv = v_data + (size_t)r * u_row_stride;
              uint8_t *du = dst_u + (size_t)r * uv_width;
              uint8_t *dv = dst_v + (size_t)r * uv_width;
              for (int c = 0; c < uv_width; c++) {
                const size_t idx = (size_t)c * (size_t)u_pixel_stride;
                du[c] = su[idx];
                dv[c] = sv[idx];
              }
            }
          }

          {
            std::lock_guard<std::mutex> lk(model_mtx_);
            pending_frame_.i420.swap(staging_i420_);
            pending_frame_.width = width;
            pending_frame_.height = height;
            pending_frame_.frame_id = fid;
            pending_frame_.timestamp_eof_ns = ts_eof;
            pending_frame_.ready = true;
          }
          model_cv_.notify_one();
        }
      }

      // 3. Publish wideRoadCameraState via LegacyPilot C++ PubMaster
      if (pm_) {
        MessageBuilder msg;
        auto event = msg.initEvent();
        auto framed = event.initWideRoadCameraState();
        framed.setFrameId(fid);
        framed.setTimestampSof(ts_eof);
        framed.setTimestampEof(ts_eof);
        pm_->send("wideRoadCameraState", msg);
      }

      cam_fps_frames_++;
      last_frame_ms_.store((int64_t)millis_since_boot(), std::memory_order_relaxed);
      if (cam_fps_frames_ >= 100) {
        double now_ms = millis_since_boot();
        double dt_s = std::max(0.001, (now_ms - cam_fps_t0_ms_) / 1000.0);
        ALOGI("NDK camera stats: %.1f FPS (%dx%d frame=%u ui=%d model=%d)",
              cam_fps_frames_ / dt_s, width, height, fid,
              vision_fn_ != nullptr ? 1 : 0,
              model_enabled_.load(std::memory_order_relaxed) ? 1 : 0);
        cam_fps_t0_ms_ = now_ms;
        cam_fps_frames_ = 0;
      }
    }

    AImage_delete(image);
  }

  std::mutex lifecycle_mtx_;
  std::mutex frame_mtx_;
  std::atomic<bool> stopping_{true};
  std::atomic<bool> running_atomic_{false};
  std::atomic<bool> device_lost_{false};
  std::atomic<int64_t> start_time_ms_{0};
  std::atomic<int64_t> last_frame_ms_{0};
  std::atomic<bool> model_enabled_{false};
  std::atomic<int> display_rotation_{1};
  std::atomic<int> sensor_orientation_{90};
  bool running_ = false;
  uint32_t frame_id_ = 0;
  double cam_fps_t0_ms_ = 0.0;
  int cam_fps_frames_ = 0;
  int target_fps_ = 20;
  uint64_t next_emit_ns_ = 0;

  float cam_fx_ = 930.0f;
  float cam_fy_ = 930.0f;
  float cam_cx_ = 640.0f;
  float cam_cy_ = 360.0f;
  bool vision_intrinsics_pushed_ = false;
  bool model_intrinsics_pushed_ = false;

  ACameraManager *manager_ = nullptr;
  ACameraDevice *device_ = nullptr;
  ACameraDevice_StateCallbacks device_callbacks_{};
  ACaptureSessionOutputContainer *output_container_ = nullptr;
  ACaptureSessionOutput *session_output_ = nullptr;
  ACameraCaptureSession *session_ = nullptr;
  ACameraCaptureSession_stateCallbacks session_callbacks_{};
  ACaptureRequest *request_ = nullptr;
  ACameraOutputTarget *output_target_ = nullptr;
  AImageReader *reader_ = nullptr;
  AImageReader_ImageListener image_listener_{};
  ANativeWindow *window_ = nullptr;

  std::unique_ptr<PubMaster> pm_;
  VisionPushPlanesFn vision_fn_ = nullptr;
  ModelEvalPlanesFn model_fn_ = nullptr;
  bool vision_logged_ = false;
  bool model_logged_ = false;

  std::vector<uint8_t> staging_i420_;
  std::mutex model_mtx_;
  std::condition_variable model_cv_;
  PendingModelFrame pending_frame_;
  std::atomic<bool> model_worker_stop_{true};
  std::thread model_worker_;
};

NdkCamera &camera_instance() {
  static NdkCamera cam;
  return cam;
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeStart(
    JNIEnv *env, jclass, jstring j_camera_id, jint width, jint height, jint target_fps) {
  std::string camera_id = "0";
  if (j_camera_id != nullptr) {
    const char *raw = env->GetStringUTFChars(j_camera_id, nullptr);
    if (raw != nullptr) {
      camera_id = raw;
      env->ReleaseStringUTFChars(j_camera_id, raw);
    }
  }
  return camera_instance().start(camera_id, width, height, target_fps) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeIsRunning(JNIEnv *, jclass) {
  return camera_instance().is_running() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeStop(JNIEnv *, jclass) {
  camera_instance().stop();
}

JNIEXPORT void JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeSetModelEnabled(JNIEnv *, jclass, jboolean enabled) {
  camera_instance().set_model_enabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeSetDisplayRotation(JNIEnv *, jclass, jint rotation) {
  camera_instance().set_display_rotation(rotation);
}

JNIEXPORT void JNICALL
Java_ai_flow_android_sensor_CameraHandler_nativeDispose(JNIEnv *, jclass) {
  camera_instance().dispose();
}

}  // extern "C"
