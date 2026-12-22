#pragma clang diagnostic ignored "-Wexceptions"

#include "selfdrive/hybrid_modeld/runners/snpemodel.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/util.h"
#include "common/timing.h"
#ifdef __ANDROID__
#include <android/log.h>
#define SNPE_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "hybrid_modeld", __VA_ARGS__)
#define SNPE_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "hybrid_modeld", __VA_ARGS__)
#define SNPE_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "hybrid_modeld", __VA_ARGS__)
#else
#define SNPE_LOGI(...) do { printf(__VA_ARGS__); printf("\n"); } while (0)
#define SNPE_LOGW(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#define SNPE_LOGE(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

static void PrintErrorStringAndExit() {
  const char *err = zdl::DlSystem::getLastErrorString();
  SNPE_LOGE("SNPE fatal error: %s", err ? err : "(null)");
  std::cerr << (err ? err : "(null)") << std::endl;
  std::exit(EXIT_FAILURE);
}

static bool file_exists_nonempty(const std::string &p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  return f.good() && f.tellg() > 0;
}

std::string SNPEModel::findInputName(const char *preferred, int fallback_idx) {
  const auto &strListi_opt = snpe->getInputTensorNames();
  if (!strListi_opt) throw std::runtime_error("Error obtaining Input tensor names");
  const auto &strListi = *strListi_opt;
  if (preferred != nullptr) {
    for (size_t i = 0; i < strListi.size(); i++) {
      if (std::strcmp(strListi.at(i), preferred) == 0) {
        return std::string(strListi.at(i));
      }
    }
  }
  if (fallback_idx >= 0 && (size_t)fallback_idx < strListi.size()) {
    return std::string(strListi.at(fallback_idx));
  }
  throw std::runtime_error(std::string("SNPE input tensor not found: ") + (preferred ? preferred : ""));
}

