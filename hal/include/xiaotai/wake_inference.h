// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int xt_hal_wake_open(size_t *used,size_t *capacity);
int xt_hal_wake_run(const int8_t *input,size_t n,int8_t *output,size_t m);
void xt_hal_wake_close(void);

#ifdef __cplusplus
}
#endif
