// SPDX-License-Identifier: MIT
#ifdef XIAOTAI_HAL_AUDIO_TIMING
#undef XIAOTAI_HAL_AUDIO_TIMING
#endif
#define XIAOTAI_HAL_AUDIO_TIMING 1
#include "xiaotai/hal_audio_handoff.h"
#include "xiaotai/hal.h"

/* A standalone media consumer. No detector or platform symbols at link time. */
#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#define CHECK static_assert
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#define CHECK _Static_assert
#endif

typedef xiaotai_hal_audio_route_t route_t;
typedef xiaotai_hal_audio_state_t state_t;
typedef xiaotai_hal_kws_t detector_t;
typedef xiaotai_hal_audio_watch_t watch_t;
typedef void (*detected_fn)(void *, uint32_t, uint64_t);
typedef void (*ready_fn)(void *, uint32_t, uint32_t);

CHECK_TYPE(((route_t *)0)->input, size_t);
CHECK_TYPE(((route_t *)0)->output, size_t);
CHECK_TYPE(((state_t *)0)->observable, uint32_t);
CHECK_TYPE(((state_t *)0)->ready, uint32_t);
CHECK_TYPE(((state_t *)0)->kws, bool);
CHECK(XIAOTAI_HAL_READY_INPUT == 1u && XIAOTAI_HAL_READY_OUTPUT == 2u &&
      XIAOTAI_HAL_READY_WORKERS == 4u && XIAOTAI_HAL_READY_MEMORY == 8u,
      "readiness conditions remain independently selectable");

CHECK_TYPE(&xiaotai_hal_audio_state, xiaotai_err_t (*)(route_t, state_t *));
CHECK_TYPE(&xiaotai_hal_kws_start,
           xiaotai_err_t (*)(size_t, uint32_t, detected_fn, void *, detector_t **));
CHECK_TYPE(&xiaotai_hal_kws_stop, xiaotai_err_t (*)(detector_t *, uint32_t));
CHECK_TYPE(&xiaotai_hal_audio_watch,
           xiaotai_err_t (*)(route_t, uint32_t, uint32_t, ready_fn, void *, watch_t **));
CHECK_TYPE(&xiaotai_hal_audio_unwatch, xiaotai_err_t (*)(watch_t *, uint32_t));

/* A timed PCM path still uses the original HAL part handles. This file
 * is compiled in C and C++ without linking a board provider. */
CHECK_TYPE(((xiaotai_audio_read_info_t *)0)->timestamp_us, uint64_t);
CHECK_TYPE(((xiaotai_audio_read_info_t *)0)->level_mdb, int32_t);
CHECK_TYPE(((xiaotai_audio_read_info_t *)0)->observation, xiaotai_err_t);
CHECK_TYPE(((xiaotai_audio_read_info_t *)0)->event, bool);
CHECK_TYPE(((xiaotai_audio_read_info_t *)0)->loud, bool);
CHECK_TYPE(&xiaotai_hal_audio_read_info,
           xiaotai_err_t (*)(const xiaotai_audio_input_t *, xiaotai_audio_read_info_t *));
CHECK_TYPE(&xiaotai_hal_audio_write_timed,
           xiaotai_err_t (*)(const xiaotai_audio_output_t *, void *, size_t, uint32_t));
CHECK_TYPE(&xiaotai_hal_audio_discard, xiaotai_err_t (*)(const xiaotai_audio_output_t *));