SNPEModel::SNPEModel(const char *path, float *loutput, size_t loutput_size, int runtime, bool luse_extra) {
  output = loutput;
  output_size = loutput_size;
  use_extra = luse_extra;

  auto ver = zdl::SNPE::SNPEFactory::getLibraryVersion();
  SNPE_LOGI("SNPE library version: %s", ver.toString().c_str());

  zdl::DlSystem::RuntimeList runtimeList;
  const char *runtime_desc = "CPU";
#if defined(QCOM) || defined(QCOM2) || defined(__ANDROID__)
  if (runtime == USE_GPU_RUNTIME) {
    bool gpu16 = zdl::SNPE::SNPEFactory::isRuntimeAvailable(zdl::DlSystem::Runtime_t::GPU_FLOAT16);
    bool gpu = zdl::SNPE::SNPEFactory::isRuntimeAvailable(zdl::DlSystem::Runtime_t::GPU);
    if (gpu16) {
      Runtime = zdl::DlSystem::Runtime_t::GPU_FLOAT16;
      runtimeList.add(zdl::DlSystem::Runtime_t::GPU_FLOAT16);
      runtime_desc = "GPU_FLOAT16";
    }
    if (gpu) {
      if (!gpu16) {
        Runtime = zdl::DlSystem::Runtime_t::GPU;
        runtime_desc = "GPU_FLOAT32_16_HYBRID";
      }
      runtimeList.add(zdl::DlSystem::Runtime_t::GPU);
    }
    if (!gpu16 && !gpu) {
      Runtime = zdl::DlSystem::Runtime_t::CPU;
      SNPE_LOGW("SNPE GPU runtime unavailable, falling back to CPU");
    }
  } else if (runtime == USE_DSP_RUNTIME) {
    if (zdl::SNPE::SNPEFactory::isRuntimeAvailable(zdl::DlSystem::Runtime_t::DSP)) {
      Runtime = zdl::DlSystem::Runtime_t::DSP;
      runtimeList.add(zdl::DlSystem::Runtime_t::DSP);
      runtime_desc = "DSP";
    } else {
      Runtime = zdl::DlSystem::Runtime_t::CPU;
    }
  } else {
    Runtime = zdl::DlSystem::Runtime_t::CPU;
  }
#endif
  runtimeList.add(zdl::DlSystem::Runtime_t::CPU);
  SNPE_LOGI("SNPE primary runtime: %s (fallback order size=%zu)", runtime_desc, runtimeList.size());

  // Open cached DLC if available so Adreno OpenCL shaders skip cold compilation on reboot
  std::string dlc_path(path);
  std::string cache_path = dlc_path + ".cache";
  bool loaded_from_cache = false;
  std::unique_ptr<zdl::DlContainer::IDlContainer> container;

  auto build_from_container = [&](zdl::DlContainer::IDlContainer *c) -> std::unique_ptr<zdl::SNPE::SNPE> {
    zdl::SNPE::SNPEBuilder snpeBuilder(c);
    return snpeBuilder.setOutputLayers({})
                      .setRuntimeProcessorOrder(runtimeList)
                      .setInitCacheMode(true)
                      .setUseUserSuppliedBuffers(true)
                      .setPerformanceProfile(zdl::DlSystem::PerformanceProfile_t::SUSTAINED_HIGH_PERFORMANCE)
                      .build();
  };

  if (file_exists_nonempty(cache_path)) {
    container = zdl::DlContainer::IDlContainer::open(cache_path);
    if (container) {
      snpe = build_from_container(container.get());
      if (snpe) {
        loaded_from_cache = true;
        SNPE_LOGI("SNPE loaded precompiled initCache from %s", cache_path.c_str());
      } else {
        SNPE_LOGW("SNPE initCache build failed (%s), rebuilding from %s",
                  zdl::DlSystem::getLastErrorString(), dlc_path.c_str());
        container.reset();
      }
    }
  }

  if (!snpe) {
    container = zdl::DlContainer::IDlContainer::open(dlc_path);
    if (!container) {
      PrintErrorStringAndExit();
    }
    snpe = build_from_container(container.get());
    if (!snpe) {
      PrintErrorStringAndExit();
    }
    if (container->save(cache_path)) {
      SNPE_LOGI("SNPE saved Adreno OpenCL initCache -> %s", cache_path.c_str());
    } else {
      SNPE_LOGW("SNPE could not save initCache to %s: %s",
                cache_path.c_str(), zdl::DlSystem::getLastErrorString());
    }
  }
  (void)loaded_from_cache;

  // Bind input and output tensors by exact name (SNPE 2.x order may differ from SNPE 1.x)
  std::string input_tensor_name = findInputName("input_imgs", 0);

  const auto &strListo_opt = snpe->getOutputTensorNames();
  if (!strListo_opt) throw std::runtime_error("Error obtaining Output tensor names");
  const auto &strListo = *strListo_opt;
  assert(strListo.size() == 1);
  const char *output_tensor_name = strListo.at(0);

  SNPE_LOGI("SNPE model: %s -> %s", input_tensor_name.c_str(), output_tensor_name);

  zdl::DlSystem::UserBufferEncodingFloat userBufferEncodingFloat;
  zdl::DlSystem::IUserBufferFactory &ubFactory = zdl::SNPE::SNPEFactory::getUserBufferFactory();

  // create primary image input buffer
  {
    const auto &inputDims_opt = snpe->getInputDimensions(input_tensor_name.c_str());
    const zdl::DlSystem::TensorShape &bufferShape = *inputDims_opt;
    std::vector<size_t> strides(bufferShape.rank());
    strides[strides.size() - 1] = sizeof(float);
    size_t product = 1;
    for (size_t i = 0; i < bufferShape.rank(); i++) product *= bufferShape[i];
    size_t stride = strides[strides.size() - 1];
    for (size_t i = bufferShape.rank() - 1; i > 0; i--) {
      stride *= bufferShape[i];
      strides[i - 1] = stride;
    }
    SNPE_LOGI("SNPE input %s product=%zu rank=%zu", input_tensor_name.c_str(), product, bufferShape.rank());
    inputBuffer = ubFactory.createUserBuffer(NULL, product * sizeof(float), strides, &userBufferEncodingFloat);
    inputMap.add(input_tensor_name.c_str(), inputBuffer.get());
  }

  if (use_extra) {
    std::string extra_tensor_name = findInputName("big_input_imgs", 1);
    const auto &extraDims_opt = snpe->getInputDimensions(extra_tensor_name.c_str());
    const zdl::DlSystem::TensorShape &bufferShape = *extraDims_opt;
    std::vector<size_t> strides(bufferShape.rank());
    strides[strides.size() - 1] = sizeof(float);
    size_t product = 1;
    for (size_t i = 0; i < bufferShape.rank(); i++) product *= bufferShape[i];
    size_t stride = strides[strides.size() - 1];
    for (size_t i = bufferShape.rank() - 1; i > 0; i--) {
      stride *= bufferShape[i];
      strides[i - 1] = stride;
    }
    SNPE_LOGI("SNPE extra %s product=%zu rank=%zu", extra_tensor_name.c_str(), product, bufferShape.rank());
    extraBuffer = ubFactory.createUserBuffer(NULL, product * sizeof(float), strides, &userBufferEncodingFloat);
    inputMap.add(extra_tensor_name.c_str(), extraBuffer.get());
  }

  // create output buffer
  {
    const zdl::DlSystem::TensorShape &bufferShape = snpe->getInputOutputBufferAttributes(output_tensor_name)->getDims();
    if (output_size != 0) {
      assert(output_size == bufferShape[1]);
    } else {
      output_size = bufferShape[1];
    }

    std::vector<size_t> outputStrides = {output_size * sizeof(float), sizeof(float)};
    outputBuffer = ubFactory.createUserBuffer(output, output_size * sizeof(float), outputStrides, &userBufferEncodingFloat);
    outputMap.add(output_tensor_name, outputBuffer.get());
    SNPE_LOGI("SNPE output %s size=%zu ready", output_tensor_name, output_size);
  }
}

