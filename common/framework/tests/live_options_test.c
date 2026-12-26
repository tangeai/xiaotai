// SPDX-License-Identifier: MIT
#include "xiaotai/live_assembly.h"
#include <assert.h>

#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    return out ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t alternate(xiaotai_application_t *out)
{
    (void)out;
    return XIAOTAI_FAIL;
}

/* Pin the optional entry point without requiring a startup implementation. */
typedef char install_declared[sizeof(&xiaotai_live_options_install) > 0 ? 1 : -1];
xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *);
#ifdef __cplusplus
}
#endif

int main(void)
{
    static const xiaotai_live_options_t empty = {0, 0, NULL, NULL, 0};
    static xiaotai_module_t module;
    const xiaotai_module_t *modules[] = {&module};
    xiaotai_live_options_t options = empty;
    xiaotai_live_options_t result = empty;
    assert(xiaotai_live_options_resolve(NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_options_resolve(NULL, &result) == XIAOTAI_OK);
    assert(result.version == 1 && result.size == sizeof(result));
    assert(result.ui_app == xiaotai_live_ui_app && !result.modules && !result.module_count);

    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_NOT_SUPPORTED);
    options.version = XIAOTAI_LIVE_OPTIONS_VERSION;
    options.size = sizeof(options) - 1;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_SIZE);
    options.size = sizeof(options) + 1;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_SIZE);
    options.size = sizeof(options);
    options.module_count = 1;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_ARG);
    options.modules = modules;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_ARG);
    module.name = "";
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_ARG);
    module.name = "extra";
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_OK);
    assert(result.ui_app == xiaotai_live_ui_app && result.modules[0] == &module);
    options.ui_app = alternate;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_OK);
    assert(result.ui_app == alternate && result.module_count == 1);
    xiaotai_application_t app;
    assert(result.ui_app(&app) == XIAOTAI_FAIL);

    modules[0] = NULL;
    options.ui_app = NULL;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_ARG);
    options.module_count = SIZE_MAX;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_SIZE);
    assert(result.ui_app == alternate && result.module_count == 1);
    options.module_count = 0;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_ERR_INVALID_ARG);
    options.modules = NULL;
    assert(xiaotai_live_options_resolve(&options, &result) == XIAOTAI_OK);
    assert(result.ui_app == xiaotai_live_ui_app && !result.modules && !result.module_count);
    return 0;
}
