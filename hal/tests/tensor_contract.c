// SPDX-License-Identifier: MIT
/* Header-only consumer. Compile under both C11 and C++17. */
#include "xiaotai/hal_tensor.h"
#ifdef __cplusplus
template <class A, class B> constexpr bool same_type = false;
template <class T> constexpr bool same_type<T, T> = true;
#define CHECK_TYPE(expr, type) static_assert(same_type<decltype(expr), type>, #expr)
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

typedef xiaotai_err_t (*open_fn)(uint32_t, xiaotai_hal_tensor_t **,
                                xiaotai_hal_tensor_input_t *, xiaotai_hal_tensor_format_t *, uint32_t);
typedef xiaotai_err_t (*run_fn)(xiaotai_hal_tensor_t *, const void **, uint32_t);
typedef xiaotai_err_t (*reclaim_fn)(void);
typedef xiaotai_err_t (*close_fn)(xiaotai_hal_tensor_t *);

CHECK_TYPE(&xiaotai_hal_tensor_open, open_fn);
CHECK_TYPE(&xiaotai_hal_tensor_reclaim, reclaim_fn);
CHECK_TYPE(&xiaotai_hal_tensor_run, run_fn);
CHECK_TYPE(&xiaotai_hal_tensor_close, close_fn);
CHECK_TYPE(((xiaotai_hal_tensor_input_t *)0)->data, uint8_t *);
CHECK_TYPE(((xiaotai_hal_tensor_input_t *)0)->format, xiaotai_hal_tensor_format_t);
CHECK_TYPE(((xiaotai_hal_tensor_input_t *)0)->workspace_used, uint32_t);
CHECK_TYPE(((xiaotai_hal_tensor_input_t *)0)->workspace_capacity, uint32_t);
CHECK_TYPE(&((xiaotai_hal_tensor_format_t *)0)->shape, uint32_t (*)[4]);
CHECK_TYPE(((xiaotai_hal_tensor_format_t *)0)->bytes, uint32_t);
CHECK_TYPE(((xiaotai_hal_tensor_format_t *)0)->row_bytes, uint32_t);
CHECK_TYPE(((xiaotai_hal_tensor_format_t *)0)->scale, float);
CHECK_TYPE(((xiaotai_hal_tensor_format_t *)0)->signed_bytes, bool);
CHECK_TYPE(((xiaotai_hal_tensor_format_t *)0)->zero_point, int32_t);
