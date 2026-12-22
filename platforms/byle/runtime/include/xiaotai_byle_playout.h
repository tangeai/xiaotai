#pragma once
/* Keep the common AI gate for all JL701N builds. Budget 10 frames for
 * startup, 14 for later replies, and 12 after an idle DAC. No live-call
 * changes. End and full-queue releases remain immediate. */
#define AI_BUFFER_SPLIT_RECOVERY 1
#define AI_BUFFER_RECOVERY_TARGET_MS 240U
#define AI_BUFFER_RECOVERY_WAIT_LIMIT_MS 300U
#include "../../../common/include/xiaotai_audio_buffer.h"

#define BYLE_AI_REPLY_MS 280U
_Static_assert(BYLE_AI_REPLY_MS <= AI_BUFFER_MAX_MS, "reply target must fit the AI gate");

static inline void byle_playout_after_write(xiaotai_audio_buffer_t *gate)
{
    gate->target_ms = BYLE_AI_REPLY_MS;
}
