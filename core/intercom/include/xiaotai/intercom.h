// SPDX-License-Identifier: MIT
#pragma once
/* Intercom (L2): a multi-person push-to-talk room as a framework module,
 * named "intercom", holding the activity "room" (rank 1, audio in and out)
 * as its audio lease. Plain C11 on the framework and port headers; no vendor,
 * no RTOS, no protocol: whoever talks to the room service reports members
 * and who talks, the module keeps the floor, the lease and what the front
 * ends see. Migrated from the 2.x room module (sdk/modules/xiaotai_mod_room:
 * join, members, talk), without its transport.
 *
 *   IDLE ──join──▶ LISTENING ──press──▶ TALKING ──release──▶ LISTENING
 *                     │  ▲
 *        remote talks │  │ remote stops (or leaves)
 *                     ▼  │
 *                   RECEIVING          (press here: XIAOTAI_ERR_BUSY, floor_denied)
 *   LISTENING / TALKING / RECEIVING ──a call takes the audio──▶ SUSPENDED ──the call ends──▶ LISTENING
 *   any ──leave, the room closes, or the system quiesces──▶ IDLE   (the terminal "intercom.ended")
 *
 * The floor: one member talks at a time. Pressing takes it only when nobody
 * else talks; a member who starts while we talk, or while another member
 * talks, is a collision: counted, the floor stays where it is.
 *
 * The lease, shared with core/call (rank 3) and core/ai_chat (rank 1): join
 * takes the audio (XIAOTAI_ERR_BUSY when a call or an AI chat holds it).
 * An incoming call while in the room never takes the audio by itself: the
 * call module turns it into a notice (call.waiting) and the room goes on.
 * Accepting it begins "call", which preempts the room: the floor is given
 * up and the room is SUSPENDED (still a member, no audio). When that call
 * ends the room takes the audio back and listens again (resumed); rejecting
 * the call leaves the room as it was.
 *
 * Events on the framework's bus, for the front ends (L1: a status panel, a
 * console, a voice prompt), through a fixed outbox of
 * XIAOTAI_INTERCOM_OUTBOX entries owned by the module: nothing is allocated,
 * an event the queue cannot take now is sent again a little later, and the
 * end uses the framework's reserved terminal slot, so no state and no end is
 * lost while the queue is full:
 *   intercom.state  args.value: state | members << 8 | suspended_by_call << 16
 *                   args.text: the member who talks (TALKING: "", RECEIVING:
 *                   the member), "" otherwise
 *   intercom.ended  args.text: "left", "closed" or "system"; exactly one per
 *                   joined room
 *
 * Media (optional, xiaotai_intercom_configure()): the room's voice goes over
 * an RTC backend of its own (xiaotai/rtc_backend.h: the official package, or
 * the loopback of xiaotai/rtc_loopback.h), coded as core/call codes a call:
 * PCMA 8 kHz on the network, 16 kHz mono board frames here
 * (xiaotai/media.h). Joining dials the room (the room name is the peer) and
 * the media bridge opens when the link is up; while TALKING the microphone's
 * board frames go out with xiaotai_intercom_send_audio(), and what arrives
 * is decoded into audio_out. SUSPENDED closes the bridge (the call has the
 * microphone and the speaker; the link stays), the resume opens it again,
 * and leaving hangs the link up. Without a backend the room works without
 * media.
 *
 * Tags as in xiaotai/framework.h: [glue], [owner]. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/err.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_INTERCOM_EVENT_STATE "intercom.state"
#define XIAOTAI_INTERCOM_EVENT_ENDED "intercom.ended"
/* The call module's end event (xiaotai/call.h), matched by name. */
#define XIAOTAI_INTERCOM_CALL_ENDED "call.ended"

