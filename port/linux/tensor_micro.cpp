// SPDX-License-Identifier: MIT
/* Adapter for a preverified, embedded int8 model. Feature extraction,
 * acceptance of a particular shape and scoring live in the media layer. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tensor_driver.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"
#include "tensor_data.inc"

namespace {
constexpr size_t kArenaBytes = 64u * 1024u;
using Resolver = tflite::MicroMutableOpResolver<8>;
struct Runtime {
    Resolver resolver;
    alignas(16) uint8_t arena[kArenaBytes];
    alignas(tflite::MicroInterpreter) uint8_t memory[sizeof(tflite::MicroInterpreter)];
    tflite::MicroInterpreter *interpreter = nullptr;
    TfLiteTensor *output = nullptr;
    xiaotai_tensor_desc_t format{};
};

bool describe(const TfLiteTensor *value, xiaotai_tensor_desc_t &format)
{
    format = {};
    if (!value || value->type != kTfLiteInt8 || !value->dims ||
        value->quantization.type != kTfLiteAffineQuantization || !value->quantization.params ||
        !value->data.int8 || value->dims->size < 1 || value->dims->size > 4 ||
        !std::isfinite(value->params.scale) || value->params.scale <= 0.f ||
        value->params.zero_point < INT8_MIN || value->params.zero_point > INT8_MAX)
        return false;
    const auto *q = static_cast<const TfLiteAffineQuantization *>(value->quantization.params);
    if (!q->scale || q->scale->size != 1 || !q->zero_point || q->zero_point->size != 1 ||
        q->scale->data[0] != value->params.scale || q->zero_point->data[0] != value->params.zero_point)
        return false;
    uint32_t bytes = 1;
    for (int i = 0; i < value->dims->size; ++i) {
        const int dim = value->dims->data[i];
        if (dim <= 0 || bytes > UINT32_MAX / static_cast<uint32_t>(dim)) return false;
        format.shape[i] = static_cast<uint32_t>(dim);
        bytes *= format.shape[i];
    }
    if (value->bytes != bytes || (value->dims->size == 4 && format.shape[0] != 1)) return false;
    format.scalar = XIAOTAI_TENSOR_I8;
    format.bytes = bytes;
    format.scale = value->params.scale;
    format.zero_point = value->params.zero_point;
    return true;
}

/* Destruction and zeroization must remain safe even after an exception
 * half way through construction. Placement new never frees the storage. */
static_assert(std::is_nothrow_destructible<Runtime>::value, "Runtime must not throw on close");
static_assert(std::is_nothrow_destructible<tflite::MicroInterpreter>::value, "Interpreter must not throw on close");

void release_storage(void *ctx) noexcept
{
    if (!ctx) return;
    volatile uint8_t *raw = static_cast<volatile uint8_t *>(ctx);
    for (size_t i = 0; i < sizeof(Runtime); ++i) raw[i] = 0;
    std::free(ctx);
}

extern "C" {
static void destroy(void *ctx) noexcept
{
    if (!ctx) return;
    Runtime *rt = static_cast<Runtime *>(ctx);
    if (rt->interpreter) rt->interpreter->~MicroInterpreter();
    rt->~Runtime();
    release_storage(ctx);
}
}

xiaotai_err_t configure(Runtime *rt, const tflite::Model *model, xiaotai_tensor_layout_t *layout)
{
    Resolver &r = rt->resolver;
    if (r.AddReshape() != kTfLiteOk || r.AddPad() != kTfLiteOk || r.AddConv2D() != kTfLiteOk ||
        r.AddDepthwiseConv2D() != kTfLiteOk || r.AddAdd() != kTfLiteOk || r.AddMean() != kTfLiteOk ||
        r.AddStridedSlice() != kTfLiteOk || r.AddConcatenation() != kTfLiteOk)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    rt->interpreter = new(rt->memory) tflite::MicroInterpreter(model, r, rt->arena, sizeof(rt->arena));
    if (rt->interpreter->AllocateTensors() != kTfLiteOk) return XIAOTAI_ERR_NO_MEM;
    if (rt->interpreter->inputs_size() != 1 || rt->interpreter->outputs_size() != 1)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    TfLiteTensor *input = rt->interpreter->input(0);
    rt->output = rt->interpreter->output(0);
    if (!describe(input, layout->input) || !describe(rt->output, rt->format))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    layout->writable = reinterpret_cast<uint8_t *>(input->data.int8);
    layout->output_count = 1;
    layout->outputs = &rt->format;
    const size_t used = rt->interpreter->arena_used_bytes();
    if (used > kArenaBytes) return XIAOTAI_ERR_INVALID_SIZE;
    layout->work_used = static_cast<uint32_t>(used);
    layout->work_capacity = kArenaBytes;
    return XIAOTAI_OK;
}

extern "C" {
static xiaotai_err_t create(void **out, xiaotai_tensor_layout_t *layout) noexcept
{
    if (!out || !layout) return XIAOTAI_ERR_INVALID_ARG;
    void *mem = nullptr;
    Runtime *rt = nullptr;
#if defined(__cpp_exceptions)
    try {
#endif
        flatbuffers::Verifier verifier(kTensorData, sizeof(kTensorData));
        if (!tflite::VerifyModelBuffer(verifier)) return XIAOTAI_ERR_INVALID_RESPONSE;
        const tflite::Model *model = tflite::GetModel(kTensorData);
        if (!model || model->version() != TFLITE_SCHEMA_VERSION ||
            !model->subgraphs() || model->subgraphs()->size() != 1) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (posix_memalign(&mem, alignof(Runtime), sizeof(Runtime))) return XIAOTAI_ERR_NO_MEM;
        std::memset(mem, 0, sizeof(Runtime));
        rt = new(mem) Runtime;
        const xiaotai_err_t rc = configure(rt, model, layout);
        if (rc) destroy(rt);
        else *out = rt;
        return rc;
#if defined(__cpp_exceptions)
    } catch (...) {
        if (rt) destroy(rt);
        else release_storage(mem);
        return XIAOTAI_FAIL;
    }
#endif
}

static xiaotai_err_t execute(void *ctx, const void **outputs) noexcept
{
    if (!ctx || !outputs) return XIAOTAI_ERR_INVALID_ARG;
    Runtime *rt = static_cast<Runtime *>(ctx);
#if defined(__cpp_exceptions)
    try {
#endif
        if (rt->interpreter->Invoke() != kTfLiteOk) return XIAOTAI_FAIL;
        outputs[0] = rt->output->data.int8;
        return XIAOTAI_OK;
#if defined(__cpp_exceptions)
    } catch (...) {
        return XIAOTAI_FAIL;
    }
#endif
}
}
} // namespace

extern "C" const xt_tensor_driver_t xt_micro_driver = {create, execute, destroy};
