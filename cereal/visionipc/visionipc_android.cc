#include "cereal/visionipc/visionipc_client.h"
#include "common/mat.h"

#include <jni.h>
#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <vector>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace {

struct AndroidIntrinsicsState {
  std::mutex mtx;
  mat3 K = (mat3){{
    930.0f, 0.0f, 640.0f,
    0.0f, 930.0f, 360.0f,
    0.0f, 0.0f, 1.0f
  }};
};

AndroidIntrinsicsState &intrinsics_state() {
  static AndroidIntrinsicsState s;
  return s;
}

struct RingState {
  std::mutex mtx;
  std::condition_variable cv;
  bool has_frame = false;
  int width = 0;
  int height = 0;
  int write_idx = 0;
  uint64_t seq = 0;

  std::vector<uint8_t> storage[VisionIpcClient::NUM_BUFFERS];
  VisionBuf bufs[VisionIpcClient::NUM_BUFFERS];
  VisionIpcBufExtra extras[VisionIpcClient::NUM_BUFFERS];

  void ensure_allocated(int w, int h) {
    if (width == w && height == h && !storage[0].empty()) {
      return;
    }
    width = w;
    height = h;
    const size_t y_size = (size_t)w * (size_t)h;
    const size_t uv_size = y_size / 2;
    for (int i = 0; i < VisionIpcClient::NUM_BUFFERS; i++) {
      storage[i].assign(y_size + uv_size, 128);
      bufs[i].y = storage[i].data();
      bufs[i].uv = storage[i].data() + y_size;
      bufs[i].len = y_size + uv_size;
      bufs[i].width = (size_t)w;
      bufs[i].height = (size_t)h;
      bufs[i].stride = (size_t)w;
      bufs[i].uv_offset = y_size;
      bufs[i].idx = i;
      bufs[i].fd = -1;
      bufs[i].buf_cl = nullptr;
    }
  }
};

RingState &ring() {
  static RingState s;
  return s;
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
void android_visionipc_set_intrinsics(float fx, float fy, float cx, float cy) {
  if (fx <= 0.0f || fy <= 0.0f || cx <= 0.0f || cy <= 0.0f) {
    return;
  }
  auto &is = intrinsics_state();
  std::lock_guard<std::mutex> lk(is.mtx);
  is.K = (mat3){{
    fx, 0.0f, cx,
    0.0f, fy, cy,
    0.0f, 0.0f, 1.0f
  }};
}

__attribute__((visibility("default")))
mat3 android_fcam_intrinsic_matrix() {
  auto &is = intrinsics_state();
  std::lock_guard<std::mutex> lk(is.mtx);
  return is.K;
}

__attribute__((visibility("default")))
void android_visionipc_push_planes(
    const uint8_t *y, const uint8_t *u, const uint8_t *v,
    int width, int height,
    int y_row_stride, int uv_row_stride, int uv_pixel_stride,
    uint32_t frame_id, uint64_t timestamp_eof_ns) {
  if (y == nullptr || u == nullptr || v == nullptr || width <= 0 || height <= 0) {
    return;
  }

  auto &r = ring();
  std::unique_lock<std::mutex> lk(r.mtx);
  r.ensure_allocated(width, height);

  const int slot = (r.write_idx + 1) % VisionIpcClient::NUM_BUFFERS;
  uint8_t *dst_y = r.bufs[slot].y;
  uint8_t *dst_uv = r.bufs[slot].uv;
  const size_t y_size = (size_t)width * (size_t)height;
  const int uv_width = width / 2;
  const int uv_height = height / 2;

  // Copy Y plane
  if (y_row_stride == width) {
    std::memcpy(dst_y, y, y_size);
  } else {
    for (int row = 0; row < height; row++) {
      std::memcpy(dst_y + (size_t)row * width, y + (size_t)row * y_row_stride, width);
    }
  }

  // CameraWidget shader expects NV12 (interleaved U, V in GL_RG)
  if (uv_pixel_stride == 2 && v == u + 1 && uv_row_stride == width) {
    // Already tightly packed NV12
    std::memcpy(dst_uv, u, (size_t)width * (size_t)uv_height);
  } else if (uv_pixel_stride == 2 && u == v + 1) {
    // Interleaved NV21 (V, U) -> NV12 (U, V) using ARM64 NEON byte-pair swap
    for (int row = 0; row < uv_height; row++) {
      const uint8_t *src = v + (size_t)row * uv_row_stride;
      uint8_t *duv = dst_uv + (size_t)row * width;
      int x = 0;
#ifdef __ARM_NEON
      for (; x + 16 <= width; x += 16) {
        uint8x16_t pairs = vld1q_u8(src + x);
        vst1q_u8(duv + x, vrev16q_u8(pairs));
      }
#endif
      for (; x + 2 <= width; x += 2) {
        duv[x] = src[x + 1];
        duv[x + 1] = src[x];
      }
    }
  } else {
    for (int row = 0; row < uv_height; row++) {
      const uint8_t *su = u + (size_t)row * uv_row_stride;
      const uint8_t *sv = v + (size_t)row * uv_row_stride;
      uint8_t *duv = dst_uv + (size_t)row * width;
      for (int col = 0; col < uv_width; col++) {
        const size_t idx = (size_t)col * (size_t)uv_pixel_stride;
        duv[col * 2] = su[idx];
        duv[col * 2 + 1] = sv[idx];
      }
    }
  }

  r.extras[slot].frame_id = frame_id;
  r.extras[slot].timestamp_sof = timestamp_eof_ns;
  r.extras[slot].timestamp_eof = timestamp_eof_ns;
  r.extras[slot].valid = true;

  r.write_idx = slot;
  r.seq++;
  r.has_frame = true;
  lk.unlock();
  r.cv.notify_all();
}

}  // extern "C"

VisionIpcClient::VisionIpcClient(std::string name, VisionStreamType type, bool conflate,
                                 cl_device_id, cl_context)
    : name(std::move(name)), type(type), conflate(conflate) {}

VisionIpcClient::~VisionIpcClient() = default;

std::set<VisionStreamType> VisionIpcClient::getAvailableStreams(const std::string &, bool) {
  auto &r = ring();
  std::lock_guard<std::mutex> lk(r.mtx);
  if (!r.has_frame) {
    return {};
  }
  return {VISION_STREAM_ROAD, VISION_STREAM_WIDE_ROAD, VISION_STREAM_DRIVER};
}

bool VisionIpcClient::connect(bool blocking) {
  auto &r = ring();
  std::unique_lock<std::mutex> lk(r.mtx);
  if (!r.has_frame) {
    if (!blocking) return false;
    r.cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return r.has_frame; });
    if (!r.has_frame) return false;
  }
  num_buffers = NUM_BUFFERS;
  for (int i = 0; i < NUM_BUFFERS; i++) {
    buffers[i] = r.bufs[i];
  }
  last_seq = r.seq;
  connected = true;
  return true;
}

VisionBuf *VisionIpcClient::recv(VisionIpcBufExtra *extra, const int timeout_ms) {
  auto &r = ring();
  std::unique_lock<std::mutex> lk(r.mtx);
  if (!r.has_frame) return nullptr;

  if (r.seq == last_seq) {
    bool ok = r.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                            [&] { return r.seq != last_seq; });
    if (!ok) return nullptr;
  }

  last_seq = r.seq;
  int slot = r.write_idx;
  // Refresh buffer metadata in case camera resolution changed
  buffers[slot] = r.bufs[slot];
  if (extra != nullptr) {
    *extra = r.extras[slot];
  }
  return &buffers[slot];
}
