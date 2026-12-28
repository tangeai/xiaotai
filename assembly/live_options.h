// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ui_live.h"

/* Private to the composition root. Validate the borrowed value before
 * checking it against the built-in modules. Only success writes *out. */
static inline xiaotai_err_t live_options_resolve(const xiaotai_live_options_t *options,
                                                 xiaotai_live_options_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_options_t resolved = {
        XIAOTAI_LIVE_OPTIONS_VERSION, sizeof(xiaotai_live_options_t), NULL, NULL, 0
    };
    if (options) {
        if (options->version != XIAOTAI_LIVE_OPTIONS_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (options->size != sizeof(resolved)) return XIAOTAI_ERR_INVALID_SIZE;
        if (options->module_count > XIAOTAI_FRAMEWORK_MAX_MODULES) return XIAOTAI_ERR_INVALID_SIZE;
        if ((!options->modules) != (!options->module_count)) return XIAOTAI_ERR_INVALID_ARG;
        /* Resolve malformed descriptors before adding the built-in modules. */
        for (size_t i = 0; i < options->module_count; ++i) {
            const xiaotai_module_t *module = options->modules[i];
            if (!module || !module->name || !*module->name) return XIAOTAI_ERR_INVALID_ARG;
        }
        resolved = *options;
    }
    if (!resolved.ui_app) resolved.ui_app = xiaotai_live_ui_app;
    *out = resolved;
    return XIAOTAI_OK;
}

#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *options);
#ifdef __cplusplus
}
#endif
