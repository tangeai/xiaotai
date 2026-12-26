// SPDX-License-Identifier: MIT
#pragma once
/* Test-only collaborators, with one byte per tensor and injected faults.
 * No serialized model, SDK objects or hardware are used here. */
#include <cstddef>
#include <cstdint>
extern "C" {
extern int inject, live_models;
}
struct Shape { int size = 1; int data[1] = {1}; };
struct Scale { int size = 1; float data[1] = {0.25f}; };
struct TfLiteAffineQuantization { Scale *scale; Shape *zero_point; };
enum { kTfLiteOk, kTfLiteAffineQuantization, kTfLiteInt8, TFLITE_SCHEMA_VERSION };
struct TfLiteTensor {
    int type = kTfLiteInt8;
    Shape *dims;
    struct { int8_t *int8; } data;
    size_t bytes = 1;
    struct { float scale = 0.25f; int zero_point = 1; } params;
    struct { int type = kTfLiteAffineQuantization; void *params; } quantization;
};
namespace flatbuffers {
struct Verifier { Verifier(const uint8_t *, size_t) {} };
}
namespace tflite {
struct Model {
    int version() const { return TFLITE_SCHEMA_VERSION; }
    const Model *subgraphs() const { return this; }
    size_t size() const { return 1; }
};
inline void fault(int point) {
#if defined(__cpp_exceptions)
    if (inject == point) throw point;
#else
    (void)point;
#endif
}
inline bool VerifyModelBuffer(flatbuffers::Verifier &) { fault(1); return true; }
inline const Model *GetModel(const uint8_t *) { static const Model model{}; return &model; }
template<int> struct MicroMutableOpResolver {
    MicroMutableOpResolver() { fault(2); }
    int AddReshape() { return 0; }
    int AddPad() { return 0; }
    int AddConv2D() { return 0; }
    int AddDepthwiseConv2D() { return 0; }
    int AddAdd() { return 0; }
    int AddMean() { return 0; }
    int AddStridedSlice() { return 0; }
    int AddConcatenation() { return 0; }
};
struct MicroInterpreter {
    Shape shape, zero;
    Scale scale;
    TfLiteAffineQuantization quant{&scale,&zero};
    TfLiteTensor tensor{};
    int8_t value = 0;
    MicroInterpreter(const Model *, MicroMutableOpResolver<8> &, uint8_t *, size_t) {
        fault(3);
        ++live_models;
        tensor.dims = &shape;
        tensor.data.int8 = &value;
        tensor.quantization.params = &quant;
        if (inject == 6) scale.size = 2;
        if (inject == 7) tensor.quantization.params = nullptr;
    }
    ~MicroInterpreter() { --live_models; }
    int AllocateTensors() { fault(4); return 0; }
    int inputs_size() const { return 1; }
    int outputs_size() const { return 1; }
    TfLiteTensor *input(int) { return &tensor; }
    TfLiteTensor *output(int) { return &tensor; }
    size_t arena_used_bytes() const { return inject == 8 ? SIZE_MAX : 16u; }
    int Invoke() { fault(5); return 0; }
};
}
