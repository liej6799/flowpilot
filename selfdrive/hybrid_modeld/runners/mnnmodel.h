#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include <MNN/Interpreter.hpp>
#include <MNN/Tensor.hpp>

#include "runmodel.h"

#ifndef USE_CPU_RUNTIME
#define USE_CPU_RUNTIME 0
#define USE_GPU_RUNTIME 1
#define USE_DSP_RUNTIME 2
#endif

class MNNModel : public RunModel {
public:
  MNNModel(const char *path, float *loutput, size_t loutput_size, int runtime, bool luse_extra = false);
  ~MNNModel() override;

  void addRecurrent(float *state, int state_size) override;
  void addTrafficConvention(float *state, int state_size) override;
  void addDesire(float *state, int state_size) override;
  void addDrivingStyle(float *state, int state_size) override;
  void addNavFeatures(float *state, int state_size) override;
  void addImage(float *image_buf, int buf_size) override;
  void addExtra(float *image_buf, int buf_size) override;
  void execute() override;

private:
  std::unique_ptr<MNN::Interpreter> net;
  MNN::Session *session = nullptr;
  bool cache_saved = false;

  MNN::Tensor *t_input = nullptr;
  MNN::Tensor *t_extra = nullptr;
  MNN::Tensor *t_desire = nullptr;
  MNN::Tensor *t_traffic = nullptr;
  MNN::Tensor *t_recurrent = nullptr;
  MNN::Tensor *t_output = nullptr;

  std::unique_ptr<MNN::Tensor> h_input;
  std::unique_ptr<MNN::Tensor> h_extra;
  std::unique_ptr<MNN::Tensor> h_desire;
  std::unique_ptr<MNN::Tensor> h_traffic;
  std::unique_ptr<MNN::Tensor> h_recurrent;
  std::unique_ptr<MNN::Tensor> h_output;

  float *input = nullptr;
  int input_size = 0;
  float *extra = nullptr;
  int extra_size = 0;
  float *desire = nullptr;
  int desire_size = 0;
  float *traffic = nullptr;
  int traffic_size = 0;
  float *recurrent = nullptr;
  int recurrent_size = 0;

  float *output = nullptr;
  size_t output_size = 0;
  bool use_extra = false;
};
