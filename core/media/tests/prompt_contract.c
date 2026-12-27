// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media_control.h"

#ifdef __cplusplus
#include <type_traits>
/* Redeclarations also detect accidental C++ linkage. */
extern "C" {
xiaotai_media_status_t xiaotai_media_prompt_start(uint64_t, uint32_t, const xiaotai_media_prompt_options_t *);
xiaotai_media_status_t xiaotai_media_prompt_cancel(uint64_t);
xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t);
xiaotai_media_status_t xiaotai_media_load_prompt(uint32_t, const uint8_t *, size_t);
xiaotai_media_status_t xiaotai_media_mix_start(uint64_t, uint64_t, uint32_t, uint32_t);
xiaotai_media_status_t xiaotai_media_mix_cancel(uint64_t, uint64_t);
}
#define REQUIRE(expr) static_assert((expr), #expr)
#define FIELD(name, type) REQUIRE((std::is_same_v<decltype(xiaotai_media_prompt_options_t::name), type>))
#define CHECK(name, args) REQUIRE((std::is_same_v<decltype(&xiaotai_media_##name), xiaotai_media_status_t (*) args>))
#else
#define REQUIRE(expr) _Static_assert((expr), #expr)
#define FIELD(name, type) REQUIRE(_Generic(((xiaotai_media_prompt_options_t *)0)->name, type: 1, default: 0))
#define CHECK(name, args) REQUIRE(_Generic(&xiaotai_media_##name, xiaotai_media_status_t (*) args: 1, default: 0))
#endif

REQUIRE(XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN == 0xffffff00U);
REQUIRE(XIAOTAI_MEDIA_PROMPT_RINGBACK == XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN);
REQUIRE(XIAOTAI_MEDIA_PROMPT_RINGTONE == XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN + 1U);
FIELD(repeat_count, uint32_t);
FIELD(gap_ms, uint32_t);
FIELD(min_volume_pct, uint8_t);
CHECK(prompt_start, (uint64_t, uint32_t, const xiaotai_media_prompt_options_t *));
CHECK(prompt_cancel, (uint64_t));
CHECK(play_prompt, (uint32_t));
CHECK(load_prompt, (uint32_t, const uint8_t *, size_t));
CHECK(mix_start, (uint64_t, uint64_t, uint32_t, uint32_t));
CHECK(mix_cancel, (uint64_t, uint64_t));

int main(void)
{
    return 0;
}
