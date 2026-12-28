// SPDX-License-Identifier: MIT
#include "xiaotai/ui.h"
#include <type_traits>

using register_fn_t = xiaotai_err_t (*)(const xiaotai_ui_surface_t *, const xiaotai_ui_pointer_ops_t *);
using step_fn_t = xiaotai_err_t (*)(size_t);
using close_fn_t = xiaotai_err_t (*)(void);
using read_fn_t = xiaotai_err_t (*)(void *, xiaotai_ui_pointer_sample_t *);
using tap_fn_t = void (*)(int32_t);
using tap_register_fn_t = xiaotai_err_t (*)(const char *, tap_fn_t);

static_assert(XIAOTAI_UI_EXTERNAL_MAX_READS == 8U);
static_assert(std::is_same_v<decltype(&xiaotai_ui_external_register), register_fn_t>);
static_assert(std::is_same_v<decltype(&xiaotai_ui_external_step), step_fn_t>);
static_assert(std::is_same_v<decltype(&xiaotai_ui_external_close), close_fn_t>);
static_assert(std::is_same_v<decltype(xiaotai_ui_pointer_ops_t::read), read_fn_t>);
static_assert(std::is_same_v<xiaotai_ui_physical_tap_fn_t, tap_fn_t>);
static_assert(std::is_same_v<decltype(&xiaotai_ui_physical_tap_register), tap_register_fn_t>);
extern const xiaotai_ui_surface_t surface;
static_assert(std::is_same_v<decltype(xiaotai_ui_external_register(&surface, nullptr)), xiaotai_err_t>);

/* A declaration with C++ linkage in ui.h would conflict here. */
extern "C" {
xiaotai_err_t xiaotai_ui_physical_tap_register(const char *, xiaotai_ui_physical_tap_fn_t);
xiaotai_err_t xiaotai_ui_external_register(const xiaotai_ui_surface_t *surface,
                                           const xiaotai_ui_pointer_ops_t *pointer);
xiaotai_err_t xiaotai_ui_external_step(size_t pointer_reads);
xiaotai_err_t xiaotai_ui_external_close(void);
}