#define XIAOTAI_INTERCOM_ROOM_MAX 33U    /* with the terminator */
#define XIAOTAI_INTERCOM_MEMBER_MAX 25U  /* with the terminator */
#define XIAOTAI_INTERCOM_MEMBERS 8U      /* other members kept */
#define XIAOTAI_INTERCOM_OUTBOX 8U
#define XIAOTAI_INTERCOM_ID_MAX 65U   /* device id, with the terminator */
/* While the room's RTC stack runs, a queuing backend is polled this often. */
#define XIAOTAI_INTERCOM_POLL_MS 10U

typedef struct {
    /* The room's media link; the module owns its session. ops NULL: no media. */
    xiaotai_rtc_backend_t backend;
    const char *device_id; /* required with a backend; copied */
    /* [owner] What the room says, decoded: 16 kHz mono board frames, only
     * while the bridge is open (in the room, not SUSPENDED). May be NULL. */
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
} xiaotai_intercom_config_t;

/* [glue] Before xiaotai_framework_start(); NULL: no media.
 * XIAOTAI_ERR_INVALID_ARG: a backend without a mandatory op, or without a
 * device_id or with one too long; XIAOTAI_ERR_INVALID_STATE while running. */
xiaotai_err_t xiaotai_intercom_configure(const xiaotai_intercom_config_t *config);

struct xiaotai_cloud_service_session;
struct xiaotai_cloud_service_access_ref;

/* [glue] Configure once before framework start, in place of intercom_configure.
 * Borrow the session until module shutdown. A null config or session returns
 * XIAOTAI_ERR_INVALID_ARG. Mixing configurations or configuring while running
 * returns XIAOTAI_ERR_INVALID_STATE. */
typedef struct {
    struct xiaotai_cloud_service_session *session;
} xiaotai_intercom_cloud_config_t;
xiaotai_err_t xiaotai_intercom_configure_cloud(const xiaotai_intercom_cloud_config_t *config);

/* [owner] Same admission and errors as join. Require cloud configuration
 * (XIAOTAI_ERR_INVALID_STATE) and a non-null room_connect reference
 * (XIAOTAI_ERR_INVALID_ARG). Copy the reference before returning without
 * extending its validity. The serial worker connects once after READY and
 * submits room_rtc_join once after CONNECTED. OK means admission only. */
xiaotai_err_t xiaotai_intercom_join_ref(const char *room, const struct xiaotai_cloud_service_access_ref *ref);

typedef enum {
    XIAOTAI_INTERCOM_IDLE = 0,
    XIAOTAI_INTERCOM_LISTENING,  /* in the room, the floor is free */
    XIAOTAI_INTERCOM_TALKING,    /* we hold the floor */
    XIAOTAI_INTERCOM_RECEIVING,  /* another member talks */
    XIAOTAI_INTERCOM_SUSPENDED,  /* in the room, a call took the audio */
} xiaotai_intercom_state_t;

typedef enum {
    XIAOTAI_INTERCOM_END_LEFT = 0,  /* xiaotai_intercom_leave() */
    XIAOTAI_INTERCOM_END_CLOSED,    /* the room service closed the room */
    XIAOTAI_INTERCOM_END_SYSTEM,    /* the system was quiesced */
} xiaotai_intercom_end_t;

/* [glue] The module. */
const xiaotai_module_t *xiaotai_intercom_module(void);

/* [owner] IDLE -> LISTENING in room (1 .. XIAOTAI_INTERCOM_ROOM_MAX - 1
 * printable characters): takes the audio. XIAOTAI_ERR_BUSY when it is not
 * given (nothing changes), XIAOTAI_ERR_INVALID_STATE when already in a room,
 * XIAOTAI_ERR_INVALID_ARG for a bad name. */
xiaotai_err_t xiaotai_intercom_join(const char *room);

/* [owner] Any room state -> IDLE, giving the audio back; the end "left".
 * XIAOTAI_ERR_INVALID_STATE when not in a room. */
xiaotai_err_t xiaotai_intercom_leave(void);

/* [owner] The room service closed the room: -> IDLE, the end "closed". */
xiaotai_err_t xiaotai_intercom_closed(void);

