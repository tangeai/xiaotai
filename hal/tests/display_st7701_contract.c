// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"

#include <stddef.h>

/* The independent driver declaration must bind to the HAL display factory ABI. */
typedef xiaotai_err_t (*factory_t)(const xiaotai_display_st7701_config_t *, const xiaotai_display_t **);
typedef xiaotai_err_t (*bind_t)(void *, const xiaotai_display_handles_t *, bool *);
#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_same<decltype(&xiaotai_display_st7701_create), factory_t>::value, "factory");
static_assert(std::is_same<xiaotai_display_bind_fn, bind_t>::value, "binder");
static_assert(std::is_same<decltype(xiaotai_display_handles_t::touch_error), xiaotai_err_t>::value,
              "combined touch result");
static_assert(xiaotai_display_handles_t{}.touch_error == XIAOTAI_OK, "zero-init: no touch error");
#else
_Static_assert(_Generic(&xiaotai_display_st7701_create, factory_t: 1, default: 0), "factory");
_Static_assert(_Generic((xiaotai_display_bind_fn)0, bind_t: 1, default: 0), "binder");
_Static_assert(_Generic(((xiaotai_display_handles_t *)0)->touch_error, xiaotai_err_t: 1, default: 0),
               "combined touch result");
_Static_assert(offsetof(xiaotai_display_handles_t, touch_error) > offsetof(xiaotai_display_handles_t, scanout_kind),
               "touch result follows existing handle fields");
#endif
