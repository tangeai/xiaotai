#ifndef APP_KWS_MODEL_H
#define APP_KWS_MODEL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define APP_KWS_MODEL_INPUT_COUNT 3136u
#define APP_KWS_MODEL_OUTPUT_COUNT 256u
#define APP_KWS_MODEL_INPUT_SCALE 0.05042155832052231f
#define APP_KWS_MODEL_INPUT_ZERO (-128)
#define APP_KWS_MODEL_OUTPUT_SCALE 0.057021960616111755f
#define APP_KWS_MODEL_OUTPUT_ZERO (-70)

/* Owned by the local wake worker. Calls must be serialized by that worker;
 * no microphone, network, SDK or application actions are performed here.
 * Returns 0 or negative errno. All model memory is released by deinit. */
int app_kws_model_init(void);
int app_kws_model_infer(const int8_t *input,size_t input_count,
                       int8_t *output,size_t output_count);
void app_kws_model_deinit(void);
size_t app_kws_model_arena_used(void);
size_t app_kws_model_arena_capacity(void);

#ifdef __cplusplus
}
#endif
#endif
