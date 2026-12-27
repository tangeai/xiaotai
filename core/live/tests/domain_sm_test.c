// SPDX-License-Identifier: MIT
#include <assert.h>
#include "ai_sm.h"
#include "system_sm.h"
#include "view_sm.h"

int main(void)
{
    static const struct {
        ai_phase_t from;
        ai_event_t event;
        ai_phase_t to;
    } turns[] = {
        {AI_CONNECTING, AI_CAPTION, AI_CONNECTING},
        {AI_CONNECTING, AI_SEND, AI_WAIT_ACK},
        {AI_WAIT_ACK, AI_INTERRUPT, AI_WAIT_ACK},
        {AI_WAIT_ACK, AI_ACCEPT, AI_LISTENING},
        {AI_LISTENING, AI_CAPTION, AI_SPEAKING},
        {AI_SPEAKING, AI_INTERRUPT, AI_CUT},
        {AI_CUT, AI_CAPTION, AI_CUT},
        {AI_CUT, AI_END_ROUND, AI_CUT},
        {AI_CUT, AI_BEGIN, AI_LISTENING},
        {AI_SPEAKING, AI_END_ROUND, AI_LISTENING},
        {AI_SPEAKING, AI_RELEASE, AI_CONNECTING},
    };
    for (unsigned i = 0; i < sizeof turns / sizeof turns[0]; ++i)
        assert(ai_next(turns[i].from, turns[i].event) == turns[i].to);
    assert(ai_timeout_due(AI_WAIT_ACK, AI_WAIT_ACK));
    assert(!ai_timeout_due(AI_LISTENING, AI_WAIT_ACK));
    assert(!ai_timeout_due(AI_WAIT_ACK, AI_CONNECTING));
    assert(!ai_can_handoff(AI_SPEAKING, true));
    assert(ai_can_handoff(AI_SPEAKING, false));
    assert(!ai_can_handoff(AI_WAIT_ACK, false));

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

    assert(view_close(VIEW_OPEN) == VIEW_CLOSING);
    assert(view_close(VIEW_DRAINING) == VIEW_DRAINING);
    assert(view_can_promote(VIEW_OPEN, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_DRAINING, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_CLOSING, VIEW_STANDBY));
    assert(!view_can_promote(VIEW_OPEN, VIEW_FOREGROUND));
    assert(!view_talkback(VIEW_PLAYBACK));
    assert(!view_talkback(VIEW_SUBSCRIBED));
    assert(view_talkback(VIEW_PLAYBACK | VIEW_SUBSCRIBED));
    return 0;
}
