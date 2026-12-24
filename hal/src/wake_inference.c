// SPDX-License-Identifier: MIT
#include "xiaotai/wake_inference.h"
#if defined(XIAOTAI_HAL_WAKE_INFERENCE) && XIAOTAI_HAL_WAKE_INFERENCE
#include "xiaotai/port/kws_model.h"
#include <errno.h>
int xt_hal_wake_open(size_t *used,size_t *capacity)
{
    if (!used || !capacity) return -EINVAL;
    int rc=app_kws_model_init();
    if (!rc) {
        *used=app_kws_model_arena_used();
        *capacity=app_kws_model_arena_capacity();
    }
    return rc;
}
int xt_hal_wake_run(const int8_t *input,size_t n,int8_t *output,size_t m)
{
    return app_kws_model_infer(input,n,output,m);
}
void xt_hal_wake_close(void) { app_kws_model_deinit(); }
#endif /* XIAOTAI_HAL_WAKE_INFERENCE */
