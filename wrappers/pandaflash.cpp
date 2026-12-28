#include <jni.h>
#include <unistd.h>
#include <android/log.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <numeric>
#include <string>
#include <vector>

#include <libusb/libusb.h>

#define LOG_TAG "pandaflash"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int FLASH_UP_TO_DATE = 0;
constexpr int FLASH_ENTERED_BOOTSTUB = 1;
constexpr int FLASH_COMPLETED = 2;
constexpr int FLASH_ERROR = -1;

constexpr uint8_t REQ_IN = LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_DEVICE;
constexpr uint8_t REQ_OUT = LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_DEVICE;
constexpr unsigned int USB_TIMEOUT_MS = 5000;

struct McuConfig {
  const char *mcu;
  uint32_t app_start_address;
  std::vector<int> sector_sizes;
  const char *app_fn;
};

const McuConfig F4Config = {
  "STM32F4",
  0x08004000U,
  {0x4000, 0x4000, 0x4000, 0x4000, 0x10000,
   0x20000, 0x20000, 0x20000, 0x20000, 0x20000,
   0x20000, 0x20000, 0x20000, 0x20000, 0x20000, 0x20000},
  "panda.bin.signed",
};

const McuConfig H7Config = {
  "STM32H7",
  0x08020000U,
  {0x20000, 0x20000, 0x20000, 0x20000, 0x20000, 0x20000, 0x20000},
  "panda_h7.bin.signed",
};

enum class McuType {
  F4,
  H7,
  UNKNOWN,
};

McuType get_mcu_type(libusb_device_handle *handle) {
  unsigned char hw_type[0x40] = {0};
  int r = libusb_control_transfer(handle, REQ_IN, 0xc1, 0, 0, hw_type, sizeof(hw_type), USB_TIMEOUT_MS);
  if (r < 1) {
    LOGE("Failed to read hw_type (0xc1): %d", r);
    return McuType::UNKNOWN;
  }
  LOGI("Panda hw_type=0x%02x", hw_type[0]);
  switch (hw_type[0]) {
    case 0x01:  // White
    case 0x02:  // Grey
    case 0x03:  // Black
    case 0x05:  // Uno
    case 0x06:  // Dos
      return McuType::F4;
    case 0x07:  // Red
    case 0x08:  // Red v2
      return McuType::H7;
    default:
      LOGE("Unsupported Panda hw_type=0x%02x", hw_type[0]);
      return McuType::UNKNOWN;
  }
}

bool flasher_present(libusb_device_handle *handle) {
  uint8_t fr[0x0c] = {0};
  int r = libusb_control_transfer(handle, REQ_IN, 0xb0, 0, 0, fr, sizeof(fr), 1000);
  if (r != sizeof(fr)) {
    return false;
  }
  return (fr[4] == 0xde && fr[5] == 0xad && fr[6] == 0xd0 && fr[7] == 0x0d);
}

bool enter_bootstub(libusb_device_handle *handle) {
  LOGI("Sending reset into bootstub (0xd1 wValue=1)");
  int r = libusb_control_transfer(handle, REQ_OUT, 0xd1, 1, 0, nullptr, 0, USB_TIMEOUT_MS);
  if (r < 0) {
    LOGI("Bootstub reset returned %d (disconnect is expected on reset)", r);
  }
  return true;
}

bool read_panda_signature(libusb_device_handle *handle, std::vector<uint8_t> &sig_out) {
  sig_out.assign(0x80, 0);
  int r1 = libusb_control_transfer(handle, REQ_IN, 0xd3, 0, 0, sig_out.data(), 0x40, USB_TIMEOUT_MS);
  int r2 = libusb_control_transfer(handle, REQ_IN, 0xd4, 0, 0, sig_out.data() + 0x40, 0x40, USB_TIMEOUT_MS);
  if (r1 != 0x40 || r2 != 0x40) {
    LOGE("Failed to read panda signature: r1=%d r2=%d", r1, r2);
    return false;
  }
  return true;
}

std::string hex_prefix(const std::vector<uint8_t> &buf, size_t n = 16) {
  static const char *hex = "0123456789abcdef";
  size_t count = std::min(n, buf.size());
  std::string out;
  out.reserve(count * 2);
  for (size_t i = 0; i < count; ++i) {
    out.push_back(hex[buf[i] >> 4]);
    out.push_back(hex[buf[i] & 0x0f]);
  }
  return out;
}

bool read_file_bytes(const std::string &path, std::vector<uint8_t> &out) {
  std::ifstream in(path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    LOGE("Cannot open firmware file: %s", path.c_str());
    return false;
  }
  out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (out.size() <= 0x80) {
    LOGE("Firmware file too small (%zu bytes): %s", out.size(), path.c_str());
    return false;
  }
  return true;
}

