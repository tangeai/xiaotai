// SPDX-License-Identifier: MIT
#include "xiaotai/media_frame.h"

typedef xiaotai_frame_result_t (*sink_t)(uint64_t, const xiaotai_media_frame_t *);
typedef xiaotai_frame_result_t (*take_t)(uint64_t, xiaotai_frame_kind_t, sink_t);
_Static_assert(_Generic(&xiaotai_media_take, take_t: 1, default: 0), "take");
_Static_assert(_Generic(&xiaotai_media_submit, sink_t: 1, default: 0), "submit");
_Static_assert(_Generic(((xiaotai_media_frame_t *)0)->data, const uint8_t *: 1, default: 0), "borrow");
_Static_assert(XIAOTAI_PCMA_UP_BYTES == 160 && XIAOTAI_PCMA_DOWN_MAX == 320, "PCMA");
