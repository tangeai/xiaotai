#include "xiaotai/port/kws_model.h"
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"
#include "kws_model_data.inc"
#include "xt_wake_profile.h"

namespace {
// Measured allocation is 45,840 bytes on the host; keep explicit bounded headroom.
constexpr size_t kArenaBytes=64u*1024u;
using Resolver=tflite::MicroMutableOpResolver<8>;
struct Runtime {
    Resolver resolver;
    alignas(16) uint8_t arena[kArenaBytes];
    alignas(tflite::MicroInterpreter) uint8_t interpreter_memory[sizeof(tflite::MicroInterpreter)];
    tflite::MicroInterpreter *interpreter=nullptr;
    TfLiteTensor *input=nullptr,*output=nullptr;
};
Runtime *runtime=nullptr;
bool tensor_matches(const TfLiteTensor *tensor,const int *shape,int rank,
                    size_t bytes,float scale,int zero) {
    if(!tensor || tensor->type!=kTfLiteInt8 || !tensor->dims || tensor->dims->size!=rank ||
       tensor->bytes!=bytes || !tensor->data.int8 || tensor->params.zero_point!=zero ||
       std::fabs(tensor->params.scale-scale)>1e-8f)return false;
    for(int i=0;i<rank;++i)if(tensor->dims->data[i]!=shape[i])return false;
    return true;
}
}

extern "C" int app_kws_model_init(void) {
    if(runtime)return 0;
    flatbuffers::Verifier verifier(kKwsModelData,sizeof(kKwsModelData));
    if(!tflite::VerifyModelBuffer(verifier))return -EPROTO;
    const tflite::Model *model=tflite::GetModel(kKwsModelData);
    if(!model || model->version()!=3 || !model->subgraphs() || model->subgraphs()->size()!=1)return -EPROTO;
    void *memory=nullptr;
    if(posix_memalign(&memory,16,sizeof(Runtime)))return -ENOMEM;
    std::memset(memory,0,sizeof(Runtime));
    runtime=new(memory) Runtime;
    auto &r=runtime->resolver;
    if(r.AddReshape()!=kTfLiteOk || r.AddPad()!=kTfLiteOk || r.AddConv2D()!=kTfLiteOk ||
       r.AddDepthwiseConv2D()!=kTfLiteOk || r.AddAdd()!=kTfLiteOk || r.AddMean()!=kTfLiteOk ||
       r.AddStridedSlice()!=kTfLiteOk || r.AddConcatenation()!=kTfLiteOk) {
        app_kws_model_deinit();return -ENOTSUP;
    }
    runtime->interpreter=new(runtime->interpreter_memory)
        tflite::MicroInterpreter(model,r,runtime->arena,sizeof(runtime->arena));
    if(runtime->interpreter->AllocateTensors()!=kTfLiteOk) {
        app_kws_model_deinit();return -ENOMEM;
    }
    if(runtime->interpreter->inputs_size()!=1 || runtime->interpreter->outputs_size()!=1) {
        app_kws_model_deinit();return -EPROTO;
    }
    runtime->input=runtime->interpreter->input(0);
    runtime->output=runtime->interpreter->output(0);
    const int input_shape[]={1,98,32},output_shape[]={1,256};
    if(!tensor_matches(runtime->input,input_shape,3,APP_KWS_MODEL_INPUT_COUNT,APP_KWS_MODEL_INPUT_SCALE,APP_KWS_MODEL_INPUT_ZERO) ||
       !tensor_matches(runtime->output,output_shape,2,APP_KWS_MODEL_OUTPUT_COUNT,XT_WAKE_OUTPUT_SCALE,XT_WAKE_OUTPUT_ZERO)) {
        app_kws_model_deinit();return -EPROTO;
    }
    return 0;
}
extern "C" int app_kws_model_infer(const int8_t *input,size_t input_count,int8_t *output,size_t output_count) {
    if(!input || !output || input_count!=APP_KWS_MODEL_INPUT_COUNT || output_count!=APP_KWS_MODEL_OUTPUT_COUNT)return -EINVAL;
    if(!runtime)return -ENODEV;
    std::memcpy(runtime->input->data.int8,input,input_count);
    if(runtime->interpreter->Invoke()!=kTfLiteOk) {
        std::memset(output,0,output_count);return -EIO;
    }
    std::memcpy(output,runtime->output->data.int8,output_count);return 0;
}
extern "C" void app_kws_model_deinit(void) {
    if(!runtime)return;
    if(runtime->interpreter)runtime->interpreter->~MicroInterpreter();
    runtime->~Runtime();
    volatile uint8_t *bytes=reinterpret_cast<volatile uint8_t *>(runtime);
    for(size_t i=0;i<sizeof(Runtime);++i)bytes[i]=0;
    std::free(runtime);runtime=nullptr;
}
extern "C" size_t app_kws_model_arena_used(void) {return runtime?runtime->interpreter->arena_used_bytes():0;}
extern "C" size_t app_kws_model_arena_capacity(void) {return kArenaBytes;}