bool flash_static(libusb_device_handle *handle, const std::vector<uint8_t> &code, const McuConfig &cfg) {
  std::vector<int> apps_sectors_cumsum(cfg.sector_sizes.size() - 1);
  std::partial_sum(cfg.sector_sizes.begin() + 1, cfg.sector_sizes.end(), apps_sectors_cumsum.begin());

  int last_sector = -1;
  for (size_t i = 0; i < apps_sectors_cumsum.size(); ++i) {
    if (static_cast<size_t>(apps_sectors_cumsum[i]) > code.size()) {
      last_sector = static_cast<int>(i) + 1;
      break;
    }
  }

  if (last_sector < 1) {
    LOGE("Binary too small? No sector to erase.");
    return false;
  }
  if (last_sector >= 7) {
    LOGE("Binary too large (last_sector=%d)! Refusing to overwrite provisioning chunk.", last_sector);
    return false;
  }

  LOGI("flash (%s): unlocking flash", cfg.mcu);
  int r = libusb_control_transfer(handle, REQ_OUT, 0xb1, 0, 0, nullptr, 0, USB_TIMEOUT_MS);
  if (r < 0) {
    LOGE("Failed to unlock flash: %d (%s)", r, libusb_strerror((enum libusb_error)r));
    return false;
  }

  LOGI("flash (%s): erasing sectors 1..%d (%zu bytes)", cfg.mcu, last_sector, code.size());
  for (int i = 1; i <= last_sector; ++i) {
    r = libusb_control_transfer(handle, REQ_OUT, 0xb2, static_cast<uint16_t>(i), 0, nullptr, 0, 15000);
    if (r < 0) {
      LOGE("Failed to erase sector %d: %d (%s)", i, r, libusb_strerror((enum libusb_error)r));
      return false;
    }
  }

  constexpr size_t STEP = 0x10;
  LOGI("flash (%s): writing %zu bytes over EP2", cfg.mcu, code.size());
  for (size_t i = 0; i < code.size(); i += STEP) {
    int chunk = static_cast<int>(std::min(STEP, code.size() - i));
    int transferred = 0;
    r = libusb_bulk_transfer(
        handle,
        0x02,
        const_cast<unsigned char *>(code.data() + i),
        chunk,
        &transferred,
        USB_TIMEOUT_MS);
    if (r < 0 || transferred != chunk) {
      LOGE("Failed to flash at offset %zu: r=%d transferred=%d/%d (%s)",
           i, r, transferred, chunk, libusb_strerror((enum libusb_error)r));
      return false;
    }
  }

  // Verify flasher prog_ptr reached exact expected end address before resetting
  uint8_t fr[0x0c] = {0};
  r = libusb_control_transfer(handle, REQ_IN, 0xb0, 0, 0, fr, sizeof(fr), USB_TIMEOUT_MS);
  if (r == sizeof(fr) && fr[4] == 0xde && fr[5] == 0xad && fr[6] == 0xd0 && fr[7] == 0x0d) {
    uint32_t prog_ptr = static_cast<uint32_t>(fr[8])
        | (static_cast<uint32_t>(fr[9]) << 8)
        | (static_cast<uint32_t>(fr[10]) << 16)
        | (static_cast<uint32_t>(fr[11]) << 24);
    uint32_t expected_end = cfg.app_start_address + static_cast<uint32_t>(code.size());
    LOGI("flash (%s): verified prog_ptr=0x%08x (expected 0x%08x)", cfg.mcu, prog_ptr, expected_end);
    if (prog_ptr != expected_end) {
      LOGE("flash (%s): prog_ptr mismatch (0x%08x != 0x%08x); aborting reset", cfg.mcu, prog_ptr, expected_end);
      return false;
    }
  } else {
    LOGW("flash (%s): post-write 0xb0 check returned %d; proceeding with reset", cfg.mcu, r);
  }

  LOGI("flash (%s): resetting into app mode (0xd8)", cfg.mcu);
  r = libusb_control_transfer(handle, REQ_OUT, 0xd8, 0, 0, nullptr, 0, USB_TIMEOUT_MS);
  if (r < 0) {
    LOGI("Reset returned %d (disconnect is expected on reset)", r);
  }
  return true;
}

