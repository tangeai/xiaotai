// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include "ai_sm.h"
#include "system_sm.h"
#include "view_sm.h"

int main(void)
{
    /* -1 rejects the event without mutating the phase. */
    static const int expected[AI_PHASE_COUNT][AI_EVENT_COUNT] = {
        /* send, accept, caption, interrupt, begin, end, release, local start, local finish */
        {AI_WAIT_ACK, -1, -1, -1, -1, -1, AI_CONNECTING, AI_LISTENING, -1},
        {-1, AI_LISTENING, -1, -1, -1, -1, AI_CONNECTING, -1, -1},
        {-1, -1, AI_SPEAKING, AI_CUT, AI_LISTENING, AI_LISTENING, AI_CONNECTING, -1, AI_LISTENING},
        {-1, -1, AI_SPEAKING, AI_CUT, AI_SPEAKING, AI_LISTENING, AI_CONNECTING, -1, AI_LISTENING},
        {-1, -1, -1, AI_CUT, AI_LISTENING, -1, AI_CONNECTING, -1, AI_LISTENING},
    };
    for (int i = -1; i <= AI_PHASE_COUNT; ++i) {
        for (int j = -1; j <= AI_EVENT_COUNT; ++j) {
            ai_phase_t phase = (ai_phase_t)i;
            int to = i < 0 || i == AI_PHASE_COUNT || j < 0 || j == AI_EVENT_COUNT ? -1 : expected[i][j];
            assert(ai_step(&phase, (ai_event_t)j) == (to != -1));
            assert(phase == (ai_phase_t)(to == -1 ? i : to));
        }
        for (int j = -1; j <= AI_PHASE_COUNT; ++j)
            assert(ai_timeout_due((ai_phase_t)i, (ai_phase_t)j) ==
                   (i == j && (i == AI_CONNECTING || i == AI_WAIT_ACK)));
        assert(!ai_can_handoff((ai_phase_t)i, true));
        assert(ai_can_handoff((ai_phase_t)i, false) ==
               (i == AI_LISTENING || i == AI_SPEAKING || i == AI_CUT));
    }
    assert(!ai_step(NULL, AI_ACCEPT));
    assert(worker_exit(AI_CREATING) == AI_EXITED_EARLY);
    assert(worker_created(AI_EXITED_EARLY) == AI_STOPPED);
    assert(worker_created(AI_CREATING) == AI_RUNNING);
    assert(worker_exit(AI_RUNNING) == AI_STOPPED);
    for (int i = SYS_IDLE; i <= SYS_FACTORY_RESET; ++i)
        for (int j = SYS_IDLE; j <= SYS_FACTORY_RESET; ++j)
            assert(system_finish((system_action_t)i, (system_action_t)j) ==
                   (i == j ? SYS_IDLE : (system_action_t)i));

    assert(system_wait(false, false, false));
    assert(system_wait(false, true, true));
    assert(!system_wait(false, true, false));
    assert(!system_wait(true, false, false));
    assert(!system_admit(SYS_IDLE, SYS_IDLE));
    assert(system_admit(SYS_IDLE, SYS_REPROVISION));
    assert(!system_admit(SYS_REPROVISION, SYS_REPROVISION));
    assert(system_admit(SYS_REPROVISION, SYS_FACTORY_RESET));
    assert(!system_admit(SYS_FACTORY_RESET, SYS_FACTORY_RESET));
    assert(!system_admit(SYS_FACTORY_RESET, SYS_REPROVISION));
    assert(system_finish(SYS_FACTORY_RESET, SYS_REPROVISION) == SYS_FACTORY_RESET);
    assert(system_finish(SYS_FACTORY_RESET, SYS_FACTORY_RESET) == SYS_IDLE);

    assert(view_close(VIEW_CLOSING) == VIEW_CLOSING);
    assert(view_close(VIEW_OPEN) == VIEW_CLOSING);
    assert(view_close(VIEW_DRAINING) == VIEW_DRAINING);
    assert(view_is_standby(VIEW_STANDBY));
    assert(view_is_standby(VIEW_CONTROL_CONNECTED));
    assert(!view_is_standby(VIEW_FOREGROUND));
    assert(!view_can_promote(VIEW_OPEN, VIEW_CONTROL_CONNECTED));
    assert(view_can_promote(VIEW_OPEN, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_DRAINING, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_CLOSING, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_OPEN, VIEW_FOREGROUND));
    assert(!view_talkback(VIEW_PLAYBACK));
    assert(!view_talkback(VIEW_SILENT));
    assert(view_talkback(VIEW_SUBSCRIBED));
    return 0;
}
