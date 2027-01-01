// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    ROOM_IDLE,
    ROOM_CONNECTING,
    ROOM_JOINING,
    ROOM_ACTIVE,
    ROOM_LEAVING,
    ROOM_PHASE_COUNT
} live_room_phase_t;

typedef enum {
    ROOM_START,
    ROOM_SEND_JOIN,
    ROOM_MEDIA_READY,
    ROOM_EXIT,
    ROOM_END,
    ROOM_EVENT_COUNT
} live_room_event_t;

/* The owner checks generation, lease and deadlines under live_lock.
 * Zero denotes a rejected edge, including duplicate joins and late replies. */
static inline bool live_room_step(live_room_phase_t *phase, live_room_event_t event)
{
    static const uint8_t next[ROOM_PHASE_COUNT][ROOM_EVENT_COUNT] = {
        [ROOM_IDLE]       = {[ROOM_START] = ROOM_CONNECTING + 1},
        [ROOM_CONNECTING] = {[ROOM_SEND_JOIN] = ROOM_JOINING + 1, [ROOM_END] = ROOM_IDLE + 1},
        [ROOM_JOINING]    = {[ROOM_MEDIA_READY] = ROOM_ACTIVE + 1, [ROOM_END] = ROOM_IDLE + 1},
        [ROOM_ACTIVE]     = {[ROOM_EXIT] = ROOM_LEAVING + 1, [ROOM_END] = ROOM_IDLE + 1},
        [ROOM_LEAVING]    = {[ROOM_END] = ROOM_IDLE + 1},
    };
    if ((unsigned)*phase >= ROOM_PHASE_COUNT || (unsigned)event >= ROOM_EVENT_COUNT) return false;
    uint8_t value = next[*phase][event];
    if (!value) return false;
    *phase = (live_room_phase_t)(value - 1);
    return true;
}
