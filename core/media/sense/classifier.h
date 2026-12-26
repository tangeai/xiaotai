// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A single worker owns the optional model. Open reports arena bytes.
 * Run borrows both arrays until return. Both return zero or negative errno. */
int xt_classifier_open(size_t *used, size_t *capacity);
int xt_classifier_run(const int8_t *input, size_t n, int8_t *output, size_t m);
/* Failure keeps the model on its worker for close-only retry. */
int xt_classifier_close(void);

#ifdef __cplusplus
}
#endif