int check_or_flash_panda_fd(int fd, const std::string &fw_dir) {
  if (fd < 0) {
    LOGE("Invalid USB fd=%d", fd);
    return FLASH_ERROR;
  }

  libusb_context *ctx = nullptr;
  libusb_device_handle *handle = nullptr;
  bool claimed = false;
  int result = FLASH_ERROR;

  libusb_set_option(nullptr, LIBUSB_OPTION_NO_DEVICE_DISCOVERY, nullptr);
  int err = libusb_init(&ctx);
  if (err != 0 || ctx == nullptr) {
    LOGE("libusb_init failed: %d", err);
    return FLASH_ERROR;
  }

  err = libusb_wrap_sys_device(ctx, static_cast<intptr_t>(fd), &handle);
  if (err != 0 || handle == nullptr) {
    LOGE("libusb_wrap_sys_device(fd=%d) failed: %d (%s)", fd, err, libusb_strerror((enum libusb_error)err));
    goto cleanup;
  }

  {
    libusb_device *dev = libusb_get_device(handle);
    libusb_device_descriptor desc{};
    libusb_get_device_descriptor(dev, &desc);
    LOGI("check_or_flash fd=%d VID=0x%04x PID=0x%04x", fd, desc.idVendor, desc.idProduct);

    if (libusb_kernel_driver_active(handle, 0) == 1) {
      libusb_detach_kernel_driver(handle, 0);
    }
    int active_cfg = 0;
    if (libusb_get_configuration(handle, &active_cfg) != 0 || active_cfg != 1) {
      libusb_set_configuration(handle, 1);
    }
    err = libusb_claim_interface(handle, 0);
    if (err != 0) {
      LOGE("libusb_claim_interface(0) failed: %d (%s)", err, libusb_strerror((enum libusb_error)err));
      goto cleanup;
    }
    claimed = true;

    McuType mcu = get_mcu_type(handle);
    if (mcu == McuType::UNKNOWN) {
      goto cleanup;
    }
    const McuConfig &cfg = (mcu == McuType::H7) ? H7Config : F4Config;

    std::string fw_path = fw_dir;
    if (!fw_path.empty() && fw_path.back() != '/') {
      fw_path.push_back('/');
    }
    fw_path += cfg.app_fn;

    std::vector<uint8_t> fw_data;
    if (!read_file_bytes(fw_path, fw_data)) {
      goto cleanup;
    }
    std::vector<uint8_t> fw_sig(fw_data.end() - 0x80, fw_data.end());

    const bool is_bootstub = (desc.idProduct == 0xddee) || flasher_present(handle);
    if (is_bootstub) {
      LOGI("Panda is in bootstub mode (%s); flashing %s (%zu bytes, sig=%s)",
           cfg.mcu, fw_path.c_str(), fw_data.size(), hex_prefix(fw_sig).c_str());
      if (!flasher_present(handle)) {
        LOGE("Bootstub flasher not responding to 0xb0");
        goto cleanup;
      }
      if (flash_static(handle, fw_data, cfg)) {
        result = FLASH_COMPLETED;
      }
      goto cleanup;
    }

    std::vector<uint8_t> panda_sig;
    if (!read_panda_signature(handle, panda_sig)) {
      goto cleanup;
    }

    LOGI("Panda (%s) sig=%s expected=%s",
         cfg.mcu, hex_prefix(panda_sig).c_str(), hex_prefix(fw_sig).c_str());

    if (panda_sig == fw_sig) {
      LOGI("Panda firmware is up to date");
      result = FLASH_UP_TO_DATE;
    } else {
      LOGW("Panda firmware mismatch; rebooting into bootstub to flash %s", cfg.app_fn);
      enter_bootstub(handle);
      result = FLASH_ENTERED_BOOTSTUB;
    }
  }

cleanup:
  if (handle != nullptr) {
    if (claimed) {
      libusb_release_interface(handle, 0);
    }
    libusb_close(handle);
  }
  if (ctx != nullptr) {
    libusb_exit(ctx);
  }
  return result;
}

}  // namespace

extern "C" {

JNIEXPORT jint JNICALL Java_ai_flow_flowy_ServicePandad_nativeCheckOrFlashPanda(
    JNIEnv *env, jclass /*clazz*/, jint fd, jstring obj_path) {
  const char *cpath = env->GetStringUTFChars(obj_path, nullptr);
  std::string fw_dir = cpath ? cpath : "";
  if (cpath) {
    env->ReleaseStringUTFChars(obj_path, cpath);
  }
  return check_or_flash_panda_fd(static_cast<int>(fd), fw_dir);
}

JNIEXPORT jint JNICALL Java_ai_flow_flowy_PythonRunner_run(
    JNIEnv *env, jobject /*obj*/, jint fd, jstring obj_path) {
  const char *cpath = env->GetStringUTFChars(obj_path, nullptr);
  std::string fw_dir = cpath ? cpath : "";
  if (cpath) {
    env->ReleaseStringUTFChars(obj_path, cpath);
  }
  return check_or_flash_panda_fd(static_cast<int>(fd), fw_dir);
}

}
