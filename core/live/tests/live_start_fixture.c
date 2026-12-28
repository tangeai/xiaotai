// SPDX-License-Identifier: MIT
#include "live_start_fixture.h"
#include "live_internal.h"
#include "live_state.h"

/* Supply only the RTC handshake precondition. The owner runs the real
 * command decoder and contact matcher against the cloud-loaded book. */
static void ai_listening(uint64_t generation)
{
    live_lock_acquire();
    g_live.fg_rtc_gen = generation;
    g_live.ai.phase = generation ? AI_LISTENING : AI_CONNECTING;
    live_view_set_ai_generation_locked(generation);
    live_view_set_ai_state_locked(generation ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE);
    live_lock_release();
}

const live_start_fixture_t live_start_fixture = {
    .ai_listening = ai_listening,
    .net_connected = xiaotai_live_net_connected,
    .set_contacts = xiaotai_live_set_contacts,
};
