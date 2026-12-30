// SPDX-License-Identifier: MIT
#pragma once
#include "../ui_core/transient_notice.h"
#include "xiaotai/ui_contract.h"

#define AI_START_NOTICE_MS 4000U
#define AI_START_NOTICE_TITLE "AI FAILED"

/* The two small layouts share a Latin-only, ten-column vocabulary. */
static inline const char *ai_start_short_text(uint8_t reason)
{
    switch (reason) {
    case XIAOTAI_UI_AI_START_ERROR_NO_MEMORY: return "LOW MEMORY";
    case XIAOTAI_UI_AI_START_ERROR_CONNECT: return "NO LINK";
    case XIAOTAI_UI_AI_START_ERROR_TIMEOUT: return "TIMEOUT";
    case XIAOTAI_UI_AI_START_ERROR_MEDIA: return "AUDIO FAIL";
    case XIAOTAI_UI_AI_START_ERROR_RESOURCE: return "BUSY";
    case XIAOTAI_UI_AI_START_ERROR_OFFLINE: return "OFFLINE";
    case XIAOTAI_UI_AI_START_ERROR_NONE: return "";
    case XIAOTAI_UI_AI_START_ERROR_OTHER:
    default: return "TRY AGAIN";
    }
}

static inline bool ai_start_notice_update(ui_transient_notice_t *notice, const xiaotai_ui_snapshot_t *s,
                                          bool home, uint32_t now)
{
    const bool idle = home && s->binding.state == XIAOTAI_UI_BOUND && s->provisioning == XIAOTAI_UI_SETUP_OFF &&
                      !s->call.ringing && s->call.state == XIAOTAI_UI_CALL_IDLE &&
                      s->ai.state == XIAOTAI_UI_SESSION_IDLE && s->room.state == XIAOTAI_UI_SESSION_IDLE &&
                      s->view.state == XIAOTAI_UI_SESSION_IDLE;
    return ui_notice_update(notice, s->ai_start_error_seq, idle ? s->ai_start_error : 0, now, AI_START_NOTICE_MS);
}