/* [owner] Push to talk: LISTENING -> TALKING. XIAOTAI_ERR_BUSY in RECEIVING
 * (another member holds the floor; floor_denied), XIAOTAI_ERR_INVALID_STATE
 * when not in the room or SUSPENDED; TALKING: nothing to do. */
xiaotai_err_t xiaotai_intercom_press(void);

/* [owner] Release: TALKING -> LISTENING. XIAOTAI_ERR_INVALID_STATE otherwise. */
xiaotai_err_t xiaotai_intercom_release(void);

/* [owner] Another member joined (true) or left (false). A member who leaves
 * while talking frees the floor. XIAOTAI_ERR_NO_MEM when
 * XIAOTAI_INTERCOM_MEMBERS are already there, XIAOTAI_ERR_INVALID_ARG for a
 * bad id, XIAOTAI_ERR_INVALID_STATE when not in a room; joining twice or
 * leaving unknown changes nothing (XIAOTAI_OK). */
xiaotai_err_t xiaotai_intercom_member(const char *member, bool joined);

/* [owner] A member started (true) or stopped (false) talking. Starting while
 * the floor is free -> RECEIVING; while we or another member talk: a
 * collision, counted, nothing changes. Stopping by the member who talks ->
 * LISTENING. XIAOTAI_ERR_NOT_FOUND for a member not in the room,
 * XIAOTAI_ERR_INVALID_STATE when not in a room. While SUSPENDED the talker is
 * noted (shown when the room listens again). */
xiaotai_err_t xiaotai_intercom_remote_talk(const char *member, bool talking);

/* [owner] One microphone board frame (XIAOTAI_MEDIA_BOARD_FRAME samples,
 * 16 kHz mono) while TALKING: encoded to one PCMA frame and sent to the room.
 * XIAOTAI_ERR_INVALID_STATE when not TALKING or the room's link is not up
 * (released, SUSPENDED: stop the microphone); XIAOTAI_ERR_INVALID_SIZE for
 * another length; XIAOTAI_ERR_BUSY when the stack's buffer is full (dropped,
 * counted). */
xiaotai_err_t xiaotai_intercom_send_audio(const int16_t *pcm, size_t samples);

typedef struct {
    xiaotai_intercom_state_t state;
    bool holds_audio;                         /* the "room" activity is ours */
    bool suspended_by_call;                   /* SUSPENDED because a call took the audio */
    char room[XIAOTAI_INTERCOM_ROOM_MAX];     /* "" when IDLE */
    char talker[XIAOTAI_INTERCOM_MEMBER_MAX]; /* the member who talks, "" when none */
    uint8_t members;                          /* other members in the room */
    char member[XIAOTAI_INTERCOM_MEMBERS][XIAOTAI_INTERCOM_MEMBER_MAX];
    /* Counters since the module started. */
    uint32_t joins, talks, floor_denied, collisions;
    uint32_t busy_refused;   /* join or resume refused the audio */
    uint32_t preempted;      /* leases revoked by a higher-ranked activity */
    uint32_t resumed;        /* rooms that took the audio back after a call */
    uint32_t ended;          /* rooms ended (each end event) */
    uint32_t members_refused;
    uint32_t notices_retried, notices_lost;
    /* Media (with a backend). */
    bool linked;             /* the room's RTC link is up */
    uint32_t links, link_failures; /* links made; joins whose link could not be made or broke */
    uint32_t media_opens, media_closes;
    uint32_t frames_sent, frames_received; /* PCMA frames */
    uint32_t frames_dropped; /* not sent (stack busy or failed), or arrived while the bridge was closed */
    uint32_t polled;         /* RTC upcalls delivered by the poll timer */
} xiaotai_intercom_status_t;

/* [owner] */
void xiaotai_intercom_status(xiaotai_intercom_status_t *status);
const char *xiaotai_intercom_state_name(xiaotai_intercom_state_t state);
const char *xiaotai_intercom_end_name(xiaotai_intercom_end_t reason);

#ifdef __cplusplus
}
#endif
