// SPDX-License-Identifier: MIT
#include "xiaotai/live_assembly.h"
#include "xiaotai_product_config.h"

/* The same application descriptor contract as the other live front ends.
 * Rendering stays on the display task, separate from the business owner. */
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    static const char *const required[] = {"terminal", NULL};
    *out = (xiaotai_application_t){.name = XIAOTAI_PRODUCT_HOME, .modules = required,
                                   .needs = XIAOTAI_PRODUCT_NEEDS_MASK};
    return XIAOTAI_OK;
}
