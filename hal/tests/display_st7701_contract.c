// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"

/* The independent driver declaration must bind to the HAL display factory ABI. */
typedef xiaotai_err_t (*factory_t)(const xiaotai_display_st7701_config_t *, const xiaotai_display_t **);
#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_same<decltype(&xiaotai_display_st7701_create), factory_t>::value, "factory");
#else
_Static_assert(_Generic(&xiaotai_display_st7701_create, factory_t: 1, default: 0), "factory");
#endif
