// SPDX-License-Identifier: MIT
#include <assert.h>
#include "call_sm.h"

int main(void)
{
    /* Each row lists every legal edge. All other pairs must preserve state. */
    static const struct {
        xiaotai_ui_call_state_t from;
        live_call_event_t event;
        xiaotai_ui_call_state_t to;
    } edges[] = {
        {XIAOTAI_UI_CALL_IDLE, CALL_RING, XIAOTAI_UI_CALL_RINGING},
        {XIAOTAI_UI_CALL_IDLE, CALL_DIAL, XIAOTAI_UI_CALL_DIALING},
        {XIAOTAI_UI_CALL_RINGING, CALL_ACCEPT, XIAOTAI_UI_CALL_ANSWERING},
        {XIAOTAI_UI_CALL_DIALING, CALL_ACCEPT, XIAOTAI_UI_CALL_ANSWERING},
        {XIAOTAI_UI_CALL_ANSWERING, CALL_CONNECT, XIAOTAI_UI_CALL_CONNECTING},
        {XIAOTAI_UI_CALL_CONNECTING, CALL_RETRY_ACCESS, XIAOTAI_UI_CALL_ANSWERING},
        {XIAOTAI_UI_CALL_DIALING, CALL_SUBSCRIBED, XIAOTAI_UI_CALL_CONNECTING},
        {XIAOTAI_UI_CALL_CONNECTING, CALL_SUBSCRIBED, XIAOTAI_UI_CALL_CONNECTING},
        {XIAOTAI_UI_CALL_CONNECTING, CALL_MEDIA_READY, XIAOTAI_UI_CALL_TALKING},
        {XIAOTAI_UI_CALL_RINGING, CALL_END, XIAOTAI_UI_CALL_IDLE},
        {XIAOTAI_UI_CALL_DIALING, CALL_END, XIAOTAI_UI_CALL_IDLE},
        {XIAOTAI_UI_CALL_ANSWERING, CALL_END, XIAOTAI_UI_CALL_IDLE},
        {XIAOTAI_UI_CALL_CONNECTING, CALL_END, XIAOTAI_UI_CALL_IDLE},
        {XIAOTAI_UI_CALL_TALKING, CALL_END, XIAOTAI_UI_CALL_IDLE},
    };
    for (int s = 0; s <= XIAOTAI_UI_CALL_TALKING + 1; ++s) {
        for (int e = 0; e <= CALL_EVENT_COUNT; ++e) {
            uint8_t state = (uint8_t)s, expected = state;
            bool allowed = false;
            for (size_t i = 0; i < sizeof edges / sizeof edges[0]; ++i) {
                if (edges[i].from == state && edges[i].event == (live_call_event_t)e) {
                    allowed = true;
                    expected = edges[i].to;
                }
            }
            assert(live_call_step(&state, (live_call_event_t)e) == allowed);
            assert(state == expected);
        }
    }
    return 0;
}
