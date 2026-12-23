#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>

#include <CL/cl.h>

enum VisionStreamType {
  VISION_STREAM_RGB_ROAD = 0,
  VISION_STREAM_RGB_DRIVER,
  VISION_STREAM_RGB_WIDE_ROAD,
  VISION_STREAM_ROAD,
  VISION_STREAM_DRIVER,
  VISION_STREAM_WIDE_ROAD,
  VISION_STREAM_MAP,
  VISION_STREAM_MAX,
};

struct VisionIpcBufExtra {
  uint32_t frame_id = 0;
  uint64_t timestamp_sof = 0;
  uint64_t timestamp_eof = 0;
  bool valid = false;
};

struct VisionBuf {
  uint8_t *y = nullptr;
  uint8_t *uv = nullptr;
  size_t len = 0;
  size_t width = 0;
  size_t height = 0;
  size_t stride = 0;
  size_t uv_offset = 0;
  int idx = 0;
  int fd = -1;
  cl_mem buf_cl = nullptr;
};

class VisionIpcClient {
public:
  static constexpr int NUM_BUFFERS = 6;

  VisionIpcClient(std::string name, VisionStreamType type, bool conflate,
                  cl_device_id device_id = nullptr, cl_context ctx = nullptr);
  ~VisionIpcClient();

  bool connect(bool blocking = true);
  VisionBuf *recv(VisionIpcBufExtra *extra = nullptr, const int timeout_ms = 100);
  static std::set<VisionStreamType> getAvailableStreams(const std::string &name, bool conflate);

  bool connected = false;
  int num_buffers = 0;
  VisionBuf buffers[NUM_BUFFERS];

private:
  std::string name;
  VisionStreamType type;
  bool conflate;
  uint64_t last_seq = 0;
};

extern "C" {
void android_visionipc_push_frame(
    const uint8_t *yuv,
    int width, int height,
    int y_row_stride, int uv_pixel_stride,
    int u_offset, int v_offset,
    uint32_t frame_id, uint64_t timestamp_eof_ns);
}
