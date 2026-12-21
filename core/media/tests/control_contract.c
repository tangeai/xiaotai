// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"

#define CHECK(name, args) _Static_assert(_Generic(&xiaotai_media_##name, xiaotai_media_status_t (*) args: 1, default: 0), #name)
CHECK(prepare, (uint64_t, const xiaotai_media_config_t *));
CHECK(start, (uint64_t));
CHECK(set_capture, (uint64_t, bool));
CHECK(request_key, (uint64_t));
CHECK(set_output, (unsigned, bool));
CHECK(get_output, (unsigned *, bool *));
CHECK(play_prompt, (uint32_t));
CHECK(stop, (uint64_t, uint32_t));
