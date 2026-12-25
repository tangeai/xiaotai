// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Owned by the local wake worker. Calls must be serialized by that worker;
 * no microphone, network, SDK or application actions are performed here.
 * Caller-owned input and output buffers are borrowed for one inference.
 * init and infer return 0 or negative errno. All model memory is released by deinit. */
int xt_port_kws_model_init(void);
int xt_port_kws_model_infer(const int8_t *input, size_t input_count,
                            int8_t *output, size_t output_count);
void xt_port_kws_model_deinit(void);
size_t xt_port_kws_model_arena_used(void);
size_t xt_port_kws_model_arena_capacity(void);

#ifdef __cplusplus
}
#endif
