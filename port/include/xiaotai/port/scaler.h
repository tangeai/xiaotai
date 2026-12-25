// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Worker-owned optional BGRA accelerator. The caller supplies the output
 * dimensions. Unsupported requests fall back to the media CPU converter.
 * The source buffer is borrowed only for the duration of fit(). */
typedef struct xt_scaler_t xt_scaler_t;
int xt_port_scaler_open(xt_scaler_t **out, unsigned width, unsigned height);
int xt_port_scaler_fit(xt_scaler_t *context, const uint32_t *source, size_t source_bytes,
                  unsigned char *destination, size_t destination_bytes);
void xt_port_scaler_close(xt_scaler_t *context);

#ifdef __cplusplus
}
#endif
