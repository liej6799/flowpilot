#include "selfdrive/hybrid_modeld/runners/mnnmodel.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>

#include <MNN/MNNForwardType.h>

#ifdef __ANDROID__
#include <android/log.h>
#define MNN_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "hybrid_modeld", __VA_ARGS__)
#define MNN_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "hybrid_modeld", __VA_ARGS__)
#else
#define MNN_LOGI(...) do { printf(__VA_ARGS__); printf("\n"); } while (0)
#define MNN_LOGE(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

namespace {

void copy_if_present(MNN::Tensor *dev_tensor, MNN::Tensor *host_tensor, const float *src, int count) {
  if (dev_tensor == nullptr || host_tensor == nullptr || src == nullptr || count <= 0) {
    return;
  }
  const size_t bytes = std::min((size_t)count * sizeof(float), (size_t)host_tensor->size());
  std::memcpy(host_tensor->host<float>(), src, bytes);
  dev_tensor->copyFromHostTensor(host_tensor);
}

}  // namespace

MNNModel::MNNModel(const char *path, float *loutput, size_t loutput_size, int runtime, bool luse_extra)
    : output(loutput), output_size(loutput_size), use_extra(luse_extra) {
  // Ensure OpenCL backend plugin is loaded before creating the MNN session
  void *cl_handle = dlopen("libMNN_CL.so", RTLD_NOW | RTLD_GLOBAL);
  MNN_LOGI("MNN dlopen(libMNN_CL.so)=%p (%s)", cl_handle, cl_handle ? "OK" : dlerror());

  net.reset(MNN::Interpreter::createFromFile(path));
  assert(net != nullptr);

  std::string cache_path = std::string(path) + ".clcache";
  net->setCacheFile(cache_path.c_str());

  MNN::ScheduleConfig config;
  config.type = (runtime == USE_GPU_RUNTIME) ? MNN_FORWARD_OPENCL : MNN_FORWARD_CPU;
  config.backupType = MNN_FORWARD_CPU;
  config.numThread = 4;
  config.mode = MNN_GPU_TUNING_FAST | MNN_GPU_MEMORY_IMAGE;

  MNN::BackendConfig bcfg;
  bcfg.precision = MNN::BackendConfig::Precision_Low;  // FP16 on OpenCL GPU
  bcfg.power = MNN::BackendConfig::Power_High;
  config.backendConfig = &bcfg;

  session = net->createSession(config);
  assert(session != nullptr);

  int active_backend = -1;
  net->getSessionInfo(session, MNN::Interpreter::BACKENDS, &active_backend);
  MNN_LOGI("MNNModel loaded %s (active_backend=%d, 3=OPENCL, 0=CPU)", path, active_backend);

  t_input = net->getSessionInput(session, "input_imgs");
  t_extra = use_extra ? net->getSessionInput(session, "big_input_imgs") : nullptr;
  t_desire = net->getSessionInput(session, "desire");
  t_traffic = net->getSessionInput(session, "traffic_convention");
  t_recurrent = net->getSessionInput(session, "initial_state");
  t_output = net->getSessionOutput(session, "outputs");
  assert(t_input != nullptr && t_output != nullptr);

  h_input.reset(new MNN::Tensor(t_input, MNN::Tensor::CAFFE));
  if (t_extra) h_extra.reset(new MNN::Tensor(t_extra, MNN::Tensor::CAFFE));
  if (t_desire) h_desire.reset(new MNN::Tensor(t_desire, MNN::Tensor::CAFFE));
  if (t_traffic) h_traffic.reset(new MNN::Tensor(t_traffic, MNN::Tensor::CAFFE));
  if (t_recurrent) h_recurrent.reset(new MNN::Tensor(t_recurrent, MNN::Tensor::CAFFE));
  h_output.reset(new MNN::Tensor(t_output, MNN::Tensor::CAFFE));

  assert(output_size == 0 || (size_t)h_output->elementSize() == output_size);
}

MNNModel::~MNNModel() {
  if (net && session) {
    net->releaseSession(session);
    session = nullptr;
  }
}

void MNNModel::addRecurrent(float *state, int state_size) {
  recurrent = state;
  recurrent_size = state_size;
}

void MNNModel::addTrafficConvention(float *state, int state_size) {
  traffic = state;
  traffic_size = state_size;
}

void MNNModel::addDesire(float *state, int state_size) {
  desire = state;
  desire_size = state_size;
}

void MNNModel::addDrivingStyle(float *state, int state_size) {
  (void)state;
  (void)state_size;
}

void MNNModel::addNavFeatures(float *state, int state_size) {
  (void)state;
  (void)state_size;
}

void MNNModel::addImage(float *image_buf, int buf_size) {
  input = image_buf;
  input_size = buf_size;
}

void MNNModel::addExtra(float *image_buf, int buf_size) {
  extra = image_buf;
  extra_size = buf_size;
}

void MNNModel::execute() {
  copy_if_present(t_input, h_input.get(), input, input_size);
  if (use_extra) {
    copy_if_present(t_extra, h_extra.get(), extra, extra_size);
  }
  copy_if_present(t_desire, h_desire.get(), desire, desire_size);
  copy_if_present(t_traffic, h_traffic.get(), traffic, traffic_size);
  copy_if_present(t_recurrent, h_recurrent.get(), recurrent, recurrent_size);

  net->runSession(session);
  t_output->copyToHostTensor(h_output.get());

  const size_t copy_elems = (output_size > 0) ? std::min(output_size, (size_t)h_output->elementSize())
                                              : (size_t)h_output->elementSize();
  std::memcpy(output, h_output->host<float>(), copy_elems * sizeof(float));

  if (!cache_saved) {
    net->updateCacheFile(session);
    cache_saved = true;
  }
}
