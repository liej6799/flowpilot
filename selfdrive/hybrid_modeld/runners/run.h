#pragma once

#include "runmodel.h"

#if defined(USE_MNN_MODEL)
#include "mnnmodel.h"
#else
#include "snpemodel.h"
#if defined(USE_THNEED)
#include "thneedmodel.h"
#elif defined(USE_ONNX_MODEL)
#include "onnxmodel.h"
#endif
#endif
