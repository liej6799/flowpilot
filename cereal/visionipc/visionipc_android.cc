#include "cereal/visionipc/visionipc_client.h"

#include <jni.h>
#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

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

void android_visionipc_push_frame(
    const uint8_t *yuv,
    int width, int height,
    int y_row_stride, int uv_pixel_stride,
    int u_offset, int v_offset,
    uint32_t frame_id, uint64_t timestamp_eof_ns) {
  if (yuv == nullptr || width <= 0 || height <= 0) {
    return;
  }

  auto &r = ring();
  std::unique_lock<std::mutex> lk(r.mtx);
  r.ensure_allocated(width, height);

  const int slot = (r.write_idx + 1) % VisionIpcClient::NUM_BUFFERS;
  uint8_t *dst_y = r.bufs[slot].y;
  uint8_t *dst_uv = r.bufs[slot].uv;
  const size_t y_size = (size_t)width * (size_t)height;
  const size_t uv_pairs = y_size / 4;

  // Copy Y plane
  if (y_row_stride == width) {
    std::memcpy(dst_y, yuv, y_size);
  } else {
    for (int row = 0; row < height; row++) {
      std::memcpy(dst_y + (size_t)row * width, yuv + (size_t)row * y_row_stride, width);
    }
  }

  // CameraWidget shader expects NV12 (interleaved U, V in GL_RG)
  if (uv_pixel_stride == 2) {
    if (u_offset + 1 == v_offset) {
      // Already NV12
      std::memcpy(dst_uv, yuv + u_offset, uv_pairs * 2);
    } else {
      // NV21 (V, U) -> NV12 (U, V)
      const uint8_t *su = yuv + u_offset;
      const uint8_t *sv = yuv + v_offset;
      for (size_t i = 0; i < uv_pairs; i++) {
        dst_uv[i * 2] = su[i * 2];
        dst_uv[i * 2 + 1] = sv[i * 2];
      }
    }
  } else {
    // Planar I420 -> NV12
    const uint8_t *su = yuv + u_offset;
    const uint8_t *sv = yuv + v_offset;
    for (size_t i = 0; i < uv_pairs; i++) {
      dst_uv[i * 2] = su[i];
      dst_uv[i * 2 + 1] = sv[i];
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

JNIEXPORT void JNICALL
Java_ai_flow_android_vision_NativeCameraBridge_nativePushFrame(
    JNIEnv *env, jclass,
    jobject j_yuv_buf,
    jint width, jint height,
    jint y_row_stride, jint uv_pixel_stride,
    jint u_offset, jint v_offset,
    jint frame_id, jlong timestamp_eof_ns) {
  if (j_yuv_buf == nullptr) return;
  const uint8_t *src = static_cast<const uint8_t *>(env->GetDirectBufferAddress(j_yuv_buf));
  if (src == nullptr) return;
  android_visionipc_push_frame(
      src, width, height, y_row_stride, uv_pixel_stride,
      u_offset, v_offset, (uint32_t)frame_id, (uint64_t)timestamp_eof_ns);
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
