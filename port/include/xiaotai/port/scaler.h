// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Worker-owned optional backend. No shared camera, audio or display state.
 * BGRA 320x240, centre crop 170x240, rotate 90 degrees clockwise, then
 * scale to the 720x512 call viewport. Other profiles use the CPU path. */
typedef struct xt_scaler_t xt_scaler_t;
int xt_port_scaler_open(xt_scaler_t **out);
int xt_port_scaler_fit(xt_scaler_t *context, const uint32_t *source, size_t source_bytes,
                  unsigned char *destination, size_t destination_bytes);
void xt_port_scaler_close(xt_scaler_t *context);

#ifdef __cplusplus
}
#endif
