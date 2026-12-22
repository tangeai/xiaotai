// SPDX-License-Identifier: MIT
#pragma once
/* Internal shared state between live_business.c, live_session.c, and
 * live_diagnostics.c inside core/desk/src/. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "live_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"

#define LIVE_MAX_DEVICES 64U
#define LIVE_QUEUE_CAP 32U

typedef struct {
    char id[65];
    char name[65];
    uint8_t online_known;
    uint8_t online;
} live_device_entry_t;

typedef struct {
    xiaotai_ui_request_t req;
    bool external;
} live_queued_req_t;

typedef struct {
    bool registered;
    bool business_installed;
    xiaotai_live_config_t config;
    xiaotai_live_snapshot_fn net_snapshot_fn;
    xiaotai_live_pump_t pump_ops;
    xiaotai_live_assembly_hooks_t assembly;
    xiaotai_cloud_service_session *cloud_session;
    xiaotai_live_cloud_ops_t cloud_ops;
    bool has_cloud_ops;
    xiaotai_live_media_ops_t media_ops;
    bool has_custom_media;
    xiaotai_live_bind_hooks_t bind_hooks;

    uint64_t next_gen;
    uint64_t next_rtc_gen;
    uint64_t online_gen;

    /* Active session tracking (owner serialized). */
    xiaotai_ui_snapshot_t snap;
    live_device_entry_t devices[LIVE_MAX_DEVICES];

    /* Call private state (owner serialized). */
    char call_room[64];
    char call_peer_id[65];
    xiaotai_cloud_service_access_ref call_access_ref;
    bool call_has_access;
    uint32_t ring_timer_id;
    uint32_t answer_timer_id;
    int64_t ring_deadline_us;
    int64_t answer_deadline_us;
    uint32_t call_activity_id;
    uint32_t fg_activity_id;
    uint64_t call_rtc_gen;
    uint64_t fg_rtc_gen;
    uint64_t draining_rtc_gen;
    xiaotai_err_t handover_drain_err;
    int64_t call_talk_start_us;
    int64_t ai_start_us;
    int64_t room_start_us;
    int64_t view_start_us;
    bool pump_running;
    uint64_t pump_gen;
    bool handover_defer;
    bool handover_pending;
    uint64_t handover_gen;
    bool media_started;
    uint64_t media_gen;

    /* Private room state (password NEVER placed in snap). */
    xiaotai_cloud_service_room active_room;
    char room_session_id[33];
    bool room_created_locally;
    char room_local_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    xiaotai_cloud_service_access_ref fg_access_ref;
    bool fg_has_access;

    /* Bounded nonblocking UI action queue (guarded by s_lock). */
    live_queued_req_t queue[LIVE_QUEUE_CAP];
    size_t q_head;
    size_t q_count;
} live_state_t;

live_state_t *live_state_ptr(void);
#define g_live (*live_state_ptr())

void live_lock_ensure(void);
void live_lock_acquire(void);
bool live_lock_try_acquire(void);
void live_lock_release(void);

void live_copy_utf8(char *dst, size_t cap, const char *src);
void live_recompute_actions_locked(void);
void live_publish_locked(void);
uint64_t live_alloc_gen_locked(void);
uint64_t live_alloc_rtc_gen_locked(uint64_t floor_gen);
const xiaotai_live_media_ops_t *live_media_ops(void);

/* Session/call state machine entry points (live_session.c, called on owner). */
void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external);
void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig);
void live_session_on_rtc_event(const xiaotai_cloud_service_rtc_event *ev);
void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result);
void live_session_reset_timers_locked(void);
