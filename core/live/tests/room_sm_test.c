// SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../internal/room_sm.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

int main(void)
{
    static const struct {
        live_room_phase_t from;
        live_room_event_t event;
        live_room_phase_t to;
    } edges[] = {
        {ROOM_IDLE, ROOM_START, ROOM_CONNECTING},
        {ROOM_CONNECTING, ROOM_SEND_JOIN, ROOM_JOINING},
        {ROOM_JOINING, ROOM_MEDIA_READY, ROOM_ACTIVE},
        {ROOM_ACTIVE, ROOM_EXIT, ROOM_LEAVING},
        {ROOM_CONNECTING, ROOM_END, ROOM_IDLE},
        {ROOM_JOINING, ROOM_END, ROOM_IDLE},
        {ROOM_ACTIVE, ROOM_END, ROOM_IDLE},
        {ROOM_LEAVING, ROOM_END, ROOM_IDLE},
    };
    for (int s = -1; s <= ROOM_PHASE_COUNT; ++s) {
        for (int e = -1; e <= ROOM_EVENT_COUNT; ++e) {
            live_room_phase_t phase = (live_room_phase_t)s, expected = phase;
            bool allowed = false;
            for (size_t i = 0; i < sizeof edges / sizeof edges[0]; ++i) {
                if (edges[i].from == phase && edges[i].event == (live_room_event_t)e) {
                    allowed = true;
                    expected = edges[i].to;
                }
            }
            CHECK(live_room_step(&phase, (live_room_event_t)e) == allowed);
            CHECK(phase == expected);
        }
    }
    return 0;
}