void SNPEModel::addRecurrent(float *state, int state_size) {
  recurrent = state;
  recurrent_size = state_size;
  recurrentBuffer = this->addExtra(state, state_size, 3, "initial_state");
}

void SNPEModel::addTrafficConvention(float *state, int state_size) {
  trafficConvention = state;
  trafficConventionBuffer = this->addExtra(state, state_size, 2, "traffic_convention");
}

void SNPEModel::addDesire(float *state, int state_size) {
  desire = state;
  desireBuffer = this->addExtra(state, state_size, 1, "desire");
}

void SNPEModel::addNavFeatures(float *state, int state_size) {
  navFeatures = state;
  navFeaturesBuffer = this->addExtra(state, state_size, 1, "nav_features");
}

void SNPEModel::addDrivingStyle(float *state, int state_size) {
  drivingStyle = state;
  drivingStyleBuffer = this->addExtra(state, state_size, 2, "driving_style");
}

void SNPEModel::addCalib(float *state, int state_size) {
  calib = state;
  calibBuffer = this->addExtra(state, state_size, 1, "calib");
}

void SNPEModel::addImage(float *image_buf, int buf_size) {
  input = image_buf;
  input_size = buf_size;
}

void SNPEModel::addExtra(float *image_buf, int buf_size) {
  extra = image_buf;
  extra_size = buf_size;
}

std::unique_ptr<zdl::DlSystem::IUserBuffer> SNPEModel::addExtra(float *state, int state_size, int idx, const char *preferred_name) {
  const int real_idx = idx + (use_extra ? 1 : 0);
  std::string input_tensor_name = findInputName(preferred_name, real_idx);
  SNPE_LOGI("SNPE binding extra input %s (size=%d)", input_tensor_name.c_str(), state_size);

  zdl::DlSystem::UserBufferEncodingFloat userBufferEncodingFloat;
  zdl::DlSystem::IUserBufferFactory &ubFactory = zdl::SNPE::SNPEFactory::getUserBufferFactory();
  std::vector<size_t> retStrides = {(size_t)state_size * sizeof(float), sizeof(float)};
  auto ret = ubFactory.createUserBuffer(state, (size_t)state_size * sizeof(float), retStrides, &userBufferEncodingFloat);
  inputMap.add(input_tensor_name.c_str(), ret.get());
  return ret;
}

void SNPEModel::execute() {
#ifdef USE_THNEED
  if (Runtime == zdl::DlSystem::Runtime_t::GPU) {
    if (thneed == NULL) {
      bool ret = inputBuffer->setBufferAddress(input);
      assert(ret == true);
      if (use_extra) {
        assert(extra != NULL);
        bool extra_ret = extraBuffer->setBufferAddress(extra);
        assert(extra_ret == true);
      }
      if (!snpe->execute(inputMap, outputMap)) {
        PrintErrorStringAndExit();
      }
      memset(recurrent, 0, recurrent_size * sizeof(float));
      thneed = new Thneed();
      if (!snpe->execute(inputMap, outputMap)) {
        PrintErrorStringAndExit();
      }
      thneed->stop();
      printf("thneed cached\n");

      float *outputs_golden = (float *)malloc(output_size * sizeof(float));
      memcpy(outputs_golden, output, output_size * sizeof(float));
      memset(output, 0, output_size * sizeof(float));
      memset(recurrent, 0, recurrent_size * sizeof(float));
      uint64_t start_time = nanos_since_boot();
      if (extra != NULL) {
        float *inputs[5] = {recurrent, trafficConvention, desire, extra, input};
        thneed->execute(inputs, output);
      } else {
        float *inputs[4] = {recurrent, trafficConvention, desire, input};
        thneed->execute(inputs, output);
      }
      uint64_t elapsed_time = nanos_since_boot() - start_time;
      printf("ran model in %.2f ms\n", float(elapsed_time) / 1e6);

      if (memcmp(output, outputs_golden, output_size * sizeof(float)) == 0) {
        printf("thneed selftest passed\n");
      } else {
        for (int i = 0; i < output_size; i++) {
          printf("mismatch %3d: %f %f\n", i, output[i], outputs_golden[i]);
        }
        assert(false);
      }
      free(outputs_golden);
    } else {
      if (use_extra) {
        float *inputs[5] = {recurrent, trafficConvention, desire, extra, input};
        thneed->execute(inputs, output);
      } else {
        float *inputs[4] = {recurrent, trafficConvention, desire, input};
        thneed->execute(inputs, output);
      }
    }
  } else {
#endif
    bool ret = inputBuffer->setBufferAddress(input);
    assert(ret == true);
    if (use_extra) {
      bool extra_ret = extraBuffer->setBufferAddress(extra);
      assert(extra_ret == true);
    }
    if (!snpe->execute(inputMap, outputMap)) {
      PrintErrorStringAndExit();
    }
#ifdef USE_THNEED
  }
#endif
}
