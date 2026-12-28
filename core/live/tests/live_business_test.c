// SPDX-License-Identifier: MIT
/* Host regression suite for core/desk live business (ui_contract.h +
 * live_business.h): serial generation arbitration, AI + incoming call handover
 * via ③, atomic three-condition TALKING commit, dual independent timeouts,
 * second incoming busy-reject, stale generation rejection, external origin
 * gating, 6+4 room invite vs local room creation password projection,
 * book-generation 64B device lookup, 48B provisioning persistence states,
 * A0 callback slots, and #144 playback failure rollback with independent
 * cleanup error retention. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "call_internal.h"
#include "live_local_runtime.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/framework.h"
#include "xiaotai/business_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_os_host.h"

static xiaotai_cloud_ai_packet ai_submit, ai_end;

static xiaotai_signal_t s_settled;
static atomic_bool s_fail_worker_run, s_fail_worker_create, s_fail_notice_create;
static atomic_bool s_race_failed_create;
static atomic_uint s_live_ai_io_task_creates;
static atomic_bool s_has_external_ram;
static atomic_uint s_live_ai_io_ext_creates;
static atomic_uint s_live_ai_io_noext_creates;
static pthread_t s_test_main_tid;

static void on_settled(void *ctx);

static xiaotai_signal_t initializing, release_init, contender_done;
static _Thread_local bool pause_init;
xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *);
xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *sig)
{
    if (pause_init) {
        xiaotai_signal_give(&initializing);
        assert(xiaotai_signal_take(&release_init, 2000));
    }
    return __real_xiaotai_signal_init(sig);
}

static void *first_progress_wait(void *first)
{
    pause_init = first != NULL;
    assert(live_sess_wait_progress(xiaotai_time_us() + 1000000, 10));
    if (!first) xiaotai_signal_give(&contender_done);
    return NULL;
}

static void test_progress_init(void)
{
    live_lock_ensure();
    assert(!xiaotai_signal_init(&initializing));
    assert(!xiaotai_signal_init(&release_init));
    assert(!xiaotai_signal_init(&contender_done));
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, first_progress_wait, &initializing));
    assert(xiaotai_signal_take(&initializing, 1000));
    assert(!pthread_create(&b, NULL, first_progress_wait, NULL));
    assert(!xiaotai_signal_take(&contender_done, 50));
    xiaotai_signal_give(&release_init);
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    xiaotai_signal_deinit(&initializing);
    xiaotai_signal_deinit(&release_init);
    xiaotai_signal_deinit(&contender_done);
}

bool __real_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void)
{
    return atomic_load(&s_has_external_ram);
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
static atomic_uint notice_creates;

xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (cfg && cfg->name && strcmp(cfg->name, "live_notice") == 0) {
        assert(cfg->stack == XIAOTAI_MEM_BULK && cfg->stack_bytes >= (atomic_load(&s_has_external_ram) ? 16384U : 8192U));
        ++notice_creates;
        if (atomic_load(&s_fail_notice_create)) return XIAOTAI_ERR_NO_MEM;
    }
    if (cfg && cfg->name && strcmp(cfg->name, "live_ai_io") == 0) {
        assert(cfg->stack == XIAOTAI_MEM_BULK);
        if (atomic_exchange(&s_race_failed_create, false)) {
            /* A second producer arrives before the first learns there is no worker. */
            const live_ai_io_op_t other = {.kind = LIVE_AI_IO_NONE, .biz_gen = 42U};
            assert(live_sess_enqueue_ai_io(&other) == XIAOTAI_ERR_BUSY);
            return XIAOTAI_ERR_NO_MEM;
        }
        if (atomic_load(&s_fail_worker_create)) return XIAOTAI_ERR_NO_MEM;
        if (atomic_load(&s_has_external_ram)) {
            assert(cfg->stack_bytes >= 16384U);
            atomic_fetch_add(&s_live_ai_io_ext_creates, 1U);
        } else {
            assert(cfg->stack_bytes == 8192U);
            atomic_fetch_add(&s_live_ai_io_noext_creates, 1U);
        }
        atomic_fetch_add(&s_live_ai_io_task_creates, 1U);
    }
    return __real_xiaotai_task_create(cfg, task);
}

static atomic_uint s_delay_worker_run_ms;
static _Thread_local unsigned refuse_posts, post_attempts;
static atomic_bool block_info_post;
static xiaotai_signal_t info_posted;
static _Thread_local bool posting_info;

xiaotai_err_t __real_xiaotai_run(void (*fn)(void *), void *ctx);
xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    if (posting_info && atomic_load(&block_info_post)) {
        xiaotai_signal_give(&info_posted);
        return XIAOTAI_ERR_NO_MEM;
    }
    if (refuse_posts) {
        --refuse_posts;
        ++post_attempts;
        return XIAOTAI_ERR_NO_MEM;
    }
    if (atomic_load(&s_fail_worker_run) && !xiaotai_on_owner() &&
        !pthread_equal(pthread_self(), s_test_main_tid) && fn != on_settled) {
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_err_t err = __real_xiaotai_run(fn, ctx);
    const unsigned delay_ms = atomic_load(&s_delay_worker_run_ms);
    if (err == XIAOTAI_OK && delay_ms > 0U && !xiaotai_on_owner() &&
        !pthread_equal(pthread_self(), s_test_main_tid) && fn != on_settled) {
        xiaotai_delay_ms(delay_ms);
    }
    return err;
}

typedef enum {
    VT_NONE = 0,
    VT_SUB_14,
    VT_UNSUB_14,
    VT_PUMP_START,
    VT_PUMP_STOP,
    VT_MEDIA_STOP,
    VT_RTC_IDLE,
    VT_VIEW_ACTIVITY_END,
    VT_HIGH_ACTIVITY_BEGIN,
} view_trace_evt_t;

#define VT_CAP 64U
static atomic_uint s_vt_count;
static atomic_int s_vt_log[VT_CAP];
static atomic_ullong s_view_lease_id;
static atomic_ullong s_high_lease_id;

static void vt_reset(void)
{
    atomic_store(&s_vt_count, 0U);
    for (unsigned i = 0U; i < VT_CAP; ++i) atomic_store(&s_vt_log[i], (int)VT_NONE);
}

static void vt_push(view_trace_evt_t ev)
{
    const unsigned idx = atomic_fetch_add(&s_vt_count, 1U);
    if (idx < VT_CAP) atomic_store(&s_vt_log[idx], (int)ev);
}

static int vt_find_nth(view_trace_evt_t ev, unsigned nth)
{
    const unsigned n = atomic_load(&s_vt_count);
    const unsigned limit = n < VT_CAP ? n : VT_CAP;
    unsigned seen = 0U;
    for (unsigned i = 0U; i < limit; ++i) {
        if ((view_trace_evt_t)atomic_load(&s_vt_log[i]) == ev) {
            if (seen == nth) return (int)i;
            ++seen;
        }
    }
    return -1;
}

static int vt_first(view_trace_evt_t ev) { return vt_find_nth(ev, 0U); }

static void on_settled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_settled);
}

static void settle(void)
{
    for (unsigned round = 0U; round < 6U; ++round) {
        assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_settled, 2000U));
        assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    }
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 2000U));
}

typedef struct {
    xiaotai_err_t room_join_err;
    xiaotai_err_t room_assignment_err;
    xiaotai_err_t room_create_err;
    xiaotai_err_t call_info_err;
    xiaotai_err_t call_request_err;
    xiaotai_err_t ai_access_err;
    xiaotai_err_t rtc_start_err;
    _Atomic xiaotai_err_t rtc_idle_err;
    bool busy_once;
    xiaotai_err_t rtc_connect_err;
    xiaotai_err_t rtc_sub_audio_err;
    xiaotai_err_t rtc_sub_video_err;
    xiaotai_err_t rtc_cmd_err;
    char ai_role_id[65];
    unsigned rtc_sub_audio_calls;
    uint8_t last_sub_audio_stream;
    bool last_sub_audio_on;
    bool auto_ai_handshake;
    xiaotai_cloud_service_room assigned_room;
    unsigned room_assignment_calls;
    unsigned room_create_calls;
    unsigned room_join_calls;
    unsigned room_leave_calls, left_calls;
    bool renewing;
    atomic_uint call_reject_calls;
    atomic_uint call_hangup_calls;
    atomic_uint call_cancel_calls;
    atomic_uint call_info_calls;
    atomic_bool call_info_busy_once, info_inflight, hangup_waiting;
    atomic_uint hangup_busy;
    atomic_bool ending;      /* a cancel or a hangup is in the business slot */
    atomic_uint end_clashes; /* and something else asked for it */
    atomic_uint rtc_start_calls, rtc_start_busy;
    unsigned rtc_idle_calls;
    atomic_uint idle_seq;
    unsigned rtc_connect_calls;
    atomic_uint ai_access_calls;
    char last_join_code[16];
    char last_join_pass[16];
    char last_created_pass[16];
    char last_rejected_room[64];
    char last_hangup_room[64];
    char last_dial_peer[65];
    bool last_dial_video;
    bool auto_rtc_connect;
    bool defer_rtc_connect;
    bool enforce_monotonic_rtc_gen;
    uint64_t highest_rtc_gen;
    uint64_t last_rtc_gen;
    xiaotai_cloud_service_rtc_mode last_rtc_mode;
    atomic_uint rtc_cmd_calls;
    uint32_t last_cmd_word;
    size_t last_cmd_size;
    char last_cmd_payload[XIAOTAI_CLOUD_AI_REQUEST_MAX];
    unsigned cmd_history_count;
    uint32_t cmd_words[8];
    size_t cmd_sizes[8];
    char cmd_history[8][XIAOTAI_CLOUD_AI_REQUEST_MAX];
    bool block_ai_access;
    xiaotai_signal_t ai_access_entered;
    xiaotai_signal_t ai_access_release;
    bool ai_access_sigs_ready;
    uint32_t ai_access_block_max_ms;
    bool inject_oom_on_ai_access_fail;
    bool simulate_business_slot;
    atomic_bool business_held;
    atomic_bool slot_occupied;
    bool block_sub_audio;
    bool revoke_in_sub_audio;
    xiaotai_signal_t sub_audio_entered;
    xiaotai_signal_t sub_audio_release;
    bool sub_audio_sigs_ready;
    const char *pause_cmd_substr;
    xiaotai_signal_t cmd_entered;
    xiaotai_signal_t cmd_release;
    bool cmd_sigs_ready;
} fake_cloud_t;

static fake_cloud_t g_cloud;

/* The real session answers BUSY and drops the access token at the end of either. */
static bool fc_ending(void)
{
    if (!atomic_load(&g_cloud.ending)) return false;
    atomic_fetch_add(&g_cloud.end_clashes, 1U);
    return true;
}

static xiaotai_err_t fc_ai_access(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out)
{
    (void)s;
    if (fc_ending()) return XIAOTAI_ERR_BUSY;
    ++g_cloud.ai_access_calls;
    if (g_cloud.block_ai_access && g_cloud.ai_access_sigs_ready) {
        xiaotai_signal_give(&g_cloud.ai_access_entered);
        const uint32_t max_ms = g_cloud.ai_access_block_max_ms ? g_cloud.ai_access_block_max_ms : 3000U;
        (void)xiaotai_signal_take(&g_cloud.ai_access_release, max_ms);
    }
    if (g_cloud.ai_access_err != XIAOTAI_OK) {
        if (g_cloud.inject_oom_on_ai_access_fail) {
            g_cloud.inject_oom_on_ai_access_fail = false;
            xiaotai_mem_host_fail_nth(1U);
        }
        return g_cloud.ai_access_err;
    }
    if (out) *out = (xiaotai_cloud_service_access){.ref = {.opaque = {1U, g_cloud.ai_access_calls}}, .heartbeat_s = 0U};
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_ai_role_id(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access_ref ref,
                                   char *out_role_id, size_t cap)
{
    (void)s;
    (void)ref;
    if (!out_role_id || cap == 0U) return XIAOTAI_ERR_INVALID_ARG;
    snprintf(out_role_id, cap, "%s", g_cloud.ai_role_id[0] ? g_cloud.ai_role_id : "role-default");
    return XIAOTAI_OK;
}

static bool fc_is_n_digits(const char *s, size_t n)
{
    if (!s || strlen(s) != n) return false;
    for (size_t i = 0U; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static xiaotai_err_t fc_room_join(xiaotai_cloud_service_session *s, const char *code, const char *password)
{
    (void)s;
    if (fc_ending()) return XIAOTAI_ERR_BUSY;
    ++g_cloud.room_join_calls;
    /* Enforce real ④a cloud_requests.c:94-103 contract: 6-digit code + 4-digit password. */
    if (!fc_is_n_digits(code, 6U) || !fc_is_n_digits(password, 4U)) return XIAOTAI_ERR_INVALID_ARG;
    snprintf(g_cloud.last_join_code, sizeof g_cloud.last_join_code, "%s", code);
    snprintf(g_cloud.last_join_pass, sizeof g_cloud.last_join_pass, "%s", password);
    return g_cloud.room_join_err;
}

static xiaotai_err_t fc_room_assignment(xiaotai_cloud_service_session *s, xiaotai_cloud_service_room *out)
{
    (void)s;
    ++g_cloud.room_assignment_calls;
    if (g_cloud.room_assignment_err != XIAOTAI_OK) return g_cloud.room_assignment_err;
    if (out) *out = g_cloud.assigned_room;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_room_create(xiaotai_cloud_service_session *s, const char *password)
{
    (void)s;
    if (fc_ending()) return XIAOTAI_ERR_BUSY;
    ++g_cloud.room_create_calls;
    snprintf(g_cloud.last_created_pass, sizeof g_cloud.last_created_pass, "%s", password ? password : "");
    if (g_cloud.room_create_err != XIAOTAI_OK) return g_cloud.room_create_err;
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 1};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-local-1");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "654321");
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_room_connect(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                     xiaotai_cloud_service_access *out)
{
    (void)s;
    (void)link;
    if (out) *out = (xiaotai_cloud_service_access){.ref = {.opaque = {2U, 1U}}, .heartbeat_s = 30U};
    return XIAOTAI_OK;
}

enum view_pause { VIEW_NONE, VIEW_MEDIA, VIEW_PUMP, VIEW_ROLLBACK, VIEW_PREPARE, CALL_PREPARE, VIEW_REENTRANT, VIEW_DRAIN, ROOM_HANDSHAKE, CALL_INFO, CALL_REQUEST, CALL_CANCEL, CALL_REJECT, CALL_HANGUP, WX_DIAL, WX_CANCEL, WX_REJECT, ROOM_SYNC, ROOM_PTT, ROOM_LEAVE };
static _Atomic enum view_pause pause_at;
static xiaotai_signal_t view_entered, view_resume, reset_entered;

static void pause_view(enum view_pause point)
{
    if (pause_at != point) return;
    xiaotai_signal_give(&view_entered);
    assert(xiaotai_signal_take(&view_resume, 2000));
}

static xiaotai_err_t fc_room_presence(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                      xiaotai_cloud_service_state state)
{
    if (pause_at == ROOM_PTT || pause_at == ROOM_LEAVE) {
        const uint32_t *magic = (const uint32_t *)s;
        assert(magic != NULL && *magic == 0xC10D5E55U);
    }
    if (atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    g_cloud.renewing = state == XIAOTAI_CLOUD_SERVICE_JOINED;
    if (!g_cloud.renewing) {
        assert(link->room.id[0] && link->session_id[0]);
        if (g_cloud.assigned_room.id[0]) assert(!strcmp(link->room.id, g_cloud.assigned_room.id));
        ++g_cloud.left_calls;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_room_leave(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_room *room)
{
    if (pause_at == ROOM_PTT || pause_at == ROOM_LEAVE) {
        const uint32_t *magic = (const uint32_t *)s;
        assert(magic != NULL && *magic == 0xC10D5E55U);
    }
    if (atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    assert(room->id[0]);
    if (g_cloud.assigned_room.id[0]) assert(!strcmp(room->id, g_cloud.assigned_room.id));
    ++g_cloud.room_leave_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_call_info(xiaotai_cloud_service_session *s, const char *peer, const char *room,
                                  xiaotai_cloud_service_access *out)
{
    assert(!xiaotai_on_owner());
    g_cloud.info_inflight = true;
    pause_view(CALL_INFO);
    (void)s;
    (void)peer;
    (void)room;
    xiaotai_err_t err = g_cloud.call_info_err;
    if (fc_ending()) err = XIAOTAI_ERR_BUSY;
    else {
        ++g_cloud.call_info_calls;
        if (atomic_exchange(&g_cloud.call_info_busy_once, false)) err = XIAOTAI_ERR_BUSY;
        if (!err && out) *out = (xiaotai_cloud_service_access){.ref = {.opaque = {3U, 1U}}, .heartbeat_s = 0U};
    }
    g_cloud.info_inflight = false;
    return err;
}

static xiaotai_err_t fc_call_request(xiaotai_cloud_service_session *s, const char *peer, bool video,
                                     char *room, size_t cap)
{
    assert(!xiaotai_on_owner());
    pause_view(CALL_REQUEST);
    (void)s;
    if (fc_ending()) return XIAOTAI_ERR_BUSY;
    snprintf(g_cloud.last_dial_peer, sizeof g_cloud.last_dial_peer, "%s", peer ? peer : "");
    g_cloud.last_dial_video = video;
    if (g_cloud.call_request_err != XIAOTAI_OK) return g_cloud.call_request_err;
    snprintf(room, cap, "out-room-1");
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_call_reject(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    pause_view(CALL_REJECT);
    snprintf(g_cloud.last_rejected_room, sizeof g_cloud.last_rejected_room, "%s", room ? room : "");
    ++g_cloud.call_reject_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_call_cancel(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    (void)room;
    atomic_store(&g_cloud.ending, true);
    if (pause_at == CALL_CANCEL) {
        pause_view(CALL_CANCEL);
        assert(*(uint32_t *)s == 0xC10D5E55U);
    }
    atomic_store(&g_cloud.ending, false);
    ++g_cloud.call_cancel_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_call_hangup(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    assert(!xiaotai_on_owner());
    /* Only admission can fail while call_info holds BUSINESS. No hangup goes on the wire. */
    if (g_cloud.info_inflight) {
        g_cloud.hangup_waiting = true;
        return XIAOTAI_ERR_BUSY;
    }
    snprintf(g_cloud.last_hangup_room, sizeof g_cloud.last_hangup_room, "%s", room);
    if (g_cloud.hangup_busy) {
        --g_cloud.hangup_busy;
        return XIAOTAI_ERR_BUSY;
    }
    atomic_store(&g_cloud.ending, true);
    pause_view(CALL_HANGUP);
    atomic_store(&g_cloud.ending, false);
    ++g_cloud.call_hangup_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_rtc_start(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                                  uint64_t generation)
{
    g_cloud.last_rtc_mode = mode;
    g_cloud.last_rtc_gen = generation;
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) {
        vt_push(VT_RTC_IDLE);
        const unsigned n = atomic_fetch_add(&g_cloud.idle_seq, 1U) + 1U;
        g_cloud.rtc_idle_calls = n;
        if (g_cloud.busy_once && n == 1U) return XIAOTAI_ERR_BUSY;
        if (pause_at == VIEW_DRAIN) {
            const uint32_t *magic = (const uint32_t *)s;
            assert(magic != NULL && *magic == 0xC10D5E55U);
            if (n == 2U) pause_view(VIEW_DRAIN);
            assert(*magic == 0xC10D5E55U);
        }
        if (pause_at == ROOM_PTT || pause_at == ROOM_LEAVE) {
            const uint32_t *magic = (const uint32_t *)s;
            assert(magic != NULL && *magic == 0xC10D5E55U);
        }
        if (g_cloud.simulate_business_slot) {
            if (atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
            atomic_store(&g_cloud.slot_occupied, false);
            return XIAOTAI_OK;
        }
        return g_cloud.rtc_idle_err;
    }
    if (fc_ending()) return XIAOTAI_ERR_BUSY;
    if (g_cloud.rtc_start_busy) {
        --g_cloud.rtc_start_busy;
        return XIAOTAI_ERR_BUSY;
    }
    ++g_cloud.rtc_start_calls;
    if (g_cloud.simulate_business_slot) {
        if (atomic_load(&g_cloud.business_held) || atomic_load(&g_cloud.slot_occupied)) {
            return XIAOTAI_ERR_BUSY;
        }
        atomic_store(&g_cloud.slot_occupied, true);
    }
    if (g_cloud.enforce_monotonic_rtc_gen) {
        if (generation == 0U || generation <= g_cloud.highest_rtc_gen) {
            return XIAOTAI_ERR_INVALID_STATE;
        }
        g_cloud.highest_rtc_gen = generation;
    }
    if (g_cloud.rtc_start_err != XIAOTAI_OK) return g_cloud.rtc_start_err;
    if (g_cloud.auto_rtc_connect && !g_cloud.defer_rtc_connect) {
        xiaotai_cloud_service_rtc_event ev = {.generation = generation,
                                              .state = XIAOTAI_CLOUD_SERVICE_RTC_READY,
                                              .result = XIAOTAI_OK};
        (void)xiaotai_live_feed_rtc_event(&ev);
        ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
        (void)xiaotai_live_feed_rtc_event(&ev);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_rtc_connect(xiaotai_cloud_service_session *s, uint64_t generation,
                                    xiaotai_cloud_service_access_ref ref)
{
    (void)s;
    (void)generation;
    (void)ref;
    ++g_cloud.rtc_connect_calls;
    if (g_cloud.simulate_business_slot && atomic_load(&g_cloud.business_held)) {
        return XIAOTAI_ERR_BUSY;
    }
    return g_cloud.rtc_connect_err;
}

static void revoke_view_on_owner_job(void *ctx)
{
    xiaotai_signal_t *done = (xiaotai_signal_t *)ctx;
    const xiaotai_lease_request_t call = {
        .name = "call",
        .generation = 1U,
        .resources = XIAOTAI_RESOURCE_LINK,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + 3000000LL,
    };
    xiaotai_lease_key_t key = {0};
    assert(xiaotai_lease_request(&call, &key) == XIAOTAI_OK);
    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) == XIAOTAI_OK) {
        if (lsnap.pending != 0U) assert(xiaotai_lease_cancel(key) == XIAOTAI_OK);
        else if (lsnap.held != 0U) assert(xiaotai_lease_confirm_return(key, lsnap.held) == XIAOTAI_OK);
    }
    if (done) xiaotai_signal_give(done);
}

static xiaotai_err_t fc_rtc_subscribe_audio(xiaotai_cloud_service_session *s, uint64_t generation,
                                            uint8_t stream, bool on)
{
    (void)s;
    (void)generation;
    ++g_cloud.rtc_sub_audio_calls;
    g_cloud.last_sub_audio_stream = stream;
    g_cloud.last_sub_audio_on = on;
    if (stream == 14U) vt_push(on ? VT_SUB_14 : VT_UNSUB_14);
    if (g_cloud.simulate_business_slot) atomic_store(&g_cloud.business_held, true);
    if (g_cloud.revoke_in_sub_audio && on) {
        g_cloud.revoke_in_sub_audio = false;
        if (xiaotai_on_owner()) {
            revoke_view_on_owner_job(NULL);
        } else {
            xiaotai_signal_t done;
            assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
            assert(xiaotai_run(revoke_view_on_owner_job, &done) == XIAOTAI_OK);
            assert(xiaotai_signal_take(&done, 2000U));
            xiaotai_signal_deinit(&done);
        }
    }
    if (g_cloud.block_sub_audio && g_cloud.sub_audio_sigs_ready) {
        xiaotai_signal_give(&g_cloud.sub_audio_entered);
        (void)xiaotai_signal_take(&g_cloud.sub_audio_release, 3000U);
    }
    if (g_cloud.simulate_business_slot) atomic_store(&g_cloud.business_held, false);
    return g_cloud.rtc_sub_audio_err;
}

static bool extract_json_id(const char *json, char out[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX])
{
    const char *p = strstr(json, "\"id\":\"");
    if (!p) return false;
    p += 6;
    const char *end = strchr(p, '"');
    if (!end || (size_t)(end - p) >= XIAOTAI_CLOUD_AI_REQUEST_ID_MAX) return false;
    const size_t n = (size_t)(end - p);
    memcpy(out, p, n);
    out[n] = '\0';
    return n > 0U;
}

static xiaotai_err_t fc_rtc_send_command(xiaotai_cloud_service_session *s, uint64_t generation,
                                         uint32_t word, const uint8_t *data, size_t size)
{
    (void)s;
    ++g_cloud.rtc_cmd_calls;
    g_cloud.last_cmd_word = word;
    g_cloud.last_cmd_size = size;
    const size_t copy_n = size < sizeof(g_cloud.last_cmd_payload) - 1U ? size : sizeof(g_cloud.last_cmd_payload) - 1U;
    if (data && copy_n > 0U) memcpy(g_cloud.last_cmd_payload, data, copy_n);
    g_cloud.last_cmd_payload[copy_n] = '\0';
    if (g_cloud.cmd_history_count < 8U) {
        g_cloud.cmd_words[g_cloud.cmd_history_count] = word;
        g_cloud.cmd_sizes[g_cloud.cmd_history_count] = size;
        memcpy(g_cloud.cmd_history[g_cloud.cmd_history_count], g_cloud.last_cmd_payload, copy_n + 1U);
        ++g_cloud.cmd_history_count;
    }
    if ((pause_at == ROOM_PTT && strstr(g_cloud.last_cmd_payload, "set_mic_state")) ||
        (pause_at == ROOM_LEAVE && strstr(g_cloud.last_cmd_payload, "leave_room"))) {
        atomic_store(&g_cloud.business_held, true);
        pause_view(pause_at);
        atomic_store(&g_cloud.business_held, false);
    }
    if (g_cloud.pause_cmd_substr && g_cloud.cmd_sigs_ready &&
        strstr(g_cloud.last_cmd_payload, g_cloud.pause_cmd_substr) != NULL) {
        g_cloud.pause_cmd_substr = NULL;
        if (g_cloud.simulate_business_slot) atomic_store(&g_cloud.business_held, true);
        xiaotai_signal_give(&g_cloud.cmd_entered);
        (void)xiaotai_signal_take(&g_cloud.cmd_release, 3000U);
        if (g_cloud.simulate_business_slot) atomic_store(&g_cloud.business_held, false);
    }
    if (g_cloud.rtc_cmd_err != XIAOTAI_OK) return g_cloud.rtc_cmd_err;
    if (g_cloud.auto_ai_handshake && word == ai_submit.word &&
        strstr(g_cloud.last_cmd_payload, "\"start_session\"") != NULL) {
        char req_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX];
        if (extract_json_id(g_cloud.last_cmd_payload, req_id)) {
            xiaotai_cloud_service_rtc_command_event cev = {.generation = generation, .word = ai_submit.word};
            const int n = snprintf(
                (char *)cev.data, sizeof cev.data,
                "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s-auto\","
                "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
                "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}",
                req_id);
            if (n > 0) {
                cev.size = (uint16_t)n;
                (void)xiaotai_live_feed_rtc_command(&cev);
            }
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_rtc_send(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_rtc_request *q)
{
    assert(q->generation && q->generation == g_cloud.last_rtc_gen);
    const char *label = NULL;
    switch (q->action) {
    case XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL:
        assert(*q->room_id && !q->request_id);
        label = q->room_id;
        break;
    case XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO:
        assert(!*q->room_id && !q->request_id && !q->speaking);
        label = "pull_video";
        break;
    case XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM:
        assert(q->request_id == 1 && !q->speaking);
        pause_view(ROOM_HANDSHAKE);
        label = "join_room";
        break;
    case XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC:
        assert(q->request_id > 1);
        label = q->speaking ? "set_mic_state speaking" : "set_mic_state off";
        break;
    case XIAOTAI_CLOUD_SERVICE_RTC_LEAVE_ROOM:
        assert(!q->request_id);
        label = "leave_room";
        break;
    default:
        assert(false);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return fc_rtc_send_command(cs, q->generation, q->action, (const uint8_t *)label, strlen(label));
}

static xiaotai_err_t fc_online_gen(xiaotai_cloud_service_session *s, uint64_t *out_generation)
{
    (void)s;
    if (out_generation) *out_generation = 1U;
    return XIAOTAI_OK;
}

static const xiaotai_live_cloud_ops_t k_fake_cloud_ops = {
    .ai_access = fc_ai_access,
    .ai_role_id = fc_ai_role_id,
    .match_peer = xiaotai_cloud_service_match_peer,
    .rtc_send = fc_rtc_send,
    .room_join = fc_room_join,
    .room_assignment = fc_room_assignment,
    .room_create = fc_room_create,
    .room_connect = fc_room_connect,
    .room_presence = fc_room_presence,
    .room_leave = fc_room_leave,
    .call_info = fc_call_info,
    .call_request = fc_call_request,
    .call_reject = fc_call_reject,
    .call_cancel = fc_call_cancel,
    .call_hangup = fc_call_hangup,
    .rtc_start = fc_rtc_start,
    .rtc_connect = fc_rtc_connect,
    .rtc_subscribe_audio = fc_rtc_subscribe_audio,
    .rtc_send_command = fc_rtc_send_command,
    .online_generation = fc_online_gen,
};

typedef struct {
    xiaotai_media_status_t prepare_status;
    xiaotai_media_status_t start_status;
    xiaotai_media_status_t stop_status;
    unsigned prepare_calls;
    unsigned start_calls;
    unsigned stop_calls;
    unsigned capture_calls;
    bool last_transmit;
    unsigned volume;
    bool muted;
    uint8_t down;
    xiaotai_video_mode_t preferred, prepared;
    xiaotai_h264_profile_t last_profile;
    bool check_view;
    bool last_decode_audio;
    bool last_playback;
    bool end_in_pump;
    bool revoke_in_start;
    bool enforce_monotonic_media_gen;
    uint64_t highest_media_gen;
    uint32_t start_delay_ms;
    uint64_t last_gen;
} fake_media_t;

static void on_test_lease_changed(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size < sizeof(xiaotai_lease_event_t)) return;
    const xiaotai_lease_event_t *le = (const xiaotai_lease_event_t *)event->data;
    if (le->change == XIAOTAI_LEASE_GRANTED && le->key.id != 0U &&
        le->key.id == atomic_load(&s_high_lease_id)) {
        atomic_store(&s_high_lease_id, 0U);
        vt_push(VT_HIGH_ACTIVITY_BEGIN);
    }
}

static void on_test_lease_idle(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
}

static xiaotai_err_t attach_view(void)
{
    const xiaotai_err_t err = xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, on_test_lease_changed, NULL);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_IDLE, on_test_lease_idle, NULL);
}

static fake_media_t g_media;
static xiaotai_ui_snapshot_t snap_now(void);

#include "live_media_fixture.h"

typedef struct {
    xiaotai_live_net_snapshot_t net;
    xiaotai_err_t pump_start_err;
    xiaotai_err_t pump_stop_err;
    unsigned pump_starts;
    unsigned pump_stops;
    uint64_t last_pump_gen;
    bool last_pump_video;
} fake_assembly_t;

static fake_assembly_t g_asm;

static xiaotai_err_t fa_net_snapshot(xiaotai_live_net_snapshot_t *out, void *ctx)
{
    (void)ctx;
    *out = g_asm.net;
    return XIAOTAI_OK;
}

static xiaotai_err_t fa_pump_start(uint64_t generation, bool video, void *ctx)
{
    (void)ctx;
    if (g_media.check_view) {
        assert(video && generation == g_media.last_gen && g_media.start_calls == g_asm.pump_starts + 1);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (g_media.end_in_pump) {
            const xiaotai_cloud_service_rtc_event ev = {.generation = generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED};
            assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
        }
    }
    vt_push(VT_PUMP_START);
    ++g_asm.pump_starts;
    pause_view(VIEW_PUMP);
    if (pause_at == VIEW_REENTRANT) xiaotai_live_reset();
    g_asm.last_pump_gen = generation;
    g_asm.last_pump_video = video;
    return g_asm.pump_start_err;
}

static xiaotai_err_t fa_pump_stop(uint64_t generation, void *ctx)
{
    (void)ctx;
    vt_push(VT_PUMP_STOP);
    ++g_asm.pump_stops;
    g_asm.last_pump_gen = generation;
    return g_asm.pump_stop_err;
}

static xiaotai_ui_snapshot_t snap_now(void)
{
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    const int64_t deadline = xiaotai_time_us() + 200000LL;
    xiaotai_err_t err = xiaotai_ui_snapshot(&s);
    while (err == XIAOTAI_ERR_BUSY && xiaotai_time_us() < deadline) {
        xiaotai_delay_ms(1U);
        err = xiaotai_ui_snapshot(&s);
    }
    assert(err == XIAOTAI_OK);
    return s;
}

/* Deterministically wait for multi-hop owner transitions or timers without
 * fragile fixed sleeps, then settle() to establish full happens-before with
 * owner-updated test counters. */
static xiaotai_ui_snapshot_t wait_for_call_state(uint64_t gen, uint8_t want_state, uint32_t timeout_ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        settle();
        xiaotai_ui_snapshot_t s = snap_now();
        if (s.call.generation == gen && s.call.state == want_state) {
            /* Drain any in-flight owner handler that just published want_state
             * so all companion fields (e.g. media_ready, last_rtc_gen) are
             * fully committed before returning. */
            settle();
            return snap_now();
        }
        if (xiaotai_time_us() >= deadline) return s;
        xiaotai_delay_ms(5U);
    }
}

static xiaotai_ui_request_t make_req(uint8_t action, uint64_t gen)
{
    return (xiaotai_ui_request_t){
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(xiaotai_ui_request_t),
        .action = (uint8_t)action,
        .generation = gen,
    };
}

static xiaotai_err_t reg_module_init(void)
{
    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof cfg,
        .ring_timeout_ms = 120U,
        .answer_timeout_ms = 150U,
    };
    return xiaotai_live_register(&cfg);
}

static xiaotai_err_t asm_net_snapshot_cb(xiaotai_live_network_t *out);

static xiaotai_live_config_t s_boot_cfg;

static xiaotai_err_t boot_live_module_init(void)
{
    return xiaotai_live_register(&s_boot_cfg);
}

static void boot_with_pump(uint32_t ring_ms, uint32_t answer_ms, const xiaotai_live_pump_t *pump)
{
    s_boot_cfg = (xiaotai_live_config_t){
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof s_boot_cfg,
        .ring_timeout_ms = ring_ms,
        .answer_timeout_ms = answer_ms,
    };
    memset(&g_cloud, 0, sizeof g_cloud);
    g_cloud.auto_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;
    memset(&g_media, 0, sizeof g_media);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    g_media.volume = 60U;
    memset(&g_asm, 0, sizeof g_asm);
    g_asm.net.online = true;
    atomic_store(&s_view_lease_id, 0U);
    atomic_store(&s_high_lease_id, 0U);

    xiaotai_framework_reset();
    xiaotai_live_reset();

    if (pump) assert(!xiaotai_live_business_install(asm_net_snapshot_cb, pump));
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &k_fake_cloud_ops);
    xiaotai_live_set_media(&k_fake_media_ops);
    const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot,
        .pump_start = fa_pump_start,
        .pump_stop = fa_pump_stop,
    };
    xiaotai_live_set_assembly(&hooks);

    static const xiaotai_priority_t k_priorities[] = {
        {"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0},
    };
    static const xiaotai_module_t live_mod = {.name = "live_business", .init = boot_live_module_init};
    static const xiaotai_module_t observer = {.name = "lease_observer", .init = attach_view};
    static const xiaotai_module_t *const modules[] = {&live_mod, &observer};
    const xiaotai_framework_config_t fw = {
        .priorities = k_priorities, .modules = modules, .module_count = 2U,
    };
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);

    assert(xiaotai_live_set_device_id("test-dev-01") == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    settle();
}

static void boot_env(uint32_t ring_ms, uint32_t answer_ms)
{
    boot_with_pump(ring_ms, answer_ms, NULL);
}

static void test_config_and_validation(void)
{
    xiaotai_framework_reset();
    xiaotai_live_reset();
    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);

    assert(xiaotai_live_register(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_live_config_t bad = {.version = 99U, .size = sizeof bad, .ring_timeout_ms = 100, .answer_timeout_ms = 100};
    assert(xiaotai_live_register(&bad) == XIAOTAI_ERR_NOT_SUPPORTED);
    bad.version = XIAOTAI_LIVE_CONFIG_VERSION;
    bad.size = sizeof bad - 1U;
    assert(xiaotai_live_register(&bad) == XIAOTAI_ERR_INVALID_SIZE);
    bad.size = sizeof bad;
    bad.ring_timeout_ms = 0U;
    assert(xiaotai_live_register(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad.ring_timeout_ms = 100U;
    bad.answer_timeout_ms = 0U;
    assert(xiaotai_live_register(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad.answer_timeout_ms = 100U;
    assert(xiaotai_live_register(&bad) == XIAOTAI_OK);
    assert(xiaotai_live_register(&bad) == XIAOTAI_ERR_INVALID_STATE);

    /* Snapshot prefix checks leave output untouched. */
    xiaotai_ui_snapshot_t s = {.version = 99U, .size = sizeof s, .revision = 777U};
    assert(xiaotai_ui_snapshot(&s) == XIAOTAI_ERR_NOT_SUPPORTED && s.revision == 777U);
    s.version = XIAOTAI_UI_CONTRACT_VERSION;
    s.size = sizeof s - 4U;
    assert(xiaotai_ui_snapshot(&s) == XIAOTAI_ERR_INVALID_SIZE && s.revision == 777U);
    assert(xiaotai_ui_snapshot(NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Request prefix & reserved checks. */
    xiaotai_ui_request_t profile = make_req(XIAOTAI_UI_WIFI_PROFILE, 7);
    profile.value = XIAOTAI_UI_WIFI_JOIN;
    assert(xiaotai_ui_post(&profile) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_post_external(&profile) == XIAOTAI_ERR_INVALID_ARG);
    assert(!strcmp(live_preference_key(XIAOTAI_UI_SETTING_VOLUME), "volume"));
    live_lock_acquire();
    assert(!live_watch_owned_locked());
    assert(!live_watch_defer_locked(7, true));
    assert(!live_has_waiting_call_locked(7));
    live_sess_voip_rejection_t expired = {.reason = 99};
    assert(!live_call_expire_waiting_locked(7, &expired));
    assert(expired.reason == 99);
    live_lock_release();
    assert(live_local_sound_idle());

    assert(xiaotai_ui_post(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ui_request_t r = make_req(XIAOTAI_UI_AI_START, 0);
    r.version = 1U;
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_NOT_SUPPORTED);
    r.version = XIAOTAI_UI_CONTRACT_VERSION;
    r.size = 16U;
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_SIZE);
    r.size = sizeof r;
    r.reserved[0] = 1U;
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_ARG);
    r.reserved[0] = 0U;
    r.generation = 5U; /* AI_START requires generation 0 */
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_ARG);

    /* Verify init-module registration helper compiles and works. */
    (void)reg_module_init;
    puts("  [pass] config_and_validation");
}

static void test_ai_answer_three_conditions_and_second_busy(void)
{
    boot_env(300U, 400U);
    xiaotai_live_set_handover_defer(true);
    g_cloud.defer_rtc_connect = true;

    /* Start AI conversation. */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_CONNECTING && s.ai.generation > 0U);
    /* Complete AI cloud RTC connection. */
    xiaotai_cloud_service_rtc_event ai_ev = {.generation = g_cloud.last_rtc_gen,
                                             .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                             .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ai_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Incoming call while AI runs -> RINGING only notifies, AI stays active. */
    const xiaotai_cloud_service_call_signal sig1 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "call-room-1",
        .caller_id = "dev-peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&sig1) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING && s.call.ringing == 1 && s.call.incoming == 1);
    const uint64_t call_gen = s.call.generation;
    assert(call_gen > s.ai.generation);

    /* Repeated identical notice is deduplicated. */
    assert(xiaotai_live_feed_call_signal(&sig1) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.generation == call_gen && s.call.busy_rejects == 0 && g_cloud.call_reject_calls == 0);

    /* Second distinct incoming call during RINGING -> auto BUSY_REJECT, primary untouched. */
    const xiaotai_cloud_service_call_signal sig2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "call-room-2",
        .caller_id = "dev-peer-2",
    };
    assert(xiaotai_live_feed_call_signal(&sig2) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.generation == call_gen && s.call.state == XIAOTAI_UI_CALL_RINGING);
    assert(s.call.busy_rejects == 1 && s.call.second_reason == XIAOTAI_UI_BUSY_REJECT);
    assert(s.call.end_reason == XIAOTAI_UI_REASON_NONE);
    assert(g_cloud.call_reject_calls == 1 && !strcmp(g_cloud.last_rejected_room, "call-room-2"));

    /* ANSWER enters ANSWERING (ringing stays set, duplicate ANSWER disabled). */
    req = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING && s.call.ringing == 1);
    assert(s.call.previous_released == 0 && s.call.cloud_connected == 0 && s.call.media_ready == 0);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ANSWER)) == 0U);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);

    /* Stale handover completion is discarded. */
    assert(xiaotai_live_complete_handover(call_gen - 1U, XIAOTAI_OK) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING && s.call.previous_released == 0);

    /* Complete handover for call_gen -> enters CONNECTING (previous_released=1, media_ready=0, waiting cloud). */
    assert(xiaotai_live_complete_handover(call_gen, XIAOTAI_OK) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING && s.call.ringing == 1);
    assert(s.call.previous_released == 1 && s.call.media_ready == 0 && s.call.cloud_connected == 0);

    /* Stale cloud CONNECTED is ignored. */
    const xiaotai_cloud_service_rtc_event stale_ev = {.generation = call_gen - 1U,
                                                      .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                      .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&stale_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING && s.call.cloud_connected == 0);

    /* Same-generation cloud CONNECTED satisfies all 3 conditions -> atomic TALKING + ringing cleared + pump started! */
    const xiaotai_cloud_service_rtc_event ok_ev = {.generation = g_cloud.last_rtc_gen,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ok_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.ringing == 0);
    assert(s.call.previous_released == 1 && s.call.cloud_connected == 1 && s.call.media_ready == 1);
    assert(g_asm.pump_starts >= 1 && g_asm.last_pump_gen == ok_ev.generation);

    /* Second incoming call while TALKING -> auto BUSY_REJECT, primary TALKING unchanged. */
    const xiaotai_cloud_service_call_signal sig3 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "call-room-3",
        .caller_id = "dev-peer-3",
    };
    assert(xiaotai_live_feed_call_signal(&sig3) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.generation == call_gen);
    assert(s.call.busy_rejects == 2 && s.call.second_reason == XIAOTAI_UI_BUSY_REJECT);

    /* Hangup ends cleanly. */
    req = make_req(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(s.call.generation == call_gen);
    puts("  [pass] ai_answer_three_conditions_and_second_busy");
}

static void test_dual_timeouts_and_stale_rejection(void)
{
    boot_env(60U, 80U);

    /* Start AI, receive incoming call, let ring_timeout_ms expire -> AI untouched! */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-timeout-room",
        .caller_id = "peer-ring",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING && s.call.ringing == 1);
    const uint64_t ring_gen = s.call.generation;
    assert(tone && mixed_into == g_cloud.last_rtc_gen);

    s = wait_for_call_state(ring_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.ringing == 0);
    assert(s.call.end_reason == XIAOTAI_UI_RING_TIMEOUT && s.call.generation == ring_gen);
    assert(!tone && !g_media.stop_calls);
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Stale ANSWER for expired ring_gen is rejected. */
    req = make_req(XIAOTAI_UI_ANSWER, ring_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);

    /* Second test: answer_timeout_ms expires while stuck in ANSWERING. */
    xiaotai_live_set_handover_defer(true);
    const xiaotai_cloud_service_call_signal sig2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "answer-timeout-room",
        .caller_id = "peer-ans",
    };
    assert(xiaotai_live_feed_call_signal(&sig2) == XIAOTAI_OK);
    settle();
    s = snap_now();
    const uint64_t ans_gen = s.call.generation;
    req = make_req(XIAOTAI_UI_ANSWER, ans_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    s = wait_for_call_state(ans_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.ringing == 0);
    assert(s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT && s.call.generation == ans_gen);

    /* Late handover completion for timed-out ans_gen must be discarded! */
    assert(xiaotai_live_complete_handover(ans_gen, XIAOTAI_OK) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);

    /* Stale online_generation signal is ignored. */
    const xiaotai_cloud_service_call_signal stale_sig = {
        .online_generation = 999U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "stale-online",
        .caller_id = "ghost",
    };
    assert(xiaotai_live_feed_call_signal(&stale_sig) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] dual_timeouts_and_stale_rejection");
}

static void test_issue_144_media_failure_rollback_and_cleanup_errors(void)
{
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = true;
    /* Simulate #144: playback/PA enable fails in media_start, AND cleanup
     * (media_stop and rtc_start IDLE) ALSO returns errors! */
    g_media.start_status = XIAOTAI_MEDIA_IO;
    g_media.stop_status = XIAOTAI_MEDIA_TIMEOUT;
    g_cloud.rtc_idle_err = XIAOTAI_FAIL;

    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-144",
        .caller_id = "peer-144",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    const uint64_t gen = snap_now().call.generation;

    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_ANSWER, gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    /* ANSWER posts an async handover_complete_job onto the owner queue (2-hop
     * owner transition: ANSWERING -> CONNECTING -> #144 rollback to IDLE).
     * Wait deterministically until rollback converges instead of a single settle. */
    xiaotai_ui_snapshot_t s = wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    /* MUST NEVER commit TALKING; rolls back to IDLE with MEDIA_FAILED. */
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(s.call.ringing == 0);
    assert(s.call.media_ready == 0);
    assert(s.call.end_reason == XIAOTAI_UI_MEDIA_FAILED);
    assert(s.call.generation == gen);
    assert(g_asm.pump_starts == 0);
    assert(g_media.stop_calls >= 1);
    assert(g_cloud.rtc_idle_calls >= 1);

    /* Cleanup/shutdown errors are recorded independently without masking original failure! */
    xiaotai_live_diagnostics_t diag;
    xiaotai_live_get_diagnostics(&diag);
    assert(diag.last_media_failed_generation == gen);
    assert(diag.original_media_status == XIAOTAI_MEDIA_IO);
    assert(diag.cleanup_media_status == XIAOTAI_MEDIA_TIMEOUT);
    assert(diag.cleanup_cloud_err == XIAOTAI_FAIL);
    assert(diag.media_failures == 1U);
    assert(diag.cleanup_errors >= 1U);
    puts("  [pass] issue_144_media_failure_rollback_and_cleanup_errors");
}

static void feed_signal(uint64_t rtc, xiaotai_cloud_service_rtc_signal_kind kind, uint32_t id,
                        xiaotai_err_t result, const char *room)
{
    xiaotai_cloud_service_rtc_signal e = {.generation = rtc, .kind = kind, .request_id = id, .result = result};
    if (room) snprintf(e.room_id, sizeof e.room_id, "%s", room);
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &e, sizeof e));
    settle();
}

static void join_ack(void)
{
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(strstr(g_cloud.last_cmd_payload, "join_room"));
    feed_signal(g_cloud.last_rtc_gen + 1, XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, 1, XIAOTAI_OK, NULL);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, 2, XIAOTAI_OK, NULL);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, 1, XIAOTAI_OK, NULL);
}

static void test_room_invite_and_local_password_projection(void)
{
    boot_env(300U, 300U);

    /* 1. Malformed 6+4 invite rejected BEFORE enqueueing. */
    xiaotai_ui_request_t inv = make_req(XIAOTAI_UI_ROOM_JOIN_INVITE, 0);
    memcpy(inv.invite.code, "01234", 6); /* only 5 digits */
    memcpy(inv.invite.password, "0001", 5);
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_ERR_INVALID_ARG);

    memcpy(inv.invite.code, "01234a", 7); /* non-digit */
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_ERR_INVALID_ARG);

    /* 2. Valid 6+4 invite with leading zeros whose cloud join fails -> NEVER falls back to room_create! */
    memcpy(inv.invite.code, "007123", 7);
    memcpy(inv.invite.password, "0042", 5);
    g_cloud.room_join_err = XIAOTAI_ERR_NOT_FOUND;
    g_cloud.assigned_room.assigned = false;
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_join_calls == 1);
    assert(!strcmp(g_cloud.last_join_code, "007123") && !strcmp(g_cloud.last_join_pass, "0042"));
    assert(g_cloud.room_create_calls == 0); /* NEVER falls back to creation! */
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* 3. Join succeeds, but assignment returns mismatched code -> NEVER falls back to room_create! */
    g_cloud.room_join_err = XIAOTAI_OK;
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .id = "r-wrong", .code = "999999"};
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_create_calls == 0);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* 4. Join succeeds AND assignment matches "007123" -> room ACTIVE, but room_password_local returns NOT_FOUND
     *    (invite password is NEVER returned by room_password_local!) and wipes output. */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .id = "r-inv", .code = "007123"};
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_OK);
    settle();
    join_ack();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_ACTIVE && !strcmp(s.room_code, "007123"));
    xiaotai_ui_room_password_t pw = {.digits = "9999"};
    assert(xiaotai_ui_room_password_local(s.room.generation, &pw) == XIAOTAI_ERR_NOT_FOUND);
    assert(pw.digits[0] == '\0' && pw.digits[1] == '\0' && pw.digits[2] == '\0' && pw.digits[3] == '\0');

    xiaotai_ui_request_t mic = make_req(XIAOTAI_UI_ROOM_TALK, s.room.generation);
    assert(!xiaotai_ui_post(&mic));
    settle();
    assert(snap_now().ptt && strstr(g_cloud.last_cmd_payload, "speaking"));
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2, XIAOTAI_OK, NULL);
    assert(snap_now().ptt);
    mic.action = XIAOTAI_UI_ROOM_LISTEN;
    assert(!xiaotai_ui_post(&mic));
    settle();
    assert(!snap_now().ptt && strstr(g_cloud.last_cmd_payload, "off"));
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && !snap_now().ptt);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 3, XIAOTAI_OK, NULL);
    /* Leave invite room. */
    xiaotai_ui_request_t leave = make_req(XIAOTAI_UI_ROOM_LEAVE, s.room.generation);
    assert(xiaotai_ui_post(&leave) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    assert(strstr(g_cloud.last_cmd_payload, "leave_room"));

    /* 5. Local ROOM_JOIN when !assigned -> creates room with 4-digit local password,
     *    readable ONLY via xiaotai_ui_room_password_local(room.generation, &pw). */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){0};
    xiaotai_ui_request_t join = make_req(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_ui_post(&join) == XIAOTAI_OK);
    settle();
    join_ack();
    s = snap_now();
    assert(g_cloud.room_create_calls == 1);
    assert(s.room.state == XIAOTAI_UI_SESSION_ACTIVE && !strcmp(s.room_code, "654321"));
    assert(xiaotai_ui_room_password_local(s.room.generation, &pw) == XIAOTAI_OK);
    assert(strlen(pw.digits) == 4U && !strcmp(pw.digits, g_cloud.last_created_pass));

    /* Stale generation clears output and fails. */
    assert(xiaotai_ui_room_password_local(s.room.generation + 1U, &pw) == XIAOTAI_ERR_INVALID_STATE);
    assert(pw.digits[0] == '\0');
    assert(xiaotai_ui_room_password_local(0U, &pw) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_room_password_local(s.room.generation, NULL) == XIAOTAI_ERR_INVALID_ARG);
    puts("  [pass] room_invite_and_local_password_projection");
}

static void test_device_lookup_external_gate_and_setup_states(void)
{
    boot_env(300U, 300U);

    /* 64-byte exact device ID + WeChat contact. */
    const char dev64[] = "dev_0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab";
    assert(strlen(dev64) == 64U);
    xiaotai_cloud_service_contact book[3] = {0};
    book[0].source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
    snprintf(book[0].id, sizeof book[0].id, "wx-alice");
    snprintf(book[0].name, sizeof book[0].name, "Alice");
    book[1].source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
    memcpy(book[1].id, dev64, 65U);
    snprintf(book[1].name, sizeof book[1].name, "Kitchen");
    book[1].online_known = true;
    book[1].online = true;
    book[2].source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
    snprintf(book[2].id, sizeof book[2].id, "Dev-Study");
    snprintf(book[2].name, sizeof book[2].name, "Study");

    assert(xiaotai_live_set_contacts(book, 3U) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.contacts_generation != 0U && s.device_count == 2U && s.wechat_count == 1U);
    assert(s.actions & (UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL));
    assert(s.actions & (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV));
    const uint64_t gen1 = s.contacts_generation;

    /* Exact 64B case-sensitive lookup in device list only. */
    xiaotai_ui_device_id_t q = {0};
    memcpy(q.text, dev64, 65U);
    uint16_t idx = 999U;
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_OK && idx == 0U);

    /* Case mismatch not found, index untouched. */
    idx = 777U;
    snprintf(q.text, sizeof q.text, "dev-study");
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_ERR_NOT_FOUND && idx == 777U);
    snprintf(q.text, sizeof q.text, "Dev-Study");
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_OK && idx == 1U);

    /* WeChat contact is NOT in device list. */
    idx = 555U;
    snprintf(q.text, sizeof q.text, "wx-alice");
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_ERR_NOT_FOUND && idx == 555U);

    /* Unterminated / empty / zero generation -> INVALID_ARG, index untouched. */
    memset(q.text, 'A', sizeof q.text);
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_ERR_INVALID_ARG && idx == 555U);
    q.text[0] = '\0';
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_ERR_INVALID_ARG && idx == 555U);
    snprintf(q.text, sizeof q.text, "Dev-Study");
    assert(xiaotai_ui_find_device(0U, &q, &idx) == XIAOTAI_ERR_INVALID_ARG && idx == 555U);

    /* Replace contacts book -> old generation rejected with INVALID_STATE! */
    assert(xiaotai_live_set_contacts(book, 3U) == XIAOTAI_OK);
    settle();
    const uint64_t gen2 = snap_now().contacts_generation;
    assert(gen2 != gen1);
    idx = 333U;
    assert(xiaotai_ui_find_device(gen1, &q, &idx) == XIAOTAI_ERR_INVALID_STATE && idx == 333U);
    assert(xiaotai_ui_find_device(gen2, &q, &idx) == XIAOTAI_OK && idx == 1U);

    /* Stale book generation rejected on DIAL, fresh generation succeeds. */
    xiaotai_ui_request_t dial = make_req(XIAOTAI_UI_VIDEO_DIAL, gen1);
    dial.value = 1U;
    assert(xiaotai_ui_post(&dial) == XIAOTAI_ERR_INVALID_STATE);
    dial.generation = gen2;
    assert(xiaotai_ui_post(&dial) == XIAOTAI_ERR_NOT_SUPPORTED);
    dial.action = XIAOTAI_UI_DIAL;
    assert(xiaotai_ui_post(&dial) == XIAOTAI_OK);
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "Dev-Study") && !g_cloud.last_dial_video);

    /* External origin gate: post_external MUST reject all BIND_* actions with NOT_ALLOWED! */
    xiaotai_ui_binding_t b = {.generation = 42U, .state = XIAOTAI_UI_BIND_PENDING_CONFIRM};
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
    settle();
    xiaotai_ui_request_t bc = make_req(XIAOTAI_UI_BIND_CONFIRM, 42U);
    assert(xiaotai_ui_post_external(&bc) == XIAOTAI_ERR_NOT_ALLOWED);
    bc = make_req(XIAOTAI_UI_BIND_CANCEL, 42U);
    assert(xiaotai_ui_post_external(&bc) == XIAOTAI_ERR_NOT_ALLOWED);
    b.state = XIAOTAI_UI_BIND_SAVE_FAILED;
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
    settle();
    bc = make_req(XIAOTAI_UI_BIND_RETRY, 42U);
    assert(xiaotai_ui_post_external(&bc) == XIAOTAI_ERR_NOT_ALLOWED);

    /* Retry is there after a cancelled binding, not before the first one. */
    b.state = XIAOTAI_UI_UNBOUND;
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
    settle();
    assert(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY));
    assert(xiaotai_ui_post_external(&bc) == XIAOTAI_ERR_NOT_ALLOWED);
    --bc.generation;
    assert(xiaotai_ui_post(&bc) == XIAOTAI_ERR_INVALID_STATE);
    ++bc.generation;
    b.generation = 0U;
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
    settle();
    assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)));

    /* Provisioning 48B setup_address + SAVING / SAVE_FAILED / DONE + A0 net_snapshot refresh. */
    const char addr47[] = "http://192.168.4.1/setup-portal-0123456789abcde";
    assert(strlen(addr47) == 47U);
    g_asm.net = (xiaotai_live_net_snapshot_t){.online = false, .setup_state = XIAOTAI_UI_SETUP_SAVING};
    snprintf(g_asm.net.setup_name, sizeof g_asm.net.setup_name, "XiaoTai-1234");
    memcpy(g_asm.net.setup_address, addr47, 48U);
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.provisioning == XIAOTAI_UI_SETUP_SAVING && !strcmp(s.setup_address, addr47));
    b.generation = bc.generation;
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
    settle();
    assert(xiaotai_ui_post(&bc) == XIAOTAI_ERR_INVALID_STATE);

    assert(xiaotai_live_set_setup(XIAOTAI_UI_SETUP_SAVE_FAILED, "XiaoTai-1234", addr47) == XIAOTAI_OK);
    settle();
    assert(snap_now().provisioning == XIAOTAI_UI_SETUP_SAVE_FAILED);

    assert(xiaotai_live_set_setup(XIAOTAI_UI_SETUP_DONE, "XiaoTai-1234", addr47) == XIAOTAI_OK);
    settle();
    assert(snap_now().provisioning == XIAOTAI_UI_SETUP_DONE);

    assert(xiaotai_live_set_setup(XIAOTAI_UI_SETUP_OFF, "XiaoTai-1234", addr47) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.provisioning == XIAOTAI_UI_SETUP_OFF && s.setup_address[0] == '\0' && s.setup_name[0] == '\0');
    puts("  [pass] device_lookup_external_gate_and_setup_states");
}

static void test_p0_1_old_rtc_drain_busy_waits_for_closed(void)
{
    boot_env(300U, 500U);
    g_cloud.defer_rtc_connect = true;

    /* Start AI and mark it active. */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t ai_rtc_gen = g_cloud.last_rtc_gen;
    assert(ai_rtc_gen > 0U);
    xiaotai_cloud_service_rtc_event ev = {.generation = ai_rtc_gen,
                                          .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                          .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Incoming call rings while AI runs. */
    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-1-room",
        .caller_id = "p0-1-peer",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    const uint64_t call_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    /* Old RTC drain returns BUSY: handover MUST NOT self-report complete! */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    const unsigned rtc_starts_before = g_cloud.rtc_start_calls;
    req = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    xiaotai_delay_ms(20U);
    settle();

    xiaotai_ui_snapshot_t s = snap_now();
    assert(g_cloud.rtc_idle_calls >= 1U);
    assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(s.call.previous_released == 0U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before);

    /* Unrelated CLOSED event must NOT complete handover. */
    ev = (xiaotai_cloud_service_rtc_event){.generation = ai_rtc_gen + 77U,
                                           .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                           .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING && s.call.previous_released == 0U);

    /* Real CLOSED for draining AI RTC generation completes handover -> CONNECTING. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    ev = (xiaotai_cloud_service_rtc_event){.generation = ai_rtc_gen,
                                           .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                           .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    s = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_CONNECTING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(s.call.previous_released == 1U && s.call.media_ready == 0U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before + 1U);

    /* Cloud CONNECTED for call RTC generation commits TALKING. */
    ev = (xiaotai_cloud_service_rtc_event){.generation = g_cloud.last_rtc_gen,
                                           .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                           .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    s = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.ringing == 0U);
    puts("  [pass] p0_1_old_rtc_drain_busy_waits_for_closed");
}

static void test_p0_1_lost_rtc_closed_recheck_and_recovery(void)
{
    boot_env(300U, 60U);
    g_cloud.auto_rtc_connect = true;
    g_cloud.defer_rtc_connect = false;

    /* Start AI and mark it active. */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t ai_rtc_gen = g_cloud.last_rtc_gen;
    assert(ai_rtc_gen > 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Incoming call #1 rings while AI runs; old RTC drain returns BUSY and
     * its RTC_CLOSED event is lost -> call #1 times out in ANSWERING. */
    const xiaotai_cloud_service_call_signal sig1 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-1b-room-1",
        .caller_id = "p0-1b-peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&sig1) == XIAOTAI_OK);
    settle();
    const uint64_t call1_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    req = make_req(XIAOTAI_UI_ANSWER, call1_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t s = wait_for_call_state(call1_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    assert(g_asm.pump_starts <= 1U); /* only AI pump, never call #1 */

    /* Step 1: Next incoming call #2 while idle, old RTC recheck STILL returns
     * BUSY -> MUST remain blocked (never let call #2 connect or commit TALKING). */
    const xiaotai_cloud_service_call_signal sig2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-1b-room-2",
        .caller_id = "p0-1b-peer-2",
    };
    assert(xiaotai_live_feed_call_signal(&sig2) == XIAOTAI_OK);
    settle();
    const uint64_t call2_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    const unsigned idle_before_2 = g_cloud.rtc_idle_calls;
    const unsigned start_before_2 = g_cloud.rtc_start_calls;
    req = make_req(XIAOTAI_UI_ANSWER, call2_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_idle_calls > idle_before_2);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE);
    assert(g_cloud.last_rtc_gen == ai_rtc_gen);
    assert(g_cloud.rtc_start_calls == start_before_2);

    s = wait_for_call_state(call2_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    assert(g_cloud.rtc_start_calls == start_before_2);

    /* Step 2: Old RTC has now truly drained (IDLE recheck returns OK despite
     * earlier lost RTC_CLOSED) -> call #3 MUST clear draining_rtc_gen, advance
     * handover, and commit TALKING! */
    const unsigned idle_before_3 = g_cloud.rtc_idle_calls;
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_call_signal sig3 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-1b-room-3",
        .caller_id = "p0-1b-peer-3",
    };
    assert(xiaotai_live_feed_call_signal(&sig3) == XIAOTAI_OK);
    settle();
    const uint64_t call3_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    req = make_req(XIAOTAI_UI_ANSWER, call3_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call3_gen, XIAOTAI_UI_CALL_TALKING, 2000U);
    assert(g_cloud.rtc_idle_calls > idle_before_3);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.ringing == 0U);
    assert(s.call.previous_released == 1U && s.call.cloud_connected == 1U && s.call.media_ready == 1U);
    puts("  [pass] p0_1_lost_rtc_closed_recheck_and_recovery");
}

static void test_p0_2_ai_during_ringing_monotonic_rtc_generation(void)
{
    boot_env(400U, 500U);
    g_cloud.defer_rtc_connect = true;
    g_cloud.enforce_monotonic_rtc_gen = true;
    g_media.enforce_monotonic_media_gen = true;

    /* 1. Incoming call arrives FIRST -> allocates lower business call_gen. */
    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-2-room",
        .caller_id = "p0-2-peer",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = s.call.generation;
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE && xiaotai_lease_idle());

    /* 2. While call is ringing, AI starts and consumes a HIGHER RTC generation. */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_CONNECTING && s.ai.generation > call_gen);
    const uint64_t ai_rtc_gen = g_cloud.last_rtc_gen;
    assert(ai_rtc_gen > call_gen);
    xiaotai_cloud_service_rtc_event ev = {.generation = ai_rtc_gen,
                                          .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                          .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(mixed_into == ai_rtc_gen && tone && !tone_asset);

    /* 3. Answering the ringing call MUST allocate a strictly higher RTC gen
     *    than ai_rtc_gen while preserving business call_gen in UI snapshot. */
    req = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_CONNECTING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(s.call.generation == call_gen);
    assert(s.call.previous_released == 1U && s.call.media_ready == 0U);
    const uint64_t call_rtc_gen = g_cloud.last_rtc_gen;
    assert(call_rtc_gen > ai_rtc_gen);
    assert(g_media.last_gen != call_rtc_gen);

    /* 4. Stale RTC events carrying business call_gen or ai_rtc_gen are ignored. */
    ev = (xiaotai_cloud_service_rtc_event){.generation = call_gen,
                                           .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                           .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    ev.generation = ai_rtc_gen;
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING && s.call.cloud_connected == 0U);

    /* 5. Real RTC_CONNECTED for call_rtc_gen commits TALKING cleanly. */
    ev = (xiaotai_cloud_service_rtc_event){.generation = call_rtc_gen,
                                           .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                           .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    s = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.generation == call_gen);
    assert(g_media.last_gen == call_rtc_gen);
    assert(g_asm.last_pump_gen == call_rtc_gen);

    /* 6. Local hangup echoes business call_gen and stops call_rtc_gen. */
    req = make_req(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_IDLE, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE && g_cloud.last_rtc_gen == call_rtc_gen);
    puts("  [pass] p0_2_ai_during_ringing_monotonic_rtc_generation");
}

typedef struct {
    uint32_t ids[XIAOTAI_FRAMEWORK_MAX_TIMERS + 4U];
    size_t count;
    size_t leave_free;
} timer_fill_t;

static void dummy_timer_cb(void *ctx) { (void)ctx; }

static void fill_timers_owner(void *ctx)
{
    timer_fill_t *f = (timer_fill_t *)ctx;
    f->count = 0U;
    while (f->count < XIAOTAI_FRAMEWORK_MAX_TIMERS + 4U) {
        uint32_t id = 0U;
        if (xiaotai_timer_start(60000U, dummy_timer_cb, NULL, &id) != XIAOTAI_OK) break;
        f->ids[f->count++] = id;
    }
    while (f->leave_free > 0U && f->count > 0U) {
        xiaotai_timer_cancel(f->ids[--f->count]);
        --f->leave_free;
    }
}

static void free_timers_owner(void *ctx)
{
    timer_fill_t *f = (timer_fill_t *)ctx;
    for (size_t i = 0U; i < f->count; ++i) {
        xiaotai_timer_cancel(f->ids[i]);
    }
    f->count = 0U;
}

static void test_p0_3_deadline_enforcement_and_timer_start_failure(void)
{
    /* Part A: Slow media_start pushes monotonic time past answer_timeout_ms
     * while still inside the owner handler (before on_answer_timeout can run).
     * Monotonic deadline check MUST reject TALKING with ANSWER_TIMEOUT! */
    boot_env(300U, 50U);
    g_cloud.auto_rtc_connect = true;
    g_media.start_delay_ms = 90U;

    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "p0-3-deadline",
        .caller_id = "p0-3-peer",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    const uint64_t g1 = snap_now().call.generation;
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_ANSWER, g1);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);

    xiaotai_ui_snapshot_t s = wait_for_call_state(g1, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    assert(g_asm.pump_starts == 0U);

    /* Part B1: Exhaust ALL framework timer slots -> CALL_INCOMING must NOT
     * enter RINGING without an active ring timer. */
    boot_env(300U, 300U);
    timer_fill_t fill = {.leave_free = 0U};
    assert(xiaotai_run(fill_timers_owner, &fill) == XIAOTAI_OK);
    settle();
    assert(fill.count > 0U);

    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);

    assert(xiaotai_run(free_timers_owner, &fill) == XIAOTAI_OK);
    settle();

    /* Part B2: Allow 1 slot for RINGING, then exhaust remaining slots so
     * answer timer start fails -> ANSWER MUST abort and NEVER commit TALKING! */
    fill = (timer_fill_t){.leave_free = 1U};
    assert(xiaotai_run(fill_timers_owner, &fill) == XIAOTAI_OK);
    settle();

    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t g2 = s.call.generation;

    /* Answer timer must fail to start while all remaining slots are occupied. */
    req = make_req(XIAOTAI_UI_ANSWER, g2);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(g2, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(s.call.end_reason == XIAOTAI_UI_HANDOVER_FAILED || s.call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    assert(g_asm.pump_starts == 0U);

    assert(xiaotai_run(free_timers_owner, &fill) == XIAOTAI_OK);
    settle();
    puts("  [pass] p0_3_deadline_enforcement_and_timer_start_failure");
}

static void test_p0_4_room_requires_cloud_and_real_assignment(void)
{
    boot_env(300U, 300U);

    /* 1. Detach cloud session completely -> ROOM_JOIN and ROOM_JOIN_INVITE
     *    MUST be rejected and NEVER fabricate an assignment or enter ACTIVE! */
    xiaotai_live_set_cloud(NULL, NULL);
    settle();

    xiaotai_ui_request_t join = make_req(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_ui_post(&join) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room_code[0] == '\0');

    xiaotai_ui_request_t inv = make_req(XIAOTAI_UI_ROOM_JOIN_INVITE, 0);
    memcpy(inv.invite.code, "007123", 7);
    memcpy(inv.invite.password, "0042", 5);
    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room_code[0] == '\0');

    /* 2. Cloud session present but missing room_assignment/room_create ops ->
     *    MUST reject and stay IDLE, never fabricating room-local/100001! */
    xiaotai_live_cloud_ops_t partial = k_fake_cloud_ops;
    partial.room_create = NULL;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &partial);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){0};
    settle();

    assert(xiaotai_ui_post(&join) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room_code[0] == '\0');

    partial = k_fake_cloud_ops;
    partial.room_assignment = NULL;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &partial);
    settle();

    assert(xiaotai_ui_post_external(&inv) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room_code[0] == '\0');
    puts("  [pass] p0_4_room_requires_cloud_and_real_assignment");
}

typedef struct {
    xiaotai_live_network_t net;
    xiaotai_err_t net_err;
    xiaotai_err_t pump_start_err;
    xiaotai_err_t pump_stop_err;
    unsigned net_calls;
    unsigned pump_starts;
    unsigned pump_stops;
    uint64_t last_start_gen;
    uint64_t last_stop_gen;
    uint8_t last_audio_stream;
    uint8_t last_video_stream;
} live_asm_stub_t;

static live_asm_stub_t g_live_asm;

static xiaotai_err_t asm_net_snapshot_cb(xiaotai_live_network_t *out)
{
    ++g_live_asm.net_calls;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_live_asm.net_err != XIAOTAI_OK) return g_live_asm.net_err;
    *out = g_live_asm.net;
    return XIAOTAI_OK;
}

static xiaotai_err_t asm_pump_start_cb(uint64_t g, uint8_t audio_stream, uint8_t video_stream)
{
    ++g_live_asm.pump_starts;
    g_live_asm.last_start_gen = g;
    g_live_asm.last_audio_stream = audio_stream;
    g_live_asm.last_video_stream = video_stream;
    return g_live_asm.pump_start_err;
}

static xiaotai_err_t asm_pump_stop_cb(uint64_t g)
{
    ++g_live_asm.pump_stops;
    g_live_asm.last_stop_gen = g;
    return g_live_asm.pump_stop_err;
}

static void test_live_assembly_install_and_wiring(void)
{
    memset(&g_live_asm, 0, sizeof g_live_asm);
    memset(&g_cloud, 0, sizeof g_cloud);
    g_cloud.auto_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;
    memset(&g_media, 0, sizeof g_media);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    g_media.volume = 60U;

    xiaotai_framework_reset();
    xiaotai_live_reset();

    /* 1. Argument validation before framework startup (invalid args do NOT consume install). */
    xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const xiaotai_live_pump_t no_start = {.start = NULL, .stop = asm_pump_stop_cb};
    const xiaotai_live_pump_t no_stop = {.start = asm_pump_start_cb, .stop = NULL};
    assert(xiaotai_live_business_install(NULL, &pump) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &no_start) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &no_stop) == XIAOTAI_ERR_INVALID_ARG);

    /* 2. Single-shot install before framework startup copies by value; repeat install rejected. */
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump) == XIAOTAI_OK);
    memset(&pump, 0, sizeof pump); /* caller struct wiped; installed copy must survive */
    const xiaotai_live_pump_t pump2 = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump2) == XIAOTAI_ERR_INVALID_STATE);

    /* Start framework and verify post-startup install is rejected even on a fresh reset. */
    static const xiaotai_priority_t k_priorities[] = {
        {"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0},
    };
    const xiaotai_framework_config_t fw = {.priorities = k_priorities};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump2) == XIAOTAI_ERR_INVALID_STATE);

    /* Wire cloud + media + register live business (without calling legacy set_assembly!). */
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &k_fake_cloud_ops);
    xiaotai_live_set_media(&k_fake_media_ops);
    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof cfg,
        .ring_timeout_ms = 300U,
        .answer_timeout_ms = 400U,
    };
    assert(xiaotai_live_register(&cfg) == XIAOTAI_OK);
    assert(xiaotai_live_set_device_id("wire-dev-01") == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    settle();

    /* 3. Network snapshot projection via installed xiaotai_live_snapshot_fn. */
    const char addr47[] = "http://192.168.4.1/wire-setup-0123456789abcdef0";
    assert(strlen(addr47) == 47U);
    g_live_asm.net = (xiaotai_live_network_t){
        .generation = 4U,
        .up = true,
        .ipv4 = true,
        .provisioning = XIAOTAI_UI_SETUP_SAVING,
    };
    snprintf(g_live_asm.net.setup_name, sizeof g_live_asm.net.setup_name, "XiaoTai-WIRE");
    memcpy(g_live_asm.net.setup_address, addr47, 48U);
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(g_live_asm.net_calls == 1U);
    assert(s.online == 1U && s.provisioning == XIAOTAI_UI_SETUP_SAVING);
    assert(!strcmp(s.setup_name, "XiaoTai-WIRE") && !strcmp(s.setup_address, addr47));

    /* Contention (BUSY) leaves previous snapshot untouched. */
    g_live_asm.net_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_ERR_BUSY);
    s = snap_now();
    assert(s.online == 1U && s.provisioning == XIAOTAI_UI_SETUP_SAVING);
    g_live_asm.net_err = XIAOTAI_OK;

    /* Transition to offline + SETUP_OFF clears setup strings. */
    g_live_asm.net = (xiaotai_live_network_t){.generation = 5U, .up = false, .ipv4 = false, .provisioning = XIAOTAI_UI_SETUP_OFF};
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    s = snap_now();
    assert(s.online == 0U && s.provisioning == XIAOTAI_UI_SETUP_OFF);
    assert(s.setup_name[0] == '\0' && s.setup_address[0] == '\0');
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);

    /* 4. Generation-scoped pump start/stop across AI and Call lifecycles. */
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_rtc_gen = g_cloud.last_rtc_gen;
    assert(g_live_asm.pump_starts == 1U && g_live_asm.last_start_gen == ai_rtc_gen);
    assert(g_live_asm.last_audio_stream == 1U && g_live_asm.last_video_stream == 0U);

    req = make_req(XIAOTAI_UI_AI_STOP, s.ai.generation);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_live_asm.pump_stops == 1U && g_live_asm.last_stop_gen == ai_rtc_gen);

    /* Incoming call -> TALKING calls pump.start(call_rtc_gen, 10, 0); hangup calls pump.stop. */
    const xiaotai_cloud_service_call_signal sig1 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "wire-call-1",
        .caller_id = "wire-peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&sig1) == XIAOTAI_OK);
    settle();
    const uint64_t call1_gen = snap_now().call.generation;
    req = make_req(XIAOTAI_UI_ANSWER, call1_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call1_gen, XIAOTAI_UI_CALL_TALKING, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);
    const uint64_t call1_rtc_gen = g_cloud.last_rtc_gen;
    assert(g_live_asm.pump_starts == 2U && g_live_asm.last_start_gen == call1_rtc_gen);
    assert(g_live_asm.last_audio_stream == 10U && g_live_asm.last_video_stream == 0U);

    req = make_req(XIAOTAI_UI_HANGUP, call1_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call1_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_live_asm.pump_stops == 2U && g_live_asm.last_stop_gen == call1_rtc_gen);

    /* 5. Pump start failure strictly rolls back call (MEDIA_FAILED) and AI (IDLE),
     *    recording diagnostics and never committing TALKING/ACTIVE. */
    g_live_asm.pump_start_err = XIAOTAI_FAIL;
    const xiaotai_cloud_service_call_signal sig2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "wire-call-2",
        .caller_id = "wire-peer-2",
    };
    assert(xiaotai_live_feed_call_signal(&sig2) == XIAOTAI_OK);
    settle();
    const uint64_t call2_gen = snap_now().call.generation;
    req = make_req(XIAOTAI_UI_ANSWER, call2_gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    s = wait_for_call_state(call2_gen, XIAOTAI_UI_CALL_IDLE, 2000U);
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_MEDIA_FAILED);
    xiaotai_live_diagnostics_t diag;
    xiaotai_live_get_diagnostics(&diag);
    assert(diag.last_media_failed_generation == call2_gen && diag.cleanup_pump_err == XIAOTAI_FAIL);

    /* AI pump start failure also rolls back cleanly to IDLE (never stuck in CONNECTING). */
    req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);

    /* 6. Post-framework-start install must be refused even when not yet installed. */
    xiaotai_live_reset();
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump2) == XIAOTAI_ERR_INVALID_STATE);
    puts("  [pass] live_assembly_install_and_wiring");
}

static void feed_ai_cmd(uint64_t rtc_gen, uint32_t word, const char *json)
{
    xiaotai_cloud_service_rtc_command_event cev = {.generation = rtc_gen, .word = word};
    const size_t n = strlen(json);
    assert(n < sizeof cev.data);
    memcpy(cev.data, json, n);
    cev.size = (uint16_t)n;
    assert(xiaotai_live_feed_rtc_command(&cev) == XIAOTAI_OK);
}

static void feed_ai(uint64_t rtc, const char *json)
{
    feed_ai_cmd(rtc, ai_submit.word, json);
}

static void caption_piece(uint64_t rtc, const char *text, const char *emotion, bool final)
{
    char data[320];
    snprintf(data, sizeof data,
             "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"mode\":1,"
             "\"text\":\"%s\",\"emotion\":\"%s\",\"is_final\":%s}}", text, emotion, final ? "true" : "false");
    feed_ai(rtc, data);
    settle();
}

static void check_caption_speakers(uint64_t rtc)
{
    const uint32_t seq = snap_now().ai_caption_seq;
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"mode\":1,"
                "\"text\":\"今天\",\"emotion\":\"happy\"}}");
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"mode\":1,\"text\":\"几度\"}}");
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(!strcmp(s.ai_text, "今天几度") && s.ai_speaker == XIAOTAI_UI_SPEAKER_USER);
    assert(s.ai_caption_seq > seq && !s.ai_emotion[0] && s.ai_phase == XIAOTAI_UI_AI_LISTENING);

    /* An empty final from the other speaker must not close or relabel this segment. */
    caption_piece(rtc, "", "", true);
    assert(snap_now().ai_speaker == XIAOTAI_UI_SPEAKER_USER);
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"mode\":1,\"text\":\"？\"}}");
    settle();
    assert(!strcmp(snap_now().ai_text, "今天几度？"));

    /* Switch in both directions without waiting for a final fragment. */
    assert(xiaotai_live_set_ai_state(s.ai_phase, s.ai_speaker, 0, 1234, false) == XIAOTAI_OK);
    assert(snap_now().ai_caption_duration_ms == 1234);
    caption_piece(rtc, "25℃", "happy", false);
    s = snap_now();
    assert(s.ai_caption_duration_ms == 0);
    assert(!strcmp(s.ai_text, "25℃") && s.ai_speaker == XIAOTAI_UI_SPEAKER_ASSISTANT);
    assert(s.ai_phase == XIAOTAI_UI_AI_SPEAKING && !strcmp(s.ai_emotion, "happy"));
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"mode\":1,\"text\":\"明天\"}}");
    settle();
    s = snap_now();
    assert(!strcmp(s.ai_text, "明天") && s.ai_speaker == XIAOTAI_UI_SPEAKER_USER && !s.ai_emotion[0]);
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"明天呢？\",\"is_final\":true}}");
    feed_ai(rtc, "{\"method\":\"round_end\"}");
    settle();
    s = snap_now();
    assert(!strcmp(s.ai_text, "明天呢？") && s.ai_speaker == XIAOTAI_UI_SPEAKER_USER);
    assert(s.ai_phase == XIAOTAI_UI_AI_LISTENING);
}

static void check_active_interrupt(uint64_t rtc)
{
    caption_piece(rtc, "speaking", "happy", false);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai_phase == XIAOTAI_UI_AI_SPEAKING);
    const unsigned before = flush_calls;
    xiaotai_ui_request_t cut = make_req(XIAOTAI_UI_AI_INTERRUPT, s.ai.generation);
    assert(s.actions & (UINT64_C(1) << cut.action));
    ++cut.generation;
    assert(xiaotai_ui_post_external(&cut) == XIAOTAI_ERR_INVALID_STATE);
    --cut.generation;
    assert(xiaotai_ui_post(&cut) == XIAOTAI_OK);
    settle();
    assert(g_cloud.last_cmd_word == ai_submit.word);
    assert(strstr(g_cloud.last_cmd_payload, "\"method\":\"interrupt\""));
    assert(strstr(g_cloud.last_cmd_payload, "\"session_id\":\"s-ok\""));
    assert(flush_calls == before + 1 && flushed_gen == rtc);
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE && s.ai_phase == XIAOTAI_UI_AI_LISTENING);
    assert(!s.ai_text[0] && !s.ai_emotion[0] && s.ai_speaker == XIAOTAI_UI_SPEAKER_NONE);
    assert(g_live.ai.phase == AI_CUT && xiaotai_ui_post(&cut) == XIAOTAI_ERR_INVALID_STATE);

    feed_ai(rtc, "{\"method\":\"round_end\"}");
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"next question\"}}");
    caption_piece(rtc, "tail", "happy", true);
    s = snap_now();
    assert(!strcmp(s.ai_text, "next question") && s.ai_speaker == XIAOTAI_UI_SPEAKER_USER);
    assert(g_live.ai.phase == AI_CUT && s.ai_phase == XIAOTAI_UI_AI_LISTENING);
    feed_ai(rtc, "{\"method\":\"round_start\"}");
    settle();
    assert(g_live.ai.phase == AI_LISTENING && (snap_now().actions & (UINT64_C(1) << cut.action)));
}

static void check_caption_boundaries(uint64_t rtc)
{
    char prefix[95];
    memset(prefix, 'a', sizeof prefix - 1U);
    prefix[sizeof prefix - 1U] = 0;
    caption_piece(rtc, prefix, "开心", false);
    caption_piece(rtc, "不", "", false);
    caption_piece(rtc, "", "", false);
    caption_piece(rtc, "!", "", false);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(!strcmp(s.ai_text, prefix));
    assert(!strcmp(s.ai_emotion, "happy"));
    caption_piece(rtc, "", "", true);
    caption_piece(rtc, "", "", false);
    caption_piece(rtc, "next", "unknown", true);
    s = snap_now();
    assert(!strcmp(s.ai_text, "next") && !s.ai_emotion[0]);
    caption_piece(rtc, "A", "embarrassed", true);
    s = snap_now();
    assert(!strcmp(s.ai_emotion, "embarrassed"));
    const uint32_t seq = s.ai_caption_seq;
    caption_piece(rtc, "", "unknown", false);
    caption_piece(rtc, "", "", false);
    s = snap_now();
    assert(!strcmp(s.ai_text, "A") && !strcmp(s.ai_emotion, "embarrassed") && s.ai_caption_seq == seq);
    caption_piece(rtc, "B", "", true);
    s = snap_now();
    assert(!strcmp(s.ai_text, "B") && !s.ai_emotion[0] && s.ai_caption_seq > seq);

    /* Replacement captions can omit the emotion on the final update. */
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"mode\":0,"
                "\"text\":\"part\",\"emotion\":\"happy\",\"is_final\":false}}");
    feed_ai(rtc,
                "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"mode\":0,"
                "\"text\":\"whole\",\"is_final\":true}}");
    settle();
    s = snap_now();
    assert(!strcmp(s.ai_text, "whole") && !strcmp(s.ai_emotion, "happy"));
    caption_piece(rtc, "ok", "安慰", true);
    feed_ai(rtc, "{\"method\":\"round_end\"}");
    settle();
    s = snap_now();
    assert(s.ai_speaker == XIAOTAI_UI_SPEAKER_ASSISTANT);
    assert(!strcmp(s.ai_text, "ok") && !strcmp(s.ai_emotion, "loving"));
    feed_ai(rtc, "{\"method\":\"interrupt\"}");
    settle();
    s = snap_now();
    assert(!s.ai_text[0] && !s.ai_emotion[0]);
    assert(s.ai_speaker == XIAOTAI_UI_SPEAKER_NONE);
    feed_ai(rtc, "{\"method\":\"round_start\"}");
    caption_piece(rtc, "last", "confident", true);
    assert(!strcmp(snap_now().ai_emotion, "confident"));
}

static void test_reg_ai_connect_reject_ended_fail_and_0x2100(void)
{
    boot_env(300U, 400U);
    g_cloud.defer_rtc_connect = true;
    g_cloud.auto_ai_handshake = false;
    snprintf(g_cloud.ai_role_id, sizeof g_cloud.ai_role_id, "role-mentor");

    /* 1. rtc_connect rejection on RTC_READY MUST roll back AI to IDLE and increment last_failures. */
    g_cloud.rtc_connect_err = XIAOTAI_FAIL;
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    const uint64_t rtc_gen1 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event ready_ev = {.generation = rtc_gen1,
                                                      .state = XIAOTAI_CLOUD_SERVICE_RTC_READY,
                                                      .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&ready_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.last_failures == 1U);

    /* 2. RTC_ENDED(FAIL) MUST increment last_failures instead of silently returning to IDLE. */
    g_cloud.rtc_connect_err = XIAOTAI_OK;
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen2 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event ended_ev = {.generation = rtc_gen2,
                                                      .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
                                                      .result = XIAOTAI_FAIL};
    assert(xiaotai_live_feed_rtc_event(&ended_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.last_failures == 2U);

    /* 2b. ai_access failure increments last_failures cleanly. */
    g_cloud.ai_access_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 3U);
    g_cloud.ai_access_err = XIAOTAI_OK;

    /* 3. RTC_CONNECTED subscribes remote audio (stream 1), sends 0x2100 start_session,
     *    stays CONNECTING until ACCEPTED, then handles SUBMIT, CAPTION, ROUND_START, STOP! */
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen3 = g_cloud.last_rtc_gen;
    g_cloud.rtc_cmd_calls = 0U;
    g_cloud.rtc_sub_audio_calls = 0U;
    const xiaotai_cloud_service_rtc_event conn_ev = {.generation = rtc_gen3,
                                                     .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                     .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == LIVE_AUDIO_STREAM_AI &&
           g_cloud.last_sub_audio_on);
    assert(g_cloud.rtc_cmd_calls == 1U);
    assert(g_cloud.last_cmd_word == ai_submit.word);
    assert(strstr(g_cloud.last_cmd_payload, "\"method\":\"start_session\"") != NULL);
    assert(strstr(g_cloud.last_cmd_payload, "\"device_id\":\"test-dev-01\"") != NULL);
    assert(strstr(g_cloud.last_cmd_payload, "\"role_id\":\"role-mentor\"") != NULL);
    assert(strstr(g_cloud.last_cmd_payload, "\"codec\":\"g711a\"") != NULL);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);

    /* Ignore interruption before the platform accepts this session. */
    const char *interrupt = "{\"method\":\"interrupt\"}";
    const unsigned before = flush_calls;
    feed_ai(rtc_gen3, interrupt);
    settle();
    assert(flush_calls == before);
    /* Extract request id and deliver ACCEPTED reply -> transitions to ACTIVE and starts pump! */
    char req_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX];
    assert(extract_json_id(g_cloud.last_cmd_payload, req_id));
    char accept_json[512];
    snprintf(accept_json, sizeof accept_json,
             "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s-ok\","
             "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"alaw\",\"sample_rate\":8000,\"channels\":1}}}",
             req_id);
    feed_ai_cmd(rtc_gen3, ai_submit.word | 1U, accept_json);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE && s.rounds == 1U);
    assert(g_asm.pump_starts >= 1U && g_asm.last_pump_gen == rtc_gen3);

    check_caption_speakers(rtc_gen3);

    /* AI_SUBMIT sends 0x2100 {"jsonrpc":"2.0","method":"submit_speech"}. */
    xiaotai_ui_request_t sub = make_req(XIAOTAI_UI_AI_SUBMIT, s.ai.generation);
    assert(xiaotai_ui_post(&sub) == XIAOTAI_OK);
    settle();
    assert(g_cloud.last_cmd_word == ai_submit.word);
    assert(strcmp(g_cloud.last_cmd_payload, (const char *)ai_submit.payload) == 0);

    /* CAPTION (piecewise append + emotion) updates snapshot cleanly. */
    feed_ai(rtc_gen3,
                "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{\"caption_type\":1,"
                "\"text\":\"你好，\",\"is_final\":false,\"mode\":1,\"emotion\":\"happy\"}}");
    feed_ai(rtc_gen3,
                "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{\"caption_type\":1,"
                "\"text\":\"小钛！\",\"is_final\":true,\"mode\":1}}");
    settle();
    s = snap_now();
    assert(strcmp(s.ai_text, "你好，小钛！") == 0);
    assert(strcmp(s.ai_emotion, "happy") == 0);

    /* Normal completion keeps the tail, a late interrupt cannot flush a newer session. */
    feed_ai(rtc_gen3, "{\"method\":\"round_end\"}");
    feed_ai(rtc_gen3 - 1U, interrupt);
    settle();
    assert(flush_calls == before);
    feed_ai(rtc_gen3, interrupt);
    settle();
    assert(flush_calls == before + 1U && flushed_gen == rtc_gen3);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    feed_ai(rtc_gen3, "{\"method\":\"round_start\"}");
    check_caption_boundaries(rtc_gen3);
    check_active_interrupt(rtc_gen3);

    /* AI_STOP ends the session without incrementing last_failures. */
    xiaotai_ui_request_t stop = make_req(XIAOTAI_UI_AI_STOP, s.ai.generation);
    assert(xiaotai_ui_post(&stop) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 3U);
    assert(!s.ai_text[0] && !s.ai_emotion[0]);
    assert(g_cloud.last_cmd_word == ai_submit.word);
    assert(strcmp(g_cloud.last_cmd_payload, (const char *)ai_end.payload) == 0);

    /* 4. start_session REFUSED reply rolls back to IDLE and increments last_failures. */
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen4 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn4 = {.generation = rtc_gen4,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn4) == XIAOTAI_OK);
    settle();
    assert(extract_json_id(g_cloud.last_cmd_payload, req_id));
    char refuse_json[128];
    snprintf(refuse_json, sizeof refuse_json, "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"error\":{\"code\":-1}}", req_id);
    feed_ai(rtc_gen4, refuse_json);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 4U);

    /* 5. start_session handshake timeout rolls back to IDLE and increments last_failures. */
    xiaotai_live_set_ai_handshake_timeout_ms(60U);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen5 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn5 = {.generation = rtc_gen5,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn5) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while (xiaotai_time_us() < dl && snap_now().ai.state != XIAOTAI_UI_SESSION_IDLE) {
        xiaotai_delay_ms(10U);
    }
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 5U);
    xiaotai_live_set_ai_handshake_timeout_ms(0U);

    /* 6. UNSUPPORTED audio reply rolls back to IDLE and increments last_failures. */
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen6 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn6 = {.generation = rtc_gen6,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn6) == XIAOTAI_OK);
    settle();
    assert(extract_json_id(g_cloud.last_cmd_payload, req_id));
    char unsup_json[256];
    snprintf(unsup_json, sizeof unsup_json,
             "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s-bad\","
             "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}",
             req_id);
    feed_ai(rtc_gen6, unsup_json);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 6U);

    /* 7. rtc_subscribe_audio failure rolls back to IDLE and increments last_failures. */
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen7 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn7 = {.generation = rtc_gen7,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn7) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 7U);
    g_cloud.rtc_sub_audio_err = XIAOTAI_OK;

    /* 8. Remote end_session closes ACTIVE cleanly without incrementing last_failures,
     *    and stale RTC_COMMAND from old generation is discarded. */
    g_cloud.auto_ai_handshake = true;
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    const uint64_t rtc_gen8 = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn8 = {.generation = rtc_gen8,
                                                   .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
                                                   .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&conn8) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    /* Stale end_session for rtc_gen7 MUST be ignored! */
    caption_piece(rtc_gen8, "still speaking", "happy", false);
    feed_ai(rtc_gen7, (const char *)ai_end.payload);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    /* Matching remote end_session for rtc_gen8 ends cleanly with last_failures unchanged. */
    assert(!strcmp(snap_now().ai_text, "still speaking"));
    feed_ai(rtc_gen8, (const char *)ai_end.payload);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.last_failures == 7U);
    assert(!s.ai_text[0] && !s.ai_emotion[0]);

    puts("  [pass] reg_ai_connect_reject_ended_fail_and_0x2100");
}

static void test_reg_ai_start_nonblocking_owner(void)
{
    boot_env(300U, 400U);
    assert(xiaotai_signal_init(&g_cloud.ai_access_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.ai_access_release) == XIAOTAI_OK);
    g_cloud.ai_access_sigs_ready = true;
    g_cloud.block_ai_access = true;

    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    /* Owner MUST NOT block in ai_access: an owner ping must complete promptly
     * while ai_access is held, and UI snapshot must already show CONNECTING. */
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 300U));
    assert(xiaotai_signal_take(&g_cloud.ai_access_entered, 1000U));
    const xiaotai_ui_snapshot_t conn_snap = snap_now();
    assert(conn_snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING);

    /* User cancels (AI_STOP) while ai_access is still blocked -> returns IDLE immediately
     * without calling rtc_start or leaking a bogus draining_rtc_gen! */
    const unsigned rtc_starts_before = g_cloud.rtc_start_calls;
    const xiaotai_ui_request_t stop = make_req(XIAOTAI_UI_AI_STOP, conn_snap.ai.generation);
    assert(xiaotai_ui_post(&stop) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 300U));
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);

    g_cloud.block_ai_access = false;
    xiaotai_signal_give(&g_cloud.ai_access_release);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    xiaotai_signal_deinit(&g_cloud.ai_access_entered);
    xiaotai_signal_deinit(&g_cloud.ai_access_release);
    g_cloud.ai_access_sigs_ready = false;
    puts("  [pass] reg_ai_start_nonblocking_owner");
}

static void test_reg_wifi_ip_does_not_forge_cloud_online(void)
{
    memset(&g_live_asm, 0, sizeof g_live_asm);
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump) == XIAOTAI_OK);
    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof cfg,
        .ring_timeout_ms = 300U,
        .answer_timeout_ms = 400U,
    };
    assert(xiaotai_live_register(&cfg) == XIAOTAI_OK);

    /* Wi-Fi up + IPv4 ready WITHOUT cloud MQTT online MUST keep snap.online == 0. */
    g_live_asm.net = (xiaotai_live_network_t){.generation = 1U, .up = true, .ipv4 = true, .provisioning = XIAOTAI_UI_SETUP_OFF};
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(xiaotai_live_net_connected());
    assert(!xiaotai_live_cloud_online());
    assert(snap_now().online == 0U);

    /* Cloud MQTT online -> snap.online becomes 1. */
    assert(xiaotai_live_set_online(true, 10U) == XIAOTAI_OK);
    assert(xiaotai_live_cloud_online());
    assert(snap_now().online == 1U);

    /* Cloud MQTT offline + Wi-Fi still up -> refresh_net_snapshot MUST NOT flip online back to 1. */
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(xiaotai_live_net_connected());
    assert(!xiaotai_live_cloud_online());
    assert(snap_now().online == 0U);

    puts("  [pass] reg_wifi_ip_does_not_forge_cloud_online");
}

/* Losing Wi-Fi takes away what losing the platform takes away: the contacts, the
 * assigned room code and the dial keys. Both network snapshot hooks are covered. */
static void test_wifi_loss_drops_contacts(void)
{
    const uint64_t dial = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .first_wechat.name = "First"};
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const xiaotai_ui_request_t sync = make_req(XIAOTAI_UI_ROOM_SYNC, 0);
    for (unsigned installed = 0U; installed < 2U; ++installed) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        g_live_asm.net = (xiaotai_live_network_t){.generation = 1U, .up = true, .ipv4 = true};
        boot_with_pump(300U, 300U, installed ? &pump : NULL);
        g_cloud.assigned_room = (xiaotai_cloud_service_room){
            .assigned = true, .version = 3, .id = "room-1", .code = "123456"};
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        assert(xiaotai_live_set_book(&peer, 1U, &stats) == XIAOTAI_OK);
        assert(xiaotai_ui_post(&sync) == XIAOTAI_OK);
        settle();
        /* A refresh with the link still up, such as a provisioning change, keeps them. */
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        xiaotai_ui_snapshot_t s = snap_now();
        assert(s.online && s.device_count == 1U && s.wechat_count == 1U && !strcmp(s.room_code, "123456"));
        assert((s.actions & dial) == dial);
        const uint64_t book = s.contacts_generation;
        live_lock_acquire(); /* one past call that can be dialled back */
        live_view_record_locked(&(xiaotai_ui_recent_call_t){.contact_index_valid = 1U});
        live_lock_release();

        g_asm.net.online = g_live_asm.net.up = false;
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK); /* the platform's own notice comes later */
        s = snap_now();
        assert(!s.online && !s.contacts_generation && !s.device_count && !s.wechat_count && !s.room_code[0]);
        xiaotai_ui_recent_call_t recent;
        assert(xiaotai_ui_recent_call(s.recent_calls_revision, 0U, &recent) == XIAOTAI_OK);
        assert(s.wechat_contacts_revision == 0U && recent.contact_index_valid == 0U);
        assert(!(s.actions & dial));
        const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_DIAL, book);
        assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);

        g_asm.net.online = g_live_asm.net.up = true;
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        assert(!snap_now().contacts_generation);
        assert(xiaotai_live_set_book(&peer, 1U, &stats) == XIAOTAI_OK);
        s = snap_now();
        assert(s.contacts_generation != book && (s.actions & dial) == dial);
    }
    puts("  [pass] wifi_loss_drops_contacts");
}

/* While the listener drains, a brief incoming ring preserves the dial and Wi-Fi loss cancels it. */
static void test_waiting_dial(bool interrupted)
{
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    boot_env(5000U, 5000U);
    assert(xiaotai_live_set_contacts(&peer, 1U) == XIAOTAI_OK);
    g_cloud.auto_rtc_connect = false;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    const uint64_t before = snap_now().call.generation;
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY; /* the listener's link is slow to close */
    const xiaotai_ui_request_t dial = make_req(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(xiaotai_ui_post(&dial) == XIAOTAI_OK);
    bool waiting = false;
    for (unsigned i = 0U; !waiting && i < 100U; ++i) {
        xiaotai_delay_ms(1U);
        live_lock_acquire();
        waiting = g_live.call.pending_dial.active;
        live_lock_release();
    }
    assert(waiting);
    if (interrupted) {
        xiaotai_cloud_service_call_signal sig = {.online_generation = 1U,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "other", .room_id = "brief"};
        assert(!xiaotai_live_feed_call_signal(&sig));
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        sig.kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
        assert(!xiaotai_live_feed_call_signal(&sig));
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        g_cloud.rtc_idle_err = XIAOTAI_OK;
        for (unsigned i = 0; i < 200 && snap_now().call.state == XIAOTAI_UI_CALL_IDLE; ++i)
            xiaotai_delay_ms(5U);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
        settle();
        assert(!strcmp(g_cloud.last_dial_peer, "peer"));
        return;
    }
    g_asm.net.online = false;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    for (unsigned i = 0U; i < 200U && snap_now().call.generation == before; ++i) xiaotai_delay_ms(5U);
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.generation != before && s.call.state == XIAOTAI_UI_CALL_IDLE &&
           s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(!strcmp(s.call.peer, "peer"));
    settle();
    puts("  [pass] wifi_loss_fails_waiting_dial");
}

/* A talk room that is already open keeps its code and its session. */
static void test_wifi_loss_keeps_open_room(void)
{
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    boot_env(5000U, 5000U);
    assert(xiaotai_live_set_contacts(&peer, 1U) == XIAOTAI_OK);
    const xiaotai_ui_request_t join = make_req(XIAOTAI_UI_ROOM_JOIN, 0U);
    assert(xiaotai_ui_post(&join) == XIAOTAI_OK);
    settle();
    join_ack();
    settle();
    const xiaotai_ui_snapshot_t open = snap_now();
    assert(open.room.state == XIAOTAI_UI_SESSION_ACTIVE && open.room_code[0]);
    g_asm.net.online = false;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(!s.device_count && s.room.state == XIAOTAI_UI_SESSION_ACTIVE && !strcmp(s.room_code, open.room_code));
    puts("  [pass] wifi_loss_keeps_open_room");
}

static void test_reg_p0_1_hangup_during_subscribe_drains_and_no_start_session(void)
{
    boot_env(300U, 400U);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_release) == XIAOTAI_OK);
    g_cloud.sub_audio_sigs_ready = true;
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.business_held, false);
    atomic_store(&g_cloud.slot_occupied, false);
    g_cloud.defer_rtc_connect = true;
    g_cloud.block_sub_audio = true;
    g_cloud.auto_ai_handshake = true;

    xiaotai_ui_request_t start_req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t conn_snap = snap_now();
    assert(conn_snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    const uint64_t rtc_gen1 = g_cloud.last_rtc_gen;
    assert(atomic_load(&g_cloud.slot_occupied));

    /* Feed RTC_CONNECTED -> ai_io_worker enters rtc_subscribe_audio and holds BUSINESS. */
    const xiaotai_cloud_service_rtc_event conn_ev = {
        .generation = rtc_gen1,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
        .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));
    assert(atomic_load(&g_cloud.business_held));

    /* Hang up while rtc_subscribe_audio holds BUSINESS -> owner's RTC_IDLE hits BUSY. */
    const xiaotai_ui_request_t stop_req = make_req(XIAOTAI_UI_AI_STOP, conn_snap.ai.generation);
    assert(xiaotai_ui_post(&stop_req) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 500U));
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);

    /* Release rtc_subscribe_audio -> worker MUST NOT send start_session, and MUST re-issue
     * real RTC_IDLE drain now that BUSINESS is free! */
    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    assert(g_cloud.rtc_cmd_calls == 0U);
    assert(!atomic_load(&g_cloud.slot_occupied));

    /* Subsequent AI start MUST NOT be blocked by the old RTC slot! */
    g_cloud.defer_rtc_connect = false;
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(atomic_load(&g_cloud.slot_occupied));

    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;
    puts("  [pass] reg_p0_1_hangup_during_subscribe_drains_and_no_start_session");
}

/* rtc_connect asks a busy platform again. Here its wait ends at the first retry,
 * so the session fails while rtc_connect and the RTC_IDLE after it are both BUSY. */
static void fail_ready_on_busy(uint64_t rtc_gen)
{
    live_lock_acquire();
    g_live.busy_wait_ms = 1U;
    live_lock_release();
    atomic_store(&g_cloud.business_held, true);
    const xiaotai_cloud_service_rtc_event ready_ev = {
        .generation = rtc_gen,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_READY,
        .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ready_ev) == XIAOTAI_OK);
    const int64_t deadline = xiaotai_time_us() + 1000000LL;
    while (snap_now().ai.state != XIAOTAI_UI_SESSION_IDLE && xiaotai_time_us() < deadline) {
        xiaotai_delay_ms(5U);
    }
    settle();
}

static void test_reg_p0_1_ready_business_busy_drains_without_worker(void)
{
    boot_env(300U, 400U);
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.business_held, false);
    atomic_store(&g_cloud.slot_occupied, false);
    g_cloud.defer_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;

    /* 1. Start AI -> DIAL completes and AI worker exits completely. */
    xiaotai_ui_request_t start_req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(xiaotai_live_wait_workers_idle(0U) == XIAOTAI_OK);
    assert(atomic_load(&g_cloud.slot_occupied));
    const uint64_t rtc_gen1 = g_cloud.last_rtc_gen;

    /* 2. External request (e.g. contacts refetch) holds BUSINESS while READY arrives:
     *    both rtc_connect AND the immediate RTC_IDLE fail with XIAOTAI_ERR_BUSY. */
    fail_ready_on_busy(rtc_gen1);
    const xiaotai_ui_snapshot_t failed_snap = snap_now();
    assert(failed_snap.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(failed_snap.last_failures == 1U);
    assert(atomic_load(&g_cloud.slot_occupied));

    /* Hold BUSINESS across multiple retry ticks, then release WITHOUT any user action. */
    xiaotai_delay_ms(120U);
    assert(atomic_load(&g_cloud.slot_occupied));
    atomic_store(&g_cloud.business_held, false);

    /* 3. Independent owner drain retry timer MUST automatically drain rtc_gen1
     *    once BUSINESS is free (no AI worker, no user action). */
    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while (xiaotai_time_us() < dl && atomic_load(&g_cloud.slot_occupied)) {
        xiaotai_delay_ms(10U);
    }
    assert(!atomic_load(&g_cloud.slot_occupied));

    /* 4. Subsequent AI session (higher generation) starts cleanly and is never
     *    disturbed by any stale timer from rtc_gen1. */
    g_cloud.defer_rtc_connect = false;
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(atomic_load(&g_cloud.slot_occupied));
    xiaotai_delay_ms(150U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(atomic_load(&g_cloud.slot_occupied));

    puts("  [pass] reg_p0_1_ready_business_busy_drains_without_worker");
}

static void test_reg_p0_1_retry_ai_during_busy_does_not_clear_draining(void)
{
    boot_env(300U, 400U);
    assert(xiaotai_signal_init(&g_cloud.ai_access_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.ai_access_release) == XIAOTAI_OK);
    g_cloud.ai_access_sigs_ready = true;
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.business_held, false);
    atomic_store(&g_cloud.slot_occupied, false);
    g_cloud.defer_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;

    /* 1. Start AI #1 -> DIAL completes and AI worker exits; slot is occupied. */
    const xiaotai_ui_request_t start_req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(xiaotai_live_wait_workers_idle(0U) == XIAOTAI_OK);
    const uint64_t rtc_gen1 = g_cloud.last_rtc_gen;
    assert(atomic_load(&g_cloud.slot_occupied));

    /* 2. External request holds BUSINESS when READY arrives -> rtc_connect and IDLE both BUSY. */
    fail_ready_on_busy(rtc_gen1);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().last_failures == 1U);
    assert(atomic_load(&g_cloud.slot_occupied));

    /* 3. Immediately retry AI #2 while old rtc_gen1 is still BUSY-draining:
     *    Under resource_lease.h (P2-1), AI #1 keeps fg_lease held until RTC_IDLE
     *    genuinely completes, so equal-priority AI #2 is rejected BUSY without
     *    entering ai_access or clearing draining_rtc_gen across >160ms (2 drain ticks). */
    const unsigned access_before = g_cloud.ai_access_calls;
    assert(!xiaotai_lease_idle());
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    xiaotai_delay_ms(160U);
    assert(g_cloud.ai_access_calls == access_before);
    assert(atomic_load(&g_cloud.slot_occupied));
    assert(!xiaotai_lease_idle());

    /* Release BUSINESS with NO further user action -> old rtc_gen1 MUST drain
     * completely and return fg_lease so a fresh AI #3 succeeds! */
    atomic_store(&g_cloud.business_held, false);

    const int64_t dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < dl && (atomic_load(&g_cloud.slot_occupied) || !xiaotai_lease_idle())) {
        xiaotai_delay_ms(10U);
    }
    settle();
    assert(!atomic_load(&g_cloud.slot_occupied));
    assert(xiaotai_lease_idle());

    g_cloud.defer_rtc_connect = false;
    assert(xiaotai_ui_post(&start_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    xiaotai_signal_deinit(&g_cloud.ai_access_entered);
    xiaotai_signal_deinit(&g_cloud.ai_access_release);
    g_cloud.ai_access_sigs_ready = false;
    puts("  [pass] reg_p0_1_retry_ai_during_busy_does_not_clear_draining");
}

static void test_reg_p0_2_oom_fail_delivery(void)
{
    boot_env(300U, 400U);
    /* Part A: OOM during async failure notification MUST NOT drop terminal failure! */
    xiaotai_mem_host_clear();
    g_cloud.ai_access_err = XIAOTAI_ERR_TIMEOUT;
    g_cloud.inject_oom_on_ai_access_fail = true;

    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    /* Static failure slot makes zero port allocations, so the injected OOM was not even hit. */
    assert(xiaotai_mem_host_fail_pending() == 1);
    xiaotai_mem_host_clear();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.last_failures == 1U);
    assert(g_media.stop_calls >= 1U);

    /* Part B: Pre-RTC_CONNECTED stall MUST time out, release media/activity leases,
     * increment last_failures, and allow subsequent AI sessions cleanly! */
    g_cloud.ai_access_err = XIAOTAI_OK;
    g_cloud.defer_rtc_connect = true;
    xiaotai_live_set_ai_connect_timeout_ms(60U);
    const unsigned media_stops_before = g_media.stop_calls;
    const unsigned rtc_idles_before = g_cloud.rtc_idle_calls;

    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while (xiaotai_time_us() < dl && snap_now().last_failures < 2U) {
        xiaotai_delay_ms(10U);
    }
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.last_failures == 2U);
    assert(g_media.stop_calls > media_stops_before);
    assert(g_cloud.rtc_idle_calls > rtc_idles_before);

    /* Activity lease was released -> subsequent normal AI session reaches ACTIVE. */
    xiaotai_live_set_ai_connect_timeout_ms(0U);
    g_cloud.defer_rtc_connect = false;
    g_cloud.auto_ai_handshake = true;
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    puts("  [pass] reg_p0_2_oom_fail_delivery");
}

static atomic_bool g_p0_3_reset_done;
static void p0_3_reset_thread(void *arg)
{
    if (arg) xiaotai_signal_give(arg);
    xiaotai_live_reset();
    atomic_store(&g_p0_3_reset_done, true);
    xiaotai_task_exit();
}

static void test_ai_io_admission(void)
{
    boot_env(300U, 400U);
    const int64_t idle = xiaotai_mem_host_outstanding();
    const xiaotai_ui_request_t start = make_req(XIAOTAI_UI_AI_START, 0);
    atomic_store(&s_race_failed_create, true);
    assert(xiaotai_ui_post(&start) == XIAOTAI_OK);
    settle();
    assert(!atomic_load(&s_race_failed_create));
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(!g_cloud.ai_access_calls && xiaotai_mem_host_outstanding() == idle);

    xiaotai_mem_host_fail_nth(1U);
    assert(xiaotai_ui_post(&start) == XIAOTAI_OK);
    settle();
    assert(!xiaotai_mem_host_fail_pending());
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(!g_cloud.ai_access_calls && xiaotai_mem_host_outstanding() == idle);

    assert(xiaotai_ui_post(&start) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.ai_access_calls == 1U);
    assert(xiaotai_mem_host_outstanding() == idle);
    puts("  [pass] ai_io_admission");
}

static void test_reg_p0_3_reset_waits_for_slow_ai_io(void)
{
    boot_env(300U, 400U);
    assert(xiaotai_signal_init(&g_cloud.ai_access_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.ai_access_release) == XIAOTAI_OK);
    g_cloud.ai_access_sigs_ready = true;
    g_cloud.ai_access_block_max_ms = 8000U;
    g_cloud.block_ai_access = true;

    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.ai_access_entered, 1500U));

    /* The worker can reach ai_access before task_create returns on the owner. */
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 2000U));
    const int64_t busy = xiaotai_mem_host_outstanding();
    const live_ai_io_op_t op = {.kind = LIVE_AI_IO_NONE};
    for (unsigned i = 0U; i < 6U; ++i) assert(live_sess_enqueue_ai_io(&op) == XIAOTAI_OK);
    assert(xiaotai_mem_host_outstanding() == busy + 6);
    xiaotai_mem_host_fail_nth(1U);
    assert(live_sess_enqueue_ai_io(&op) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_mem_host_fail_pending());
    xiaotai_mem_host_fail_nth(0U);

    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t t;
    const xiaotai_task_config_t cfg = {
        .name = "p0_3_reset",
        .entry = p0_3_reset_thread,
        .arg = NULL,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &t) == XIAOTAI_OK);

    /* Wait 5200ms (> old 5000ms timeout): reset MUST still wait while ai_access is running! */
    xiaotai_delay_ms(5200U);
    assert(!atomic_load(&g_p0_3_reset_done));
    assert(live_sess_enqueue_ai_io(&op) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_mem_host_outstanding() == busy);

    /* Release ai_access -> worker exits -> reset completes cleanly! */
    g_cloud.block_ai_access = false;
    xiaotai_signal_give(&g_cloud.ai_access_release);
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < dl && !atomic_load(&g_p0_3_reset_done)) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_p0_3_reset_done));

    xiaotai_signal_deinit(&g_cloud.ai_access_entered);
    xiaotai_signal_deinit(&g_cloud.ai_access_release);
    g_cloud.ai_access_sigs_ready = false;
    puts("  [pass] reg_p0_3_reset_waits_for_slow_ai_io");
}

void view_devices_init(void);
void view_use_jpeg(void);
void view_reset_media_stats(void);
void view_set_speaker_present(bool present);
void view_assert_inactive(uint64_t generation);
unsigned view_video_frames(void);
unsigned view_audio_frames(void);
unsigned view_speaker_writes(void);
unsigned view_speaker_nonzero_pcm(void);
unsigned view_speaker_volume(void);
bool view_speaker_muted(void);
bool view_speaker_enabled(void);
unsigned view_speaker_opens(void);
unsigned view_speaker_closes(void);
int view_inject_downlink_pcma(uint64_t generation, uint8_t alaw_byte);

typedef xiaotai_err_t (*view_post_fn)(const xiaotai_ui_request_t *);

static void view_post_error(const char *phase, const xiaotai_ui_request_t *req, xiaotai_err_t err, unsigned attempts)
{
    fprintf(stderr, "view_post %s action=%u generation=%llu err=%d attempts=%u\n",
            phase, (unsigned)req->action, (unsigned long long)req->generation, (int)err, attempts);
    fflush(stderr);
}

static xiaotai_err_t view_enqueue(const xiaotai_ui_request_t *req, view_post_fn post)
{
    const int64_t deadline = xiaotai_time_us() + 100000;
    unsigned attempts = 1;
    xiaotai_err_t err = post(req);
    if (err == XIAOTAI_OK) return err;
    const bool injected = post != xiaotai_ui_post;
    view_post_error(injected ? "selftest first" : "first", req, err, attempts);
    /* BUSY never enqueued the request. Do not retarget it to a newer generation. */
    while (err == XIAOTAI_ERR_BUSY && xiaotai_time_us() < deadline) {
        xiaotai_delay_ms(1U);
        if (xiaotai_time_us() >= deadline) break;
        ++attempts;
        err = post(req);
    }
    if (err != XIAOTAI_OK) view_post_error(injected ? "selftest failed" : "failed", req, err, attempts);
    return err;
}

static void view_post(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(view_enqueue(&req, xiaotai_ui_post) == XIAOTAI_OK);
    settle();
}

static struct {
    const xiaotai_ui_request_t *original;
    xiaotai_err_t first, next;
    unsigned attempts, queued;
} view_probe;

static xiaotai_err_t view_probe_post(const xiaotai_ui_request_t *req)
{
    assert(req == view_probe.original && req->action == XIAOTAI_UI_VIEW_CLOSE);
    assert(req->generation == UINT64_C(0x100000009));
    const xiaotai_err_t err = view_probe.attempts++ ? view_probe.next : view_probe.first;
    if (err == XIAOTAI_OK) ++view_probe.queued;
    return err;
}

static void test_view_enqueue(void)
{
    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIEW_CLOSE, UINT64_C(0x100000009));
    view_probe.original = &req;
    view_probe.first = XIAOTAI_ERR_BUSY;
    view_probe.next = XIAOTAI_OK;
    view_probe.attempts = view_probe.queued = 0;
    assert(view_enqueue(&req, view_probe_post) == XIAOTAI_OK);
    assert(view_probe.attempts == 2 && view_probe.queued == 1);

    view_probe.attempts = view_probe.queued = 0;
    view_probe.next = XIAOTAI_ERR_BUSY;
    const int64_t start = xiaotai_time_us();
    assert(view_enqueue(&req, view_probe_post) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_time_us() - start >= 100000 && view_probe.attempts > 1 && !view_probe.queued);

    view_probe.attempts = 0;
    view_probe.next = XIAOTAI_ERR_INVALID_STATE;
    assert(view_enqueue(&req, view_probe_post) == XIAOTAI_ERR_INVALID_STATE);
    assert(view_probe.attempts == 2 && !view_probe.queued);

    view_probe.attempts = 0;
    view_probe.first = XIAOTAI_ERR_INVALID_STATE;
    view_probe.next = XIAOTAI_OK;
    assert(view_enqueue(&req, view_probe_post) == XIAOTAI_ERR_INVALID_STATE);
    assert(view_probe.attempts == 1 && !view_probe.queued);

    view_probe.attempts = 0;
    view_probe.first = XIAOTAI_OK;
    assert(view_enqueue(&req, view_probe_post) == XIAOTAI_OK);
    assert(view_probe.attempts == 1 && view_probe.queued == 1);
    view_probe.original = NULL;
}

static void view_connected(uint64_t rtc)
{
    const xiaotai_cloud_service_rtc_event ev = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
}

static uint32_t call_resources, view_resources;
static bool deny_call;
xiaotai_err_t __real_xiaotai_lease_request(const xiaotai_lease_request_t *, xiaotai_lease_key_t *);
static atomic_bool refuse_foreground, refresh_book_on_call_lease;

xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *req, xiaotai_lease_key_t *out)
{
    if (req && req->name) {
        if (atomic_load(&refuse_foreground) && (!strcmp(req->name, "room") || !strcmp(req->name, "view")))
            return XIAOTAI_ERR_BUSY;
        if (!strcmp(req->name, "call")) {
            if (atomic_exchange(&refresh_book_on_call_lease, false))
                assert(!xiaotai_live_set_contacts(NULL, 0));
            call_resources = req->resources;
            if (deny_call) {
                if (out) *out = (xiaotai_lease_key_t){0};
                return XIAOTAI_ERR_BUSY;
            }
        } else if (!strcmp(req->name, "view")) {
            view_resources = req->resources;
        }
    }
    const xiaotai_err_t err = __real_xiaotai_lease_request(req, out);
    if (err == XIAOTAI_OK && req && req->name && out && out->id != 0U) {
        if (!strcmp(req->name, "view")) {
            atomic_store(&s_view_lease_id, out->id);
        } else if (!strcmp(req->name, "ai") || !strcmp(req->name, "room") || !strcmp(req->name, "call")) {
            xiaotai_lease_snapshot_t snap = {0};
            if (xiaotai_lease_snapshot(*out, &snap) == XIAOTAI_OK && snap.held != 0U && snap.pending == 0U) {
                vt_push(VT_HIGH_ACTIVITY_BEGIN);
            } else {
                atomic_store(&s_high_lease_id, out->id);
            }
        }
    }
    return err;
}

xiaotai_err_t __real_xiaotai_lease_confirm_return(xiaotai_lease_key_t key, uint32_t resources);
xiaotai_err_t __wrap_xiaotai_lease_confirm_return(xiaotai_lease_key_t key, uint32_t resources)
{
    if (key.id != 0U && key.id == atomic_load(&s_view_lease_id)) {
        atomic_store(&s_view_lease_id, 0U);
        vt_push(VT_VIEW_ACTIVITY_END);
        pause_view(VIEW_ROLLBACK);
    }
    return __real_xiaotai_lease_confirm_return(key, resources);
}

static void test_handshake_abort(void)
{
    for (int i = 0; i < 7; ++i) {
        boot_env(500, 120);
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        uint64_t rtc = g_cloud.last_rtc_gen;
        assert(!g_media.prepare_calls && snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (i == 6) {
            join_ack();
            view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
            assert(!snap_now().ptt);
        }
        if (i == 0) feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, 1, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
        if (i == 1) view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
        if (i == 2) {
            xiaotai_cloud_service_rtc_event closed = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
            assert(!xiaotai_live_feed_rtc_event(&closed));
        }
        if (i == 3) xiaotai_delay_ms(200);
        if (i == 4) {
            xiaotai_live_reset();
            assert(g_cloud.rtc_idle_calls == 1 && xiaotai_lease_idle());
            continue;
        }
        if (i == 5) {
            const xiaotai_cloud_service_call_signal ring = {.online_generation = 1,
                .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "incoming", .caller_id = "peer"};
            assert(!xiaotai_live_feed_call_signal(&ring));
            settle();
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
            view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        }
        settle();
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
        assert(g_cloud.room_leave_calls == 1 && g_cloud.rtc_idle_calls >= 1);
    }
    for (int i = 0; i < 3; ++i) {
        boot_env(i ? 1000 : 100, 500);
        const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
        assert(!xiaotai_live_set_contacts(&peer, 1));
        settle();
        view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        uint64_t gen = snap_now().call.generation;
        if (!i) {
            assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 1000).call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
            settle();
            assert(!g_cloud.rtc_sub_audio_calls && xiaotai_lease_idle());
        } else {
            xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_live_feed_call_signal(&sig));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "wrong");
            assert(!g_cloud.rtc_sub_audio_calls);
            if (i == 2) {
                const xiaotai_cloud_service_rtc_event closed = {.generation = g_cloud.last_rtc_gen,
                    .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
                assert(!xiaotai_live_feed_rtc_event(&closed));
                settle();
                assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
            } else {
                assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000).call.state == XIAOTAI_UI_CALL_TALKING);
                assert(g_cloud.rtc_sub_audio_calls == 1);
                view_post(XIAOTAI_UI_HANGUP, gen);
            }
        }
    }
}

static void test_device_answer(bool mqtt)
{
    boot_env(150, 900);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    settle();
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    uint64_t rtc = g_cloud.last_rtc_gen;
    feed_signal(rtc + 1, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_ERR_INVALID_RESPONSE, "out-room-1");
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "wrong");
    if (mqtt) {
        const xiaotai_cloud_service_call_signal answer = {.online_generation = 1,
            .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
        assert(!xiaotai_live_feed_call_signal(&answer));
        settle();
        xiaotai_delay_ms(200);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
        view_connected(rtc);
        assert(!g_cloud.rtc_sub_audio_calls);
    } else {
        view_connected(rtc);
        assert(!g_cloud.rtc_sub_audio_calls);
    }
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_cloud.rtc_sub_audio_calls == 1);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
}

static void test_video_modes(void)
{
    static const struct {
        bool incoming, video;
        xiaotai_media_status_t prepare, start;
    } cases[] = {
        {false, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {false, false, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {true, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {true, false, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {false, true, XIAOTAI_MEDIA_NO_MEMORY, XIAOTAI_MEDIA_OK},
        {false, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_IO},
    };
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(500, 500, &pump);
        const bool video = cases[i].video;
        g_media.preferred = video ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF;
        g_media.prepare_status = cases[i].prepare;
        g_media.start_status = cases[i].start;
        call_resources = 0;
        if (cases[i].incoming) {
            g_cloud.auto_rtc_connect = false;
            const xiaotai_cloud_service_call_signal sig = {
                .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                .video = false, .room_id = "room", .caller_id = "peer"};
            assert(!xiaotai_live_feed_call_signal(&sig));
            settle();
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(!g_media.prepare_calls && !g_cloud.rtc_sub_audio_calls && !g_live_asm.pump_starts);
            view_connected(g_cloud.last_rtc_gen);
        } else {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_contacts(&peer, 1));
            settle();
            g_cloud.auto_rtc_connect = false;
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            assert(!g_cloud.last_dial_video && !snap_now().call.video);
            g_media.preferred = XIAOTAI_VIDEO_H264;
            view_connected(g_cloud.last_rtc_gen);
            xiaotai_cloud_service_call_signal answer = {.online_generation = 2,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&answer));
            settle();
            assert(!g_media.prepare_calls);
            answer.online_generation = 1;
            assert(!xiaotai_live_feed_call_signal(&answer));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
            assert(g_cloud.last_sub_audio_stream == 10 && g_cloud.last_sub_audio_on);
        }
        assert(call_resources && !(call_resources & XIAOTAI_RESOURCE_CAMERA));
        assert(g_media.prepare_calls == 1 && !g_media.prepared && !g_media.down);
        if (cases[i].prepare || cases[i].start) {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
            assert(!g_live_asm.pump_starts && g_cloud.rtc_idle_calls == 1);
        } else {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !snap_now().call.video);
            assert(g_cloud.rtc_sub_audio_calls == 1 && g_cloud.last_sub_audio_stream == 10);
            if (cases[i].incoming) assert(g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL);
            assert(g_live_asm.pump_starts == 1 && g_live_asm.last_audio_stream == 10);
            assert(g_live_asm.last_video_stream == 0);
            view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        }
    }
    boot_env(500, 500);
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(!g_cloud.rtc_start_calls && xiaotai_lease_idle() && !g_media.prepare_calls);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    xiaotai_live_diagnostics_t d;
    xiaotai_live_get_diagnostics(&d);
    assert(d.media_failures == 1 && d.original_media_status == XIAOTAI_MEDIA_UNSUPPORTED);
}

static void test_view_closed(void)
{
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 1);

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    ev.generation = g_cloud.last_rtc_gen;
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 2);
}

static void test_view_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&reset_entered) == XIAOTAI_OK);
    if (point == VIEW_ROLLBACK) g_asm.pump_start_err = XIAOTAI_FAIL;
    xiaotai_ui_request_t req = make_req(point == ROOM_HANDSHAKE ? XIAOTAI_UI_ROOM_JOIN : XIAOTAI_UI_VIEW_OPEN, 0);
    if (point == CALL_PREPARE) {
        const xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "room", .caller_id = "peer"};
        assert(!xiaotai_live_feed_call_signal(&sig));
        settle();
        req = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    }
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&view_entered, 2000));
    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "view_reset", .entry = p0_3_reset_thread, .arg = &reset_entered,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&reset_entered, 2000));
    xiaotai_delay_ms(30);
    const bool early = atomic_load(&g_p0_3_reset_done);
    xiaotai_signal_give(&view_resume);
    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    settle();
    fprintf(stderr, "view reset %d early=%d media=%u pump=%u rtc=%u\n", point, early,
            g_media.stop_calls, g_asm.pump_stops, g_cloud.rtc_idle_calls);
    assert(!early && xiaotai_lease_idle());
    assert(g_media.stop_calls == (point != ROOM_HANDSHAKE) && g_cloud.rtc_idle_calls == 1);
    assert(g_asm.pump_stops == (point == VIEW_PUMP));
    xiaotai_signal_deinit(&reset_entered);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    pause_at = VIEW_NONE;
}

typedef struct {
    xiaotai_signal_t *entered;
    uint32_t *cloud_ctx;
} drain_reset_arg_t;

static void drain_reset_thread(void *arg)
{
    drain_reset_arg_t *a = (drain_reset_arg_t *)arg;
    xiaotai_signal_give(a->entered);
    xiaotai_live_reset();
    if (a->cloud_ctx) {
        *a->cloud_ctx = 0xDEADDEADU;
        free(a->cloud_ctx);
    }
    atomic_store(&g_p0_3_reset_done, true);
    xiaotai_task_exit();
}

static uint8_t wx_dir, sub_video;
static uint64_t wx_attempt, occupied_attempt, valid_invite;
static xiaotai_cloud_service_session *attempt_owner;
static unsigned cancel_busy, wx_calls;
static atomic_uint wx_cancel_count;
static atomic_uint wx_reject_count;
static unsigned reject_busy;
static atomic_uint rejected_refs;
static xiaotai_media_video_capabilities_t test_caps;

static xiaotai_media_status_t query_caps(xiaotai_media_video_capabilities_t *out)
{
    *out = test_caps;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_err_t wx_call(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_voip_contact *c,
                             uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    assert(cs && !strcmp(c->name, "First") && attempt);
    ++wx_calls;
    if (occupied_attempt) return XIAOTAI_ERR_BUSY;
    occupied_attempt = attempt;
    attempt_owner = cs;
    wx_dir = dir;
    wx_attempt = attempt;
    pause_view(WX_DIAL);
    if (pause_at == WX_DIAL) assert(*(uint32_t *)cs == 0xC10D5E55U);
    return XIAOTAI_OK;
}

static xiaotai_err_t wx_access(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_voip_ref ref,
                               xiaotai_cloud_service_access *access)
{
    if (g_cloud.simulate_business_slot && atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    if (!cs || !valid_invite || ref.opaque[1] != valid_invite) return XIAOTAI_ERR_INVALID_STATE;
    *access = (xiaotai_cloud_service_access){.ref = {{1, 99}}};
    return XIAOTAI_OK;
}

static xiaotai_err_t wx_cancel(xiaotai_cloud_service_session *cs, uint64_t attempt)
{
    assert(cs == attempt_owner && wx_attempt == attempt);
    if (atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    if (cancel_busy) {
        --cancel_busy;
        return XIAOTAI_ERR_BUSY;
    }
    pause_view(WX_CANCEL);
    if (pause_at == WX_CANCEL) assert(*(uint32_t *)cs == 0xC10D5E55U);
    assert(occupied_attempt == attempt);
    occupied_attempt = 0;
    ++wx_cancel_count;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_cloud_service_reject_invitation(
    xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_reject_request *request)
{
    assert(!xiaotai_on_owner());
    assert(cs && request);
    const xiaotai_cloud_service_voip_ref ref = request->invitation;
    const xiaotai_cloud_service_voip_reason reason = request->reason;
    assert(ref.opaque[1] && (reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED ||
                             reason == XIAOTAI_CLOUD_SERVICE_VOIP_BUSY));
    /* READY has not been consumed. Only RTC_IDLE frees this backend. */
    if (g_cloud.simulate_business_slot && atomic_load(&g_cloud.slot_occupied)) return XIAOTAI_ERR_BUSY;
    if (ref.opaque[1] == 25) assert((void *)cs == &g_cloud);
    if (reject_busy) {
        --reject_busy;
        return XIAOTAI_ERR_BUSY;
    }
    if (ref.opaque[1] == 71U) {
        xiaotai_signal_give(&view_entered);
        assert(xiaotai_signal_take(&view_resume, 2000));
    }
    if (ref.opaque[1] >= 71U && ref.opaque[1] <= 73U)
        atomic_fetch_or(&rejected_refs, 1U << (ref.opaque[1] - 71U));
    if (reason == XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) pause_view(WX_REJECT);
    if (pause_at == WX_REJECT) assert(*(uint32_t *)cs == 0xC10D5E55U);
    if (valid_invite == ref.opaque[1]) valid_invite = 0;
    ++wx_reject_count;
    return XIAOTAI_OK;
}

static xiaotai_err_t video_sub(xiaotai_cloud_service_session *cs, uint64_t rtc, uint8_t stream, bool on)
{
    assert(cs && rtc == g_cloud.last_rtc_gen && on);
    sub_video = stream;
    return g_cloud.rtc_sub_video_err;
}

static xiaotai_err_t read_member(xiaotai_cloud_service_session *cs, uint64_t rtc, uint64_t revision,
                                  uint16_t index, xiaotai_cloud_service_room_member *out)
{
    assert(cs && rtc == g_cloud.last_rtc_gen && revision == (index ? 8 : 0));
    *out = (xiaotai_cloud_service_room_member){.revision = 8, .count = 2, .speaking = true};
    strcpy(out->name, index ? "B" : "A");
    return XIAOTAI_OK;
}

static xiaotai_err_t sync_room(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_room *out)
{
    pause_view(ROOM_SYNC);
    if (pause_at == ROOM_SYNC) assert(*(uint32_t *)cs == 0xC10D5E55U);
    return fc_room_assignment(cs, out);
}

static xiaotai_cloud_service_peer_video matching_peer(void)
{
    uint8_t up, down;
    live_call_profile(test_caps, &up, &down);
    return (xiaotai_cloud_service_peer_video){live_profile_video(down), live_profile_video(up)};
}

static void install_extensions(void *ctx)
{
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = wx_call;
    ops.voip_access = wx_access;
    ops.voip_cancel = wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.rtc_subscribe_video = video_sub;
    ops.room_member_read = read_member;
    ops.room_assignment = sync_room;
    xiaotai_live_set_cloud(ctx, &ops);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    xiaotai_live_set_media(&media);
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    occupied_attempt = valid_invite = cancel_busy = wx_calls = 0;
    wx_attempt = sub_video = wx_cancel_count = wx_reject_count = 0;
    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .dropped = 1, .first_wechat.name = "First"};
    const xiaotai_cloud_service_contact rows[] = {
        {.id = "device", .peer_video = matching_peer()},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "first", .peer_video = matching_peer()},
    };
    assert(!xiaotai_live_set_book(rows, 2, &stats));
}

static void wx_job(void *ctx) { live_voip_signal(ctx); }
static void room_job(void *ctx) { live_room_signal(ctx); }

static void wx_reply(uint8_t kind, uint64_t attempt, uint64_t ref, bool video)
{
    xiaotai_cloud_service_voip_signal sig = {.online_gen = 1, .attempt = attempt, .kind = kind, .ref = {{1, ref}}};
    sig.video = video;
    sig.video_dir = video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;
    sig.peer_video = matching_peer();
    if ((kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING && snap_now().call.state == XIAOTAI_UI_CALL_IDLE) ||
        (kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && attempt == occupied_attempt)) valid_invite = ref;
    if (attempt && attempt == occupied_attempt && kind == XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED)
        occupied_attempt = 0;
    assert(!xiaotai_run(wx_job, &sig));
    settle();
}

static void wx_event(uint8_t kind, uint64_t attempt, uint64_t ref)
{
    wx_reply(kind, attempt, ref, false);
}

static void closed_event(uint64_t rtc)
{
    xiaotai_cloud_service_rtc_event ev = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
    assert(!xiaotai_live_feed_rtc_event(&ev));
    settle();
    assert(xiaotai_lease_idle());
}

static enum { MEMBERS_OLD, MEMBERS_OOM, MEMBERS_CHANGED, MEMBERS_NEW, MEMBERS_EMPTY } member_reply;

static xiaotai_err_t changing_member(xiaotai_cloud_service_session *cs, uint64_t rtc, uint64_t revision,
                                     uint16_t index, xiaotai_cloud_service_room_member *out)
{
    if (member_reply == MEMBERS_OLD) return read_member(cs, rtc, revision, index, out);
    assert(cs && rtc == g_cloud.last_rtc_gen && revision == (index ? 9U : 0U));
    if (member_reply == MEMBERS_EMPTY) return XIAOTAI_ERR_NOT_FOUND;
    if (member_reply == MEMBERS_OOM && !index) xiaotai_mem_host_fail_nth(1U);
    *out = (xiaotai_cloud_service_room_member){.revision = 9U, .count = 3U};
    if (member_reply == MEMBERS_CHANGED && index == 1U) ++out->revision;
    strcpy(out->name, "new");
    return XIAOTAI_OK;
}

static void check_member_storage(unsigned members)
{
    static xiaotai_mem_host_ledger_entry_t entries[XIAOTAI_MEM_HOST_LEDGER_CAPACITY];
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, XIAOTAI_MEM_HOST_LEDGER_CAPACITY, &count));
    unsigned tables = 0U;
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].kind != XIAOTAI_MEM_BULK) continue;
        const size_t row = sizeof(xiaotai_ui_room_member_t);
        if (entries[i].bytes == 2U * row || entries[i].bytes == 3U * row) {
            assert(entries[i].bytes == members * row);
            ++tables;
        }
    }
    assert(tables == (members ? 1U : 0U));
}

static void test_room_member_storage(void)
{
    xiaotai_mem_host_ledger_start();
    for (unsigned end = 0; end < 3U; ++end) {
        boot_env(3000U, 3000U);
        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.room_member_read = changing_member;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &ops);
        member_reply = MEMBERS_OLD;
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        join_ack();
        const uint64_t rtc = g_cloud.last_rtc_gen;
        xiaotai_ui_room_member_t m;
        for (member_reply = MEMBERS_OOM; member_reply <= MEMBERS_CHANGED; ++member_reply) {
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
            assert(snap_now().room_members == 2U);
            assert(!xiaotai_ui_room_member(snap_now().revision, 0, &m) && !strcmp(m.name, "A") && m.speaking);
            assert(!xiaotai_mem_host_fail_pending());
            check_member_storage(2U);
        }
        if (!end) {
            member_reply = MEMBERS_EMPTY;
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
            assert(!snap_now().room_members);
            assert(xiaotai_ui_room_member(snap_now().revision, 0, &m) == XIAOTAI_ERR_NOT_FOUND);
            check_member_storage(0U);
        }
        member_reply = MEMBERS_NEW;
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
        assert(snap_now().room_members == 3U);
        assert(!xiaotai_ui_room_member(snap_now().revision, 2, &m) && !strcmp(m.name, "new"));
        check_member_storage(3U);
        if (!end) view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
        else if (end == 1U) closed_event(rtc);
        else xiaotai_live_reset();
        check_member_storage(0U);
    }
    puts("  [pass] room_member_storage");
}

static void set_link(bool up)
{
    g_asm.net.online = up;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    settle();
}

static void ring_device(uint64_t online_generation, const char *room)
{
    xiaotai_cloud_service_call_signal ring = {
        .online_generation = online_generation, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "peer"};
    snprintf(ring.room_id, sizeof ring.room_id, "%s", room);
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
}

static void pass_ms(uint32_t ms)
{
    xiaotai_os_host_advance_us((int64_t)ms * 1000);
    settle();
}

/* A device call that is ringing when Wi-Fi drops can still be answered once the
 * device is online again, and its page ends after eight seconds offline. */
static void test_ringing_across_link_drop(void)
{
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    pass_ms(5000U);
    set_link(true);
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    pass_ms(5000U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    /* The next drop has its own eight seconds. */
    set_link(false);
    pass_ms(5000U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    set_link(true);
    assert(xiaotai_live_set_online(true, 3U) == XIAOTAI_OK);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    xiaotai_ui_snapshot_t s = wait_for_call_state(snap_now().call.generation, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);
    /* A connected call is left to its own transport event. */
    set_link(false);
    pass_ms(8100U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    set_link(true);
    assert(xiaotai_live_set_online(true, 4U) == XIAOTAI_OK);
    ring_device(4U, "link-2");
    set_link(false);
    pass_ms(7000U);
    set_link(true); /* Wi-Fi alone is not enough, the cloud login is still missing */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    pass_ms(1100U);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !s.call.ringing && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    puts("  [pass] ringing_across_link_drop");
}

/* A WeChat invitation dies with its online generation, so nothing is left to wait for. */
static void test_wechat_ringing_ends_with_link(void)
{
    boot_env(30000U, 15000U);
    install_extensions(&g_cloud);
    set_link(true);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const unsigned rejected = (unsigned)wx_reject_count;
    set_link(true); /* a provisioning refresh with the link still up changes nothing */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    set_link(false);
    assert(!tone);
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !s.call.ringing && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(wx_reject_count == rejected); /* nothing is sent without a link */
    puts("  [pass] wechat_ringing_ends_with_link");
}

/* A new drop cancels the old timer and gets eight seconds of its own. */
static void test_second_link_drop_has_own_limit(void)
{
    /* The login notice may overtake the Wi-Fi one, or follow it. */
    for (unsigned login_first = 0U; login_first < 2U; ++login_first) {
        boot_env(30000U, 15000U);
        set_link(true);
        ring_device(1U, "link-1");
        set_link(false);
        pass_ms(3000U);
        if (login_first) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        set_link(true);
        if (!login_first) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        pass_ms(1000U);
        set_link(false);
        pass_ms(5000U); /* nine seconds after the first drop, five after the second */
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        pass_ms(3100U);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    puts("  [pass] second_link_drop_has_own_limit");
}

/* An online notice that was queued before the drop does not stop the eight seconds. */
static void test_late_online_notice_keeps_link_limit(void)
{
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    pass_ms(8100U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] late_online_notice_keeps_link_limit");
}

/* A reset takes the running limit with it, also when the framework stays up. */
static void test_reset_drops_the_link_limit(void)
{
    static const xiaotai_live_config_t config = {.version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof config, .ring_timeout_ms = 30000U, .answer_timeout_ms = 15000U};
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    pass_ms(3000U);
    xiaotai_live_reset();
    assert(xiaotai_live_register(&config) == XIAOTAI_OK);
    const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot, .pump_start = fa_pump_start, .pump_stop = fa_pump_stop};
    xiaotai_live_set_assembly(&hooks);
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &k_fake_cloud_ops);
    set_link(true);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    ring_device(1U, "link-2");
    set_link(false);
    pass_ms(5500U); /* eight and a half seconds after the drop before the reset */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    pass_ms(2700U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] reset_drops_the_link_limit");
}

/* Only ringing ends here. A WeChat call that was answered is left to its transport. */
static void test_answered_wechat_survives_link_drop(void)
{
    boot_env(30000U, 15000U);
    install_extensions(&g_cloud);
    set_link(true);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    settle();
    const uint8_t before = snap_now().call.state;
    assert(before != XIAOTAI_UI_CALL_RINGING && before != XIAOTAI_UI_CALL_IDLE);
    set_link(false);
    assert(snap_now().call.state == before);
    puts("  [pass] answered_wechat_survives_link_drop");
}

/* The product installs its network hook through xiaotai_live_business_install. */
static void test_ringing_link_drop_installed(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned wechat = 0U; wechat < 2U; ++wechat) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        g_live_asm.net = (xiaotai_live_network_t){.generation = 1U, .up = true, .ipv4 = true};
        boot_with_pump(30000U, 15000U, &pump);
        if (wechat) install_extensions(&g_cloud);
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        if (wechat) wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
        else ring_device(1U, "link-1");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        g_live_asm.net.up = g_live_asm.net.ipv4 = false;
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        settle();
        assert(snap_now().call.state == (wechat ? XIAOTAI_UI_CALL_IDLE : XIAOTAI_UI_CALL_RINGING));
        pass_ms(8100U);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    puts("  [pass] ringing_link_drop_installed");
}

static void quiesce_call(void *ctx)
{
    (void)ctx;
    uint32_t ticket;
    assert(!xiaotai_quiesce_begin("test", &ticket));
    xiaotai_quiesce_end(ticket);
}

static void test_revoked_confirmation(void)
{
    boot_env(500, 500);
    test_caps = (xiaotai_media_video_capabilities_t){.up_mask = 2};
    install_extensions(&g_cloud);
    deny_call = true;
    const uint8_t actions[] = {XIAOTAI_UI_WECHAT_VIDEO_DIAL, XIAOTAI_UI_WECHAT_AUDIO_DIAL, XIAOTAI_UI_DIAL};
    for (unsigned i = 0; i < sizeof actions; ++i) {
        const xiaotai_ui_snapshot_t before = snap_now();
        view_post(actions[i], before.contacts_generation);
        const xiaotai_ui_snapshot_t after = snap_now();
        assert(after.call.generation > before.call.generation && after.revision > before.revision);
        assert(after.call.state == XIAOTAI_UI_CALL_IDLE && after.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
        assert(!wx_attempt && xiaotai_lease_idle());
    }
    deny_call = false;
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(!xiaotai_run(quiesce_call, NULL));
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_asm.pump_stops == 1);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 18);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(g_asm.pump_starts == 1 && snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(g_media.prepare_calls == 1 && g_media.start_calls == 1);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(g_asm.pump_starts == 2);
    closed_event(g_cloud.last_rtc_gen);
}

static void test_incoming_duplex(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    boot_with_pump(500, 500, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    const xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "video", .caller_id = "peer", .video = true,
        .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, .peer_video = matching_peer()};
    assert(!xiaotai_live_feed_call_signal(&sig));
    settle();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video);
    assert(g_media.down == XIAOTAI_VIDEO_H264 && g_media.prepared == XIAOTAI_VIDEO_MJPEG &&
           sub_video == 11 && g_live_asm.last_video_stream == 11);
    closed_event(g_cloud.last_rtc_gen);
}

static void test_reset_ringing_with_ai_before_ready(void)
{
    boot_env(5000, 500);
    install_extensions(&g_cloud);
    g_cloud.simulate_business_slot = true;
    g_cloud.defer_rtc_connect = true;
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 33);
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_OK);
    const xiaotai_ui_snapshot_t snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_RINGING && snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(g_cloud.rtc_start_calls == 1 && atomic_load(&g_cloud.slot_occupied));
    const uint64_t rtc = g_cloud.last_rtc_gen;

    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "ai_wx_reset", .entry = p0_3_reset_thread, .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(!xiaotai_task_create(&cfg, &task));
    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    assert(!tone);
    assert(g_cloud.rtc_idle_calls == 1 && g_cloud.last_rtc_gen == rtc && !atomic_load(&g_cloud.slot_occupied));
    assert(wx_reject_count == 1 && !valid_invite && xiaotai_lease_idle());
}

static void test_offline_reject(void)
{
    for (unsigned timeout = 0; timeout < 2; ++timeout) {
        boot_env(150, 500);
        install_extensions(&g_cloud);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 21);
        const uint64_t gen = snap_now().call.generation;
        assert(!xiaotai_live_set_online(false, 0));
        reject_busy = 1;
        if (timeout) (void)wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 1000);
        else view_post(XIAOTAI_UI_REJECT, gen);
        const int64_t until = xiaotai_time_us() + 1000000;
        while (!wx_reject_count && xiaotai_time_us() < until) xiaotai_delay_ms(5);
        assert(wx_reject_count == 1 && !valid_invite);
        assert(!xiaotai_live_set_online(true, 1));
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 22);
        view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 23);
        assert(wx_reject_count == 2);
        xiaotai_live_reset();
        assert(wx_reject_count == 2); /* RTC already owns B. */
    }
    boot_env(500, 500);
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 24);
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(wx_reject_count == 1 && !valid_invite);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 25);
    assert(!xiaotai_live_set_online(false, 0));
    xiaotai_live_set_cloud(NULL, NULL);
    reject_busy = 2;
    const unsigned before = notice_creates;
    const int64_t start = xiaotai_time_us();
    xiaotai_live_reset();
    assert(notice_creates == before + 1U && xiaotai_time_us() - start >= 30000);
    live_lock_acquire();
    assert(!g_live.call.notice_running[LIVE_NOTICE_REJECT]);
    live_lock_release();
    assert(wx_reject_count == 2 && !valid_invite);
}

static void post_while_subscribing(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(!xiaotai_ui_post(&req));
    assert(!xiaotai_run(on_settled, NULL));
    assert(xiaotai_signal_take(&s_settled, 500));
    assert(atomic_load(&g_cloud.business_held));
}

static void test_wechat_redial_during_cancel(void)
{
    boot_env(1000, 1000);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_entered));
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_release));
    g_cloud.sub_audio_sigs_ready = g_cloud.block_sub_audio = g_cloud.simulate_business_slot = true;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    const uint64_t first = wx_attempt;
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, first, 17, true);
    assert(snap_now().call.video);
    const xiaotai_cloud_service_rtc_signal signal = {
        .generation = g_cloud.last_rtc_gen, .kind = XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED};
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &signal, sizeof signal));
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500));
    post_while_subscribing(XIAOTAI_UI_HANGUP, first);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && occupied_attempt == first);

    assert(!xiaotai_live_set_contacts(NULL, 0));
    post_while_subscribing(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide) && guide.guide);
    assert(snap_now().call.end_reason != XIAOTAI_UI_CLOUD_FAILED && wx_calls == 1);

    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .first_wechat.name = "First"};
    const xiaotai_cloud_service_contact row = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "first", .peer_video = matching_peer()};
    assert(!xiaotai_live_set_book(&row, 1, &stats));
    post_while_subscribing(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_call_t failed = snap_now().call;
    assert(failed.state == XIAOTAI_UI_CALL_IDLE && failed.generation > first);
    assert(failed.end_reason == XIAOTAI_UI_CLOUD_FAILED && wx_calls == 1 && !wx_cancel_count);
    assert(!strcmp(failed.peer, "First") && failed.video && !snap_now().call_is_wechat);

    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    const int64_t deadline = xiaotai_time_us() + 1000000;
    while (!wx_cancel_count && xiaotai_time_us() < deadline) xiaotai_delay_ms(10);
    assert(wx_cancel_count == 1 && !occupied_attempt && wx_calls == 1);
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && wx_attempt > failed.generation && wx_calls == 2);
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
}

static void test_offline_cancel(void)
{
    for (unsigned timeout = 0; timeout < 2; ++timeout) {
        boot_env(120, 500);
        install_extensions(&g_cloud);
        view_post(20, snap_now().contacts_generation);
        assert(occupied_attempt && !g_cloud.rtc_start_calls);
        assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
        assert(!xiaotai_live_set_online(false, 0));
        cancel_busy = 1;
        if (timeout) (void)wait_for_call_state(wx_attempt, XIAOTAI_UI_CALL_IDLE, 1000);
        else view_post(XIAOTAI_UI_HANGUP, wx_attempt);
        const int64_t deadline = xiaotai_time_us() + 1000000;
        do {
            xiaotai_delay_ms(10);
            settle();
        } while (!wx_cancel_count && xiaotai_time_us() < deadline);
        assert(wx_cancel_count == 1 && !occupied_attempt);
        assert(!tone);
        assert(!xiaotai_live_set_online(true, 2));
        const xiaotai_cloud_service_contact_stats stats = {.has_first_wechat = true, .first_wechat.name = "First"};
        assert(!xiaotai_live_set_book(NULL, 0, &stats));
        view_post(20, snap_now().contacts_generation);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && occupied_attempt);
        /* Reset has to drain an offline cancellation even with its retry
         * timer disabled and the live binding already detached. */
        assert(!xiaotai_live_set_online(false, 0));
        xiaotai_live_set_cloud(NULL, NULL);
        cancel_busy = 2;
        xiaotai_live_reset();
        assert(!tone);
        assert(wx_cancel_count == 2 && !occupied_attempt);
    }
}

static void test_answering_revision(void)
{
    boot_env(30000, 30000);
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t dialing = snap_now();
    assert(dialing.call.state == XIAOTAI_UI_CALL_DIALING);
    /* Keep the old link draining so CONNECTING cannot mask a missing publication. */
    live_lock_acquire();
    g_live.draining_rtc_gen = 17U;
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    live_lock_release();
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    const xiaotai_ui_snapshot_t answering = snap_now();
    assert(answering.call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(answering.revision > dialing.revision);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
}

static void test_extensions(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned phase = 0; phase < 2; ++phase) {
        boot_with_pump(30000, 30000, &pump);
        install_extensions(&g_cloud);
        g_cloud.defer_rtc_connect = true;
        view_post(20, snap_now().contacts_generation);
        xiaotai_os_host_advance_us(25000000);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
        xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen,
                                              .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
        assert(!xiaotai_live_feed_rtc_event(&ev));
        settle();
        xiaotai_os_host_advance_us(30000000);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
        if (phase) {
            ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
            assert(!xiaotai_live_feed_rtc_event(&ev));
            settle();
            xiaotai_os_host_advance_us(30000000);
            assert(!xiaotai_live_feed_rtc_event(&ev)); /* duplicate must not extend confirmation */
            settle();
            assert(snap_now().call.cloud_connected);
        }
        xiaotai_os_host_advance_us(6000000);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    for (unsigned i = 0; i < 6; ++i) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(600, 600, &pump);
        bool wx = i < 3, duplex = i == 2 || i == 4;
        test_caps = (xiaotai_media_video_capabilities_t){.up_mask = i == 5 ? 0 : 4, .down_mask = 2,
                                                         .duplex_mask = duplex || i == 3 ? 4 : 0,
                                                         .screen_width = 320, .screen_height = 240};
        install_extensions(&g_cloud);
        const uint8_t actions[] = {20, 21, 21, 23, 24, 24};
        view_post(actions[i], snap_now().contacts_generation);
        xiaotai_ui_snapshot_t snap = snap_now();
        assert(snap.call.state == XIAOTAI_UI_CALL_DIALING);
        xiaotai_ui_video_view_t v;
        assert(!xiaotai_ui_video_view(snap.revision, &v));
        assert(v.up_mask == test_caps.up_mask && v.down_video == (duplex || i == 5) && v.up_video == (i && i != 5 ? 2 : 0));
        if (wx) {
            assert(wx_dir == i && !g_cloud.rtc_start_calls);
            wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt + 1, 17);
            assert(!g_cloud.rtc_start_calls);
            wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17, i != 0);
            wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17, i != 0);
            wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ENDED, wx_attempt, 18);
            assert(g_cloud.rtc_connect_calls == 1 && !g_live_asm.pump_starts);
            assert(!g_media.prepare_calls && !g_media.start_calls && !g_cloud.rtc_sub_audio_calls);
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        } else {
            xiaotai_cloud_service_call_signal answer = {.online_generation = 1,
                .video = true, .peer_video = matching_peer(), .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&answer));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        }
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_live_asm.pump_starts == 1);
        if (wx) {
            assert(g_cloud.rtc_sub_audio_calls == 1 && !g_cloud.last_sub_audio_stream);
            assert(g_media.prepare_calls == 1 && g_media.start_calls == 1 && g_media.prepared == v.up_video);
        }
        assert(g_live_asm.last_audio_stream == (wx ? 0 : 10));
        assert(g_live_asm.last_video_stream == (wx ? (i ? 1 : 0) : 11));
        assert(sub_video == (v.down_video ? (wx ? 1 : 11) : 0) && g_media.down == v.down_video);
        closed_event(g_cloud.last_rtc_gen);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_live_asm.pump_stops == 1);
        assert(xiaotai_ui_video_view(snap.revision, &v) == XIAOTAI_ERR_INVALID_STATE);
    }
    boot_env(500, 500);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.video);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_media.prepare_calls);
    assert(snap_now().call.end_reason == XIAOTAI_UI_MEDIA_FAILED && !sub_video);
    /* A failed stream-0 subscription must never reach camera preparation. */
    boot_env(500, 500);
    install_extensions(&g_cloud);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 19, true);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.video && !g_media.prepare_calls && !g_media.start_calls);
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(g_cloud.rtc_sub_audio_calls == 1 && !g_cloud.last_sub_audio_stream);
    assert(!g_media.prepare_calls && !g_media.start_calls && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    boot_env(120, 600);
    install_extensions(&g_cloud);
    view_post(20, snap_now().contacts_generation);
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
    assert(wx_cancel_count == 1);
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED, wx_attempt, 17);
    assert(snap_now().call.end_reason == XIAOTAI_UI_PEER_REJECT);
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    closed_event(g_cloud.last_rtc_gen);
    assert(!g_asm.pump_starts && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 16);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    view_post(XIAOTAI_UI_REJECT, snap_now().call.generation);
    assert(!tone);
    assert(wx_reject_count == 1 && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 17);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 17);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 18);
    assert(wx_reject_count == 2);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(!tone);
    assert(!g_asm.pump_starts);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ENDED, 0, 17);
    assert(xiaotai_lease_idle());
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 19);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 19);
    assert(!tone);
    assert(snap_now().call.end_reason == XIAOTAI_UI_PEER_CANCEL);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 20);
    assert(wait_for_call_state(snap_now().call.generation, XIAOTAI_UI_CALL_IDLE, 1000).call.end_reason ==
           XIAOTAI_UI_RING_TIMEOUT);
    assert(!tone);
    const xiaotai_cloud_service_contact device = {.id = "device"};
    assert(!xiaotai_live_set_contacts(&device, 1));
    view_post(21, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide) && guide.guide);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_cloud.last_dial_peer[0]);

    view_post(22, 0);
    assert(!g_cloud.room_create_calls);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.id = "room", .code = "111111", .assigned = true, .version = 2};
    xiaotai_cloud_service_room_signal sig = {.online_generation = 2, .assignment_version = 2,
        .kind = XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED, .room_id = "room"};
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(!snap_now().room_code[0]);
    sig.online_generation = 1;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(!strcmp(snap_now().room_code, "111111"));
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    xiaotai_ui_room_member_t m;
    assert(snap_now().room_members == 2 && !xiaotai_ui_room_member(snap_now().revision, 1, &m));
    assert(m.speaking && !strcmp(m.name, "B"));
    sig.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED;
    strcpy(sig.room_id, "wrong");
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    strcpy(sig.room_id, "room");
    sig.assignment_version = 1;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    sig.assignment_version = 2;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(xiaotai_lease_idle() && !snap_now().room_members);
    for (unsigned active = 0; active < 2; ++active) {
        boot_env(500, 500);
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        if (active) join_ack();
        closed_event(g_cloud.last_rtc_gen);
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    }
}

static uint64_t ring_from(const char *room)
{
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "peer"};
    live_copy_utf8(sig.room_id, sizeof sig.room_id, room);
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    return snap_now().call.generation;
}

static uint64_t talk_with(const char *room)
{
    const uint64_t gen = ring_from(room);
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    return gen;
}

/* Post without waiting for the workers: the platform is still holding its answer. */
static void post_owner(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
}

static bool wait_until(bool (*done)(void), uint32_t ms)
{
    const int64_t until = xiaotai_time_us() + (int64_t)ms * 1000;
    while (!done()) {
        if (xiaotai_time_us() >= until) return false;
        xiaotai_delay_ms(2U);
    }
    return true;
}

static bool live_flag(const bool *flag)
{
    live_lock_acquire();
    const bool set = *flag;
    live_lock_release();
    return set;
}

static bool call_idle(void) { return snap_now().call.state == XIAOTAI_UI_CALL_IDLE; }
static bool call_talking(void) { return snap_now().call.state == XIAOTAI_UI_CALL_TALKING; }
static bool call_dialing(void) { return snap_now().call.state == XIAOTAI_UI_CALL_DIALING; }
static bool dial_failed(void) { return snap_now().call.end_reason == XIAOTAI_UI_CLOUD_FAILED; }
static bool call_timed_out(void) { return snap_now().call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT; }
static bool ai_active(void) { return snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE; }
static bool view_active(void) { return snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE; }
static bool view_open(void) { return snap_now().view.state != XIAOTAI_UI_SESSION_IDLE; }
static bool room_open(void) { return snap_now().room.state != XIAOTAI_UI_SESSION_IDLE; }
static bool answer_waits(void)
{
    live_lock_acquire();
    const bool waiting = g_live.call.access_retry_gen != 0U;
    live_lock_release();
    return waiting;
}
static bool start_held(void) { return live_flag(&g_live.held_start.active); }
static bool nothing_held(void) { return !start_held(); }
static bool held_invite(void)
{
    live_lock_acquire();
    const bool there = g_live.held_start.item.req.invite.code[0] != '\0';
    live_lock_release();
    return there;
}
static bool listening(void)
{
    live_lock_acquire();
    const bool standby = g_live.view.role == VIEW_STANDBY;
    live_lock_release();
    return standby;
}
static bool guide_shown(void)
{
    live_lock_acquire();
    const bool shown = g_live.guide != 0U;
    live_lock_release();
    return shown;
}
static bool hung_up(void) { return g_cloud.call_hangup_calls != 0U; }
static bool command_sent(void) { return g_cloud.rtc_cmd_calls != 0U; }

static void end_while_platform_waits(enum view_pause point, uint8_t action, uint64_t gen, uint8_t reason)
{
    pause_at = point;
    const int64_t posted = xiaotai_time_us();
    post_owner(action, gen);
    assert(xiaotai_time_us() - posted <= 100000);
    assert(xiaotai_signal_take(&view_entered, 1000U));
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == reason);
}

static void platform_answers(void)
{
    pause_at = VIEW_NONE;
    xiaotai_signal_give(&view_resume);
}

static void boot_call_end(uint32_t answer_ms)
{
    static uint32_t cloud_ctx = 0xC10D5E55U;
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer",
        .peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    boot_env(5000U, answer_ms);
    live_set_video_caps((xiaotai_media_video_capabilities_t){.up_mask = 2});
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&cloud_ctx, &k_fake_cloud_ops);
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK && xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
}

static void finish_call_end(void)
{
    assert(!g_cloud.end_clashes); /* nothing met the slot the notice was in */
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
}

static void test_media_ringtone(void)
{
    /* A failed start owns no generation. Both cancel doubles reject an unowned ID. */
    for (unsigned mix = 0; mix < 2; ++mix) {
        boot_env(5000, 5000);
        xiaotai_live_media_ops_t media = k_fake_media_ops;
        media.prompt_start = unsupported_prompt;
        media.mix_start = unsupported_mix;
        xiaotai_live_set_media(&media);
        if (mix) view_post(XIAOTAI_UI_AI_START, 0);
        const uint64_t gen = talk_with("silent-ring");
        assert(!tone && unsupported_prompts == 1 && unsupported_mixes == mix);
        view_post(XIAOTAI_UI_HANGUP, gen);
        assert(call_idle());
    }

    boot_env(5000, 5000);
    const uint64_t pending = ring_from("failed-start");
    g_media.start_status = XIAOTAI_MEDIA_IO;
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(tone && !mixed_into && g_media.stop_calls == 1);
    view_post(XIAOTAI_UI_REJECT, pending);
    assert(!tone);

    boot_env(150, 500);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    const uint64_t before = last_tone;
    atomic_store(&s_fail_worker_create, true);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    atomic_store(&s_fail_worker_create, false);
    assert(call_idle() && dial_failed() && last_tone == before);

    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
    const uint64_t dial = snap_now().call.generation;
    assert(wait_for_call_state(dial, XIAOTAI_UI_CALL_IDLE, 2000).call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    settle();
    assert(!tone);

    boot_env(5000, 5000);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t room = g_cloud.last_rtc_gen;
    const uint64_t call = ring_from("room-ring");
    assert(tone && mixed_into == room);
    view_post(XIAOTAI_UI_REJECT, call);
    assert(!tone && !g_media.stop_calls && snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_live_reset();

    boot_env(5000, 5000);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t view = g_cloud.last_rtc_gen;
    (void)ring_from("view-ring");
    assert(tone && mixed_into == view);
    const xiaotai_cloud_service_call_signal cancel = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "view-ring"};
    assert(!xiaotai_live_feed_call_signal(&cancel));
    settle();
    assert(!tone && !g_media.stop_calls && snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t next = ring_from("next-ring");
    assert(tone && mixed_into == view);
    closed_event(view);
    settle();
    assert(!mixed_into && tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    assert(snap_now().call.generation == next && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_live_set_media(NULL); /* Cleanup can detach the assembly before reset. */
    xiaotai_live_reset();
    assert(!tone);
}

static void test_device_terminals(void)
{
    static const struct {
        uint8_t state;
        xiaotai_cloud_service_signal_kind kind;
        uint8_t reason;
    } cases[] = {
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_PEER_REJECT},
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_RINGING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_RINGING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_CONNECTING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_CONNECTING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_TALKING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_TALKING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_call_end(5000U);
        const uint8_t state = cases[i].state;
        g_cloud.auto_rtc_connect = state != XIAOTAI_UI_CALL_CONNECTING;
        xiaotai_cloud_service_call_signal sig = {.online_generation = 1U, .kind = cases[i].kind,
                                                .room_id = "out-room-1"};
        if (state == XIAOTAI_UI_CALL_DIALING || state == XIAOTAI_UI_CALL_TALKING) {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_online(true, 2U));
            assert(!xiaotai_live_set_contacts(&peer, 1U));
            settle();
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
            assert(!xiaotai_live_feed_call_signal(&sig)); /* previous online generation */
            sig.online_generation = 2U;
            if (state == XIAOTAI_UI_CALL_TALKING || sig.kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL) {
                xiaotai_cloud_service_call_signal answer = sig;
                answer.kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED;
                assert(!xiaotai_live_feed_call_signal(&answer));
                if (state == XIAOTAI_UI_CALL_TALKING)
                    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
            }
        } else {
            const uint64_t gen = ring_from(sig.room_id);
            assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
            if (state != XIAOTAI_UI_CALL_RINGING) view_post(XIAOTAI_UI_ANSWER, gen);
        }
        if (state != XIAOTAI_UI_CALL_DIALING) {
            xiaotai_cloud_service_call_signal reject = sig;
            reject.kind = XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
            assert(!xiaotai_live_feed_call_signal(&reject));
        }
        xiaotai_cloud_service_call_signal wrong = sig;
        live_copy_utf8(wrong.room_id, sizeof wrong.room_id, "out-room-");
        assert(!xiaotai_live_feed_call_signal(&wrong));
        wrong.room_id[0] = '\0';
        assert(!xiaotai_live_feed_call_signal(&wrong));
        settle();
        assert(snap_now().call.state == state && !snap_now().recent_calls_count);

        assert(!xiaotai_live_feed_call_signal(&sig));
        assert(!xiaotai_live_feed_call_signal(&sig));
        sig.kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED;
        assert(!xiaotai_live_feed_call_signal(&sig));
        settle();
        const xiaotai_ui_snapshot_t end = snap_now();
        assert(!tone);
        assert(end.call.state == XIAOTAI_UI_CALL_IDLE && end.call.end_reason == cases[i].reason);
        assert(end.recent_calls_count == 1U && xiaotai_lease_idle());
        assert(g_cloud.rtc_idle_calls == (state == XIAOTAI_UI_CALL_RINGING ? 0U : 1U));
        assert(g_media.stop_calls == g_media.start_calls && g_media.stop_calls <= 1U);
        assert(g_asm.pump_stops == g_asm.pump_starts && g_asm.pump_stops <= 1U);
        assert(!g_cloud.call_cancel_calls && !g_cloud.call_hangup_calls && !g_cloud.call_reject_calls);
        finish_call_end();
    }
}

static bool dial_completed(void) { return call_idle() || g_cloud.rtc_start_calls != 0U; }

static void test_early_device_terminal(void)
{
    static const struct {
        xiaotai_cloud_service_signal_kind kind;
        uint8_t reason;
    } cases[] = {
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_PEER_REJECT},
        {XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_REASON_NONE},
        {XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_LOCAL_HANGUP},
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_CLOUD_FAILED},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_call_end(5000U);
        const uint8_t reason = cases[i].reason;
        const bool local = reason == XIAOTAI_UI_LOCAL_HANGUP;
        if (reason == XIAOTAI_UI_CLOUD_FAILED) g_cloud.call_request_err = XIAOTAI_FAIL;
        pause_at = CALL_REQUEST;
        post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(xiaotai_signal_take(&view_entered, 1000U));
        const uint64_t gen = snap_now().call.generation;
        xiaotai_cloud_service_call_signal sig = {
            .online_generation = 2U, .kind = cases[i].kind, .room_id = "out-room-1"};
        assert(!xiaotai_live_feed_call_signal(&sig)); /* different online generation */
        sig.online_generation = 1U;
        xiaotai_cloud_service_call_signal other = sig;
        live_copy_utf8(other.room_id, sizeof other.room_id, "out-room-10");
        assert(!xiaotai_live_feed_call_signal(&other));
        if (reason != XIAOTAI_UI_REASON_NONE) {
            /* notify and cmd have already converged to the same public signal. */
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_live_feed_call_signal(&sig));
            sig.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&sig)); /* first reason wins */
            for (unsigned n = 0; n < LIVE_DIAL_END_CAP; ++n)
                assert(!xiaotai_live_feed_call_signal(&other));
        }
        /* Fence the owner while the platform is still blocked, not after it replies. */
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        assert(call_dialing() && !snap_now().recent_calls_count && !g_cloud.rtc_start_calls);
        if (local) {
            post_owner(XIAOTAI_UI_HANGUP, gen);
            assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
        }
        platform_answers();
        assert(wait_until(dial_completed, 1000U));
        assert(!xiaotai_live_wait_workers_idle(1000U));
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        if (reason == XIAOTAI_UI_REASON_NONE) {
            assert(call_dialing() && g_cloud.rtc_start_calls == 1U && !g_cloud.call_cancel_calls);
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(wait_until(call_idle, 1000U));
        } else {
            const xiaotai_ui_snapshot_t end = snap_now();
            assert(end.call.state == XIAOTAI_UI_CALL_IDLE && end.call.end_reason == reason);
            assert(end.recent_calls_count == 1U && xiaotai_lease_idle());
            assert(!g_cloud.rtc_start_calls && !g_cloud.rtc_idle_calls && !g_media.prepare_calls);
            assert(!g_cloud.call_hangup_calls && !g_cloud.call_reject_calls);
            assert(g_cloud.call_cancel_calls == (local ? 1U : 0U));
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
            assert(snap_now().recent_calls_revision == end.recent_calls_revision);
            if (local) {
                /* The fixture reuses the same room. An old pending end cannot kill this dial. */
                post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
                assert(wait_until(dial_completed, 1000U));
                assert(call_dialing() && snap_now().call.generation != gen && g_cloud.rtc_start_calls == 1U);
            }
        }
        finish_call_end();
    }
}

/* Keep HTTP blocked until the owner has ended the old call and accepted a new ring. */
static void test_call_http_races(void)
{
    for (unsigned i = 0; i < 5U; ++i) {
        const bool incoming = i < 3U;
        const bool timeout = i == 2U || i == 4U;
        boot_call_end(timeout ? 150U : 5000U);
        if (timeout && !incoming) {
            live_lock_acquire();
            g_live.config.ring_timeout_ms = 150U;
            live_lock_release();
        }
        pause_at = incoming ? CALL_INFO : CALL_REQUEST;
        if (incoming) post_owner(XIAOTAI_UI_ANSWER, ring_from("old"));
        else post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(xiaotai_signal_take(&view_entered, 1000U));
        const uint64_t old = snap_now().call.generation;
        if (i == 3U) {
            /* The outgoing room is still unknown: two empty IDs must not match. */
            xiaotai_cloud_service_call_signal empty = {.online_generation = 1U};
            empty.kind = XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
            assert(!xiaotai_live_feed_call_signal(&empty));
            empty.kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&empty));
            empty.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&empty));
            assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
            assert(call_dialing() && !snap_now().recent_calls_count);
        }
        if (i == 1U) {
            const xiaotai_cloud_service_call_signal cancel = {
                .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
                .caller_id = "peer", .room_id = "old"};
            assert(!xiaotai_live_feed_call_signal(&cancel));
        } else if (!timeout) {
            post_owner(XIAOTAI_UI_HANGUP, old);
        }
        const uint8_t reason = timeout ? XIAOTAI_UI_ANSWER_TIMEOUT :
                               i == 1U ? XIAOTAI_UI_PEER_CANCEL : XIAOTAI_UI_LOCAL_HANGUP;
        assert(wait_until(call_idle, 1000U) && snap_now().call.end_reason == reason);
        const uint64_t next = ring_from("next");
        assert(next != old);
        if (i == 0U) {
            for (unsigned n = 0; n < 500 && !g_cloud.hangup_waiting && !g_cloud.call_reject_calls; ++n)
                xiaotai_delay_ms(2U);
            assert(g_cloud.info_inflight && g_cloud.hangup_waiting);
            assert(!g_cloud.call_hangup_calls && !g_cloud.call_reject_calls);
        }
        platform_answers();
        settle();
        assert(!g_cloud.rtc_idle_calls);
        assert(!g_cloud.rtc_start_calls && g_cloud.call_cancel_calls == (incoming ? 0U : 1U));
        if (!timeout) {
            assert(!g_cloud.call_reject_calls && g_cloud.call_hangup_calls == (i == 0U ? 1U : 0U));
            if (i == 0U) assert(g_cloud.call_info_calls == 1U && !strcmp(g_cloud.last_hangup_room, "old"));
        }
        assert(snap_now().call.generation == next && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        finish_call_end();
    }
}

static void test_answer_hangup_before_connected(void)
{
    /* The last call still holds its lease and its END notice is in flight. */
    boot_call_end(5000U);
    const uint64_t old = talk_with("previous");
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, old, XIAOTAI_UI_LOCAL_HANGUP);
    const uint64_t next = ring_from("waiting");
    post_owner(XIAOTAI_UI_ANSWER, next);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && live_flag(&g_live.call.lease_retry));
    post_owner(XIAOTAI_UI_HANGUP, next);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    live_lock_acquire();
    assert(g_live.call.notice_count == 2U && g_live_variant.notices[1].lane == LIVE_NOTICE_END);
    assert(!strcmp(g_live_variant.notices[1].room, "waiting"));
    live_lock_release();
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    platform_answers();
    settle();
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_reject_calls == 1U && !g_cloud.call_cancel_calls);
    assert(!strcmp(g_cloud.last_rejected_room, "waiting") && g_cloud.call_info_calls == 1U);
    finish_call_end();

    /* Access is available, but RTC has not reported CONNECTED. */
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    const uint64_t gen = ring_from("connecting");
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING && !snap_now().call.cloud_connected);
    assert(g_cloud.call_info_calls == 1U && g_cloud.rtc_start_calls == 1U);
    assert(!g_cloud.rtc_connect_calls);
    view_post(XIAOTAI_UI_HANGUP, gen);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(g_cloud.call_hangup_calls == 1U && !strcmp(g_cloud.last_hangup_room, "connecting"));
    assert(!g_cloud.call_reject_calls && !g_cloud.call_cancel_calls && g_cloud.rtc_idle_calls == 1U);
    finish_call_end();

    /* #822: the platform accepted connect, but CONNECTED has not reached the owner. */
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    const uint64_t fast = ring_from("fast");
    view_post(XIAOTAI_UI_ANSWER, fast);
    const xiaotai_cloud_service_rtc_event ready = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
    assert(!xiaotai_live_feed_rtc_event(&ready));
    assert(!xiaotai_live_feed_rtc_event(&ready)); /* Duplicate readiness cannot submit a second answer. */
    settle();
    assert(g_cloud.rtc_connect_calls == 1U && !snap_now().call.cloud_connected);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    g_cloud.hangup_busy = 2U;
    post_owner(XIAOTAI_UI_HANGUP, fast);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(wait_until(hung_up, 1000U) && !g_cloud.hangup_busy);
    settle();
    assert(g_cloud.call_hangup_calls == 1U && !g_cloud.call_reject_calls);
    assert(!strcmp(g_cloud.last_hangup_room, "fast"));
    assert(!g_cloud.call_cancel_calls && g_cloud.rtc_idle_calls == 1U);
    finish_call_end();

    boot_env(5000U, 5000U);
    install_extensions(&g_cloud);
    g_cloud.auto_rtc_connect = false;
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 19U, false);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING && !snap_now().call.cloud_connected);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(call_idle() && wx_reject_count == 1U);
    assert(!g_cloud.call_reject_calls && !g_cloud.call_hangup_calls && !g_cloud.call_cancel_calls);
}

/* Ending a call is local first: a platform that is slow to answer may not keep
 * the call on screen, the microphone open, or the next call from ringing. */
static void test_call_end_slow_platform(void)
{
    boot_call_end(5000U);

    /* Hangup: sound stops at once, the call is on record and the next one rings. */
    uint64_t gen = talk_with("slow-1");
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, gen);
    assert(snap_now().call_mic_muted);
    const unsigned stops = g_media.stop_calls, pumps = g_asm.pump_stops;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    assert(g_media.stop_calls == stops + 1U && g_asm.pump_stops == pumps + 1U && !g_cloud.call_hangup_calls);
    xiaotai_ui_snapshot_t s = snap_now();
    xiaotai_ui_recent_call_t last = {0};
    assert(!s.call_mic_muted && s.recent_calls_count == 1U);
    assert(!xiaotai_ui_recent_call(s.recent_calls_revision, 0U, &last));
    assert(last.direction == XIAOTAI_UI_CALL_DIR_INCOMING && last.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    gen = ring_from("slow-2");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t dial_mask = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL) |
        (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDONLY) | (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV);
    assert(!(snap_now().actions & dial_mask));
    /* The platform drops the call token with the old call, so the new one waits
     * for it. The screen shows the answer at once. */
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, gen);
    assert(wait_until(answer_waits, 1000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && g_cloud.call_info_calls == infos);
    g_cloud.call_info_busy_once = true;
    platform_answers();
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_info_calls == infos + 2U);
    assert(snap_now().recent_calls_count == 1U);

    /* Telling a second caller "busy" does not hold up the hangup. */
    g_cloud.call_hangup_calls = 0U;
    pause_at = CALL_REJECT;
    (void)ring_from("slow-3");
    assert(xiaotai_signal_take(&view_entered, 1000U));
    g_cloud.hangup_busy = 2U; /* a passing BUSY is retried, not lost */
    post_owner(XIAOTAI_UI_HANGUP, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(wait_until(hung_up, 1000U) && !g_cloud.call_reject_calls && !g_cloud.hangup_busy);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 1U && g_cloud.call_hangup_calls == 1U);

    /* Reject. */
    gen = ring_from("slow-4");
    end_while_platform_waits(CALL_REJECT, XIAOTAI_UI_REJECT, gen, XIAOTAI_UI_LOCAL_REJECT);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 2U && !strcmp(g_cloud.last_rejected_room, "slow-4"));

    /* Cancel, then dial again: the second call goes out once the first is cancelled. */
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    end_while_platform_waits(CALL_CANCEL, XIAOTAI_UI_HANGUP, snap_now().call.generation, XIAOTAI_UI_LOCAL_HANGUP);
    g_cloud.last_dial_peer[0] = '\0';
    post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_cloud.last_dial_peer[0]);
    platform_answers();
    assert(wait_until(call_dialing, 1000U) && g_cloud.call_cancel_calls == 1U);
    settle(); /* DIALING now precedes the room id needed by the notice worker. */
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));

    /* No room for another stack: the drain timer retries, never the shared worker. */
    atomic_store(&s_fail_notice_create, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_cloud.call_cancel_calls == 1U);
    atomic_store(&s_fail_notice_create, false);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(wait_until(call_dialing, 1000U));
    settle();
    assert(g_cloud.call_cancel_calls == 2U);

    /* Not even for that one: everything on this device goes on, and the platform
     * hears about both calls when memory is back. */
    atomic_store(&s_fail_notice_create, true);
    atomic_store(&s_fail_worker_create, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    gen = ring_from("no-memory");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_REJECT, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    xiaotai_ui_request_t volume = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    volume.value = 30U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().volume_percent == 30U);
    assert(g_cloud.call_cancel_calls == 2U && g_cloud.call_reject_calls == 2U);
    atomic_store(&s_fail_worker_create, false);
    atomic_store(&s_fail_notice_create, false);
    const int64_t until = xiaotai_time_us() + 1000000;
    while ((g_cloud.call_cancel_calls != 3U || g_cloud.call_reject_calls != 3U) && xiaotai_time_us() < until) {
        xiaotai_delay_ms(2U);
    }
    settle();
    assert(g_cloud.call_cancel_calls == 3U && g_cloud.call_reject_calls == 3U);
    assert(!strcmp(g_cloud.last_rejected_room, "no-memory"));

    finish_call_end();
    puts("  [pass] call_end_slow_platform");
}

static void turn_away_slowly(const char *room)
{
    const uint64_t gen = ring_from(room);
    pause_at = CALL_REJECT;
    post_owner(XIAOTAI_UI_REJECT, gen);
    assert(xiaotai_signal_take(&view_entered, 1000U));
}

/* A reject has a slot of its own and leaves the access token alone, so a platform
 * that is slow to take it holds up neither a call nor any other session. */
static void test_call_end_slow_reject(void)
{
    boot_call_end(5000U);
    const uint64_t gen = ring_from("main");
    pause_at = CALL_REJECT;
    (void)ring_from("other-1");
    assert(xiaotai_signal_take(&view_entered, 1000U));
    post_owner(XIAOTAI_UI_ANSWER, gen);
    (void)ring_from("other-2");
    (void)ring_from("other-3");
    assert(wait_until(call_talking, 1000U) && !g_cloud.call_reject_calls);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 3U && !strcmp(g_cloud.last_rejected_room, "other-3"));
    view_post(XIAOTAI_UI_HANGUP, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* AI: the next round, the stop and a new session. */
    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(wait_until(ai_active, 1000U));
    turn_away_slowly("ai-caller");
    g_cloud.rtc_cmd_calls = 0U;
    post_owner(XIAOTAI_UI_AI_SUBMIT, snap_now().ai.generation);
    assert(wait_until(command_sent, 1000U));
    post_owner(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(wait_until(xiaotai_lease_idle, 1000U));
    post_owner(XIAOTAI_UI_AI_START, 0U);
    assert(wait_until(ai_active, 1000U) && g_cloud.call_reject_calls == 3U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    /* Intercom: push to talk. */
    view_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    turn_away_slowly("room-caller");
    g_cloud.rtc_cmd_calls = 0U;
    post_owner(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    assert(wait_until(command_sent, 1000U) && g_cloud.call_reject_calls == 4U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    /* A view. */
    turn_away_slowly("view-caller");
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(wait_until(view_active, 1000U) && g_cloud.call_reject_calls == 5U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(g_cloud.call_reject_calls == 6U);

    finish_call_end();
    puts("  [pass] call_end_slow_reject");
}

static void hang_up_slowly(const char *room)
{
    const uint64_t gen = talk_with(room);
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    g_cloud.last_dial_peer[0] = '\0';
}

static void dial_never_goes_out(void)
{
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!g_cloud.last_dial_peer[0] && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
}

static void stop_drain_timer(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    assert(g_live.drain_timer_id != 0U);
    xiaotai_timer_cancel(g_live.drain_timer_id); /* the id stays, so no other one starts */
    live_lock_release();
}

/* A start that waits for the platform is invisible: it goes out only if nothing
 * else happened since, and never late. */
static void test_call_end_held_start(void)
{
    boot_call_end(5000U);
    const uint64_t book = snap_now().contacts_generation;

    /* A chat started and stopped meanwhile. */
    hang_up_slowly("held-ai");
    post_owner(XIAOTAI_UI_DIAL, book);
    post_owner(XIAOTAI_UI_AI_START, 0);
    post_owner(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    dial_never_goes_out();

    /* Another call came: turned away by the user, or given up by its caller. */
    hang_up_slowly("held-reject");
    post_owner(XIAOTAI_UI_DIAL, book);
    post_owner(XIAOTAI_UI_REJECT, ring_from("held-reject-2"));
    dial_never_goes_out();

    hang_up_slowly("held-cancel");
    post_owner(XIAOTAI_UI_DIAL, book);
    (void)ring_from("held-cancel-2");
    const xiaotai_cloud_service_call_signal gone = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "held-cancel-2", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&gone) == XIAOTAI_OK);
    dial_never_goes_out();

    /* Too late: the user is told instead. */
    hang_up_slowly("held-late");
    post_owner(XIAOTAI_UI_DIAL, book);
    const uint64_t last = snap_now().call.generation;
    live_lock_acquire();
    assert(g_live.held_start.deadline_us - xiaotai_time_us() > 3000000);
    g_live.held_start.deadline_us = xiaotai_time_us() + 50000;
    live_lock_release();
    assert(wait_until(dial_failed, 1000U) && snap_now().call.generation != last);
    dial_never_goes_out();

    /* Without a WeChat contact the shortcut only explains how to add one, at once. */
    hang_up_slowly("held-guide");
    post_owner(XIAOTAI_UI_WECHAT_VIDEO_DIAL, book);
    assert(guide_shown() && !start_held());
    platform_answers();
    settle();

    /* It goes out as soon as the platform has heard, not with the next timer. */
    hang_up_slowly("held-wake");
    post_owner(XIAOTAI_UI_DIAL, book);
    assert(start_held() && xiaotai_run(stop_drain_timer, NULL) == XIAOTAI_OK);
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* Turning the volume is not a change of mind. */
    hang_up_slowly("held-volume");
    post_owner(XIAOTAI_UI_DIAL, book);
    xiaotai_ui_request_t volume = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    volume.value = 30U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    volume = make_req(XIAOTAI_UI_SETTING_SET, 0);
    volume.muted = XIAOTAI_UI_SETTING_VOLUME;
    volume.value = 40U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* The last call cannot give its RTC back yet. The next one is answered on
     * screen and goes on when it can. */
    const uint64_t old = talk_with("held-old");
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.slot_occupied, true);
    atomic_store(&g_cloud.business_held, true);
    post_owner(XIAOTAI_UI_HANGUP, old);
    const uint64_t next = ring_from("held-next");
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, next);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && g_cloud.call_info_calls == infos);
    atomic_store(&g_cloud.business_held, false);
    assert(wait_for_call_state(next, XIAOTAI_UI_CALL_TALKING, 2000U).call.state == XIAOTAI_UI_CALL_TALKING);
    g_cloud.simulate_business_slot = false;

    /* The worker is stuck in a subscription: the platform hears about the hangup all the same. */
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_entered) && !xiaotai_signal_init(&g_cloud.sub_audio_release));
    view_post(XIAOTAI_UI_HANGUP, next);
    g_cloud.sub_audio_sigs_ready = g_cloud.block_sub_audio = true;
    const uint64_t busy = ring_from("held-subscribing");
    post_owner(XIAOTAI_UI_ANSWER, busy);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));
    assert(snap_now().call.cloud_connected && snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    const unsigned rejects_before = g_cloud.call_reject_calls;
    g_cloud.block_sub_audio = false;
    g_cloud.call_hangup_calls = 0U;
    post_owner(XIAOTAI_UI_HANGUP, busy);
    assert(wait_until(hung_up, 1000U));
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_reject_calls == rejects_before);
    const uint64_t behind = ring_from("held-behind");
    post_owner(XIAOTAI_UI_ANSWER, behind);
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    assert(wait_for_call_state(behind, XIAOTAI_UI_CALL_TALKING, 2000U).call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, behind);

    /* A view does not open while the worker is in there, so it waits for that, too. */
    g_cloud.block_sub_audio = true;
    const uint64_t stuck = ring_from("held-view");
    post_owner(XIAOTAI_UI_ANSWER, stuck);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));
    g_cloud.block_sub_audio = false;
    g_cloud.call_hangup_calls = 0U;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, stuck, XIAOTAI_UI_LOCAL_HANGUP);
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0);
    platform_answers();
    assert(wait_until(hung_up, 1000U));
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(!view_open());
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    assert(wait_until(view_active, 1000U));
    settle();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    const uint64_t again = talk_with("held-again");
    g_cloud.sub_audio_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);

    /* AI shows at once that it connects, and asks for access after the notice. */
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, again, XIAOTAI_UI_LOCAL_HANGUP);
    const unsigned accesses = g_cloud.ai_access_calls;
    post_owner(XIAOTAI_UI_AI_START, 0);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING && g_cloud.ai_access_calls == accesses);
    platform_answers();
    assert(wait_until(ai_active, 2000U) && snap_now().last_failures == 0U);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    /* The Wi-Fi goes: whatever waited is gone, and a dial says that it failed. */
    hang_up_slowly("held-wifi");
    post_owner(XIAOTAI_UI_DIAL, book);
    assert(start_held() && !dial_failed());
    g_asm.net.online = false;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(wait_until(dial_failed, 1000U) && nothing_held());
    g_asm.net.online = true;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK && !xiaotai_live_set_online(true, 1U));
    dial_never_goes_out();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* And a new login. */
    hang_up_slowly("held-offline");
    const unsigned rooms = g_cloud.room_create_calls + g_cloud.room_join_calls;
    xiaotai_ui_request_t invited = make_req(XIAOTAI_UI_ROOM_JOIN_INVITE, 0);
    memcpy(invited.invite.code, "654321", 7);
    assert(xiaotai_ui_post(&invited) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    assert(start_held() && held_invite());
    assert(!xiaotai_live_set_online(false, 0U) && !held_invite() && !xiaotai_live_set_online(true, 2U));
    assert(wait_until(nothing_held, 1000U));
    dial_never_goes_out();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_create_calls + g_cloud.room_join_calls == rooms);

    /* A reset does not sit out the BUSY retries. */
    assert(!xiaotai_live_set_online(false, 0U) && !xiaotai_live_set_online(true, 1U));
    const uint64_t final = talk_with("held-reset");
    g_cloud.hangup_busy = 1000000U;
    post_owner(XIAOTAI_UI_HANGUP, final);
    atomic_store(&g_p0_3_reset_done, false);
    const int64_t from = xiaotai_time_us();
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "held_reset", .entry = p0_3_reset_thread, .arg = NULL,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() - from < 3000000) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() - from < 1000000);

    finish_call_end();
    puts("  [pass] call_end_held_start");
}

/* The next call is answered on screen while the platform still hears about the
 * last one. It can end there like any other call. */
static void test_call_end_next_call(void)
{
    boot_call_end(400U);

    /* Given up by its caller. */
    hang_up_slowly("next-cancel");
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, ring_from("next-cancel-2"));
    assert(wait_until(answer_waits, 1000U));
    const xiaotai_cloud_service_call_signal gone = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "next-cancel-2", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&gone) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && snap_now().call.end_reason == XIAOTAI_UI_PEER_CANCEL);
    platform_answers();
    settle();
    assert(g_cloud.call_info_calls == infos && !answer_waits());

    /* The platform takes too long. */
    hang_up_slowly("next-late");
    const unsigned late_infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, ring_from("next-late-2"));
    assert(wait_until(call_timed_out, 1500U));
    platform_answers();
    settle();
    assert(g_cloud.call_info_calls == late_infos && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* A third caller is turned away, and the second one gets through. */
    hang_up_slowly("next-third");
    const uint64_t second = ring_from("next-second");
    post_owner(XIAOTAI_UI_ANSWER, second);
    const unsigned rejects = g_cloud.call_reject_calls;
    (void)ring_from("next-third-2");
    assert(snap_now().call.generation == second && snap_now().call.busy_rejects == 1U);
    platform_answers();
    assert(wait_for_call_state(second, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.call_reject_calls == rejects + 1U && !strcmp(g_cloud.last_rejected_room, "next-third-2"));
    view_post(XIAOTAI_UI_HANGUP, second);

    finish_call_end();
    puts("  [pass] call_end_next_call");
}

/* The last call holds the link until its RTC is closed, and that can come after the
 * platform has answered. Every start waits for it, pressed before or after. */
static void test_call_end_link_still_held(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_AI_START,  XIAOTAI_UI_DIAL,      XIAOTAI_UI_VIDEO_DIAL,
                                      XIAOTAI_UI_VIEW_OPEN, XIAOTAI_UI_ROOM_JOIN, XIAOTAI_UI_ROOM_CREATE_OPEN};
    for (unsigned i = 0U; i < 2U * sizeof actions; ++i) {
        const uint8_t action = actions[i / 2U];
        const bool after = i % 2U;
        printf("  start action=%u %s the platform answered\n", (unsigned)action, after ? "after" : "before");
        fflush(stdout);
        boot_call_end(5000U);
        const uint64_t arg = action == XIAOTAI_UI_DIAL || action == XIAOTAI_UI_VIDEO_DIAL
                                 ? snap_now().contacts_generation : 0U;
        g_cloud.simulate_business_slot = true;
        const uint64_t gen = talk_with("link-held");
        atomic_store(&g_cloud.business_held, true); /* closing the RTC meets BUSY */
        end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
        if (!after) post_owner(action, arg);
        platform_answers();
        assert(wait_until(hung_up, 1000U));
        assert(xiaotai_live_wait_workers_idle(1000U) == XIAOTAI_OK);
        if (after) post_owner(action, arg);
        xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
        assert(snap_now().last_failures == 0U && snap_now().call.generation == gen);
        atomic_store(&g_cloud.business_held, false);
        assert(wait_until(action == XIAOTAI_UI_AI_START    ? ai_active
                          : action == XIAOTAI_UI_VIEW_OPEN ? view_active
                          : arg                            ? call_dialing
                                                           : room_open, 1500U));
        assert(snap_now().last_failures == 0U);
        finish_call_end();
    }
    puts("  [pass] call_end_link_still_held");
}

static void hang_up_unwatched(uint64_t gen)
{
    g_cloud.auto_rtc_connect = false; /* the listener finds no viewer */
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!listening());
}

/* A bound device listens for viewers when no session is open. After a call that
 * comes second to the platform hearing about it, and to what the user asks next. */
static void test_call_end_while_listening(void)
{
    const xiaotai_ui_binding_t bound = {.state = (uint8_t)XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    assert(listening());

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-again"));
    const unsigned starts = g_cloud.rtc_start_calls;
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(!listening() && g_cloud.rtc_start_calls == starts);
    platform_answers();
    assert(wait_until(listening, 1000U));

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-dial"));
    g_cloud.last_dial_peer[0] = '\0';
    post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(!g_cloud.last_dial_peer[0]);
    platform_answers();
    assert(wait_until(call_dialing, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer") && !listening());
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(wait_until(listening, 1000U));

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-answer"));
    const uint64_t next = ring_from("listen-next");
    post_owner(XIAOTAI_UI_ANSWER, next);
    g_cloud.auto_rtc_connect = true;
    platform_answers();
    assert(wait_for_call_state(next, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);

    hang_up_unwatched(next);
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(!view_open());
    platform_answers();
    assert(wait_until(view_open, 1000U));
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(wait_until(listening, 1000U));

    finish_call_end();
    puts("  [pass] call_end_while_listening");
}

static atomic_uint s_system_runs;

static xiaotai_err_t system_runs(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&s_system_runs, 1U);
    return XIAOTAI_OK;
}

static bool system_ran(void) { return atomic_load(&s_system_runs) != 0U; }

static void boot_system_action(void)
{
    const xiaotai_live_system_hooks_t hooks = {.reprovision = system_runs, .factory_reset = system_runs};
    boot_call_end(5000U);
    xiaotai_live_set_system_hooks(&hooks);
    atomic_store(&s_system_runs, 0U);
}

static void owner_timer(void *ctx)
{
    uint32_t timer;
    assert(!xiaotai_timer_start(10U, on_settled, ctx, &timer));
}

static void wx_during_http(uint8_t kind, uint64_t ref)
{
    xiaotai_cloud_service_voip_signal sig = {.online_gen = 1, .kind = kind, .ref = {{1, ref}}};
    assert(!xiaotai_run(wx_job, &sig));
    assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 500));
}

static void test_reject_overlap(void)
{
    for (unsigned cancel = 0; cancel < 2; ++cancel) {
        boot_system_action();
        install_extensions(&g_cloud);
        rejected_refs = 0U;
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 70);
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 71);
        assert(xiaotai_signal_take(&view_entered, 1000));
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 72);
        /* Cloud releases A before HTTP returns to live, with or without a terminal signal. */
        if (cancel) wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 71);
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 73);
        xiaotai_signal_give(&view_resume);
        settle();
        assert(rejected_refs == 7U && wx_reject_count == 3U);
        finish_call_end();
    }
}

static void test_reject_deadline(void)
{
    boot_system_action();
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 70);
    reject_busy = 10000U;
    wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 72);
    live_lock_acquire();
    assert(g_live.call.notice_running[LIVE_NOTICE_REJECT] && !g_live.drain_timer_id);
    assert(g_sess.reject_pending[0].session && g_sess.reject_deadline_us[0] > xiaotai_time_us());
    g_sess.reject_deadline_us[0] = xiaotai_time_us() - 1;
    live_lock_release();
    assert(!xiaotai_live_wait_workers_idle(1000U));
    live_lock_acquire();
    assert(!live_sess_has_voip_rejection_locked() && !wx_reject_count);
    live_lock_release();
    reject_busy = 0;
    finish_call_end();
}

static void test_reject_system(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_FACTORY_RESET, XIAOTAI_UI_REPROVISION};
    for (unsigned i = 0; i < sizeof actions; ++i) {
        boot_system_action();
        install_extensions(&g_cloud);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 71);
        /* Reprovision becomes available once the local ring has closed. */
        if (actions[i] == XIAOTAI_UI_REPROVISION)
            post_owner(XIAOTAI_UI_REJECT, snap_now().call.generation);
        post_owner(actions[i], 0U);
        assert(xiaotai_signal_take(&view_entered, 1000));
        assert(!xiaotai_run(owner_timer, NULL) && xiaotai_signal_take(&s_settled, 500));
        assert(!system_ran());
        xiaotai_signal_give(&view_resume);
        assert(wait_until(system_ran, 1000U) && wx_reject_count == 1U);
        finish_call_end();
    }
}

/* Setting up the network again and a factory reset let the platform hear first,
 * for as long as they wait for anything else, and end a running call for it, too. */
static void test_call_end_system_action(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_REPROVISION, XIAOTAI_UI_FACTORY_RESET};
    for (unsigned i = 0U; i < sizeof actions; ++i) {
        boot_system_action();
        hang_up_slowly("system-1");
        post_owner(actions[i], 0U);
        /* A caller meanwhile is turned away without waiting for either. */
        (void)ring_from("system-2");
        const int64_t until = xiaotai_time_us() + 1000000;
        while (!g_cloud.call_reject_calls && xiaotai_time_us() < until) xiaotai_delay_ms(2U);
        assert(g_cloud.call_reject_calls == 1U);
        xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
        assert(!system_ran() && !g_cloud.call_hangup_calls);
        platform_answers();
        assert(wait_until(system_ran, 1000U) && g_cloud.call_hangup_calls == 1U);
        finish_call_end();

        /* The platform never answers. */
        boot_system_action();
        hang_up_slowly("system-3");
        post_owner(actions[i], 0U);
        live_lock_acquire();
        assert(g_live.sys_pending_deadline_us - xiaotai_time_us() < 3000000);
        g_live.sys_pending_deadline_us = xiaotai_time_us() + 100000;
        live_lock_release();
        assert(wait_until(system_ran, 1000U) && !g_cloud.call_hangup_calls);
        platform_answers();
        finish_call_end();
    }

    /* A factory reset in the middle of a call. */
    boot_system_action();
    (void)talk_with("system-talking");
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_hangup_calls == 1U);
    finish_call_end();

    boot_system_action();
    (void)ring_from("system-ringing");
    end_while_platform_waits(CALL_REJECT, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_REJECT);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_reject_calls == 1U);
    finish_call_end();

    boot_system_action();
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(call_dialing());
    end_while_platform_waits(CALL_CANCEL, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_cancel_calls == 1U);
    finish_call_end();
    puts("  [pass] call_end_system_action");
}

static void test_drain_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    uint32_t *mock_ctx = (uint32_t *)malloc(sizeof *mock_ctx);
    assert(mock_ctx != NULL);
    *mock_ctx = 0xC10D5E55U;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)mock_ctx, &k_fake_cloud_ops);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&reset_entered) == XIAOTAI_OK);
    if (point == VIEW_DRAIN) {
        g_media.check_view = true;
        g_cloud.busy_once = true;
        g_media.start_status = XIAOTAI_MEDIA_IO;
        const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
        assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    } else if (point == WX_REJECT) {
        install_extensions(mock_ctx);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 31);
        reject_busy = 1;
        static const xiaotai_cloud_service_voip_signal second = {
            .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 32}}};
        assert(!xiaotai_run(wx_job, (void *)&second));
    } else if (point == WX_DIAL || point == WX_CANCEL || point == ROOM_SYNC) {
        install_extensions(mock_ctx);
        xiaotai_ui_request_t req = make_req(20, snap_now().contacts_generation);
        if (point == ROOM_SYNC) req = make_req(22, 0);
        if (point == WX_CANCEL) {
            view_post(20, req.generation);
            assert(!xiaotai_live_set_online(false, 0));
            cancel_busy = 1;
            req = make_req(XIAOTAI_UI_HANGUP, wx_attempt);
        }
        assert(!xiaotai_ui_post(&req));
    } else if (point == CALL_INFO) {
        post_owner(XIAOTAI_UI_ANSWER, ring_from("reset"));
    } else if (point == CALL_REQUEST || point == CALL_CANCEL) {
        const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
        assert(!xiaotai_live_set_contacts(&peer, 1));
        settle();
        if (point == CALL_REQUEST) post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        else view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    } else {
        g_cloud.simulate_business_slot = true;
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        join_ack();
        assert(g_cloud.renewing && atomic_load(&g_cloud.slot_occupied));
        uint64_t gen = snap_now().room.generation;
        if (point == ROOM_PTT) {
            xiaotai_ui_request_t talk = make_req(XIAOTAI_UI_ROOM_TALK, gen);
            assert(!xiaotai_ui_post(&talk));
            assert(xiaotai_signal_take(&view_entered, 2000));
        }
        xiaotai_ui_request_t leave = make_req(XIAOTAI_UI_ROOM_LEAVE, gen);
        assert(!xiaotai_ui_post(&leave));
    }
    if (point != ROOM_PTT) assert(xiaotai_signal_take(&view_entered, 2000));
    if (point == WX_REJECT) {
        /* HTTP is paused after a BUSY retry. The owner must still dispatch jobs. */
        assert(!xiaotai_run(on_settled, NULL));
        assert(xiaotai_signal_take(&s_settled, 500));
        assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_ERR_BUSY);
    }
    if (point == ROOM_LEAVE) {
        const uint64_t mask = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN) |
            (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        assert(!(snap_now().actions & mask));
    }
    if (point == CALL_CANCEL) {
        /* Waits for the cancel, and must not outlive the reset. */
        g_cloud.last_dial_peer[0] = '\0';
        const xiaotai_ui_request_t again = make_req(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(!xiaotai_ui_post(&again));
    }
    if (point == ROOM_PTT || point == ROOM_LEAVE) {
        const int64_t until = xiaotai_time_us() + 1200000;
        while (!atomic_load(&g_cloud.idle_seq) && xiaotai_time_us() < until) xiaotai_delay_ms(2);
        assert(atomic_load(&g_cloud.idle_seq) && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    }

    atomic_store(&g_p0_3_reset_done, false);
    drain_reset_arg_t rarg = {.entered = &reset_entered, .cloud_ctx = mock_ctx};
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "drain_reset", .entry = drain_reset_thread, .arg = &rarg,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&reset_entered, 2000));
    xiaotai_delay_ms(30);
    const bool early = atomic_load(&g_p0_3_reset_done);
    const unsigned idle_while_paused = atomic_load(&g_cloud.idle_seq);
    xiaotai_signal_give(&view_resume);

    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    xiaotai_delay_ms(120);
    settle();
    fprintf(stderr, "view drain reset early=%d paused_idle=%u final_idle=%u media=%u\n",
            early, idle_while_paused, atomic_load(&g_cloud.idle_seq), g_media.stop_calls);
    assert(!early && xiaotai_lease_idle());
    if (point == VIEW_DRAIN) {
        assert(idle_while_paused == 2U && atomic_load(&g_cloud.idle_seq) == 2U && g_media.stop_calls == 1U);
    } else if (point == CALL_INFO || point == CALL_REQUEST) {
        assert(!g_cloud.rtc_start_calls && g_cloud.call_cancel_calls == (point == CALL_REQUEST ? 1U : 0U));
    } else if (point == CALL_CANCEL) {
        assert(g_cloud.call_cancel_calls == 1 && !g_cloud.last_dial_peer[0]);
    } else if (point == WX_DIAL || point == WX_CANCEL || point == ROOM_SYNC) {
        assert(!g_cloud.room_create_calls);
    } else if (point == WX_REJECT) {
        assert(wx_reject_count == 2 && !valid_invite);
    } else {
        assert(g_cloud.left_calls == 1 && g_cloud.room_leave_calls == 1 && !g_cloud.renewing);
        assert(!atomic_load(&g_cloud.slot_occupied));
    }
    xiaotai_signal_deinit(&reset_entered);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    pause_at = VIEW_NONE;
}

static void test_room_busy_retry_without_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    uint32_t *mock_ctx = (uint32_t *)malloc(sizeof *mock_ctx);
    assert(mock_ctx != NULL);
    *mock_ctx = 0xC10D5E55U;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)mock_ctx, &k_fake_cloud_ops);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    g_cloud.simulate_business_slot = true;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    assert(g_cloud.renewing && atomic_load(&g_cloud.slot_occupied));
    const uint64_t gen = snap_now().room.generation;
    if (point == ROOM_PTT) {
        xiaotai_ui_request_t talk = make_req(XIAOTAI_UI_ROOM_TALK, gen);
        assert(!xiaotai_ui_post(&talk));
        assert(xiaotai_signal_take(&view_entered, 2000));
    }
    xiaotai_ui_request_t leave = make_req(XIAOTAI_UI_ROOM_LEAVE, gen);
    assert(!xiaotai_ui_post(&leave));
    if (point != ROOM_PTT) assert(xiaotai_signal_take(&view_entered, 2000));

    const int64_t until = xiaotai_time_us() + 1200000;
    while (!atomic_load(&g_cloud.idle_seq) && xiaotai_time_us() < until) xiaotai_delay_ms(2);
    assert(atomic_load(&g_cloud.idle_seq) && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.left_calls == 0 && g_cloud.room_leave_calls == 0 && g_cloud.renewing);
    assert(atomic_load(&g_cloud.slot_occupied));

    xiaotai_signal_give(&view_resume);
    const int64_t dl = xiaotai_time_us() + 1500000;
    while ((atomic_load(&g_cloud.slot_occupied) || g_cloud.renewing ||
            g_cloud.left_calls < 1 || g_cloud.room_leave_calls < 1) &&
           xiaotai_time_us() < dl) {
        xiaotai_delay_ms(5);
    }
    settle();
    assert(g_cloud.left_calls == 1 && g_cloud.room_leave_calls == 1 && !g_cloud.renewing);
    assert(!atomic_load(&g_cloud.slot_occupied));

    /* Subsequent room join must succeed cleanly once drained. */
    pause_at = VIEW_NONE;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.renewing);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && !g_cloud.renewing);
    assert(!atomic_load(&g_cloud.slot_occupied));

    xiaotai_live_reset();
    free(mock_ctx);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
}

static void test_view_frames(void)
{
    view_devices_init();
    view_reset_media_stats();
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_pump_t pump;
    assert(xiaotai_net_live_pump_get(&pump) == XIAOTAI_OK);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump) == XIAOTAI_OK);
    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    memset(&g_cloud, 0, sizeof g_cloud);
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &k_fake_cloud_ops);
    const xiaotai_live_media_ops_t media = xiaotai_live_media_ops_production();
    xiaotai_live_set_media(&media);
    assert(reg_module_init() == XIAOTAI_OK);
    xiaotai_ui_request_t vol = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    vol.value = 80U;
    vol.muted = 0U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    settle();

    for (unsigned i = 0; i < 2; ++i) {
        if (i) view_use_jpeg();
        const unsigned sub_before = g_cloud.rtc_sub_audio_calls;
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
        view_assert_inactive(g_cloud.last_rtc_gen);
        assert(view_video_frames() == 0);
        view_connected(g_cloud.last_rtc_gen);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        assert(g_cloud.rtc_sub_audio_calls == sub_before + 1U);
        assert(g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

        /* Inject real 8kHz G.711 A-law downlink frames (0x80 decodes to non-zero PCM16). */
        const unsigned writes_before = view_speaker_writes();
        const unsigned nonzero_before = view_speaker_nonzero_pcm();
        assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
        assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);

        const int64_t deadline = xiaotai_time_us() + 2000000;
        while ((view_video_frames() < 3 || view_audio_frames() < 1 ||
                view_speaker_writes() < writes_before + 2U ||
                view_speaker_nonzero_pcm() <= nonzero_before) &&
               xiaotai_time_us() < deadline) {
            xiaotai_delay_ms(5);
        }
        fprintf(stderr, "view %s before=0 active=%u audio_up=%u spk_writes=%u spk_nz=%u\n",
                i ? "MJPEG" : "H264", view_video_frames(), view_audio_frames(),
                view_speaker_writes(), view_speaker_nonzero_pcm());
        assert(view_video_frames() >= 3 && view_audio_frames() >= 1);
        assert(view_speaker_writes() >= writes_before + 2U && view_speaker_nonzero_pcm() > nonzero_before);
        assert(view_speaker_enabled() && !view_speaker_muted() && view_speaker_volume() == 80U);

        /* Mute and unmute mid-session without crashing or disrupting video/uplink audio. */
        if (i == 0) {
            vol.value = 80U;
            vol.muted = 1U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
            const unsigned w_mute = view_speaker_writes();
            assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
            const int64_t m_dl = xiaotai_time_us() + 1000000;
            while (view_speaker_writes() <= w_mute && xiaotai_time_us() < m_dl) xiaotai_delay_ms(5);
            assert(view_speaker_writes() > w_mute && view_speaker_muted() && view_speaker_volume() == 0U);

            vol.value = 70U;
            vol.muted = 0U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
            const unsigned w_unmute = view_speaker_writes();
            assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
            const int64_t u_dl = xiaotai_time_us() + 1000000;
            while (view_speaker_writes() <= w_unmute && xiaotai_time_us() < u_dl) xiaotai_delay_ms(5);
            assert(view_speaker_writes() > w_unmute && !view_speaker_muted() && view_speaker_volume() == 70U);
            vol.value = 80U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
        }

        view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
        assert(g_cloud.rtc_sub_audio_calls == sub_before + 2U);
        assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
        assert(!view_speaker_enabled() && view_speaker_opens() == view_speaker_closes());
        view_assert_inactive(g_cloud.last_rtc_gen);
        unsigned stopped = view_video_frames();
        unsigned spk_stopped = view_speaker_writes();
        xiaotai_delay_ms(80);
        assert(view_video_frames() == stopped && view_speaker_writes() == spk_stopped);
        fprintf(stderr, "view %s after stop delta=0\n", i ? "MJPEG" : "H264");
    }

    /* Hardware without speaker / playback capability disabled: safe degradation
     * preserves live_view video + uplink audio without claiming AUDIO_OUT or subscribing 14. */
    view_set_speaker_present(false);
    live_set_view_playback_capable(false);
    const unsigned sub_no_spk = g_cloud.rtc_sub_audio_calls;
    const unsigned opens_no_spk = view_speaker_opens();
    const unsigned vid_no_spk = view_video_frames();
    const unsigned aud_no_spk = view_audio_frames();
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert((view_resources & XIAOTAI_RESOURCE_AUDIO_OUT) == 0U);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == sub_no_spk);
    assert(view_speaker_opens() == opens_no_spk);
    /* Stray downlink PCMA must be cleanly rejected (INACTIVE), never crash. */
    assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 2 /* XIAOTAI_FRAME_INACTIVE */);
    const int64_t ns_dl = xiaotai_time_us() + 2000000;
    while ((view_video_frames() < vid_no_spk + 3U || view_audio_frames() < aud_no_spk + 1U) &&
           xiaotai_time_us() < ns_dl) {
        xiaotai_delay_ms(5);
    }
    assert(view_video_frames() >= vid_no_spk + 3U && view_audio_frames() >= aud_no_spk + 1U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_sub_audio_calls == sub_no_spk);
    view_set_speaker_present(true);
    live_set_view_playback_capable(true);
}

static void test_failed_dial_target(void)
{
    boot_env(5000, 5000);
    xiaotai_cloud_service_contact contact = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-a", .name = "Kitchen",
    };
    contact.peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    live_set_video_caps((xiaotai_media_video_capabilities_t){.up_mask = 2});
    g_cloud.call_request_err = XIAOTAI_FAIL;
    assert(!xiaotai_live_set_contacts(&contact, 1U));
    view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t first = snap_now();
    assert(first.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(!strcmp(first.call.peer, "Kitchen") && first.call.video && !first.call_is_wechat);
    contact.name[0] = 0;
    strcpy(contact.id, "dev-b");
    assert(!xiaotai_live_set_contacts(&contact, 1U));
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t second = snap_now();
    assert(first.call.generation != second.call.generation && !second.call.video);
    assert(!strcmp(second.call.peer, "dev-b"));
    live_set_video_caps((xiaotai_media_video_capabilities_t){0});
    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!snap_now().call.video);
}

static void test_call_memory_flag(void)
{
    boot_env(5000, 5000);
    for (unsigned i = 0; i < 4; ++i) {
        g_media.prepare_status = i == 0U ? XIAOTAI_MEDIA_NO_MEMORY :
                                 i == 3U ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
        g_asm.pump_start_err = i == 1U ? XIAOTAI_ERR_NO_MEM : XIAOTAI_OK;
        g_cloud.call_info_err = i == 2U ? XIAOTAI_FAIL : XIAOTAI_OK;
        xiaotai_cloud_service_call_signal ring = {
            .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
            .room_id = "memory-0", .caller_id = "peer",
        };
        ring.room_id[7] += i;
        assert(!xiaotai_live_feed_call_signal(&ring));
        settle();
        const uint64_t gen = snap_now().call.generation;
        view_post(XIAOTAI_UI_ANSWER, gen);
        const xiaotai_ui_snapshot_t s = wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 2000U);
        assert(s.call.end_reason == (i == 2U ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_MEDIA_FAILED));
        assert(s.no_memory == (i < 2U));
        if (i == 0U) {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_contacts(&peer, 1U));
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            const xiaotai_ui_snapshot_t dial = snap_now();
            assert(dial.call.state == XIAOTAI_UI_CALL_DIALING && !dial.no_memory);
            view_post(XIAOTAI_UI_HANGUP, dial.call.generation);
            assert(snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP && !snap_now().no_memory);
        }
    }
}

static unsigned rejected_outputs;

static xiaotai_media_status_t reject_output(unsigned percent, bool muted)
{
    ++rejected_outputs;
    (void)percent;
    (void)muted;
    return XIAOTAI_MEDIA_IO;
}

static xiaotai_err_t load_output(const char *key, int32_t fallback, int32_t *value)
{
    (void)fallback;
    if (!strcmp(key, "volume")) *value = 17;
    else if (!strcmp(key, "muted")) *value = 1;
    else return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_OK;
}

static void test_rejected_output(void)
{
    boot_env(5000, 5000);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.set_output = reject_output;
    xiaotai_live_set_media(&media);
    const xiaotai_ui_snapshot_t initial = snap_now();
    rejected_outputs = 0;
    assert(live_restore_settings(XIAOTAI_NEED_AUDIO_OUT, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!live_restore_settings(XIAOTAI_NEED_AUDIO_OUT, load_output));
    assert(rejected_outputs == 1);
    const xiaotai_ui_snapshot_t restored = snap_now();
    xiaotai_ui_settings_view_t settings;
    assert(!xiaotai_ui_settings_view(restored.settings_revision, &settings));
    assert(restored.volume_percent == initial.volume_percent && restored.muted == initial.muted);
    assert(settings.volume_percent == initial.volume_percent && settings.speaker_enabled == !initial.muted);
    const uint8_t keys[] = {0U, XIAOTAI_UI_SETTING_VOLUME, XIAOTAI_UI_SETTING_SPEAKER_ENABLED};
    for (unsigned i = 0; i < sizeof keys; ++i) {
        const xiaotai_ui_snapshot_t before = snap_now();
        xiaotai_ui_request_t req = make_req(i ? XIAOTAI_UI_SETTING_SET : XIAOTAI_UI_SET_OUTPUT, 0);
        req.value = i == 2U ? before.muted : (before.volume_percent + 1U) % 100U;
        req.muted = i ? keys[i] : !before.muted;
        assert(!xiaotai_ui_post(&req));
        settle();
        const xiaotai_ui_snapshot_t after = snap_now();
        assert(after.volume_percent == before.volume_percent && after.muted == before.muted);
        assert(after.revision > before.revision && after.settings_revision > before.settings_revision);
    }
}

static void test_rejected_session_start(void)
{
    boot_env(5000, 5000);
    atomic_store(&refuse_foreground, true);
    const unsigned before = snap_now().last_failures;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().last_failures == before + 1U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().last_failures == before + 2U);
    atomic_store(&refuse_foreground, false);
}

static void test_view_start(void)
{
    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    g_media.check_view = true;
    for (unsigned i = 0; i < 2; ++i) {
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        const uint64_t rtc = g_cloud.last_rtc_gen;
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (i) view_connected(rtc - 1);
        assert(g_media.prepare_calls == i);
        view_connected(rtc);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        view_connected(rtc);
        view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
        view_connected(rtc);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
        assert(g_media.prepare_calls == i + 1 && g_media.start_calls == i + 1 && g_media.stop_calls == i + 1);
        assert(g_asm.pump_starts == i + 1 && g_asm.pump_stops == i + 1 && g_cloud.rtc_idle_calls == i + 1);
    }

    enum { NO_MEDIA, NO_PUMP, PREPARE, START, PUMP };
    for (int stage = NO_MEDIA; stage <= PUMP; ++stage) {
        boot_env(300, 300);
        g_media.check_view = true;
        if (stage == NO_MEDIA) xiaotai_live_set_media(NULL);
        if (stage == NO_PUMP) xiaotai_live_set_assembly(NULL);
        if (stage == PREPARE) g_media.prepare_status = XIAOTAI_MEDIA_NO_MEMORY;
        if (stage == START) g_media.start_status = XIAOTAI_MEDIA_BUSY;
        if (stage == PUMP) g_asm.pump_start_err = XIAOTAI_ERR_NO_MEM;
        g_media.stop_status = XIAOTAI_MEDIA_TIMEOUT;
        g_cloud.rtc_idle_err = XIAOTAI_FAIL;
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.view.state == XIAOTAI_UI_SESSION_IDLE && !s.view_video && !s.view.elapsed_s);
        assert(xiaotai_lease_idle() && g_cloud.rtc_idle_calls == (stage != NO_MEDIA));
        assert(g_media.prepare_calls == (stage >= PREPARE) && g_media.start_calls == (stage >= START));
        assert(g_media.stop_calls == (stage >= START) && g_asm.pump_starts == (stage == PUMP));
        xiaotai_live_diagnostics_t d;
        xiaotai_live_get_diagnostics(&d);
        assert(d.media_failures == 1 && d.last_media_failed_generation == s.view.generation);
        assert(d.original_media_status == (stage == PREPARE ? XIAOTAI_MEDIA_NO_MEMORY :
               stage == START ? XIAOTAI_MEDIA_BUSY : stage == NO_MEDIA ? XIAOTAI_MEDIA_UNSUPPORTED : XIAOTAI_MEDIA_IO));
        assert(d.cleanup_media_status == (stage >= START ? XIAOTAI_MEDIA_TIMEOUT : XIAOTAI_MEDIA_OK));
        assert(d.cleanup_cloud_err == (stage == NO_MEDIA ? XIAOTAI_OK : XIAOTAI_FAIL));
        assert(d.cleanup_pump_err == (stage == PUMP ? XIAOTAI_ERR_NO_MEM :
               stage == NO_PUMP ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK));
    }

    boot_env(300, 300);
    g_media.check_view = true;
    g_cloud.busy_once = true;
    g_media.start_status = XIAOTAI_MEDIA_IO;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    xiaotai_delay_ms(250);
    settle();
    xiaotai_live_diagnostics_t drain;
    xiaotai_live_get_diagnostics(&drain);
    assert(drain.original_media_status == XIAOTAI_MEDIA_IO && drain.cleanup_cloud_err == XIAOTAI_ERR_BUSY);
    assert(g_cloud.rtc_idle_calls == 2 && g_media.stop_calls == 1 && xiaotai_lease_idle());

    boot_env(300, 300);
    g_media.check_view = true;
    g_media.revoke_in_start = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_starts == 0 && g_cloud.rtc_idle_calls == 1);
    g_media.revoke_in_start = false;
    g_media.check_view = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);

    boot_env(300, 300);
    g_media.check_view = true;
    g_media.end_in_pump = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 1);
    g_media.end_in_pump = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
}

typedef struct {
    const char *name;
    uint32_t resources;
    xiaotai_err_t err;
} preempt_job_ctx_t;

static void preempt_on_owner(void *ctx)
{
    preempt_job_ctx_t *job = (preempt_job_ctx_t *)ctx;
    const xiaotai_lease_request_t req = {
        .name = job->name,
        .generation = 1U,
        .resources = job->resources,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + 3000000LL,
    };
    xiaotai_lease_key_t key = {0};
    job->err = xiaotai_lease_request(&req, &key);
    if (job->err == XIAOTAI_OK) {
        xiaotai_lease_snapshot_t snap = {0};
        if (xiaotai_lease_snapshot(key, &snap) == XIAOTAI_OK) {
            if (snap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (snap.held != 0U) (void)xiaotai_lease_confirm_return(key, snap.held);
        }
    }
}

static void test_view_downlink_intercom(void)
{
    /* 1. Normal H5 live_view: claims AUDIO_OUT, prepares decode_audio+playback,
     *    subscribes stream 14 after media/pump ready, and unsubscribes on close. */
    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert((view_resources & (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT |
                              XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK)) ==
           (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT |
            XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK));
    assert(g_cloud.rtc_sub_audio_calls == 0U);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_media.last_decode_audio && g_media.last_playback);
    assert(g_media.start_calls == 1U && g_asm.pump_starts == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 1U);
    assert(g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U);
    assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);

    /* 2. Network/RTC disconnect (RTC_ENDED) cleans up pump, media, lease and unsubscribes. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t ended_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    const xiaotai_cloud_service_rtc_event ended_ev = {
        .generation = ended_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&ended_ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 2U && !g_cloud.last_sub_audio_on);

    /* 3. Subscribe stream 14 failure rolls back media, RTC and lease without ever starting pump. */
    boot_env(300, 300);
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const xiaotai_ui_snapshot_t failed_snap = snap_now();
    assert(failed_snap.view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U);
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U);
    assert(g_media.start_calls == 1U && g_media.stop_calls == 1U);
    assert(g_cloud.rtc_idle_calls == 1U);
    xiaotai_live_diagnostics_t diag;
    xiaotai_live_get_diagnostics(&diag);
    assert(diag.media_failures == 1U && diag.original_media_status == XIAOTAI_MEDIA_IO &&
           diag.cleanup_cloud_err == XIAOTAI_FAIL);

    /* 4. Revocation mid-subscribe cleans up without leaks, never starts pump, and recovers cleanly. */
    boot_env(300, 300);
    g_cloud.revoke_in_sub_audio = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(!g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 5a. Preemption: active live_view -> incoming device call RINGING (continues) -> ANSWER -> call TALKING. */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    const xiaotai_cloud_service_call_signal dev_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-preempt-call", .caller_id = "peer-call", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&dev_in) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.stop_calls >= 1U && g_asm.pump_stops >= 1U);
    assert(g_cloud.last_sub_audio_stream == 10U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 5b. Preemption: active live_view -> incoming WeChat VoIP -> ANSWER -> wechat TALKING. */
    boot_env(500, 500);
    install_extensions(&g_cloud);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 9U, false);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(g_media.stop_calls >= 1U && g_asm.pump_stops >= 1U);
    assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.last_sub_audio_stream == 0U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 5c. Preemption into ai_talk: higher-priority ai preempts view (unsub 14, stop media/pump), then AI_START runs. */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    preempt_job_ctx_t p_ai = {.name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_OUT, .err = XIAOTAI_FAIL};
    assert(xiaotai_run(preempt_on_owner, &p_ai) == XIAOTAI_OK);
    settle();
    assert(p_ai.err == XIAOTAI_OK);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_media.stop_calls == 1U && g_asm.pump_stops == 1U && g_cloud.rtc_idle_calls == 1U);
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.last_sub_audio_stream == 1U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 5d. Preemption into room: higher-priority room preempts view (unsub 14, stop media/pump), then ROOM_JOIN runs. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-preempt-1", .code = "123456", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    preempt_job_ctx_t p_room = {.name = "room", .resources = XIAOTAI_RESOURCE_AUDIO_OUT, .err = XIAOTAI_FAIL};
    assert(xiaotai_run(preempt_on_owner, &p_room) == XIAOTAI_OK);
    settle();
    assert(p_room.err == XIAOTAI_OK);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_media.stop_calls == 1U && g_asm.pump_stops == 1U && g_cloud.rtc_idle_calls == 1U);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 6. Safe degradation: playback capability disabled + muted toggle. */
    boot_env(300, 300);
    live_set_view_playback_capable(false);
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert((view_resources & XIAOTAI_RESOURCE_AUDIO_OUT) == 0U);
    assert(!g_media.last_decode_audio && !g_media.last_playback);
    assert(g_cloud.rtc_sub_audio_calls == 0U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 0U);

    live_set_view_playback_capable(true);
    xiaotai_ui_request_t mute_req = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    mute_req.value = 0U;
    mute_req.muted = 1U;
    assert(xiaotai_ui_post(&mute_req) == XIAOTAI_OK);
    settle();
    assert(g_media.muted && g_media.volume == 0U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE && g_media.muted);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    mute_req.value = 75U;
    mute_req.muted = 0U;
    assert(xiaotai_ui_post(&mute_req) == XIAOTAI_OK);
    settle();
    assert(!g_media.muted && g_media.volume == 75U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    puts("  [pass] view_downlink_intercom");
}

static void owner_ping_only(void)
{
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 300U));
}

static void test_p1_1_view_async_nonblocking_owner(void)
{
    /* 1a. Slow/blocking rtc_subscribe_audio(14, true) MUST NOT block business owner thread,
     *     and real incoming call ANSWER must proceed into ANSWERING without starving. */
    boot_env(1500, 1500);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_release) == XIAOTAI_OK);
    g_cloud.sub_audio_sigs_ready = true;
    g_cloud.block_sub_audio = true;

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));

    /* While subscribe(14, true) is blocked on worker, owner MUST stay responsive. */
    xiaotai_ui_request_t vol = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    vol.value = 66U;
    vol.muted = 0U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().volume_percent == 66U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);

    /* Incoming call + real ANSWER during blocked subscribe(14, true) MUST NOT block owner. */
    const xiaotai_cloud_service_call_signal dev_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p1-1", .caller_id = "peer-p1-1", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&dev_in) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Release blocked subscribe(14, true); subsequent unsub(14, false) + call sub(10, true) proceed cleanly. */
    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 1b. Slow/blocking rtc_subscribe_audio(14, false) on VIEW_CLOSE MUST NOT block owner thread. */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t close_req = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&close_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));

    vol.value = 55U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().volume_percent == 55U);

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;
    puts("  [pass] p1_1_view_async_nonblocking_owner");
}

static void test_p1_2_view_no_stream10_before_sub14(void)
{
    /* 2a. Stream-14 subscribe MUST finish BEFORE pump_start is ever called. */
    boot_env(300, 300);
    vt_reset();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const int i_sub = vt_first(VT_SUB_14);
    const int i_pump = vt_first(VT_PUMP_START);
    assert(i_sub >= 0 && i_pump >= 0 && i_sub < i_pump);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);

    /* 2b. Failed stream-14 subscribe MUST NEVER start the pump (zero stream-10 misplay window). */
    boot_env(300, 300);
    vt_reset();
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U);
    assert(vt_first(VT_PUMP_START) == -1);
    puts("  [pass] p1_2_view_no_stream10_before_sub14");
}

static void test_p1_3_real_entry_preemption(void)
{
    /* 3a. Real XIAOTAI_UI_AI_START preempts active live_view directly (no synthetic activity_begin). */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    const xiaotai_cloud_service_contact dev = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-1"};
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_INVITE)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_DIAL)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);

    view_post(XIAOTAI_UI_AI_START, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.last_sub_audio_stream == 1U && g_cloud.last_sub_audio_on);
    /* Lower-priority VIEW_OPEN must stay blocked while AI is active. */
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);
    const xiaotai_ui_request_t blocked_view = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&blocked_view) != XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 3b. Real XIAOTAI_UI_ROOM_JOIN preempts active live_view directly. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-p1-3", .code = "223344", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    /* Lower-priority VIEW_OPEN must NOT preempt active room. */
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);
    assert(xiaotai_ui_post(&blocked_view) != XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 3c. Real XIAOTAI_UI_DIAL preempts active live_view directly. */
    boot_env(500, 500);
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
    puts("  [pass] p1_3_real_entry_preemption");
}

static void assert_strict_view_teardown_order(bool expect_unsub, bool expect_pump, bool expect_act_end,
                                              bool expect_high_after)
{
    const int i_unsub = vt_first(VT_UNSUB_14);
    const int i_pump = vt_first(VT_PUMP_STOP);
    const int i_media = vt_first(VT_MEDIA_STOP);
    const int i_idle = vt_first(VT_RTC_IDLE);
    const int i_end = vt_first(VT_VIEW_ACTIVITY_END);
    const int i_high = vt_first(VT_HIGH_ACTIVITY_BEGIN);

    if (expect_unsub) assert(i_unsub >= 0);
    else assert(i_unsub == -1);
    if (expect_pump) assert(i_pump >= 0);
    else assert(i_pump == -1);
    assert(i_media >= 0 && i_idle >= 0);
    if (expect_unsub && expect_pump) assert(i_unsub < i_pump);
    if (expect_unsub) assert(i_unsub < i_media);
    if (expect_pump) assert(i_pump < i_media);
    assert(i_media < i_idle);
    if (expect_act_end) {
        assert(i_end >= 0 && i_idle < i_end);
        if (expect_high_after) assert(i_high >= 0 && i_end < i_high);
    }
}

/* An ended call keeps who it was with and why it ended, not the marks of a live one. */
static void test_ended_call_drops_live_marks(void)
{
    boot_env(5000U, 5000U);
    const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "live-marks", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    const uint64_t gen = snap_now().call.generation;
    view_post(XIAOTAI_UI_ANSWER, gen);
    xiaotai_ui_snapshot_t s = wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);
    assert(s.call.previous_released && s.call.cloud_connected && s.call.media_ready);
    view_post(XIAOTAI_UI_HANGUP, gen);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
    assert(!s.call.previous_released && !s.call.cloud_connected && !s.call.media_ready && !s.call.ringing);
    assert(s.call.incoming && !strcmp(s.call.peer, "peer") && s.call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    puts("  [pass] ended_call_drops_live_marks");
}

static void test_p1_4_strict_teardown_order(void)
{
    /* 4a. Normal VIEW_CLOSE: unsub_14 < pump_stop < media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 4b. Subscribe-14 failure rollback: no pump, media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    vt_reset();
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(false, false, true, false);

    /* 4c. Preemption revocation (AI_START, ROOM_JOIN, ANSWER): strict 5-step order before new activity_begin. */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-p1-4-r", .code = "334455", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE &&
           snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_call_signal call_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p1-4", .caller_id = "peer-p1-4", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    vt_reset();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* 4d. Re-entrant cancel during pump_start (end_in_pump): unsub_14 < pump_stop < media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    vt_reset();
    g_media.check_view = true;
    g_media.end_in_pump = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 4e. Re-entrant revocation during media.start & mid-subscribe: unsub_14/media_stop < rtc_idle. */
    boot_env(300, 300);
    vt_reset();
    g_media.check_view = true;
    g_media.revoke_in_start = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(false, false, false, false);

    boot_env(300, 300);
    vt_reset();
    g_cloud.revoke_in_sub_audio = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, false, false, false);

    /* 4f. BUSY RTC_IDLE drain on VIEW_CLOSE: activity_end MUST wait until second RTC_IDLE completes. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    xiaotai_delay_ms(220U);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    const int i_idle0 = vt_find_nth(VT_RTC_IDLE, 0U);
    const int i_idle1 = vt_find_nth(VT_RTC_IDLE, 1U);
    const int i_end = vt_first(VT_VIEW_ACTIVITY_END);
    assert(vt_first(VT_UNSUB_14) < vt_first(VT_PUMP_STOP));
    assert(vt_first(VT_PUMP_STOP) < vt_first(VT_MEDIA_STOP));
    assert(vt_first(VT_MEDIA_STOP) < i_idle0 && i_idle0 < i_idle1 && i_idle1 < i_end);
    puts("  [pass] p1_4_strict_teardown_order");
}

static void test_p0_answer_preempt_view_busy_hangup(void)
{
    /* P0-a: ANSWER preempts active view -> first RTC_IDLE returns BUSY ->
     * immediate HANGUP before 80ms retry calls recheck_draining_rtc_owner() (returns OK) ->
     * view MUST finish teardown and release activity (NEVER permanently wedged). */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal call_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p0-hangup", .caller_id = "peer-p0", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(g_cloud.rtc_idle_calls == 1U);

    /* Immediately HANGUP before 80ms drain timer fires (call_rtc_gen is still 0). */
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    /* Also feed a late RTC_CLOSED for the view generation. */
    const xiaotai_cloud_service_rtc_event late_closed = {
        .generation = view_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&late_closed) == XIAOTAI_OK);
    xiaotai_delay_ms(120U);
    settle();

    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    /* Must be able to reopen view AND answer a new call cleanly afterwards. */
    g_cloud.busy_once = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* P0-b: Same race with PEER_CANCEL during ANSWERING while view_waiting_drain. */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc2 = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    const uint64_t call_gen2 = snap_now().call.generation;
    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen2);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    const xiaotai_cloud_service_call_signal peer_cancel = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
        .room_id = "room-p0-hangup", .caller_id = "peer-p0",
    };
    assert(xiaotai_live_feed_call_signal(&peer_cancel) == XIAOTAI_OK);
    const xiaotai_cloud_service_rtc_event late_closed2 = {
        .generation = view_rtc2, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&late_closed2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());
    puts("  [pass] p0_answer_preempt_view_busy_hangup");
}

/* Who ended a connected call: the peer, or a link that failed under it. */
static void test_call_end_names_the_side(void)
{
    static const struct { xiaotai_err_t result; uint8_t reason; } k_ends[] = {
        {XIAOTAI_OK, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_FAIL, XIAOTAI_UI_CLOUD_FAILED},
        {XIAOTAI_ERR_TIMEOUT, XIAOTAI_UI_CLOUD_FAILED},
    };
    for (unsigned i = 0U; i < sizeof k_ends / sizeof k_ends[0]; ++i) {
        boot_env(5000U, 5000U);
        const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "end-side", .caller_id = "peer"};
        assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
        settle();
        const uint64_t gen = snap_now().call.generation;
        view_post(XIAOTAI_UI_ANSWER, gen);
        assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
        const xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen,
            .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = k_ends[i].result};
        assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
        assert(s.call.end_reason == k_ends[i].reason);
    }
    /* A normal close before the call connected is still a failed connection. */
    boot_env(5000U, 5000U);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "end-early", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    const xiaotai_cloud_service_rtc_event early = {.generation = g_cloud.last_rtc_gen,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&early) == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED && !s.call.talking_s);
    puts("  [pass] call_end_names_the_side");
}

static void test_rel_a_closed_preempt_replay_busy(void)
{
    /* When RTC_CLOSED arrives while backend is still transiently BUSY, preemption
     * replay MUST defer via bounded drain retry instead of dropping the handover. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-rel-a", .code = "556677", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Backend returns BUSY on both RTC_IDLE and rtc_start while view RTC is finishing. */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    g_cloud.rtc_start_err = XIAOTAI_ERR_BUSY;
    const xiaotai_ui_request_t join_req = make_req(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_ui_post(&join_req) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_idle_calls >= 1U);

    /* Inject RTC_CLOSED while backend is STILL transiently BUSY. */
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = view_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();

    /* Release transient BUSY: drain retry must replay ROOM_JOIN cleanly without dropping it. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    g_cloud.rtc_start_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 1000000LL;
    while (snap_now().room.state != XIAOTAI_UI_SESSION_CONNECTING && xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    puts("  [pass] rel_a_closed_preempt_replay_busy");
}

static void test_owner_post_deadline(void)
{
    boot_env(500, 500);
    settle();
    refuse_posts = 1000;
    post_attempts = 0;
    const int64_t start = xiaotai_time_us();
    assert(live_sess_post_until(on_settled, NULL, start + 90000, NULL, NULL) == XIAOTAI_ERR_TIMEOUT);
    const int64_t elapsed = xiaotai_time_us() - start;
    assert(elapsed >= 90000 && elapsed < 1000000);
    assert(post_attempts && post_attempts < 12);
    assert(!xiaotai_signal_take(&s_settled, 0));
    refuse_posts = 1;
    assert(!live_sess_post_until(on_settled, NULL, 0, NULL, NULL));
    assert(xiaotai_signal_take(&s_settled, 1000));
}

static void test_rel_b_view_io_done_queue_full_delivery(void)
{
    /* Even when xiaotai_run from ai_io_worker fails continuously (queue saturated),
     * persistent completion flags + owner watchdog MUST deliver both subscribe and
     * unsubscribe completions without ever stalling view in CONNECTING or closing. */
    boot_env(500, 500);
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);
    const int64_t dl_open = xiaotai_time_us() + 1200000LL;
    while (snap_now().view.state != XIAOTAI_UI_SESSION_ACTIVE && xiaotai_time_us() < dl_open) {
        xiaotai_delay_ms(10U);
    }
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    const xiaotai_ui_request_t close_req = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&close_req) == XIAOTAI_OK);
    const int64_t dl_close = xiaotai_time_us() + 1200000LL;
    while ((snap_now().view.state != XIAOTAI_UI_SESSION_IDLE || !xiaotai_lease_idle()) &&
           xiaotai_time_us() < dl_close) {
        xiaotai_delay_ms(10U);
    }
    atomic_store(&s_fail_worker_run, false);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    puts("  [pass] rel_b_view_io_done_queue_full_delivery");
}

/* The length of the last call stays readable until the next call starts. */
static void test_call_length_after_hangup(void)
{
    boot_env(5000U, 5000U);
    xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "length-1", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    const uint64_t gen = snap_now().call.generation;
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    const uint64_t before_tick = snap_now().revision;
    xiaotai_os_host_advance_us(65000000);
    const xiaotai_ui_snapshot_t tick = snap_now();
    assert(tick.call.talking_s >= 65U && tick.revision == before_tick + 1U);
    assert(snap_now().revision == tick.revision);
    view_post(XIAOTAI_UI_HANGUP, gen);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
    assert(s.call.talking_s >= 65U && s.call.talking_s < 75U);
    const uint32_t length = s.call.talking_s;
    xiaotai_ui_recent_call_t recent = {0}; /* the call list shows the same length */
    assert(xiaotai_ui_recent_call(s.recent_calls_revision, 0U, &recent) == XIAOTAI_OK && recent.duration_s == length);
    xiaotai_os_host_advance_us(5000000);
    assert(snap_now().call.talking_s == length);
    assert(snap_now().revision == s.revision);

    /* The next call starts from zero, and one that never connected has no length. */
    snprintf(ring.room_id, sizeof ring.room_id, "length-2");
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING && s.call.talking_s == 0U);
    view_post(XIAOTAI_UI_REJECT, s.call.generation);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.talking_s == 0U);
    puts("  [pass] call_length_after_hangup");
}

static void test_p0_watchdog_reentrant_reset(void)
{
    /* Watchdog path (s_fail_worker_run) triggers flush_pending_view_io_owner() ->
     * start_pump_for_gen() -> synchronous VIEW_REENTRANT xiaotai_live_reset().
     * Must defer reset via s_view_depth > s_wire_depth instead of self-locking owner! */
    boot_env(500, 500);
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);
    pause_at = VIEW_REENTRANT;

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);

    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while ((g_cloud.rtc_idle_calls < 1U || g_media.stop_calls < 1U || g_asm.pump_stops < 1U ||
            !xiaotai_lease_idle()) &&
           xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    pause_at = VIEW_NONE;
    atomic_store(&s_fail_worker_run, false);
    settle();

    assert(xiaotai_lease_idle());
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    puts("  [pass] p0_watchdog_reentrant_reset");
}

static xiaotai_cloud_service_voip_contact g_ai313_wx_contact;
static uint8_t g_ai313_wx_dir;
static unsigned g_ai313_wx_calls;
static unsigned reply_busy, end_busy, dial_busy, join_busy, assignment_busy, connect_busy;

static bool platform_busy(unsigned *left)
{
    if (!*left) return false;
    assert(!xiaotai_on_owner());
    --*left;
    return true;
}
static unsigned g_ai313_wx_cancels;
static unsigned g_ai313_room_assign_calls;
static unsigned g_ai313_room_connect_calls;
static uint64_t g_ai313_wx_attempt;
static bool g_ai313_assert_off_owner;
static bool g_ai313_pause_call_req;
static bool g_ai313_pause_room_join;
static bool g_ai313_pause_handoff_cmd;
static bool g_ai313_pause_room_connect;
static bool g_ai313_emit_early_wx_answer;
static bool g_ai313_hold_business_on_early_wx;
static xiaotai_signal_t g_ai313_entered;
static xiaotai_signal_t g_ai313_release;
static xiaotai_signal_t g_ai313_owner_entered;
static xiaotai_signal_t g_ai313_owner_release;
static uint32_t *g_ai313_heap_cs;

static void ai313_hold_owner_job(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&g_ai313_owner_entered);
    assert(xiaotai_signal_take(&g_ai313_owner_release, 3000U));
}

static void ai313_request_direct_restart_owner(void *ctx)
{
    xiaotai_err_t *err = (xiaotai_err_t *)ctx;
    *err = xiaotai_restart_request_direct("test_1539");
}

static xiaotai_cloud_service_voip_signal g_ai313_early_ans;

static xiaotai_err_t ai313_wx_call(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_voip_contact *c,
                                   uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    assert(cs && c && attempt);
    if (platform_busy(&dial_busy)) return XIAOTAI_ERR_BUSY;
    g_ai313_wx_contact = *c;
    g_ai313_wx_dir = dir;
    g_ai313_wx_attempt = attempt;
    ++g_ai313_wx_calls;
    if (g_ai313_emit_early_wx_answer) {
        g_ai313_emit_early_wx_answer = false;
        const bool hold_bus = g_ai313_hold_business_on_early_wx;
        g_ai313_hold_business_on_early_wx = false;
        if (hold_bus) atomic_store(&g_cloud.business_held, true);
        /* Simulate cloud_requests.c:867 replaying early VOIP_ANSWERED before voip_call returns! */
        valid_invite = 77U;
        g_ai313_early_ans = (xiaotai_cloud_service_voip_signal){
            .online_gen = 1U,
            .attempt = attempt,
            .kind = XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED,
            .video = dir != XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, .video_dir = dir, .peer_video = matching_peer(),
            .ref = {.opaque = {1U, 77U}},
            .name = "妈妈",
        };
        assert(xiaotai_run(wx_job, &g_ai313_early_ans) == XIAOTAI_OK);
        xiaotai_delay_ms(40U); /* let owner process early ANSWERED while BUSINESS is held */
        if (hold_bus) atomic_store(&g_cloud.business_held, false);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t ai313_call_request(xiaotai_cloud_service_session *cs, const char *peer, bool video,
                                        char *room, size_t cap)
{
    assert(!xiaotai_on_owner());
    if (g_ai313_pause_call_req) {
        g_ai313_pause_call_req = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    return fc_call_request(cs, peer, video, room, cap);
}

static xiaotai_err_t ai313_room_join(xiaotai_cloud_service_session *cs, const char *code, const char *password)
{
    if (g_ai313_assert_off_owner) assert(!xiaotai_on_owner());
    if (platform_busy(&join_busy)) return XIAOTAI_ERR_BUSY;
    if (g_ai313_pause_room_join) {
        g_ai313_pause_room_join = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    return fc_room_join(cs, code, password);
}

static xiaotai_err_t ai313_room_assignment(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_room *out)
{
    if (platform_busy(&assignment_busy)) return XIAOTAI_ERR_BUSY;
    ++g_ai313_room_assign_calls;
    return fc_room_assignment(cs, out);
}

static xiaotai_err_t ai313_room_connect(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_link *link,
                                        xiaotai_cloud_service_access *out)
{
    if (platform_busy(&connect_busy)) return XIAOTAI_ERR_BUSY;
    ++g_ai313_room_connect_calls;
    if (g_ai313_pause_room_connect) {
        g_ai313_pause_room_connect = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    return fc_room_connect(cs, link, out);
}

static xiaotai_err_t ai313_rtc_send_cmd(xiaotai_cloud_service_session *cs, uint64_t gen, uint32_t word,
                                        const uint8_t *payload, size_t len)
{
    if (platform_busy(len == ai_end.size && !memcmp(payload, ai_end.payload, len) ? &end_busy : &reply_busy))
        return XIAOTAI_ERR_BUSY;
    if (g_ai313_pause_handoff_cmd && payload && len > 0U &&
        strstr((const char *)payload, "\"ok\":true") != NULL) {
        g_ai313_pause_handoff_cmd = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    return fc_rtc_send_command(cs, gen, word, payload, len);
}

static void *ai313_reset_thread(void *arg)
{
    uint32_t *heap_cs = (uint32_t *)arg;
    xiaotai_live_reset();
    if (heap_cs) {
        *heap_cs = 0xDEADBEEFU;
        free(heap_cs);
    }
    return NULL;
}

static xiaotai_err_t ai313_wx_cancel(xiaotai_cloud_service_session *cs, uint64_t attempt)
{
    (void)cs;
    (void)attempt;
    ++g_ai313_wx_cancels;
    g_ai313_wx_attempt = 0U;
    return XIAOTAI_OK;
}

static void ai313_setup(bool with_video_caps)
{
    xiaotai_live_reset();
    boot_env(300U, 400U);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = ai313_wx_call;
    ops.voip_access = wx_access;
    ops.voip_cancel = ai313_wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.call_request = ai313_call_request;
    ops.room_join = ai313_room_join;
    ops.room_assignment = ai313_room_assignment;
    ops.room_connect = ai313_room_connect;
    ops.rtc_send_command = ai313_rtc_send_cmd;
    ops.rtc_subscribe_video = video_sub;
    ops.room_member_read = read_member;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    g_ai313_assert_off_owner = true;
    g_ai313_pause_call_req = false;
    g_ai313_pause_room_join = false;
    g_ai313_pause_handoff_cmd = false;
    g_ai313_pause_room_connect = false;
    g_ai313_emit_early_wx_answer = false;
    g_ai313_hold_business_on_early_wx = false;
    g_ai313_wx_cancels = 0U;
    g_ai313_room_assign_calls = 0U;
    g_ai313_room_connect_calls = 0U;
    g_ai313_heap_cs = NULL;

    test_caps = with_video_caps
                    ? (xiaotai_media_video_capabilities_t){.up_mask = 1U << XIAOTAI_VIDEO_H264,
                                                           .down_mask = 1U << XIAOTAI_VIDEO_H264,
                                                           .duplex_mask = 1U,
                                                           .screen_width = 320U,
                                                           .screen_height = 240U}
                    : (xiaotai_media_video_capabilities_t){0};
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    xiaotai_live_set_media(&media);
    g_media.preferred = with_video_caps ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF;
    g_cloud.auto_ai_handshake = true;
    memset(&g_ai313_wx_contact, 0, sizeof g_ai313_wx_contact);
    g_ai313_wx_dir = 0U;
    g_ai313_wx_calls = 0U;
    g_ai313_wx_attempt = 0U;

    const xiaotai_cloud_service_contact contacts[5] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-living", .peer_video = matching_peer(),
         .name = "客厅",
         .online_known = true,
         .online = true},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-offline",
         .name = "书房",
         .online_known = true,
         .online = false},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-dup",
         .name = "小明",
         .online_known = true,
         .online = true},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT,
         .id = "wx-openid-mama", .peer_video = matching_peer(),
         .name = "妈妈"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT,
         .id = "wx-openid-xiaoming",
         .name = "小明"},
    };
    const xiaotai_cloud_service_contact_stats stats = {
        .count = 5U,
        .devices = 3U,
        .wechat = 2U,
        .has_first_wechat = true,
        .first_wechat = {
            .wx_app_id = "wx-app-1",
            .wx_model_id = "wx-model-1",
            .wx_user_openid = "wx-openid-mama",
            .name = "妈妈",
        },
    };
    assert(xiaotai_live_set_book(contacts, 5U, &stats) == XIAOTAI_OK);
}

static uint64_t ai313_start_active_ai(void)
{
    xiaotai_ui_request_t start_ai = make_req(XIAOTAI_UI_AI_START, 0);
    assert(view_enqueue(&start_ai, xiaotai_ui_post) == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.cmd_history_count = 0U;
    return g_cloud.last_rtc_gen;
}

static void test_issue_313_ai_voice_control(void)
{
    /* 1. AI voice call WeChat contact (default video with video caps):
     *    reply sent BEFORE end_session, AI exits cleanly, dials WeChat contact. */
    ai313_setup(true);
    uint64_t ai_rtc = ai313_start_active_ai();
    const unsigned pumps_before = g_asm.pump_stops;
    const unsigned media_before = g_media.stop_calls;
    reply_busy = end_busy = dial_busy = 2U;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(s.call.peer, "妈妈") == 0);
    assert(g_ai313_wx_calls == 1U && !reply_busy && !end_busy && !dial_busy);
    assert(strcmp(g_ai313_wx_contact.wx_user_openid, "wx-openid-mama") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_app_id, "wx-app-1") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_model_id, "wx-model-1") == 0);
    assert(g_ai313_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
    assert(g_asm.pump_stops > pumps_before && g_media.stop_calls > media_before);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":\"wx-1\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"ok\":true") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"contact_type\":\"wechat_voip\"") != NULL);
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);

    /* 1b. AI voice call verified WeChat contact on audio-only device + explicit audio. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-2\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(g_ai313_wx_calls == 1U && g_ai313_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    assert(strcmp(g_ai313_wx_contact.wx_user_openid, "wx-openid-mama") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_app_id, "wx-app-1") == 0);

    /* 2. AI voice call Device contact (int JSON-RPC id + BUSY RTC_IDLE drain handoff!). */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.busy_once = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":42,\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    /* AI exited to IDLE; BUSY drain defers dial until RTC_CLOSED / retry clears slot. */
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_rtc_event closed_ev = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(g_cloud.last_dial_peer, "dev-living") == 0 && !g_cloud.last_dial_video);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":42") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"contact_type\":\"device_call\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"target_device_id\":\"dev-living\"") != NULL);
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);

    /* 2b. Legacy call_intent notification (no id -> no reply, directly end_session + dial). */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}");
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(g_cloud.last_dial_peer, "dev-living") == 0);
    assert(g_cloud.cmd_history_count == 1U && strcmp(g_cloud.cmd_history[0], (const char *)ai_end.payload) == 0);

    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.call_request_err = XIAOTAI_FAIL;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}");
    settle();
    s = snap_now();
    assert(s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED && !s.no_memory && !strcmp(s.call.peer, "客厅"));

    /* 3. AI voice join room by 6-digit code (ai=5 > room=4: AI releases lease first!). */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 10};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    const unsigned starts = g_cloud.rtc_start_calls;
    g_cloud.rtc_start_busy = 2U;
    join_busy = assignment_busy = connect_busy = 2U;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-join-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"room_join_by_code\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    for (unsigned i = 0; i < 400 && g_cloud.rtc_start_calls == starts; ++i) xiaotai_delay_ms(5U);
    assert(g_cloud.rtc_start_calls == starts + 1U && !g_cloud.rtc_start_busy);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(strcmp(s.room_code, "631578") == 0);
    assert(!join_busy && !assignment_busy && !connect_busy);
    assert(g_cloud.room_join_calls == 1U && g_cloud.room_create_calls == 0U);
    assert(strcmp(g_cloud.last_join_code, "631578") == 0 && strcmp(g_cloud.last_join_pass, "0429") == 0);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":\"rm-join-1\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"ok\":true") != NULL);
    assert(strstr(g_cloud.cmd_history[0], "0429") == NULL); /* password never echoed in reply */
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);
    /* Complete room handshake to ACTIVE! */
    const uint64_t room_rtc = g_cloud.last_rtc_gen;
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Security negative during ACTIVE ROOM: 0x2100 leave_room / exit_room MUST NOT leave room! */
    feed_ai(room_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"forb-rm-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"leave_room\",\"arguments\":{}}}");
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"forb-rm-2\",\"method\":\"exit_room\",\"params\":{}}");
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.room_leave_calls == 0U);

    /* 3b. AI voice join room via tools/call (6-digit code + 4-digit password) + BUSY drain. */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 11};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    ai_rtc = ai313_start_active_ai();
    g_cloud.busy_once = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-open\",\"method\":\"tools/call\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\",\"password\":\"0912\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_rtc_event closed_rm = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_rm) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING && strcmp(snap_now().room_code, "007123") == 0);
    assert(strcmp(g_cloud.last_join_code, "007123") == 0 && strcmp(g_cloud.last_join_pass, "0912") == 0);

    /* 4. Error/boundary handling & mandatory security negative tests during ACTIVE AI. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();

    /* 4a. Non-existent contact -> error reply not_found, AI remains ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-nf\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"不存在的人\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-nf\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"not_found\"") != NULL);

    /* 4b. Ambiguous contact ("小明" exists as both device and WeChat) -> ambiguous_target, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-amb\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"小明\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-amb\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"ambiguous_target\"") != NULL);

    /* 4c. Offline device contact ("书房") -> offline, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-off\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"书房\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-off\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"offline\"") != NULL);

    /* 4d. Illegal/overlong room code & malformed JSON -> rejected safely, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-rm\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"1234567\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_join_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-rm\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"invalid_params\"") != NULL);
    feed_ai(ai_rtc, "{\"bad_json\":");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* 4e. Reply send failure MUST abort handoff and restore AI to ACTIVE (no dial, no end_session). */
    g_cloud.cmd_history_count = 0U;
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"fail-tx\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.cmd_history_count == 1U); /* only failed reply attempted, never end_session */

    /* 5. MANDATORY SECURITY REDLINE: voice hangup, voice leave_room, create_room, reset, unknown
     *    are strictly FORBIDDEN/REJECTED and NEVER disrupt active sessions. */
    const char *forbidden_cmds[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-1\",\"method\":\"device_action\",\"params\":{\"name\":\"hangup\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-2\",\"method\":\"device_action\",\"params\":{\"name\":\"end_call\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-3\",\"method\":\"device_action\",\"params\":{\"name\":\"call_hangup\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-4\",\"method\":\"device_action\",\"params\":{\"name\":\"leave_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-5\",\"method\":\"device_action\",\"params\":{\"name\":\"exit_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-6\",\"method\":\"device_action\",\"params\":{\"name\":\"room_leave\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-7\",\"method\":\"hangup\",\"params\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-8\",\"method\":\"leave_room\",\"params\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-9\",\"method\":\"device_action\",\"params\":{\"name\":\"create_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-10\",\"method\":\"device_action\",\"params\":{\"name\":\"factory_reset\",\"arguments\":{}}}",
    };
    for (size_t i = 0U; i < sizeof(forbidden_cmds) / sizeof(forbidden_cmds[0]); ++i) {
        feed_ai(ai_rtc, forbidden_cmds[i]);
        settle();
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
        assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32003") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"status\":\"forbidden\"") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"ok\":false") != NULL);
    }
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-unk\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"reboot_now\",\"arguments\":{}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32601") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"unsupported\"") != NULL);
    assert(g_cloud.call_hangup_calls == 0U && g_cloud.call_cancel_calls == 0U &&
           g_cloud.room_leave_calls == 0U && g_cloud.room_create_calls == 0U);

    /* 5b. Incoming call RINGING during ACTIVE AI: voice call/room rejected as busy AND voice hangup forbidden. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-sec-1",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"busy-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(strstr(g_cloud.last_cmd_payload, "\"status\":\"busy\"") != NULL);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-ring\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"hangup\",\"arguments\":{}}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.call_hangup_calls == 0U && g_cloud.call_reject_calls == 0U);

    /* Answer the call -> TALKING, then send 0x2100 hangup -> call MUST stay TALKING! */
    xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    const uint64_t call_rtc = g_cloud.last_rtc_gen;
    feed_ai(call_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-talk-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"hangup\",\"arguments\":{}}}");
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-talk-2\",\"method\":\"end_call\",\"params\":{}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_cloud.call_hangup_calls == 0U);

    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_ai_voice_control");
}

/* Asks the AI to call `name`; `action` picks the kind of contact it may be. */
static void ai161_say_call(uint64_t ai_rtc, const char *action, const char *name)
{
    char json[320];
    snprintf(json, sizeof json,
             "{\"jsonrpc\":\"2.0\",\"id\":\"book\",\"method\":\"device_action\","
             "\"params\":{\"name\":\"%s\",\"arguments\":{\"contact_name\":\"%s\",\"call_type\":\"audio\"}}}",
             action, name);
    feed_ai(ai_rtc, json);
    settle();
}

static bool ai161_refused_as_ambiguous(void)
{
    return snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"ambiguous_target\"") != NULL;
}

static void test_issue_161_wechat_routes(void)
{
    const xiaotai_cloud_service_contact items[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "book-1", .name = "First"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "book-2", .name = "Second"},
    };
    const xiaotai_cloud_service_contact_stats stats = {
        .wechat = 2U, .has_first_wechat = true,
        .first_wechat = {.wx_app_id = "legacy-app", .wx_model_id = "legacy-model", .wx_user_openid = "legacy-user"},
    };
    ai313_setup(false);
    xiaotai_cloud_service_contact_stats invalid = stats;
    invalid.first_wechat.wx_app_id[0] = (char)0xff;
    assert(!xiaotai_live_set_book(items, 2U, &invalid));
    const uint64_t ai_rtc = ai313_start_active_ai();
    ai161_say_call(ai_rtc, "call_wechat", "book-1");
    assert(!g_ai313_wx_calls && strstr(g_cloud.last_cmd_payload, "route_unavailable"));
    assert(xiaotai_live_set_book(items, 2U, &stats) == XIAOTAI_OK);
    /* Routing rows must not keep another copy of the legacy credentials. */
    const unsigned char *rows = (const unsigned char *)&g_live.wechats;
    const size_t marker_len = sizeof "legacy-" - 1U;
    for (size_t i = 0; i + marker_len <= sizeof g_live.wechats; ++i) {
        assert(memcmp(rows + i, "legacy-", marker_len) != 0);
    }
    assert(sizeof g_live.wechats[0] < sizeof stats.first_wechat);
    ai161_say_call(ai_rtc, "call_wechat", "book-2");
    assert(g_ai313_wx_calls == 0U && strstr(g_cloud.last_cmd_payload, "route_unavailable"));
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"mismatch\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_wechat\",\"arguments\":{\"contact_name\":\"Second\",\"target_id\":\"legacy-user\"}}}");
    settle();
    assert(g_ai313_wx_calls == 0U && strstr(g_cloud.last_cmd_payload, "not_found"));
    g_cloud.cmd_history_count = 0U;
    ai161_say_call(ai_rtc, "call_wechat", "legacy-user");
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "legacy-user"));
    assert(!strcmp(g_ai313_wx_contact.name, "First") && !strcmp(snap_now().call.peer, "First"));
    assert(g_cloud.cmd_history_count >= 2U && !strstr(g_cloud.cmd_history[0], "legacy-"));

    /* Skipping an invalid first ID must not give its credentials to the second row. */
    ai313_setup(false);
    const xiaotai_cloud_service_contact skipped[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT}, items[1],
    };
    assert(xiaotai_live_set_book(skipped, 2U, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    post_owner(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    settle();
    assert(g_ai313_wx_calls == 0U && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* The first contact can also arrive without any list rows. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(NULL, 0U, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    post_owner(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    settle();
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_model_id, "legacy-model"));

    ai313_setup(false);
    const xiaotai_cloud_service_voip_contact empty = {0};
    const xiaotai_cloud_service_wechat_entry replacement = {.ref = {{5U, 1U}}, .name = "First"};
    assert(xiaotai_live_set_wechat_entries(&replacement, 1U) == XIAOTAI_OK);
    assert(!memcmp(&g_live.first_wechat, &empty, sizeof empty));
    assert(xiaotai_live_set_book(items, 2U, &stats) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(!memcmp(&g_live.first_wechat, &empty, sizeof empty));
}

/* #161: the contacts book keeps as many entries as the build has room for, and
 * a call by voice never picks a kept contact whose name an entry left out also
 * carries. Runs once per capacity (CMakeLists.txt). */
static void test_issue_161_book_capacity(void)
{
#ifdef CONFIG_XIAOTAI_DESK_CONTACTS_MAX
    enum { KEPT = CONFIG_XIAOTAI_DESK_CONTACTS_MAX };
#else
    enum { KEPT = 64 };
#endif
    enum { EACH = KEPT + 3 };
    static xiaotai_cloud_service_contact items[2 * EACH];
    ai313_setup(false);
    memset(items, 0, sizeof items);
    for (unsigned i = 0U; i < EACH; ++i) {
        items[i].source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
        items[i].online_known = items[i].online = true;
        snprintf(items[i].id, sizeof items[i].id, "dev-%u", i);
        snprintf(items[i].name, sizeof items[i].name, "Room %u", i);
        items[EACH + i].source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
        snprintf(items[EACH + i].id, sizeof items[i].id, "wx-%u", i);
        snprintf(items[EACH + i].name, sizeof items[i].name, "Friend %u", i);
    }
    /* Left out: a device named like device 1, one named like WeChat contact 0,
     * one named like the ID of device 4, and a WeChat contact named like device 2. */
    snprintf(items[KEPT].name, sizeof items[0].name, "room1");
    snprintf(items[KEPT + 1].name, sizeof items[0].name, "Friend 0");
    snprintf(items[KEPT + 2].name, sizeof items[0].name, "dev-4");
    snprintf(items[EACH + KEPT].name, sizeof items[0].name, "ROOM 2");
    const xiaotai_cloud_service_contact_stats stats = {
        .count = 2U * EACH,
        .devices = EACH,
        .wechat = EACH,
        .has_first_wechat = true,
        .first_wechat = {.wx_app_id = "app", .wx_model_id = "model", .wx_user_openid = "wx-0", .name = "Friend 0"},
    };
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);

    /* Devices do not use up the room of WeChat contacts, nor the other way round. */
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.device_count == KEPT && s.wechat_count == EACH);
    assert(g_live.wechat_entry_count == KEPT);
    assert(sizeof g_live.devices / sizeof g_live.devices[0] == KEPT);
    assert(sizeof g_live.wechats / sizeof g_live.wechats[0] == KEPT);
    xiaotai_ui_contact_t shown = {0};
    char last[32];
    snprintf(last, sizeof last, "Room %u", KEPT - 1U);
    assert(xiaotai_ui_contact(s.contacts_generation, KEPT - 1U, &shown) == XIAOTAI_OK && !strcmp(shown.name, last));
    assert(xiaotai_ui_contact(s.contacts_generation, KEPT, &shown) == XIAOTAI_ERR_NOT_FOUND);

    const uint64_t ai_rtc = ai313_start_active_ai();
    ai161_say_call(ai_rtc, "call_contact", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_device", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Room 2");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Friend 0");
    assert(ai161_refused_as_ambiguous());
    assert(g_cloud.last_dial_peer[0] == '\0' && g_ai313_wx_calls == 0U);

    /* The list that WeChat calls are made from replaces the one above. Now the
     * contact left out is named like device 3, no longer like device 2. */
    static xiaotai_cloud_service_wechat_entry entries[EACH];
    memset(entries, 0, sizeof entries);
    for (unsigned i = 0U; i < EACH; ++i) {
        entries[i].ref.opaque[0] = 1U;
        entries[i].ref.opaque[1] = i + 1U;
        snprintf(entries[i].name, sizeof entries[i].name, "Friend %u", i);
    }
    snprintf(entries[KEPT].name, sizeof entries[0].name, "ROOM 3");
    assert(xiaotai_live_set_wechat_entries(entries, EACH) == XIAOTAI_OK);
    const xiaotai_ui_snapshot_t w = snap_now();
    assert(w.device_count == KEPT && w.wechat_count == KEPT && g_live.wechat_entry_count == KEPT);
    xiaotai_ui_wechat_contact_t friend = {0};
    snprintf(last, sizeof last, "Friend %u", KEPT - 1U);
    assert(xiaotai_ui_wechat_contact(w.wechat_contacts_revision, KEPT - 1U, &friend) == XIAOTAI_OK &&
           !strcmp(friend.name, last));
    assert(xiaotai_ui_wechat_contact(w.wechat_contacts_revision, KEPT, &friend) == XIAOTAI_ERR_NOT_FOUND);
    ai161_say_call(ai_rtc, "call_contact", "Room 3");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Friend 0");
    assert(ai161_refused_as_ambiguous());

    /* Asked for the device, the WeChat contact left out does not matter. */
    ai161_say_call(ai_rtc, "call_device", "Room 3");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-3"));

    /* Nor does the device left out when asked for the WeChat contact. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_wechat", "Friend 0");
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "wx-0"));

    /* An ID given as the name is not a shared name. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_contact", "dev-4");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-4"));

    /* The quick call still reaches the first WeChat contact. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    const xiaotai_ui_request_t quick = make_req(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    assert(xiaotai_ui_post(&quick) == XIAOTAI_OK);
    settle();
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "wx-0"));

    /* A device left out can still call: its ID stands in for the name. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    xiaotai_cloud_service_call_signal incoming = {
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .online_generation = 1U, .room_id = "room-left-out"};
    snprintf(incoming.caller_id, sizeof incoming.caller_id, "dev-%u", (unsigned)KEPT);
    assert(xiaotai_live_feed_call_signal(&incoming) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !strcmp(snap_now().call.peer, incoming.caller_id));

    /* Going offline forgets the book, the names left out included. */
    assert(live_name_left_out(&g_live.left_out_devices, "friend0"));
    assert(live_name_left_out(&g_live.left_out_wechats, "room2"));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(!live_name_left_out(&g_live.left_out_devices, "friend0"));
    assert(!live_name_left_out(&g_live.left_out_wechats, "room2"));

    /* The same contacts without the ones left out: nothing is ambiguous. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, KEPT, NULL) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_contact", "Room 1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-1"));
}

static void test_issue_313_p0_p1_regressions(void)
{
    /* R1 (P1): Missing 4-digit room password MUST be rejected immediately without
     * replying ok or exiting AI, matching cloud_requests.c contract. */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 20};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    uint64_t ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-nopw\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_join_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"rm-nopw\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"ok\":false") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"password_required\"") != NULL);

    /* R2 (P1): 2nd WeChat contact without its own VoIP route MUST NOT borrow first_wechat's
     * wx_app_id/wx_model_id or guess openid from device_id. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-noroute\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"小明\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_ai313_wx_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"wx-noroute\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"route_unavailable\"") != NULL);

    /* R3 (P1): call_device MUST NOT dial a WeChat contact ("妈妈"). */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"cd-wx\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_ai313_wx_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"cd-wx\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"not_found\"") != NULL);

    /* R4 (P1): Answer preemption during AI BUSY RTC drain MUST NOT be swallowed by old AI handoff. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"pre-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-preempt-ai",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    /* Delivering RTC_CLOSED for old ai_rtc MUST complete the incoming answer (TALKING),
     * NEVER dial the stale AI handoff target! */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_pre = {.generation = ai_rtc,
                                                        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                        .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_pre) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.incoming == 1U);

    /* R5 (P1): Offline/online_gen change during BUSY drain MUST cancel stale AI handoff. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"off-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_off = {.generation = ai_rtc,
                                                        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                        .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_off) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* R6 (P1): Remote RTC_CLOSED during ENDING + reply failure MUST NOT bounce back to ACTIVE! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    const xiaotai_cloud_service_rtc_event ai_closed = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_FAIL};
    /* Trigger handoff (enters ENDING) and immediately deliver remote RTC_CLOSED on owner. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"dead-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_live_feed_rtc_event(&ai_closed) == XIAOTAI_OK);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* R4b (P1): Immediate recheck_draining_rtc_owner() succeeding during answer preemption
     * MUST clear stale AI handoff target & password so a late RTC_CLOSED never fires it! */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 21};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"pre-rc\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\",\"password\":\"1234\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    /* Release BUSY -> recheck_draining_rtc_owner() succeeds immediately on ANSWER. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_call_signal inc2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-recheck",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc2) == XIAOTAI_OK);
    settle();
    xiaotai_ui_request_t ans2 = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    xiaotai_ui_request_t hup2 = make_req(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(xiaotai_ui_post(&hup2) == XIAOTAI_OK);
    const xiaotai_cloud_service_rtc_event late_closed = {.generation = ai_rtc,
                                                         .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                         .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&late_closed) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && g_cloud.room_join_calls == 0U);

    /* R7 (P1): Queued AI_STOP during ENDING cancels & wipes pending handoff (never dials). */
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"stop-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    xiaotai_ui_request_t stop_ai = make_req(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_ui_post(&stop_ai) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.last_dial_peer[0] == '\0');

    /* R8 (P1): Queue-full (s_fail_worker_run) during AI tool handoff -> owner watchdog
     * MUST complete both handoff reply and off-owner target dial without wedging in ENDING! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"qfull-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    const int64_t dl_qf = xiaotai_time_us() + 2000000LL;
    while (snap_now().call.state != XIAOTAI_UI_CALL_DIALING && xiaotai_time_us() < dl_qf) {
        xiaotai_delay_ms(10U);
    }
    atomic_store(&s_fail_worker_run, false);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && strcmp(g_cloud.last_dial_peer, "dev-living") == 0);

    /* R9 (P1): Forbidden prefix variants & forbidden-priority override return -32003;
     * invalid JSON-RPC id is rejected without executing call/room. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    const char *extra_forbidden[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-1\",\"method\":\"device_action\",\"params\":{\"name\":\"hangup_wechat\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-2\",\"method\":\"device_action\",\"params\":{\"name\":\"leave_room_now\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-3\",\"method\":\"device_action\",\"params\":{\"name\":\"room_exit_all\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-4\",\"method\":\"hangup\",\"params\":{\"action\":\"call_contact\",\"contact_name\":\"客厅\"}}",
    };
    for (size_t i = 0U; i < sizeof(extra_forbidden) / sizeof(extra_forbidden[0]); ++i) {
        feed_ai(ai_rtc, extra_forbidden[i]);
        settle();
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
        assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32003") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"status\":\"forbidden\"") != NULL);
    }
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* R10 (P0 UAF + Off-Owner HTTP): Concurrent xiaotai_live_reset() + immediate free(cs)
     * while AI handoff target HTTP (call_request & room_join) is in-flight on worker.
     * Under ASan+UBSan+LSan, missing enter_operation/s_view_depth barrier triggers instant UAF. */
    for (unsigned round = 0U; round < 2U; ++round) {
        ai313_setup(false);
        g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 30U + round};
        snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
        snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
        uint32_t *heap_cs = (uint32_t *)malloc(sizeof(*heap_cs));
        assert(heap_cs != NULL);
        *heap_cs = 0xC10D5E55U;
        g_ai313_heap_cs = heap_cs;

        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.voip_call = ai313_wx_call;
        ops.voip_access = wx_access;
        ops.voip_cancel = ai313_wx_cancel;
        ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
        ops.call_request = ai313_call_request;
        ops.room_join = ai313_room_join;
        ops.rtc_send_command = ai313_rtc_send_cmd;
        ops.rtc_subscribe_video = video_sub;
        ops.room_member_read = read_member;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)heap_cs, &ops);

        ai_rtc = ai313_start_active_ai();
        if (round == 0U) {
            g_ai313_pause_call_req = true;
            feed_ai(ai_rtc,
                        "{\"jsonrpc\":\"2.0\",\"id\":\"p0-call\",\"method\":\"device_action\","
                        "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
        } else {
            g_ai313_pause_room_join = true;
            feed_ai(ai_rtc,
                        "{\"jsonrpc\":\"2.0\",\"id\":\"p0-room\",\"method\":\"device_action\","
                        "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
        }
        assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
        pthread_t rtid;
        assert(pthread_create(&rtid, NULL, ai313_reset_thread, heap_cs) == 0);
        xiaotai_delay_ms(30U); /* give reset thread time to enter barrier wait */
        xiaotai_signal_give(&g_ai313_release);
        assert(pthread_join(rtid, NULL) == 0);
        g_ai313_heap_cs = NULL;
        assert(xiaotai_lease_idle());
    }

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    g_ai313_assert_off_owner = false;
    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_p0_p1_regressions");
}

static void test_issue_313_commit3_regressions(void)
{
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    /* C3-1 (R7 deterministic CI root cause):
     * AI_STOP queued while owner is busy, then ai_io_worker completes handoff
     * BEFORE owner dispatches AI_STOP. Must NOT dial target! */
    ai313_setup(false);
    uint64_t ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-r7\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    xiaotai_ui_request_t stop_ai = make_req(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_ui_post(&stop_ai) == XIAOTAI_OK);
    /* Release ai_io_worker while owner is STILL held, so worker sets ai_handoff_done_pending first! */
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(40U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.last_dial_peer[0] == '\0');
    assert(xiaotai_lease_idle());

    /* C3-2 (Deterministic RTC_CLOSED before reply-fail consumption):
     * RTC_CLOSED enqueued while owner is busy, then worker sets ai_handoff_done_pending + reply_failed
     * BEFORE owner runs rtc_event_job. Must NEVER bounce dead AI back to ACTIVE! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-closed\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    const xiaotai_cloud_service_rtc_event closed_dead = {.generation = ai_rtc,
                                                         .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                         .result = XIAOTAI_FAIL};
    assert(xiaotai_live_feed_rtc_event(&closed_dead) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(40U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* C3-3 (1681/1539): Answer preemption clears pending handoff, then activity_begin fails
     * during ENDING (e.g. direct restart pending does not revoke AI yet causes
     * xiaotai_activity_begin to return BUSY) -> AI MUST NOT wedge in ENDING! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-1539\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    const xiaotai_cloud_service_call_signal inc_blk = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-blk-1539",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc_blk) == XIAOTAI_OK);
    owner_ping_only();
    /* Direct restart with a restart hold does NOT revoke AI (stays ENDING),
     * yet makes xiaotai_activity_begin(&call_act) at line 1539 return XIAOTAI_ERR_BUSY! */
    xiaotai_restart_hold();
    xiaotai_err_t rerr = XIAOTAI_FAIL;
    assert(xiaotai_run(ai313_request_direct_restart_owner, &rerr) == XIAOTAI_OK);
    owner_ping_only();
    assert(rerr == XIAOTAI_OK);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ENDING);
    xiaotai_ui_request_t ans_blk = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans_blk) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           snap_now().call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_restart_release();

    /* C3-4 (4295/4996/4514-4538): HANGUP before async device call_request returns MUST send
     * call_cancel compensation once call_request finishes with a room! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-hup\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    xiaotai_ui_request_t hup_early = make_req(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(xiaotai_ui_post(&hup_early) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_cloud.call_cancel_calls == 1U);
    assert(xiaotai_lease_idle());

    /* C3-5 (3981/4509-4536, cf. cloud_requests.c:867): Early VOIP_ANSWERED arriving BEFORE
     * voip_call returns MUST be accepted (transitioning to CONNECTING) and NEVER cancelled
     * when voip_call subsequently returns OK! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_emit_early_wx_answer = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-wx-early\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    settle();
    assert(g_ai313_wx_calls == 1U);
    assert(g_ai313_wx_cancels == 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_ai313_wx_cancels == 0U);

    /* C3-6 (2677-2707): Room cancelled while room_join is in-flight MUST abort immediately,
     * NEVER call room_assignment/room_connect and NEVER write active_room! */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 40};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_room_join = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-rm-cancel\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    xiaotai_ui_request_t leave_rm = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_rm) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_ai313_room_assign_calls == 0U && g_ai313_room_connect_calls == 0U);
    assert(g_cloud.room_leave_calls == 0U && xiaotai_lease_idle());

    /* C3-7 (2624/2667/4533/4588): Offline during async dial & async room MUST release
     * pre-acquired ③ activity lease so subsequent sessions are NOT deadlocked! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-off-dial\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 41};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_room_join = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-off-room\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_ai313_room_assign_calls == 0U && g_ai313_room_connect_calls == 0U);

    /* C3-8 (4258/4284/1356): Deadline written BEFORE timer start -> short dial timeout
     * fires reliably (never dropped as stale) and cleans up lease + cancels late room. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-dl\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    /* Wait past ring_timeout_ms (300ms) while call_request is still in-flight. */
    xiaotai_delay_ms(380U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           snap_now().call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_cloud.call_cancel_calls == 1U && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    g_ai313_assert_off_owner = false;
    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_commit3_regressions");
}

typedef struct {
    atomic_uint reprov_calls;
    atomic_uint reset_calls;
    xiaotai_err_t reprov_err;
    xiaotai_err_t reset_err;
    bool pause_reprov;
    bool pause_reset;
    bool observed_snap_ok;
    bool observed_reprov_bit_clear;
    bool observed_reset_bit_clear;
    bool observed_no_activity;
    xiaotai_signal_t entered;
    xiaotai_signal_t release;
} sys_hook_fixture_t;

static xiaotai_err_t fake_sys_reprovision(void *ctx)
{
    sys_hook_fixture_t *f = (sys_hook_fixture_t *)ctx;
    atomic_fetch_add(&f->reprov_calls, 1U);
    /* Verify live_lock is NOT held during callback and bit 25 is cleared while running. */
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK) {
        f->observed_snap_ok = true;
        f->observed_reprov_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U;
    }
    f->observed_no_activity = xiaotai_lease_idle();
    if (f->pause_reprov) {
        xiaotai_signal_give(&f->entered);
        (void)xiaotai_signal_take(&f->release, 5000U);
    }
    return f->reprov_err;
}

static xiaotai_err_t fake_sys_factory_reset(void *ctx)
{
    sys_hook_fixture_t *f = (sys_hook_fixture_t *)ctx;
    atomic_fetch_add(&f->reset_calls, 1U);
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK) {
        f->observed_snap_ok = true;
        f->observed_reprov_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U;
        f->observed_reset_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U;
    }
    f->observed_no_activity = xiaotai_lease_idle();
    if (f->pause_reset) {
        xiaotai_signal_give(&f->entered);
        (void)xiaotai_signal_take(&f->release, 5000U);
    }
    return f->reset_err;
}

static void concurrent_live_reset_task(void *arg)
{
    xiaotai_signal_t *done = (xiaotai_signal_t *)arg;
    xiaotai_live_reset();
    xiaotai_signal_give(done);
    xiaotai_task_exit();
}

static void test_issue_313_actions_25_26_27_full(void)
{
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sys_hooks = {
        .reprovision = fake_sys_reprovision,
        .factory_reset = fake_sys_factory_reset,
        .ctx = &fix,
    };

    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);

    /* 1. External post of REPROVISION(25) and FACTORY_RESET(26) MUST strictly return NOT_ALLOWED
     * even before hooks are installed, and malformed payloads MUST return INVALID_ARG. */
    xiaotai_ui_request_t req_reprov = make_req(XIAOTAI_UI_REPROVISION, 0U);
    xiaotai_ui_request_t req_reset = make_req(XIAOTAI_UI_FACTORY_RESET, 0U);
    xiaotai_ui_request_t req_join_assigned = make_req(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0U);
    assert(xiaotai_ui_post_external(&req_reprov) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_external(&req_reset) == XIAOTAI_ERR_NOT_ALLOWED);

    const uint8_t checked_actions[3] = {
        XIAOTAI_UI_REPROVISION, XIAOTAI_UI_FACTORY_RESET, XIAOTAI_UI_ROOM_JOIN_ASSIGNED
    };
    for (unsigned i = 0U; i < 3U; ++i) {
        xiaotai_ui_request_t bad = make_req(checked_actions[i], 1U);
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.value = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.muted = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.invite.code[0] = '1';
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.reserved[0] = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
    }

    /* 2. Without system hooks installed, action bits 25 and 26 MUST be 0 and local post MUST
     * return INVALID_STATE. */
    xiaotai_ui_snapshot_t s = snap_now();
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_ERR_INVALID_STATE);

    /* 3. Install system hooks -> bits 25 & 26 become enabled; external post STILL NOT_ALLOWED. */
    xiaotai_live_set_system_hooks(&sys_hooks);
    s = snap_now();
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert(xiaotai_ui_post_external(&req_reprov) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_external(&req_reset) == XIAOTAI_ERR_NOT_ALLOWED);

    /* 4. REPROVISION gated out during active call (RINGING), enabled again after REJECT;
     * when idle or during AI session, cleanly winds down AI and invokes hook off live_lock. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "call-reprov-gate",
        .caller_id = "peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_request_t rej = make_req(XIAOTAI_UI_REJECT, s.call.generation);
    assert(xiaotai_ui_post(&rej) == XIAOTAI_OK);
    settle();
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);

    /* Trigger REPROVISION while AI is active -> tears down AI & releases ③ lease before hook. */
    xiaotai_ui_request_t ai_start = make_req(XIAOTAI_UI_AI_START, 0U);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && !xiaotai_lease_idle());
    fix.reprov_err = XIAOTAI_ERR_BUSY;
    const uint32_t fail_before = snap_now().last_failures;
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 1U);
    assert(fix.observed_snap_ok && fix.observed_reprov_bit_clear && fix.observed_no_activity);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(snap_now().last_failures == fail_before + 1U);
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);

    /* Retry REPROVISION with OK -> succeeds cleanly. */
    fix.reprov_err = XIAOTAI_OK;
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 2U);

    /* 5. ROOM_JOIN_ASSIGNED(27) without assigned room MUST NOT call room_create, clears stale
     * room_code, increments last_failures, and stays IDLE with zero activity lease leaked. */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 9, .id = "old", .code = "111222"};
    xiaotai_ui_request_t sync_req = make_req(XIAOTAI_UI_ROOM_SYNC, 0U);
    assert(xiaotai_ui_post(&sync_req) == XIAOTAI_OK);
    settle();
    assert(strcmp(snap_now().room_code, "111222") == 0);

    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = false, .version = 10};
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    const uint32_t room_fails_before = snap_now().last_failures;
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) != 0U);
    assert(xiaotai_ui_post(&req_join_assigned) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_assignment_calls == 1U);
    assert(g_cloud.room_create_calls == 0U);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && snap_now().room_code[0] == '\0');
    assert(snap_now().last_failures == room_fails_before + 1U && xiaotai_lease_idle());

    /* 6. ROOM_JOIN_ASSIGNED(27) with pre-assigned room joins cleanly (room_create_calls == 0),
     * including preempting active live_view (room=4 > view=3)! */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 12};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-assigned-42");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "424242");
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) != 0U);
    assert(xiaotai_ui_post_external(&req_join_assigned) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_assignment_calls == 1U && g_cloud.room_create_calls == 0U);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING &&
           strcmp(snap_now().room_code, "424242") == 0);
    xiaotai_ui_request_t leave_r = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_r) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 7. Regression check: XIAOTAI_UI_ROOM_JOIN(9) without assigned room STILL creates a room! */
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = false, .version = 0};
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    xiaotai_ui_request_t req_room_create = make_req(XIAOTAI_UI_ROOM_JOIN, 0U);
    assert(xiaotai_ui_post(&req_room_create) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_create_calls == 1U && snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    leave_r = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_r) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* 8. FACTORY_RESET(26): error recovery restores bit 26; success during active call tears down
     * call, clears bits 25/26/new-sessions (idempotent), and async failure notification restores bit 26. */
    fix.reset_err = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reset_calls) == 1U);
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);

    xiaotai_cloud_service_call_signal inc2 = inc;
    inc2.online_generation = 2U;
    assert(xiaotai_live_feed_call_signal(&inc2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    fix.reset_err = XIAOTAI_OK;
    fix.observed_snap_ok = fix.observed_reprov_bit_clear = fix.observed_reset_bit_clear = false;
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reset_calls) == 2U);
    assert(fix.observed_snap_ok && fix.observed_reprov_bit_clear && fix.observed_reset_bit_clear &&
           fix.observed_no_activity);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) == 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_live_notify_system_reset_failed();
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);

    /* 9. P1-3: Queueing AI_START or VIEW_OPEN right behind FACTORY_RESET(26) before owner
     * drains MUST reject both and never start a session during system_resetting! */
    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    fix.reprov_err = XIAOTAI_OK;
    fix.reset_err = XIAOTAI_OK;
    fix.pause_reprov = false;
    fix.pause_reset = false;
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    xiaotai_ui_request_t view_open = make_req(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&view_open) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);

    /* 10. Operation barrier: concurrent xiaotai_live_reset() while reprovision or factory_reset
     * hook is in flight MUST wait until callback exits (zero UAF / zero deadlock). */
    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    xiaotai_live_set_system_hooks(&sys_hooks);
    fix.pause_reprov = true;
    xiaotai_signal_t reset_done;
    assert(xiaotai_signal_init(&reset_done) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&fix.entered, 2000U));
    xiaotai_task_t rtask;
    const xiaotai_task_config_t rcfg = {
        .name = "test_reset_25",
        .entry = concurrent_live_reset_task,
        .arg = &reset_done,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&rcfg, &rtask) == XIAOTAI_OK);
    /* Reset MUST wait while callback is inside enter_operation() barrier. */
    assert(!xiaotai_signal_take(&reset_done, 40U));
    xiaotai_signal_give(&fix.release);
    assert(xiaotai_signal_take(&reset_done, 2000U));
    xiaotai_signal_deinit(&reset_done);
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);

    puts("  [pass] issue_313_actions_25_26_27_full");
}

typedef struct {
    const char *name;
    uint32_t mask;
    int64_t timeout_us;
    xiaotai_err_t err;
    xiaotai_lease_key_t key;
    xiaotai_lease_snapshot_t snap;
} lease_probe_ctx_t;

static void lease_probe_request_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    const xiaotai_lease_request_t req = {
        .name = p->name,
        .generation = 9999U,
        .resources = p->mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + p->timeout_us,
    };
    p->err = xiaotai_lease_request(&req, &p->key);
    if (p->err == XIAOTAI_OK) (void)xiaotai_lease_snapshot(p->key, &p->snap);
}

static void lease_probe_snap_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    p->err = xiaotai_lease_snapshot(p->key, &p->snap);
}

static void lease_probe_return_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    p->err = xiaotai_lease_confirm_return(p->key, p->mask);
}

static void lease_probe_advance_owner(void *ctx)
{
    const int64_t delta_us = *(const int64_t *)ctx;
    xiaotai_os_host_advance_us(delta_us);
}

static void test_b2_2_resource_lease_arbitration(void)
{
    /* 1. Active live_view MUST hold a resource_lease (NOT legacy xiaotai_activity)
     *    and external higher-priority xiaotai_lease_request MUST trigger async 5-step
     *    teardown + explicit confirm_return before granting! */
    boot_env(500U, 500U);
    assert(xiaotai_lease_idle());
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(!xiaotai_lease_idle());
    assert(!xiaotai_activity_active());

    /* Equal/lower priority request must fail BUSY without disturbing view. */
    lease_probe_ctx_t low = {.name = "view", .mask = XIAOTAI_RESOURCE_LINK, .timeout_us = 3000000LL};
    assert(xiaotai_run(lease_probe_request_owner, &low) == XIAOTAI_OK);
    settle();
    assert(low.err == XIAOTAI_ERR_BUSY);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Higher-priority request ("ai") preempts view asynchronously via resource_lease.h! */
    lease_probe_ctx_t high = {
        .name = "ai",
        .mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK);
    assert(high.snap.pending == high.mask && high.snap.held == 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_sub_audio_calls == 2U && !g_cloud.last_sub_audio_on);
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);

    assert(xiaotai_run(lease_probe_snap_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK && high.snap.held == high.mask && high.snap.pending == 0U);
    assert(xiaotai_run(lease_probe_return_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK && xiaotai_lease_idle());

    /* 2. 3-second timeout isolation: if view RTC_IDLE stays BUSY across the 3s handoff
     *    deadline, framework reclaims view's bits into recovering (blocking new grants),
     *    waiter times out, and once RTC_IDLE succeeds view confirms recovery -> idle! */
    boot_env(500U, 500U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;

    lease_probe_ctx_t waiter = {
        .name = "call",
        .mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &waiter) == XIAOTAI_OK);
    settle();
    assert(waiter.err == XIAOTAI_OK && waiter.snap.pending == waiter.mask);

    /* Advance monotonic clock past 3s while RTC_IDLE is still BUSY. */
    int64_t advance = 3100000LL;
    assert(xiaotai_run(lease_probe_advance_owner, &advance) == XIAOTAI_OK);
    settle();

    /* Waiter key is retired (TIMED_OUT); resources are isolated in recovering (BUSY)! */
    assert(xiaotai_run(lease_probe_snap_owner, &waiter) == XIAOTAI_OK);
    settle();
    assert(waiter.err == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_lease_idle());
    lease_probe_ctx_t blocked = {
        .name = "call",
        .mask = XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &blocked) == XIAOTAI_OK);
    settle();
    assert(blocked.err == XIAOTAI_ERR_BUSY);

    /* Unblock RTC_IDLE -> view drain completes and confirms recovery -> idle! */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while (!xiaotai_lease_idle() && xiaotai_time_us() < dl) xiaotai_delay_ms(10U);
    settle();
    assert(xiaotai_lease_idle());
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);

    /* 3. Reset with active + reclaimed/draining leases releases everything cleanly (zero leak). */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE && !xiaotai_lease_idle());
    xiaotai_live_reset();
    settle();
    assert(xiaotai_lease_idle());
    puts("  [pass] b2_2_resource_lease_arbitration");
}

#include "live_busy_fixture.h"

/* Only the worker sees a full FIFO. Reset and hangup must cancel its
 * outstanding call-info delivery well before the answer timer expires. */
static void test_cancel_info_post(bool reset)
{
    busy_boot();
    assert(!xiaotai_signal_init(&info_posted));
    atomic_store(&block_info_post, true);
    busy_begin(BUSY_CALL);
    assert(xiaotai_signal_take(&info_posted, 1000));
    const int64_t start = xiaotai_time_us();
    if (reset) xiaotai_live_reset();
    else busy_end_by_user(BUSY_CALL);
    assert(!xiaotai_live_wait_workers_idle(500));
    assert(xiaotai_time_us() - start < 1000000);
    atomic_store(&block_info_post, false);
    xiaotai_signal_deinit(&info_posted);
    assert(xiaotai_lease_idle());
}

static bool busy_wait(enum busy_flow flow, bool up, uint32_t ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)ms * 1000;
    do {
        const xiaotai_ui_snapshot_t s = snap_now();
        const uint8_t state = flow == BUSY_AI ? s.ai.state : flow == BUSY_ROOM ? s.room.state : s.call.state;
        const uint8_t want = flow == BUSY_CALL ? (up ? XIAOTAI_UI_CALL_TALKING : XIAOTAI_UI_CALL_IDLE)
                                               : (up ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE);
        if (state == want) return true;
        xiaotai_delay_ms(5U);
    } while (xiaotai_time_us() < deadline);
    return false;
}

static void busy_wait_hits(unsigned want)
{
    for (unsigned i = 0U; i < 400U && atomic_load(&busy_hits) < want; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&busy_hits) >= want);
}

static void test_busy_dial_and_commands(void)
{
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    for (unsigned i = 0; i < 2; ++i) {
        busy_boot();
        assert(!xiaotai_live_set_contacts(&peer, 1U));
        settle();
        busy_arm(i ? BUSY_RTC_START : BUSY_ACCESS, 2U, XIAOTAI_OK);
        busy_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(wait_until(dial_completed, 1000U));
        settle();
        assert(call_dialing() && g_cloud.rtc_start_calls == 1U && busy_hits == 2U);
        assert(dial_attempts == (i ? 1U : 3U));
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    }

    /* A platform failure is final, even when the same entry point can return BUSY. */
    busy_boot();
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    busy_arm(BUSY_ACCESS, 0U, XIAOTAI_FAIL);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(dial_attempts == 1U && !g_cloud.rtc_start_calls);

    busy_boot();
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    busy_arm(BUSY_ACCESS, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_CALL);
    assert(busy_wait(BUSY_CALL, false, 500U));
    assert(!xiaotai_live_wait_workers_idle(500U));
    assert(!g_cloud.last_dial_peer[0] && !g_cloud.rtc_start_calls);

    busy_boot();
    busy_begin(BUSY_AI);
    assert(busy_wait(BUSY_AI, true, 2000U));
    settle();
    const uint64_t gen = snap_now().ai.generation;
    busy_arm(BUSY_COMMAND, 2U, XIAOTAI_OK);
    view_post(XIAOTAI_UI_AI_SUBMIT, gen);
    assert(busy_hits == 2U && strstr(g_cloud.last_cmd_payload, "submit_speech"));
    caption_piece(g_cloud.last_rtc_gen, "speaking", "happy", false);
    busy_arm(BUSY_COMMAND, 2U, XIAOTAI_OK);
    view_post(XIAOTAI_UI_AI_INTERRUPT, gen);
    assert(busy_hits == 2U && strstr(g_cloud.last_cmd_payload, "interrupt"));
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
}

static void busy_open_room(void)
{
    busy_begin(BUSY_ROOM);
    for (unsigned i = 0U; i < 400U && atomic_load(&busy_step) == BUSY_COMMAND && atomic_load(&busy_left); ++i) {
        xiaotai_delay_ms(5U);
    }
    settle();
    for (unsigned i = 0U; i < 40U && !g_cloud.rtc_cmd_calls; ++i) {
        xiaotai_delay_ms(10U);
        settle();
    }
    join_ack();
}

/* Sends the talk command and reports whether the platform heard it. */
static bool busy_talk_heard(void)
{
    g_cloud.last_cmd_payload[0] = '\0';
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    settle();
    return snap_now().ptt && !strcmp(g_cloud.last_cmd_payload, "set_mic_state speaking");
}

/* The platform says BUSY only after the test lets it. */
static xiaotai_err_t busy_late_mic(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *q)
{
    if (q->action != XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC || atomic_load(&busy_step) != BUSY_COMMAND)
        return fc_rtc_send(s, q);
    xiaotai_signal_give(&view_entered);
    assert(xiaotai_signal_take(&view_resume, 5000U));
    return XIAOTAI_ERR_BUSY;
}

/* Answering, starting AI and joining a room all wait the refresh out. */
static void test_busy_platform_only_delays(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; } cases[] = {
        {BUSY_AI, BUSY_ACCESS}, {BUSY_AI, BUSY_ROLE}, {BUSY_AI, BUSY_RTC_START}, {BUSY_AI, BUSY_CONNECT},
        {BUSY_AI, BUSY_SUBSCRIBE}, {BUSY_AI, BUSY_COMMAND}, {BUSY_AI, BUSY_PUMP},
        {BUSY_CALL, BUSY_ACCESS}, {BUSY_CALL, BUSY_RTC_START}, {BUSY_CALL, BUSY_CONNECT},
        {BUSY_CALL, BUSY_SUBSCRIBE}, {BUSY_CALL, BUSY_COMMAND}, {BUSY_CALL, BUSY_PUMP},
        {BUSY_ROOM, BUSY_CONNECT}, {BUSY_ROOM, BUSY_COMMAND},
    };
    for (unsigned i = 0U; i < sizeof cases / sizeof *cases; ++i) {
        const enum busy_flow flow = cases[i].flow;
        printf("  busy flow=%u step=%u\n", (unsigned)flow, (unsigned)cases[i].step);
        fflush(stdout);
        busy_boot();
        busy_arm(cases[i].step, 2U, XIAOTAI_OK);
        if (flow == BUSY_ROOM) busy_open_room();
        else busy_begin(flow);
        assert(busy_wait(flow, true, 2000U));
        settle();
        assert(atomic_load(&busy_hits) == 2U && snap_now().last_failures == 0U);
        if (flow == BUSY_CALL) assert(atomic_load(&busy_infos) == 1U); /* one access is enough */
        if (flow == BUSY_AI) assert(strstr(g_cloud.cmd_history[0], "role-default"));
        busy_end_by_user(flow);
        assert(busy_wait(flow, false, 1000U));
        settle();
        assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_platform_only_delays");
}

/* Nobody waits any longer once the session is over, and a user's own stop is not a failure. */
static void test_busy_wait_stops_with_session(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; enum busy_end end; } cases[] = {
        {BUSY_AI, BUSY_ACCESS, BUSY_END_USER}, {BUSY_AI, BUSY_RTC_START, BUSY_END_USER},
        {BUSY_AI, BUSY_CONNECT, BUSY_END_USER}, {BUSY_AI, BUSY_PUMP, BUSY_END_USER},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_USER}, {BUSY_CALL, BUSY_SUBSCRIBE, BUSY_END_USER},
        {BUSY_ROOM, BUSY_COMMAND, BUSY_END_USER},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_OFFLINE}, {BUSY_AI, BUSY_PUMP, BUSY_END_OFFLINE},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_OFFLINE}, {BUSY_CALL, BUSY_SUBSCRIBE, BUSY_END_OFFLINE},
        {BUSY_ROOM, BUSY_COMMAND, BUSY_END_OFFLINE},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_NEW_ONLINE}, {BUSY_CALL, BUSY_ACCESS, BUSY_END_NEW_ONLINE},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_RESET}, {BUSY_AI, BUSY_CONNECT, BUSY_END_RESET},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_RESET}, {BUSY_ROOM, BUSY_COMMAND, BUSY_END_RESET},
    };
    for (unsigned i = 0U; i < sizeof cases / sizeof *cases; ++i) {
        const enum busy_flow flow = cases[i].flow;
        const enum busy_end end = cases[i].end;
        printf("  busy flow=%u step=%u end=%u\n", (unsigned)flow, (unsigned)cases[i].step, (unsigned)end);
        fflush(stdout);
        busy_boot();
        if (flow == BUSY_ROOM) {
            busy_open_room();
            busy_arm(cases[i].step, BUSY_FOREVER, XIAOTAI_OK);
            busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
        } else {
            busy_arm(cases[i].step, BUSY_FOREVER, XIAOTAI_OK);
            busy_begin(flow);
        }
        busy_wait_hits(2U);
        const int64_t from = xiaotai_time_us();
        if (end == BUSY_END_USER) busy_end_by_user(flow);
        else if (end == BUSY_END_OFFLINE) assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
        else if (end == BUSY_END_NEW_ONLINE) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        else xiaotai_live_reset();
        if (end == BUSY_END_RESET) {
            assert(xiaotai_time_us() - from < 1000000LL);
        } else {
            assert(busy_wait(flow, false, end == BUSY_END_USER ? 300U : 1000U));
            settle();
            const xiaotai_ui_snapshot_t s = snap_now();
            const bool failed = end != BUSY_END_USER;
            if (flow == BUSY_CALL) {
                assert(s.call.end_reason == (failed ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_LOCAL_HANGUP));
            } else {
                assert(s.last_failures == (failed ? 1U : 0U));
            }
        }
        const unsigned hits = atomic_load(&busy_hits);
        xiaotai_delay_ms(LIVE_RTC_DRAIN_RETRY_MS + 20U);
        assert(atomic_load(&busy_hits) == hits);
        if (end != BUSY_END_RESET) assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_wait_stops_with_session");
}

/* The wait has an end, and any other error still fails at its first answer. */
static void test_busy_wait_limit_and_other_errors(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; } cases[] = {
        {BUSY_AI, BUSY_ACCESS}, {BUSY_AI, BUSY_PUMP}, {BUSY_CALL, BUSY_ACCESS}, {BUSY_CALL, BUSY_SUBSCRIBE},
        {BUSY_ROOM, BUSY_COMMAND},
    };
    for (unsigned i = 0U; i < 2U * (sizeof cases / sizeof *cases); ++i) {
        const enum busy_flow flow = cases[i / 2U].flow;
        const enum busy_step step = cases[i / 2U].step;
        const bool limit = i % 2U == 0U;
        printf("  busy flow=%u step=%u limit=%d\n", (unsigned)flow, (unsigned)step, limit);
        fflush(stdout);
        busy_boot();
        if (flow == BUSY_ROOM) busy_open_room();
        live_lock_acquire();
        g_live.busy_wait_ms = limit ? 100U : 0U;
        live_lock_release();
        busy_arm(step, limit ? BUSY_FOREVER : 1U, XIAOTAI_FAIL);
        if (flow == BUSY_ROOM) busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
        else busy_begin(flow);
        assert(busy_wait(flow, false, 1000U));
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        if (flow != BUSY_CALL) assert(s.last_failures == 1U);
        else assert(s.call.end_reason == (step == BUSY_PUMP ? XIAOTAI_UI_MEDIA_FAILED : XIAOTAI_UI_CLOUD_FAILED));
        assert(limit ? atomic_load(&busy_hits) >= 2U : atomic_load(&busy_hits) == 1U);
        busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
        settle();
        assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_wait_limit_and_other_errors");
}

/* Pressing the talk key over and over while the platform is busy keeps the room,
 * and the server ends up with the last key state. */
static void test_busy_talk_key_keeps_room(void)
{
    busy_boot();
    busy_open_room();
    const uint64_t room = snap_now().room.generation;
    for (unsigned last = 0U; last < 2U; ++last) {
        busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
        for (unsigned i = 0U; i < 3U * LIVE_AI_IO_CAP + last; ++i) {
            busy_post(i % 2U ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK, room);
        }
        busy_wait_hits(2U);
        busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.room.state == XIAOTAI_UI_SESSION_ACTIVE && s.room.generation == room && !s.last_failures);
        assert(s.ptt == last && !strcmp(g_cloud.last_cmd_payload,
                                        last ? "set_mic_state speaking" : "set_mic_state off"));
    }
    /* Free again: each press goes out by itself. */
    const unsigned calls = g_cloud.rtc_cmd_calls;
    view_post(XIAOTAI_UI_ROOM_LISTEN, room);
    view_post(XIAOTAI_UI_ROOM_TALK, room);
    assert(g_cloud.rtc_cmd_calls == calls + 2U && strstr(g_cloud.last_cmd_payload, "speaking"));
    view_post(XIAOTAI_UI_ROOM_LEAVE, room);
    puts("  [pass] busy_talk_key_keeps_room");
}

/* A talk command that was waiting when the room ended leaves nothing behind: the
 * talk key works in the next room. */
static void test_busy_talk_key_in_next_room(void)
{
    /* The user leaves while the command waits. */
    busy_boot();
    busy_open_room();
    busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_ROOM);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
    settle();
    busy_open_room();
    assert(busy_talk_heard());

    /* The room drops first, and the platform says BUSY only after that. */
    busy_boot();
    live_lock_acquire();
    g_live.cloud_ops.rtc_send = busy_late_mic;
    live_lock_release();
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK && xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    busy_open_room();
    busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    assert(xiaotai_signal_take(&view_entered, 1000U));
    const xiaotai_cloud_service_rtc_event closed = {.generation = g_cloud.last_rtc_gen,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_FAIL};
    assert(xiaotai_live_feed_rtc_event(&closed) == XIAOTAI_OK);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
    xiaotai_signal_give(&view_resume);
    settle();
    busy_open_room();
    assert(busy_talk_heard());
    puts("  [pass] busy_talk_key_in_next_room");
}

/* A member change that meets a busy platform is read again without another change. */
static void test_busy_members_are_read_again(void)
{
    busy_boot();
    busy_open_room();
    const uint64_t rtc = g_cloud.last_rtc_gen;
    /* Each round comes after the limit of the one before, and gets a full wait again. */
    for (unsigned round = 0U; round < 2U; ++round) {
        if (round) xiaotai_delay_ms(400U);
        live_lock_acquire();
        g_live.busy_wait_ms = 400U;
        live_view_set_room_members_locked(0U);
        live_lock_release();
        busy_arm(BUSY_MEMBERS, 2U, XIAOTAI_OK);
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
        assert(atomic_load(&busy_hits) == 1U && snap_now().room_members == 0U);
        for (unsigned i = 0U; i < 200U && snap_now().room_members != 2U; ++i) xiaotai_delay_ms(5U);
        assert(snap_now().room_members == 2U && atomic_load(&busy_hits) == 2U);
    }
    busy_arm(BUSY_MEMBERS, BUSY_FOREVER, XIAOTAI_OK);
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_ROOM);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    settle();
    const unsigned hits = atomic_load(&busy_hits);
    xiaotai_delay_ms(LIVE_RTC_DRAIN_RETRY_MS + 20U);
    assert(atomic_load(&busy_hits) == hits && xiaotai_lease_idle());
    puts("  [pass] busy_members_are_read_again");
}

static void test_b2_2_memo1_wx_early_answer_business_busy(void)
{
    ai313_setup(false);
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.business_held, false);
    const uint64_t ai_rtc = ai313_start_active_ai();
    g_ai313_emit_early_wx_answer = true;
    g_ai313_hold_business_on_early_wx = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"memo1-wx\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (snap_now().call.state != XIAOTAI_UI_CALL_CONNECTING && xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    settle();
    assert(g_ai313_wx_calls == 1U);
    assert(g_ai313_wx_cancels == 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_ai313_wx_cancels == 0U);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
    puts("  [pass] b2_2_memo1_wx_early_answer_business_busy");
}

static void memo2_bus_rtc_handler(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}

static xiaotai_err_t memo2_bus_init(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, memo2_bus_rtc_handler, NULL);
}

static void test_b2_2_memo2_bus_backlog_gt80ms_terminal_order(void)
{
    /* Simulate real production bus path (live_start.c:946): terminal RTC_CLOSED is
     * emitted via xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC) while the owner
     * is stalled for >100ms (>80ms drain retry timer). When owner resumes, framework
     * runs timers_run() BEFORE popping the queued bus event; dead AI MUST NOT bounce
     * back to ACTIVE! */
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    xiaotai_framework_reset();
    xiaotai_live_reset();
    memset(&g_cloud, 0, sizeof g_cloud);
    g_cloud.auto_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;
    memset(&g_media, 0, sizeof g_media);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    g_media.volume = 60U;
    memset(&g_asm, 0, sizeof g_asm);
    g_asm.net.online = true;

    static const xiaotai_priority_t k_priorities[] = {
        {"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0},
    };
    static const xiaotai_module_t live_mod = {.name = "live", .init = reg_module_init};
    static const xiaotai_module_t bus_mod = {.name = "memo2_bus", .init = memo2_bus_init};
    static const xiaotai_module_t *const mods[] = {&live_mod, &bus_mod};
    const xiaotai_framework_config_t fw = {
        .priorities = k_priorities,
        .modules = mods,
        .module_count = 2U,
    };
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.rtc_send_command = ai313_rtc_send_cmd;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    xiaotai_live_set_media(&k_fake_media_ops);
    const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot,
        .pump_start = fa_pump_start,
        .pump_stop = fa_pump_stop,
    };
    xiaotai_live_set_assembly(&hooks);
    assert(xiaotai_live_set_device_id("memo2-dev") == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    const xiaotai_cloud_service_contact dev = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-living", .name = "客厅",
        .online_known = true, .online = true,
    };
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();

    const uint64_t ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"memo2-id\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));

    /* Hold owner >110ms (>80ms drain retry timer) while enqueuing terminal RTC_CLOSED on real bus. */
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    const xiaotai_cloud_service_rtc_event closed_bus = {
        .generation = ai_rtc,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
        .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &closed_bus, sizeof(closed_bus)) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(120U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;

    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    puts("  [pass] b2_2_memo2_bus_backlog_gt80ms_terminal_order");
}

static void test_b2_2_memo3_room_closed_or_cancel_during_token_window(void)
{
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);

    for (unsigned mode = 0U; mode < 2U; ++mode) {
        ai313_setup(false);
        g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 50U + mode};
        snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-token-win");
        snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
        const uint64_t ai_rtc = ai313_start_active_ai();
        const unsigned rtc_starts_before = g_cloud.rtc_start_calls;

        g_ai313_pause_room_connect = true;
        feed_ai(ai_rtc,
                    "{\"jsonrpc\":\"2.0\",\"id\":\"memo3-rm\",\"method\":\"device_action\","
                    "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
        assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);

        if (mode == 0U) {
            /* Deliver ROOM_CLOSED during token fetch with SAME assignment_version! */
            xiaotai_cloud_service_room_signal rsig = {
                .online_generation = 1U,
                .assignment_version = 50U + mode,
                .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED,
            };
            snprintf(rsig.room_id, sizeof rsig.room_id, "room-token-win");
            assert(xiaotai_run(room_job, &rsig) == XIAOTAI_OK);
            owner_ping_only();
        } else {
            /* Deliver ROOM_CANCEL during token fetch! */
            const xiaotai_cloud_service_call_signal csig = {
                .online_generation = 1U,
                .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL,
                .room_id = "room-token-win",
            };
            assert(xiaotai_live_feed_call_signal(&csig) == XIAOTAI_OK);
            owner_ping_only();
        }

        /* Now let late room_connect (token) return OK! */
        xiaotai_signal_give(&g_ai313_release);
        settle();

        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
        assert(g_live.room.active.id[0] == '\0');
        assert(g_cloud.rtc_start_calls == rtc_starts_before);
        assert(xiaotai_lease_idle());
    }

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    puts("  [pass] b2_2_memo3_room_closed_or_cancel_during_token_window");
}

static void test_b2_2_memo7_actions25_26_drain_and_late_call_guard(void)
{
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sys_hooks = {
        .reprovision = fake_sys_reprovision,
        .factory_reset = fake_sys_factory_reset,
        .ctx = &fix,
    };

    /* 7a: Action 25 (REPROVISION) while live_view is active with slow async unsub_14
     *     MUST wait for unsub_14 -> pump_stop -> media_stop -> rtc_idle -> confirm_return
     *     convergence BEFORE invoking reprovision hook! */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_release) == XIAOTAI_OK);
    g_cloud.sub_audio_sigs_ready = true;
    xiaotai_live_set_system_hooks(&sys_hooks);

    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    vt_reset();
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t req_reprov = make_req(XIAOTAI_UI_REPROVISION, 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 2000U));
    xiaotai_delay_ms(40U);
    /* Hook MUST NOT have fired while unsub_14 is still in flight, and lease MUST NOT be early-returned! */
    assert(atomic_load(&fix.reprov_calls) == 0U);
    assert(!xiaotai_lease_idle());

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    const int64_t dl7a = xiaotai_time_us() + 2000000LL;
    while (atomic_load(&fix.reprov_calls) == 0U && xiaotai_time_us() < dl7a) xiaotai_delay_ms(5U);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 1U);
    assert(fix.observed_no_activity);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 7b: Action 26 (FACTORY_RESET) while live_view is ALREADY closing (view_closing == true)
     *     MUST NOT prematurely release view lease and MUST wait for full 5-step convergence! */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t req_close = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&req_close) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 2000U));

    const xiaotai_ui_request_t req_reset = make_req(XIAOTAI_UI_FACTORY_RESET, 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&fix.reset_calls) == 0U);
    assert(!xiaotai_lease_idle());

    /* 7c: Late CALL_INCOMING and VOIP_INCOMING during draining / system_resetting MUST be
     *     rejected and NEVER enter RINGING! */
    const xiaotai_cloud_service_call_signal late_dev = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "late-dev-room",
        .caller_id = "late-peer",
    };
    const unsigned rej_before = g_cloud.call_reject_calls;
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    xiaotai_delay_ms(20U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.call_reject_calls == rej_before + 1U);

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    const int64_t dl7b = xiaotai_time_us() + 2000000LL;
    while (atomic_load(&fix.reset_calls) == 0U && xiaotai_time_us() < dl7b) xiaotai_delay_ms(5U);
    settle();
    assert(atomic_load(&fix.reset_calls) == 1U);
    assert(fix.observed_no_activity);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* Late CALL_INCOMING after system_resetting is set MUST still be rejected! */
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.call_reject_calls == rej_before + 2U);

    /* Queued ANSWER right behind FACTORY_RESET while RINGING MUST be rejected! */
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;

    boot_env(500U, 500U);
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t ring_gen = snap_now().call.generation;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const xiaotai_ui_request_t queued_ans = make_req(XIAOTAI_UI_ANSWER, ring_gen);
    assert(xiaotai_ui_post(&queued_ans) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);
    puts("  [pass] b2_2_memo7_actions25_26_drain_and_late_call_guard");
}

static void test_b2_2_c2_p0_worker_drain_keeps_fg_lease_and_gates_call_lease(void)
{
    /* P0: Active AI executes LIVE_AI_IO_SEND_CMD on ai_io_worker while holding BUSINESS.
     * Incoming device call ANSWER preempts AI -> AI teardown hits RTC_IDLE BUSY ->
     * sets draining_rtc_gen + fg_lease_draining_rtc_gen and keeps fg_lease held (call_lease
     * stays pending). When ai_io_worker finishes SEND_CMD and calls
     * live_sess_drain_cancelled_rtc_worker():
     *   1) It MUST NOT clear draining_rtc_gen without owner releasing fg_lease (otherwise
     *      fg_lease is reclaimed after 3s and permanently wedged in recovering!).
     *   2) It MUST NOT call xiaotai_live_complete_handover() while call_lease is still
     *      ungranted (and live_session_on_handover_complete MUST reject ungranted handover complete). */
    boot_env(500U, 500U);
    g_cloud.auto_ai_handshake = true;
    g_cloud.simulate_business_slot = true;
    assert(xiaotai_signal_init(&g_cloud.cmd_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.cmd_release) == XIAOTAI_OK);
    g_cloud.cmd_sigs_ready = true;

    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_gen = snap_now().ai.generation;

    /* Trigger LIVE_AI_IO_SEND_CMD (submit_speech) and pause ai_io_worker holding BUSINESS. */
    g_cloud.pause_cmd_substr = "submit_speech";
    const xiaotai_ui_request_t submit_req = make_req(XIAOTAI_UI_AI_SUBMIT, ai_gen);
    assert(xiaotai_ui_post(&submit_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.cmd_entered, 2000U));

    /* Incoming device call + ANSWER while ai_io_worker holds BUSINESS. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-c2-p0",
        .caller_id = "peer-c2-p0",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    const xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    /* Give owner loop a few pings to process RETURN_REQUESTED and hit BUSY RTC_IDLE. */
    for (unsigned i = 0U; i < 6U; ++i) owner_ping_only();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(!xiaotai_lease_idle());

    /* Defense-in-depth: premature xiaotai_live_complete_handover while call_lease is STILL
     * ungranted (fg_lease held for BUSY drain) MUST NOT enter CONNECTING/TALKING! */
    assert(xiaotai_live_complete_handover(call_gen, XIAOTAI_OK) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Unblock SEND_CMD -> ai_io_worker runs live_sess_drain_cancelled_rtc_worker().
     * Owner MUST release fg_lease, framework grants call_lease, call reaches TALKING,
     * and after HANGUP all leases MUST be 100% idle (NOT wedged in recovering!). */
    xiaotai_signal_give(&g_cloud.cmd_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);

    /* Advance past 3s to prove fg_lease was genuinely returned (never reclaimed/wedged!). */
    int64_t advance = 3200000LL;
    assert(xiaotai_run(lease_probe_advance_owner, &advance) == XIAOTAI_OK);
    settle();

    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(xiaotai_lease_idle());

    /* Subsequent session must acquire leases cleanly (not permanently BUSY). */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_lease_idle());

    g_cloud.cmd_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.cmd_entered);
    xiaotai_signal_deinit(&g_cloud.cmd_release);
    puts("  [pass] b2_2_c2_p0_worker_drain_keeps_fg_lease_and_gates_call_lease");
}

static void test_b2_2_c2_p1_1_answer_reads_authoritative_returning_snapshot(void)
{
    /* P1-1: Active live_view + incoming call RINGING. Hold owner and queue [AI_START, ANSWER]:
     * owner_drain_queue() runs both in the same owner turn before owner_loop() can dispatch
     * queued XIAOTAI_LEASE_RETURN_REQUESTED:
     *   1) AI_START calls xiaotai_lease_request("ai") -> framework sets view.returning != 0
     *      and queues RETURN_REQUESTED(view) on the lease FIFO.
     *   2) ANSWER immediately cancels ai waiter and calls xiaotai_lease_request("call") ->
     *      returns XIAOTAI_ERR_BUSY while local g_live.fg_lease.returning is STILL false!
     * request_answer_lease_owner MUST query xiaotai_lease_snapshot(fg_key), observe
     * returning != 0, wait for view teardown, and complete ANSWER -> TALKING (NOT
     * HANDOVER_FAILED!). */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-c2-p1-1",
        .caller_id = "peer-c2-p1-1",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));

    const xiaotai_ui_request_t req_ai = make_req(XIAOTAI_UI_AI_START, 0U);
    const xiaotai_ui_request_t req_ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req_ai) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&req_ans) == XIAOTAI_OK);

    xiaotai_signal_give(&g_ai313_owner_release);
    settle();

    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);

    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    puts("  [pass] b2_2_c2_p1_1_answer_reads_authoritative_returning_snapshot");
}

static void test_b2_2_c2_p1_2_ai_stop_holds_lease_until_end_and_idle(void)
{
    /* P1-2: AI_STOP with handshake acked enqueues async LIVE_AI_IO_END_AND_STOP.
     * fg_lease MUST remain held (!xiaotai_lease_idle()) while end_session is still
     * in flight AND while RTC_IDLE returns BUSY, and only confirm_return once both
     * LIVE_AI_IO_END_AND_STOP and RTC_IDLE truly complete! */
    boot_env(500U, 500U);
    g_cloud.auto_ai_handshake = true;
    assert(xiaotai_signal_init(&g_cloud.cmd_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.cmd_release) == XIAOTAI_OK);
    g_cloud.cmd_sigs_ready = true;

    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(!xiaotai_lease_idle());
    const uint64_t ai_gen = snap_now().ai.generation;

    g_cloud.pause_cmd_substr = "end_session";
    const xiaotai_ui_request_t stop_req = make_req(XIAOTAI_UI_AI_STOP, ai_gen);
    assert(xiaotai_ui_post(&stop_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.cmd_entered, 2000U));
    owner_ping_only();

    /* While LIVE_AI_IO_END_AND_STOP is blocked in flight, fg_lease MUST NOT be returned! */
    assert(!xiaotai_lease_idle());

    /* Also keep RTC_IDLE BUSY when end_session finishes: fg_lease MUST stay held! */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    xiaotai_signal_give(&g_cloud.cmd_release);
    xiaotai_delay_ms(120U);
    owner_ping_only();
    assert(!xiaotai_lease_idle());

    /* Once RTC_IDLE succeeds, owner confirms return and framework becomes idle. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (!xiaotai_lease_idle() && xiaotai_time_us() < dl) xiaotai_delay_ms(10U);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    g_cloud.cmd_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.cmd_entered);
    xiaotai_signal_deinit(&g_cloud.cmd_release);
    puts("  [pass] b2_2_c2_p1_2_ai_stop_holds_lease_until_end_and_idle");
}

static void test_issue_160_p0_2_default_volume_60(void)
{
    xiaotai_framework_reset();
    xiaotai_live_reset();
    const xiaotai_live_media_ops_t prod_media = xiaotai_live_media_ops_production();
    xiaotai_live_set_media(&prod_media);

    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof cfg,
        .ring_timeout_ms = 200U,
        .answer_timeout_ms = 200U,
    };
    assert(xiaotai_live_register(&cfg) == XIAOTAI_OK);

    /* Cold-start snapshot MUST report 60% unmuted (never 0% from zero-init pipeline.c). */
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.volume_percent == 60U && s.muted == 0U);
    unsigned pct = 0U;
    bool muted = true;
    assert(xiaotai_media_get_output(&pct, &muted) == XIAOTAI_MEDIA_OK && pct == 60U && !muted);

    /* Registration enqueues passive-view reconciliation. Let it release the
     * live lock before exercising the nonblocking UI post. */
    settle();
    /* Explicit 0% volume via UI contract MUST still mute output to 0%. */
    xiaotai_ui_request_t set0 = make_req(XIAOTAI_UI_SET_OUTPUT, 0U);
    set0.value = 0U;
    set0.muted = 0U;
    assert(xiaotai_ui_post(&set0) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.volume_percent == 0U && s.muted == 0U);
    assert(xiaotai_media_get_output(&pct, &muted) == XIAOTAI_MEDIA_OK && pct == 0U && !muted);

    /* Restore default 60% so subsequent tests start cleanly. */
    assert(xiaotai_media_set_output(60U, false) == XIAOTAI_MEDIA_OK);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_p0_2_default_volume_60");
}

static void test_issue_160_p0_3_passive_view_listen(void)
{
    /* 0. Camera-less board: even when BOUND + online, passive RTC_LISTEN MUST NOT start. */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    const xiaotai_ui_binding_t bound = {.state = (uint8_t)XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 0U && xiaotai_lease_idle());
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);

    /* 1. Bound + online + camera idle -> auto passive RTC_LISTEN (LINK-only lease,
     *    zero media/camera/mic/speaker open, UI stays IDLE with all actions enabled). */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    view_resources = 0U;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const uint64_t passive_gen1 = g_cloud.last_rtc_gen;
    assert(passive_gen1 > 0U);
    assert(view_resources == XIAOTAI_RESOURCE_LINK);
    assert(g_media.prepare_calls == 0U && g_media.start_calls == 0U);
    assert(g_asm.pump_starts == 0U && g_cloud.rtc_sub_audio_calls == 0U);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE && s.view_video == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_CLOSE)) == 0U);

    /* RTC_READY on passive listen keeps UI IDLE and zero hardware opened. */
    const xiaotai_cloud_service_rtc_event ready_ev = {
        .generation = passive_gen1, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ready_ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && g_media.prepare_calls == 0U);

    /* 2. Inbound App/H5 RTC_CONNECTED -> acquires media lease (AUDIO_IN|CAMERA|AUDIO_OUT),
     *    opens camera/mic/speaker + stream-14 downlink talkback -> view ACTIVE;
     *    RTC_ENDED -> strict 5-step teardown -> auto-restores passive RTC_LISTEN! */
    view_resources = 0U;
    vt_reset();
    view_connected(passive_gen1);
    s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_ACTIVE && s.view_video == 1U);
    assert(view_resources == (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_AUDIO_OUT));
    assert(g_media.prepare_calls == 1U && g_media.start_calls == 1U && g_asm.pump_starts == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    vt_reset();
    const xiaotai_cloud_service_rtc_event ended_ev = {
        .generation = passive_gen1, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ended_ev) == XIAOTAI_OK);
    settle();
    /* Strict 5-step teardown order preserved: unsub_14 < pump_stop < media_stop < rtc_idle. */
    assert(vt_first(VT_UNSUB_14) >= 0 && vt_first(VT_PUMP_STOP) > vt_first(VT_UNSUB_14));
    assert(vt_first(VT_MEDIA_STOP) > vt_first(VT_PUMP_STOP));
    assert(vt_first(VT_RTC_IDLE) > vt_first(VT_MEDIA_STOP));
    /* Automatically returned to background passive RTC_LISTEN with UI IDLE & hardware off. */
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);
    assert(g_cloud.rtc_start_calls == 2U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const uint64_t passive_gen2 = g_cloud.last_rtc_gen;
    assert(passive_gen2 > passive_gen1);
    assert(g_media.prepare_calls == 1U && g_media.start_calls == 1U && g_media.stop_calls == 1U);

    /* 3. Preemption by AI_START (with async BUSY RTC_IDLE drain!) -> waits for RTC_CLOSED ->
     *    AI starts cleanly -> AI_STOP -> auto-restores passive RTC_LISTEN! */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    g_cloud.auto_rtc_connect = true;
    const xiaotai_ui_request_t ai_start = make_req(XIAOTAI_UI_AI_START, 0U);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    settle();
    /* Passive listen is draining RTC_IDLE (BUSY); AI must NOT start RTC yet! */
    assert(g_cloud.rtc_idle_calls >= 2U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = passive_gen2, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_gen = snap_now().ai.generation;
    const unsigned rtc_starts_during_ai = g_cloud.rtc_start_calls;

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_AI_STOP, ai_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_ai + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3b. Preemption by ROOM_JOIN -> room CONNECTING -> ROOM_LEAVE -> restores passive listen. */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 101, .id = "room-p03-passive", .code = "612345",
    };
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    const unsigned rtc_starts_during_room = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_room + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3c. Preemption by outgoing DIAL -> call DIALING -> HANGUP -> restores passive listen. */
    const xiaotai_cloud_service_contact dev = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-p03-1", .name = "Dev-P03",
        .online_known = true, .online = true,
    };
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    xiaotai_ui_request_t dial_req = make_req(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    dial_req.value = 0U;
    assert(xiaotai_ui_post(&dial_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    const unsigned rtc_starts_during_dial = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_dial + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3d. Manual VIEW_OPEN promotes passive listen to visible CONNECTING without duplicate rtc_start,
     *     and VIEW_CLOSE tears down and restores passive listen. */
    const unsigned rtc_starts_before_manual_view = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING && snap_now().view_video == 1U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_manual_view);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_manual_view + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 4. Preemption by incoming call ANSWER -> call TALKING -> HANGUP -> restores passive listen. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-passive-preempt", .caller_id = "peer-passive", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;
    g_cloud.auto_rtc_connect = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    const unsigned rtc_starts_during_call = g_cloud.rtc_start_calls;

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_call + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 5. Offline -> immediately stops passive listen & frees lease; re-online -> restores! */
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    const unsigned rtc_starts_offline = g_cloud.rtc_start_calls;
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_offline + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 6. UNBOUND -> immediately stops passive listen & frees lease; re-BOUND -> restores! */
    const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
    assert(xiaotai_live_set_binding(&unbound) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    const unsigned rtc_starts_unbound = g_cloud.rtc_start_calls;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_unbound + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 7. Action 25 (REPROVISION) & Action 26 (FACTORY_RESET) stop passive listen and converge cleanly. */
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sh = {
        .reprovision = fake_sys_reprovision, .factory_reset = fake_sys_factory_reset, .ctx = &fix,
    };
    xiaotai_live_set_system_hooks(&sh);
    view_post(XIAOTAI_UI_REPROVISION, 0U);
    assert(atomic_load(&fix.reprov_calls) == 1U && fix.observed_no_activity);
    /* Reprovision finished & still online+bound -> passive listen restored cleanly. */
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    view_post(XIAOTAI_UI_FACTORY_RESET, 0U);
    assert(atomic_load(&fix.reset_calls) == 1U && fix.observed_no_activity && xiaotai_lease_idle());
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);

    /* 8. Failure & disconnect bounded backoff (anti-storm): never tight-loops on error! */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && xiaotai_lease_idle());
    xiaotai_delay_ms(40U);
    settle();
    /* Must NOT tight-loop while waiting for 1s backoff! */
    assert(g_cloud.rtc_start_calls == 1U && xiaotai_lease_idle());
    /* Advance virtual clock past 1s backoff with error cleared -> retries once and succeeds! */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == 2U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(a): Normal exit from an ACTIVE live view (ACTIVE -> RTC_ENDED(XIAOTAI_OK))
     * MUST rebuild passive view listen immediately with 0 backoff and reset retry_count. */
    const unsigned rtc_starts_before_active_exit = g_cloud.rtc_start_calls;
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_rtc_event active_remote_end = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&active_remote_end) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_active_exit + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(b): Repeated RTC_ENDED(XIAOTAI_OK) while STILL passive (never reached ACTIVE)
     * MUST trigger exponential backoff (1s -> 2s) and NEVER tight-loop at 0 ms! */
    const unsigned rtc_starts_before_passive_ok_drop = g_cloud.rtc_start_calls;
    const xiaotai_cloud_service_rtc_event passive_ok_drop_1 = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&passive_ok_drop_1) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop);
    /* Attempt 1 backoff is 1000ms: 500ms must NOT retry; +600ms retries once. */
    xiaotai_os_host_advance_us(500000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop);
    xiaotai_os_host_advance_us(600000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(c): Second consecutive passive drop (RTC_ENDED(XIAOTAI_FAIL)) -> attempt 2 backoff is 2000ms. */
    const xiaotai_cloud_service_rtc_event drop_ev = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&drop_ev) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 2U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(d): RTC_READY and promoted passive view stuck in CONNECTING (never reached ACTIVE)
     * MUST NOT reset retry_count: backoff continues escalating exponentially (attempt 3 = 4000ms). */
    const xiaotai_cloud_service_rtc_event ready_ev_no_reset = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ready_ev_no_reset) == XIAOTAI_OK);
    settle();
    const uint64_t connecting_gen = g_cloud.last_rtc_gen;
    const unsigned rtc_starts_before_conn_drop = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    const xiaotai_cloud_service_rtc_event conn_ok_drop = {
        .generation = connecting_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ok_drop) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop);
    xiaotai_os_host_advance_us(2100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop);
    xiaotai_os_host_advance_us(2000000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(e): Inbound promotion failing before ACTIVE also keeps escalating (attempt 4 = 8000ms);
     * reaching ACTIVE resets retry_count back to 0 so a subsequent passive drop starts at 1000ms. */
    const unsigned rtc_starts_before_inb_fail = g_cloud.rtc_start_calls;
    g_media.prepare_status = XIAOTAI_MEDIA_IO;
    const xiaotai_cloud_service_rtc_event inb_fail_ev = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&inb_fail_ev) == XIAOTAI_OK);
    settle();
    g_media.prepare_status = XIAOTAI_MEDIA_OK;
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail);
    xiaotai_os_host_advance_us(4100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail);
    xiaotai_os_host_advance_us(4000000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_rtc_event active_reset_end = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&active_reset_end) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const unsigned rtc_starts_after_active_reset = g_cloud.rtc_start_calls;
    const xiaotai_cloud_service_rtc_event post_active_drop = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&post_active_drop) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_after_active_reset);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_after_active_reset + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 9. xiaotai_live_reset() while passive listen is active (with BUSY drain) cleans up 100%. */
    atomic_store(&g_cloud.idle_seq, 0U);
    g_cloud.busy_once = true;
    xiaotai_live_reset();
    assert(xiaotai_lease_idle());
    xiaotai_framework_reset();
    puts("  [pass] issue_160_p0_3_passive_view_listen");
}

static void p0_1_enter_op_job(void *ctx)
{
    (void)ctx;
    assert(live_sess_enter_operation());
}

static void p0_1_leave_op_job(void *ctx)
{
    (void)ctx;
    live_sess_leave_operation();
}

static void p1_1_preempt_media_lease_only_job(void *ctx)
{
    (void)ctx;
    /* Request AUDIO_IN|AUDIO_OUT only (disjoint from fg_lease's LINK) with room priority (4 > view 3)
     * so framework marks view_media_lease.returning != 0 while fg_lease.returning stays 0,
     * then immediately cancel so only view_media_lease remains in returning state. */
    const xiaotai_lease_request_t req = {
        .name = "room",
        .generation = 9001U,
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + 2000000LL,
    };
    xiaotai_lease_key_t key = {0};
    assert(xiaotai_lease_request(&req, &key) == XIAOTAI_OK);
    assert(xiaotai_lease_cancel(key) == XIAOTAI_OK);
}

static void test_issue_160_r2_p0_1_and_p2_1_passive_reconcile(void)
{
    /* Part A (P0-1): High-priority owner preempting ai_io_worker between post_view_io_done()
     * and wire_depth/view_depth decrement MUST NOT permanently drop passive RTC_LISTEN! */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    const uint64_t passive_gen = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const unsigned starts_before = g_cloud.rtc_start_calls;
    /* Hold ai_io_worker inside __wrap_xiaotai_run AFTER enqueueing view_io_done_job so
     * owner finishes teardown + lease release + reconcile while worker still has view_depth == 1! */
    atomic_store(&s_delay_worker_run_ms, 80U);
    const xiaotai_cloud_service_rtc_event end_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&end_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    atomic_store(&s_delay_worker_run_ms, 0U);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == starts_before + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* Part B (P2-1): Coalesced offline + online_gen change resets stale 30s backoff immediately. */
    boot_env(300U, 300U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    g_cloud.auto_rtc_connect = false;
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U);
    /* Drive exponential backoff to 30s cap (1s, 2s, 4s, 8s, 16s -> 30s). */
    const int64_t steps_us[5] = {1100000LL, 2100000LL, 4100000LL, 8100000LL, 16100000LL};
    for (size_t i = 0U; i < 5U; ++i) {
        xiaotai_os_host_advance_us(steps_us[i]);
        settle();
    }
    assert(g_cloud.rtc_start_calls == 6U);

    /* Hold owner while coalescing offline(0) + online(2) with error cleared. */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    /* Must start passive RTC_LISTEN immediately on online_gen=2 (NOT stuck for 30s)! */
    assert(g_cloud.rtc_start_calls == 7U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* Part C (P0-1 timer path): backoff timer firing while view_depth > 0 is not swallowed. */
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    const xiaotai_cloud_service_rtc_event drop2 = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&drop2) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 7U && xiaotai_lease_idle());
    /* Hold view_depth == 1 across owner turns so on_passive_view_retry_timeout ACTUALLY fires
     * while view_depth == 1, then release view_depth and verify retry is NOT swallowed! */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    assert(xiaotai_run(p0_1_enter_op_job, NULL) == XIAOTAI_OK);
    settle();
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    /* Deferred while view_depth == 1 */
    assert(g_cloud.rtc_start_calls == 7U);
    assert(xiaotai_run(p0_1_leave_op_job, NULL) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 8U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_r2_p0_1_and_p2_1_passive_reconcile");
}

static void test_issue_160_r2_p1_1_answer_busy_view_media_lease(void)
{
    /* P1-1: Inbound passive view holds fg_lease (LINK) + view_media_lease (AUDIO_IN|CAMERA|AUDIO_OUT).
     * When only view_media_lease is marked returning in the framework (while fg_lease.returning == 0
     * and local view_media_lease.returning is still false before RETURN_REQUESTED dispatch),
     * incoming ANSWER hits XIAOTAI_ERR_BUSY on xiaotai_lease_request("call").
     * request_answer_lease_owner MUST inspect view_media_lease's authoritative snapshot, wait for
     * view teardown + media lease return, and complete ANSWER -> TALKING (NOT HANDOVER_FAILED!). */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    const uint64_t passive_gen = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-r2-p1-1",
        .caller_id = "peer-r2-p1-1",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    g_cloud.auto_rtc_connect = true;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));

    /* Same owner turn: preempt view_media_lease ONLY (fg_lease stays non-returning), then ANSWER! */
    assert(xiaotai_run(p1_1_preempt_media_lease_only_job, NULL) == XIAOTAI_OK);
    const xiaotai_ui_request_t req_ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req_ans) == XIAOTAI_OK);

    xiaotai_signal_give(&g_ai313_owner_release);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();

    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    /* Passive listen also automatically restored after hangup! */
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_r2_p1_1_answer_busy_view_media_lease");
}

/* ------------------------------------------- v3 contract actions & subviews */

static unsigned s_v3_voip_by_ref_calls;
static xiaotai_cloud_service_wechat_ref s_v3_last_wx_ref;
static uint8_t s_v3_last_wx_dir;
static unsigned s_v3_room_create_calls;
static char s_v3_last_room_create_pw[8];
static unsigned s_v3_room_join_calls;
static char s_v3_last_room_join_pw[8];
static unsigned s_v3_room_leave_calls;
static unsigned s_v3_bind_replay_calls;
static unsigned s_v3_contacts_refresh_calls;
static unsigned s_v3_setting_cb_calls;
static xiaotai_ui_setting_key_t s_v3_last_setting_key;
static uint16_t s_v3_last_setting_val;
static unsigned s_v3_set_capture_calls;
static bool s_v3_last_capture_tx;

static xiaotai_err_t v3_voip_call_by_ref(xiaotai_cloud_service_session *cs,
                                         xiaotai_cloud_service_wechat_ref ref,
                                         uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    (void)cs;
    (void)attempt;
    ++s_v3_voip_by_ref_calls;
    s_v3_last_wx_ref = ref;
    s_v3_last_wx_dir = dir;
    attempt_owner = cs;
    occupied_attempt = attempt;
    wx_attempt = attempt;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_room_create(xiaotai_cloud_service_session *cs, const char *password)
{
    (void)cs;
    ++s_v3_room_create_calls;
    snprintf(s_v3_last_room_create_pw, sizeof s_v3_last_room_create_pw, "%s", password ? password : "");
    g_cloud.assigned_room.assigned = true;
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "rm-v3-%u", s_v3_room_create_calls);
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "778899");
    ++g_cloud.assigned_room.version;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_room_join(xiaotai_cloud_service_session *cs, const char *code, const char *password)
{
    (void)cs;
    ++s_v3_room_join_calls;
    snprintf(s_v3_last_room_join_pw, sizeof s_v3_last_room_join_pw, "%s", password ? password : "");
    g_cloud.assigned_room.assigned = true;
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "rm-join-%u", s_v3_room_join_calls);
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "%s", code ? code : "");
    ++g_cloud.assigned_room.version;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_room_leave(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_room *room)
{
    (void)cs;
    (void)room;
    ++s_v3_room_leave_calls;
    g_cloud.assigned_room.assigned = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_bind_action(uint8_t action, uint64_t generation, bool from_external, void *ctx)
{
    (void)ctx;
    (void)generation;
    if (from_external) return XIAOTAI_ERR_NOT_ALLOWED;
    if (action == XIAOTAI_UI_BIND_REPLAY_CODE) ++s_v3_bind_replay_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_contacts_refresh(void *ctx)
{
    (void)ctx;
    ++s_v3_contacts_refresh_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_on_setting(xiaotai_ui_setting_key_t key, uint16_t val, void *ctx)
{
    (void)ctx;
    ++s_v3_setting_cb_calls;
    s_v3_last_setting_key = key;
    s_v3_last_setting_val = val;
    return XIAOTAI_OK;
}

static xiaotai_media_status_t v3_set_capture(uint64_t gen, bool transmit)
{
    (void)gen;
    ++s_v3_set_capture_calls;
    s_v3_last_capture_tx = transmit;
    return XIAOTAI_MEDIA_OK;
}

static void test_v3_contract_actions_and_subviews(void)
{
    s_v3_voip_by_ref_calls = 0;
    s_v3_room_create_calls = 0;
    s_v3_room_join_calls = 0;
    s_v3_room_leave_calls = 0;
    s_v3_bind_replay_calls = 0;
    s_v3_contacts_refresh_calls = 0;
    s_v3_setting_cb_calls = 0;
    s_v3_set_capture_calls = 0;

    boot_env(500, 500);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = wx_call;
    ops.voip_call_by_ref = v3_voip_call_by_ref;
    ops.voip_access = wx_access;
    ops.voip_cancel = wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.rtc_subscribe_video = video_sub;
    ops.room_create = v3_room_create;
    ops.room_join = v3_room_join;
    ops.room_leave = v3_room_leave;
    ops.room_member_read = read_member;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&g_cloud, &ops);

    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    test_caps = (xiaotai_media_video_capabilities_t){.up_mask = 2};
    media.set_capture = v3_set_capture;
    xiaotai_live_set_media(&media);
    g_media.preferred = XIAOTAI_VIDEO_H264;

    const xiaotai_live_bind_hooks_t bhooks = {.on_action = v3_bind_action};
    xiaotai_live_set_bind_hooks(&bhooks);
    const xiaotai_live_system_hooks_t shocks = {
        .contacts_refresh = v3_contacts_refresh,
        .on_setting_changed = v3_on_setting,
    };
    xiaotai_live_set_system_hooks(&shocks);

    /* 1. Multi-WeChat opaque entries & subview revision gating (0 wx_* leak). */
    const xiaotai_cloud_service_wechat_entry wx_entries[2] = {
        {.ref = {{11U, 101U}}, .video_capable = true, .name = "Mom"},
        {.ref = {{11U, 202U}}, .video_capable = false, .name = "Dad", .peer_video = matching_peer()},
    };
    assert(xiaotai_live_set_wechat_entries(wx_entries, 2U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = snap_now();
    assert(snap.wechat_count == 2U && snap.wechat_contacts_revision > 0U);
    xiaotai_ui_wechat_contact_t wc = {.video_capable = 99U, .name = "untouched"};
    assert(xiaotai_ui_wechat_contact(0U, 0U, &wc) == XIAOTAI_ERR_INVALID_ARG && !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision + 1U, 0U, &wc) == XIAOTAI_ERR_INVALID_STATE &&
           !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 2U, &wc) == XIAOTAI_ERR_NOT_FOUND &&
           !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 1U, &wc) == XIAOTAI_OK);
    assert(!strcmp(wc.name, "Dad") && wc.video_capable == 0U);

    /* 2. Multi-WeChat dial with value=1 routes via voip_call_by_ref with opaque ref {11, 202}. */
    xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = XIAOTAI_UI_WECHAT_VIDEO_DIAL,
        .value = 1U,
        .generation = snap.contacts_generation,
    };
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(s_v3_voip_by_ref_calls == 1U && s_v3_last_wx_ref.opaque[0] == 11U && s_v3_last_wx_ref.opaque[1] == 202U);
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_DIALING && snap.call_is_wechat == 1U && !strcmp(snap.call.peer, "Dad"));

    /* Complete WeChat call to TALKING and verify CALL_MIC_TOGGLE / CALL_CAMERA_TOGGLE / CALL_VIDEO_ROTATE. */
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 41U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_TALKING && snap.call_mic_muted == 0U && snap.call_camera_off == 0U);
    const uint64_t call_gen = snap.call.generation;

    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, call_gen);
    assert(snap_now().call_mic_muted == 1U && s_v3_set_capture_calls >= 1U && !s_v3_last_capture_tx);
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, call_gen);
    assert(snap_now().call_mic_muted == 0U && s_v3_last_capture_tx);

    if (snap_now().call.video) {
        assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)));
        view_post(XIAOTAI_UI_CALL_VIDEO_ROTATE, call_gen);
        assert(snap_now().call_video_rotation == 1U);
        view_post(XIAOTAI_UI_CALL_VIDEO_ROTATE, call_gen);
        assert(snap_now().call_video_rotation == 2U);
    }

    /* Hang up and verify recent_calls subview recorded the call with revision bump. */
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_IDLE && snap.recent_calls_count == 1U && snap.recent_calls_revision > 0U);
    xiaotai_ui_recent_call_t rc = {.peer = "untouched"};
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision + 1U, 0U, &rc) == XIAOTAI_ERR_INVALID_STATE &&
           !strcmp(rc.peer, "untouched"));
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc) == XIAOTAI_OK);
    assert(rc.is_wechat == 1U && rc.direction == XIAOTAI_UI_CALL_DIR_OUTGOING &&
           rc.contact_index_valid == 1U && rc.contact_index == 1U && !strcmp(rc.peer, "Dad"));

    /* 3. ROOM_CREATE_OPEN, ROOM_DISCONNECT (preserves assignment), ROOM_CREATE_PROTECTED, ROOM_JOIN_INVITE (empty pw). */
    view_post(XIAOTAI_UI_ROOM_CREATE_OPEN, 0U);
    snap = snap_now();
    assert(s_v3_room_create_calls == 1U && s_v3_last_room_create_pw[0] == '\0');
    assert(snap.room.state == XIAOTAI_UI_SESSION_CONNECTING && snap.room_created_locally == 1U &&
           snap.room_has_password == 0U && !strcmp(snap.room_code, "778899"));
    join_ack();
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_ui_room_password_t pw = {0};
    assert(xiaotai_ui_room_password_local(snap.room.generation, &pw) == XIAOTAI_ERR_NOT_FOUND);

    const unsigned leave_before = s_v3_room_leave_calls;
    view_post(XIAOTAI_UI_ROOM_DISCONNECT, snap.room.generation);
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s_v3_room_leave_calls == leave_before); /* disconnect MUST NOT call room_leave */
    assert(!strcmp(snap.room_code, "778899"));     /* assignment preserved */

    view_post(XIAOTAI_UI_ROOM_CREATE_PROTECTED, 0U);
    snap = snap_now();
    assert(s_v3_room_create_calls == 2U && strlen(s_v3_last_room_create_pw) == 4U);
    assert(snap.room.state == XIAOTAI_UI_SESSION_CONNECTING && snap.room_created_locally == 1U &&
           snap.room_has_password == 1U);
    join_ack();
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(xiaotai_ui_room_password_local(snap.room.generation, &pw) == XIAOTAI_OK &&
           !strcmp(pw.digits, s_v3_last_room_create_pw));
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap.room.generation);
    assert(s_v3_room_leave_calls == leave_before + 1U && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* Open-room invite with empty password succeeds; malformed 2-digit password rejected. */
    xiaotai_ui_request_t inv_bad = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof inv_bad,
        .action = XIAOTAI_UI_ROOM_JOIN_INVITE,
        .invite = {.code = "112233", .password = "12"},
    };
    assert(xiaotai_ui_post(&inv_bad) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ui_request_t inv_open = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof inv_open,
        .action = XIAOTAI_UI_ROOM_JOIN_INVITE,
        .invite = {.code = "112233", .password = ""},
    };
    assert(xiaotai_ui_post(&inv_open) == XIAOTAI_OK);
    settle();
    assert(s_v3_room_join_calls == 1U && s_v3_last_room_join_pw[0] == '\0' &&
           snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING && snap_now().room_has_password == 0U);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    /* 4. SETTING_SET + settings_view + mic_muted gating AI_START + CONTACTS_REFRESH. */
    const uint64_t prev_set_rev = snap_now().settings_revision;
    xiaotai_ui_request_t set_vol = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof set_vol,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_VOLUME, .value = 80U,
    };
    assert(xiaotai_ui_post(&set_vol) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.volume_percent == 80U && snap.settings_revision > prev_set_rev && s_v3_setting_cb_calls == 1U &&
           s_v3_last_setting_key == XIAOTAI_UI_SETTING_VOLUME && s_v3_last_setting_val == 80U);
    xiaotai_ui_settings_view_t sv = {0};
    assert(xiaotai_ui_settings_view(snap.settings_revision, &sv) == XIAOTAI_OK && sv.volume_percent == 80U);

    /* Mute mic via SETTING_SET -> AI_START disabled! */
    xiaotai_ui_request_t mute_mic = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof mute_mic,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_MIC_ENABLED, .value = 0U,
    };
    assert(xiaotai_ui_post(&mute_mic) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.mic_muted == 1U && (snap.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) == 0U);
    xiaotai_ui_request_t ai_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof ai_req, .action = XIAOTAI_UI_AI_START,
    };
    assert(xiaotai_ui_post(&ai_req) == XIAOTAI_ERR_INVALID_STATE);
    mute_mic.value = 1U;
    assert(xiaotai_ui_post(&mute_mic) == XIAOTAI_OK);
    settle();
    assert(snap_now().mic_muted == 0U);

    /* Unsupported setting bit in supported_mask must be rejected with NOT_SUPPORTED. */
    xiaotai_ui_settings_view_t restricted = sv;
    restricted.supported_mask &= ~(UINT32_C(1) << XIAOTAI_UI_SETTING_BRIGHTNESS);
    assert(xiaotai_live_set_settings(&restricted) == XIAOTAI_OK);
    xiaotai_ui_request_t set_bright = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof set_bright,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_BRIGHTNESS, .value = 50U,
    };
    const unsigned cb_before_unsup = s_v3_setting_cb_calls;
    assert(xiaotai_ui_post(&set_bright) == XIAOTAI_ERR_NOT_SUPPORTED);
    settle();
    assert(s_v3_setting_cb_calls == cb_before_unsup);

    /* CONTACTS_REFRESH invokes hook. */
    view_post(XIAOTAI_UI_CONTACTS_REFRESH, 0U);
    assert(s_v3_contacts_refresh_calls == 1U);

    /* 5. network_view & diag_view revision-gated subviews. */
    const xiaotai_ui_network_view_t net_in = {
        .rssi_dbm = -52, .connected = 1U, .has_ipv4 = 1U, .signal_bars = 3U, .cloud_connected = 1U,
        .time_synced = 1U, .channel = 6U, .ssid = "StudioWiFi", .ipv4 = "10.0.0.42",
        .mac = "AA:BB:CC:DD:EE:FF", .service_host = "api.xiaotai.chat",
    };
    assert(xiaotai_live_set_network_info(&net_in) == XIAOTAI_OK);
    const xiaotai_ui_diag_view_t diag_in = {
        .uptime_s = 1234U, .build_number = 77U, .internal_free_bytes = 65536U,
        .internal_min_free_bytes = 32768U, .bulk_free_bytes = 2097152U, .has_external_mem = 1U,
        .bound = 1U, .audio_ready = 1U, .camera_ready = 1U, .firmware_version = "3.0.0-dev",
        .device_id = "dev-v3", .ai_role = "小钛",
    };
    assert(xiaotai_live_set_diag_info(&diag_in) == XIAOTAI_OK);
    snap = snap_now();
    xiaotai_ui_network_view_t nv = {0};
    xiaotai_ui_diag_view_t dv = {0};
    assert(xiaotai_ui_network_view(snap.network_revision, &nv) == XIAOTAI_OK && !strcmp(nv.ssid, "StudioWiFi"));
    assert(xiaotai_ui_diag_view(snap.diag_revision, &dv) == XIAOTAI_OK && !strcmp(dv.device_id, "dev-v3"));

    /* 6. VIEW_TALKBACK_STOP tears down active live view cleanly. */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    snap = snap_now();
    assert(snap.view.state == XIAOTAI_UI_SESSION_ACTIVE && snap.view_talkback == 1U);
    view_post(XIAOTAI_UI_VIEW_TALKBACK_STOP, snap.view.generation);
    snap = snap_now();
    assert(snap.view.state == XIAOTAI_UI_SESSION_IDLE && snap.view_talkback == 0U && xiaotai_lease_idle());

    /* 7. Binding expiry passthrough (monotonic countdown + expiry to 0) + local-only BIND_REPLAY_CODE. */
    const xiaotai_ui_binding_t bwait = {.generation = 77U, .state = XIAOTAI_UI_BIND_WAITING, .code = "246810"};
    assert(xiaotai_live_set_binding(&bwait) == XIAOTAI_OK);
    const xiaotai_cloud_service_expiry bexp = {.known = true, .remaining_ms = 90000U, .remaining_s = 90U};
    assert(xiaotai_live_set_binding_expiry(&bexp, XIAOTAI_UI_BIND_REASON_NONE) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.bind_expiry_known == 1U && snap.bind_total_s == 90U && snap.bind_remaining_s >= 88U);
    xiaotai_ui_request_t replay_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof replay_req,
        .action = XIAOTAI_UI_BIND_REPLAY_CODE, .generation = 77U,
    };
    assert(xiaotai_ui_post_external(&replay_req) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post(&replay_req) == XIAOTAI_OK);
    settle();
    assert(s_v3_bind_replay_calls == 1U && snap_now().bind_expiry_known == 1U);
    /* Short expiry reaches 0 purely from monotonic xiaotai_time_us(). */
    const xiaotai_cloud_service_expiry bexp_short = {.known = true, .remaining_ms = 50U, .remaining_s = 1U};
    assert(xiaotai_live_set_binding_expiry(&bexp_short, XIAOTAI_UI_BIND_REASON_NONE) == XIAOTAI_OK);
    xiaotai_delay_ms(80U);
    assert(snap_now().bind_remaining_s == 0U);

    /* 8. Monotonic wall-clock anchor populates time_synced and recent_call timestamp_s without port/clock.h. */
    assert(xiaotai_live_set_wall_clock(false, 0LL) == XIAOTAI_OK);
    assert(snap_now().time_synced == 0U);
    assert(xiaotai_live_set_wall_clock(true, 1770000000000LL) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.time_synced == 1U);
    assert(xiaotai_ui_network_view(snap.network_revision, &nv) == XIAOTAI_OK && nv.time_synced == 1U);
    const xiaotai_ui_binding_t bbound = {.generation = 78U, .state = XIAOTAI_UI_BOUND};
    assert(xiaotai_live_set_binding(&bbound) == XIAOTAI_OK);
    xiaotai_ui_request_t wx_dial = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof wx_dial,
        .action = XIAOTAI_UI_WECHAT_AUDIO_DIAL, .generation = snap.contacts_generation, .value = 0U,
    };
    assert(xiaotai_ui_post(&wx_dial) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_DIALING);
    view_post(XIAOTAI_UI_HANGUP, snap.call.generation);
    snap = snap_now();
    assert(snap.recent_calls_count >= 1U);
    xiaotai_ui_recent_call_t rc_ts = {0};
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc_ts) == XIAOTAI_OK);
    assert(rc_ts.timestamp_s >= 1770000000U && rc_ts.timestamp_s <= 1770000060U);
    assert(rc_ts.contact_index_valid == 1U);

    /* 9. Replacing WeChat contacts bumps contacts_generation and invalidates recent_calls indices. */
    const uint64_t prev_book_gen = snap.contacts_generation;
    const uint64_t rc_rev_before = snap.recent_calls_revision;
    const xiaotai_cloud_service_wechat_entry wx_reordered[1] = {
        {.ref = {{1U, 2002U}}, .video_capable = true, .name = "新联系人"},
    };
    assert(xiaotai_live_set_wechat_entries(wx_reordered, 1U) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.contacts_generation != prev_book_gen);
    assert(snap.recent_calls_revision > rc_rev_before);
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc_ts) == XIAOTAI_OK);
    assert(rc_ts.contact_index_valid == 0U && rc_ts.contact_index == 0U);
    /* Stale book generation from before contact reorder MUST be rejected (prevents misdial). */
    xiaotai_ui_request_t stale_wx_dial = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof stale_wx_dial,
        .action = XIAOTAI_UI_WECHAT_AUDIO_DIAL, .generation = prev_book_gen, .value = 0U,
    };
    assert(xiaotai_ui_post(&stale_wx_dial) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] v3_contract_actions_and_subviews");
}

/* The family can open the live view only while the passive listener is up. */
static uint64_t listen_ring(const char *room)
{
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "peer"};
    live_copy_utf8(sig.room_id, sizeof sig.room_id, room);
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    return snap_now().call.generation;
}

/* A bound device talks and hangs up. Returns the RTC starts counted before the hang-up. */
static unsigned listen_talk_and_hang_up(xiaotai_err_t close_result)
{
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    boot_env(800U, 5000U);
    g_cloud.auto_rtc_connect = false; /* nobody is watching */
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    const uint64_t gen = listen_ring("listen-1");
    g_cloud.auto_rtc_connect = true;
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    g_cloud.auto_rtc_connect = false;
    const unsigned starts = g_cloud.rtc_start_calls;
    g_cloud.rtc_idle_err = close_result;
    view_post(XIAOTAI_UI_HANGUP, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    return starts;
}

static void listen_close_old_call(void)
{
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    bool closing = true;
    for (unsigned i = 0U; closing && i < 100U; ++i) {
        xiaotai_delay_ms(5U);
        live_lock_acquire();
        closing = g_live.draining_rtc_gen != 0U;
        live_lock_release();
    }
    assert(!closing);
    settle();
}

static void listen_expect_one_restart(unsigned starts)
{
    for (unsigned i = 0U; i < 200U && g_cloud.rtc_start_calls == starts; ++i) xiaotai_delay_ms(5U);
    /* Leave time for a second restart, or for a close of the new listener. */
    xiaotai_delay_ms(3U * LIVE_RTC_DRAIN_RETRY_MS);
    settle();
    assert(g_cloud.rtc_start_calls == starts + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    xiaotai_live_reset();
    xiaotai_framework_reset();
}

/* The next call rings before the old connection has closed, and is never answered. */
static void listen_after_second_call(bool reject)
{
    const unsigned starts = listen_talk_and_hang_up(XIAOTAI_ERR_BUSY);
    const uint64_t gen = listen_ring("listen-2");
    listen_close_old_call();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && g_cloud.rtc_start_calls == starts);
    const uint64_t previous = snap_now().recent_calls_revision;
    if (reject) view_post(XIAOTAI_UI_REJECT, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 2000U).call.end_reason ==
           (reject ? XIAOTAI_UI_LOCAL_REJECT : XIAOTAI_UI_RING_TIMEOUT));
    xiaotai_ui_recent_call_t recent;
    assert(xiaotai_ui_recent_call(previous, 0, &recent) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_recent_call(snap_now().recent_calls_revision, 0, &recent));
    assert(recent.direction == XIAOTAI_UI_CALL_DIR_MISSED);
    assert(recent.end_reason == (reject ? XIAOTAI_UI_LOCAL_REJECT : XIAOTAI_UI_RING_TIMEOUT));
    listen_expect_one_restart(starts);
}

static void test_listen_after_rejected_call(void)
{
    listen_after_second_call(true);
    puts("  [pass] listen_after_rejected_call");
}

static void test_listen_after_missed_call(void)
{
    listen_after_second_call(false);
    puts("  [pass] listen_after_missed_call");
}

static void test_listen_restarts_once_after_answered_call(void)
{
    listen_expect_one_restart(listen_talk_and_hang_up(XIAOTAI_OK));
    const unsigned starts = listen_talk_and_hang_up(XIAOTAI_ERR_BUSY);
    listen_close_old_call();
    listen_expect_one_restart(starts);
    puts("  [pass] listen_restarts_once_after_answered_call");
}

#include "call_controls_fixture.h"

#include "call_video_fixture.h"

static void test_wechat_video_pull_and_voip_profile(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};

    /* 1. WeChat duplex video (H.264 up + MJPEG down): subscribes video stream 1,
     * requests video, prepares XIAOTAI_H264_VOIP, binds video stream 1. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 1U << (2U * (XIAOTAI_VIDEO_H264 - 1U) + XIAOTAI_VIDEO_MJPEG - 1U),
        .screen_width = 800,
        .screen_height = 480,
    };
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 51U, true);
    assert(!tone);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(sub_video == 1U);
    assert(g_cloud.rtc_cmd_calls == 1U);
    assert(g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_VOIP);
    assert(g_live_asm.last_audio_stream == 0U && g_live_asm.last_video_stream == 1U);
    check_camera_gate();
    const uint64_t old_recent = snap_now().recent_calls_revision;
    assert(!xiaotai_live_set_contacts(NULL, 0));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    xiaotai_ui_recent_call_t recent;
    assert(xiaotai_ui_recent_call(old_recent, 0, &recent) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_recent_call(snap_now().recent_calls_revision, 0, &recent));
    assert(!recent.contact_index_valid && recent.peer[0]);
    assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)));
    install_extensions(&g_cloud);
    closed_event(g_cloud.last_rtc_gen);

    /* 2. Consecutive WeChat duplex video call (no reset) also requests video. */
    sub_video = 0U;
    g_cloud.rtc_cmd_calls = 0U;
    g_cloud.last_cmd_word = 0U;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 52U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    closed_event(g_cloud.last_rtc_gen);

    /* 4. Uplink H.264 WITHOUT downlink decode capability (SENDONLY):
     * dials VOIP_SENDONLY, prepares XIAOTAI_H264_VOIP, and NEVER sends PULL_VIDEO. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 0U,
        .duplex_mask = 0U,
        .screen_width = 320,
        .screen_height = 240,
    };
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 55U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == 0U);
    assert(g_media.last_profile == XIAOTAI_H264_VOIP);
    assert(g_live_asm.last_audio_stream == 0U && g_live_asm.last_video_stream == 1U);
    check_camera_gate();
    gate_result = XIAOTAI_MEDIA_IO;
    view_post(XIAOTAI_UI_CALL_CAMERA_TOGGLE, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);
    closed_event(g_cloud.last_rtc_gen);

    /* 5. WeChat voice call: NEVER sends PULL_VIDEO, uses XIAOTAI_H264_LIVE (0), video stream 0. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 1U << (2U * (XIAOTAI_VIDEO_H264 - 1U) + XIAOTAI_VIDEO_MJPEG - 1U),
        .screen_width = 800,
        .screen_height = 480,
    };
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 56U, false);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U && g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(g_live_asm.last_video_stream == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 6. Device duplex uses the camera stream without a WeChat pull command. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
    const xiaotai_cloud_service_call_signal ans = device_video_answer();
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(sub_video == 11U && g_cloud.rtc_cmd_calls == 0U);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    closed_event(g_cloud.last_rtc_gen);

    /* 7. rtc_subscribe_video failure on WeChat duplex video: MUST NOT send PULL_VIDEO. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    install_extensions(&g_cloud);
    g_cloud.rtc_sub_video_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 57U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 0U && g_media.prepare_calls == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 9. Headless board WITH hardware decoder (screen_width=0 or screen_height=0):
     * live_video_pair() MUST gate down_mask consistently with live_profile_scenes(),
     * preventing profile="none" vs call sending PULL_VIDEO split-brain across all call paths. */
    for (unsigned mode = 0U; mode < 2U; ++mode) {
        const xiaotai_media_video_capabilities_t headless_caps = {
            .up_mask = 1U << XIAOTAI_VIDEO_H264,
            .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
            .duplex_mask = 1U << (2U * (XIAOTAI_VIDEO_H264 - 1U) + XIAOTAI_VIDEO_MJPEG - 1U),
            .screen_width = mode == 0U ? 0U : 800U,
            .screen_height = 0U,
        };
        xiaotai_cloud_service_profile_fields pf = {0};
        live_profile_scenes(&pf, headless_caps);
        assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264);
        assert(pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);

        /* 9a. Outgoing WeChat video call on headless+decoder board -> SENDONLY, no PULL_VIDEO. */
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(600, 600, &pump);
        test_caps = headless_caps;
        install_extensions(&g_cloud);
        view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
        assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY);
        wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 60U + mode, true);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY);
        assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
        assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == 0U);
        closed_event(g_cloud.last_rtc_gen);

        /* 9b. Incoming WeChat video call on headless+decoder board -> down=0, no PULL_VIDEO. */
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(600, 600, &pump);
        test_caps = headless_caps;
        install_extensions(&g_cloud);
        wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 62U + mode, true);
        view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY);
        assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
        assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == 0U);
        closed_event(g_cloud.last_rtc_gen);

        /* 9c. Device SENDRECV dial on headless+decoder board -> send only. */
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(600, 600, &pump);
        test_caps = headless_caps;
        install_extensions(&g_cloud);
        view_post(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
        const xiaotai_cloud_service_call_signal ans2 = device_video_answer();
        assert(xiaotai_live_feed_call_signal(&ans2) == XIAOTAI_OK);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY);
        assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U && g_media.down == 0U);
        closed_event(g_cloud.last_rtc_gen);
    }

    /* 9d. AI voice handoff to WeChat video on headless+decoder board -> VOIP_SENDONLY, down=0. */
    uint8_t pair_up = 0U, pair_down = 0U;
    const xiaotai_media_video_capabilities_t headless_pair = {
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 1U << (2U * (XIAOTAI_VIDEO_H264 - 1U) + XIAOTAI_VIDEO_MJPEG - 1U),
        .screen_width = 0U,
        .screen_height = 0U,
    };
    live_video_pair(headless_pair, true, &pair_up, &pair_down);
    assert(pair_up == XIAOTAI_VIDEO_H264 && pair_down == 0U);
}

static void test_device_call_video_profiles(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const xiaotai_media_video_capabilities_t full_caps = {
        .up_mask = (1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG),
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 0x0AU,
        .screen_width = 800,
        .screen_height = 480,
        .up_width = 1280,
        .up_height = 960,
        .up_rotation_deg = 270,
    };

    /* 1. Full capability set shared across three scenes:
     *    stream = (H264, NONE), voip = (H264, MJPEG), call = (H264, MJPEG). */
    xiaotai_cloud_service_profile_fields pf = {0};
    live_profile_scenes(&pf, full_caps);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    /* 2. Outgoing device duplex video. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = full_caps;
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    const xiaotai_cloud_service_call_signal ans = device_video_answer();
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 11U && g_cloud.rtc_cmd_calls == 0U);
    assert(g_live_asm.last_audio_stream == 10U && g_live_asm.last_video_stream == 11);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    closed_event(g_cloud.last_rtc_gen);

    /* 3. SENDONLY restricts a duplex device to uplink. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = full_caps;
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, snap_now().contacts_generation);
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_OFF);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 4. Incoming device duplex video. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = full_caps;
    install_extensions(&g_cloud);
    const xiaotai_cloud_service_call_signal in_sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .video = true, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG, XIAOTAI_CLOUD_SERVICE_CODEC_H264},
        .room_id = "in-room-mjpeg",
        .caller_id = "peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&in_sig) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "in-room-mjpeg");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 11U);
    assert(g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL);
    assert(g_live_asm.last_audio_stream == 10U && g_live_asm.last_video_stream == 11);
    closed_event(g_cloud.last_rtc_gen);

    /* 5. AI voice handoff to device video call -> video uplink. */
    ai313_setup(true);
    test_caps = full_caps;
    {
        xiaotai_live_media_ops_t media = k_fake_media_ops;
        media.get_video_capabilities = query_caps;
        xiaotai_live_set_media(&media);
    }
    sub_video = 0U;
    uint64_t ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"dev-vid-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"video\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(g_cloud.last_dial_peer, "dev-living") == 0 && g_cloud.last_dial_video);
    const unsigned cmds_before_call = g_cloud.rtc_cmd_calls;
    const xiaotai_cloud_service_call_signal ai_ans = device_video_answer();
    assert(xiaotai_live_feed_call_signal(&ai_ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_OFF);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 0U);
    assert(g_cloud.rtc_cmd_calls == cmds_before_call); /* PULL_VIDEO never sent for device call */
    closed_event(g_cloud.last_rtc_gen);

    /* 6. Regression: WeChat video call on the exact same full_caps keeps (H264, MJPEG) + stream 1 + VOIP + PULL_VIDEO. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = full_caps;
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 71U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_VOIP);
    assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    closed_event(g_cloud.last_rtc_gen);

    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = full_caps;
    install_extensions(&g_cloud);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 72U, true);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_VOIP);
    assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    closed_event(g_cloud.last_rtc_gen);

    /* 7. Degradation matrix:
     *    7a. H.264 uplink only (no MJPEG, down_mask=0) -> device sends video. */
    const xiaotai_media_video_capabilities_t h264_only = {
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 0U,
        .duplex_mask = 0U,
        .screen_width = 800,
        .screen_height = 480,
    };
    memset(&pf, 0, sizeof pf);
    live_profile_scenes(&pf, h264_only);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = h264_only;
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_OFF);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE && sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 7b. Headless board with full encoder + decoder -> screen=0 forces down=OFF across all scenes. */
    xiaotai_media_video_capabilities_t headless_full = full_caps;
    headless_full.screen_width = 0U;
    headless_full.screen_height = 0U;
    memset(&pf, 0, sizeof pf);
    live_profile_scenes(&pf, headless_full);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = headless_full;
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_OFF);
    assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 7c. Pure audio device -> all scenes NONE, device call prepares (OFF, OFF). */
    const xiaotai_media_video_capabilities_t audio_only = {.screen_width = 320, .screen_height = 240};
    memset(&pf, 0, sizeof pf);
    live_profile_scenes(&pf, audio_only);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = audio_only;
    install_extensions(&g_cloud);
    const xiaotai_ui_request_t unsupported = make_req(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
    assert(xiaotai_ui_post(&unsupported) == XIAOTAI_ERR_NOT_SUPPORTED);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.prepared == XIAOTAI_VIDEO_OFF && g_media.down == XIAOTAI_VIDEO_OFF);
    assert(sub_video == 0U && g_cloud.rtc_cmd_calls == 0U);
    closed_event(g_cloud.last_rtc_gen);

    /* 7d. Duplex H264+MJPEG only (duplex_mask=0x02, no MJPEG+MJPEG bit 0x08) ->
     *     device advertises the supported pair. */
    xiaotai_media_video_capabilities_t h264_mjpeg_only = full_caps;
    h264_mjpeg_only.duplex_mask = 0x02U;
    memset(&pf, 0, sizeof pf);
    live_profile_scenes(&pf, h264_mjpeg_only);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    /* 8. pending_dial lease-retry path for both device call (!wechat) and WeChat call (wechat):
     *    block passive listener teardown so lease is deferred into pending_dial, then release
     *    and verify continuation selects the exact scene-aware video codecs and signaling. */
    {
        const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};

        /* 8a. Device call pending_dial retry -> negotiated video. */
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(2000U, 2000U, &pump);
        test_caps = full_caps;
        install_extensions(&g_cloud);
        g_media.preferred = XIAOTAI_VIDEO_H264;
        g_cloud.auto_rtc_connect = false;
        assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
        settle();
        g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
        const xiaotai_ui_request_t dev_req =
            make_req(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, snap_now().contacts_generation);
        assert(xiaotai_ui_post(&dev_req) == XIAOTAI_OK);
        bool waiting = false;
        for (unsigned i = 0U; !waiting && i < 200U; ++i) {
            xiaotai_delay_ms(1U);
            live_lock_acquire();
            waiting = g_live.call.pending_dial.active;
            live_lock_release();
        }
        assert(waiting);
        g_cloud.auto_rtc_connect = true;
        g_cloud.rtc_idle_err = XIAOTAI_OK;
        for (unsigned i = 0U; i < 200U && snap_now().call.state != XIAOTAI_UI_CALL_DIALING; ++i) xiaotai_delay_ms(5U);
        /* DIALING precedes the worker publishing the new RTC generation.
         * Wait for that publication before injecting the peer response. */
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
        assert(xiaotai_live_feed_call_signal(&ans) == XIAOTAI_OK);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
        assert(g_media.last_profile == XIAOTAI_H264_LIVE);
        assert(sub_video == 11U && g_cloud.rtc_cmd_calls == 0U);
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        xiaotai_live_reset();

        /* 8b. WeChat call pending_dial retry -> (H264, MJPEG) + stream 1 + H264_VOIP + PULL_VIDEO. */
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(2000U, 2000U, &pump);
        test_caps = full_caps;
        install_extensions(&g_cloud);
        g_media.preferred = XIAOTAI_VIDEO_H264;
        g_cloud.auto_rtc_connect = false;
        assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
        settle();
        g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
        const xiaotai_ui_request_t wx_req =
            make_req(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
        assert(xiaotai_ui_post(&wx_req) == XIAOTAI_OK);
        waiting = false;
        for (unsigned i = 0U; !waiting && i < 200U; ++i) {
            xiaotai_delay_ms(1U);
            live_lock_acquire();
            waiting = g_live.call.pending_dial.active;
            live_lock_release();
        }
        assert(waiting);
        g_cloud.auto_rtc_connect = true;
        g_cloud.rtc_idle_err = XIAOTAI_OK;
        for (unsigned i = 0U; i < 200U && snap_now().call.state != XIAOTAI_UI_CALL_DIALING; ++i) xiaotai_delay_ms(5U);
        /* DIALING precedes the worker publishing the new RTC generation.
         * Wait for that publication before injecting the peer response. */
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
        assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
        wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 73U, true);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.down == XIAOTAI_VIDEO_MJPEG);
        assert(g_media.last_profile == XIAOTAI_H264_VOIP);
        assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 1U &&
               g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        xiaotai_live_reset();
    }

    /* 9. Camera-less recv-only screen board (up_mask=0, down_mask=H264|MJPEG, screen=800x480):
     *    both call types prefer H264 downlink. */
    const xiaotai_media_video_capabilities_t recv_both = {
        .up_mask = 0U,
        .down_mask = (1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG),
        .duplex_mask = 0U,
        .screen_width = 800,
        .screen_height = 480,
    };
    memset(&pf, 0, sizeof pf);
    live_profile_scenes(&pf, recv_both);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264);
    assert(pf.call.up_video == pf.voip.up_video && pf.call.down_video == pf.voip.down_video);

    /* 9a. Incoming WeChat video on recv-only screen board -> down=H264 + stream 1 + PULL_VIDEO. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = recv_both;
    install_extensions(&g_cloud);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 74U, true);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call.video && snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(g_media.prepared == XIAOTAI_VIDEO_OFF && g_media.down == XIAOTAI_VIDEO_H264);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    closed_event(g_cloud.last_rtc_gen);

    /* 9b. Incoming device video on a receive-only screen. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = recv_both;
    install_extensions(&g_cloud);
    assert(xiaotai_live_feed_call_signal(&in_sig) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "in-room-mjpeg");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call.video && snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(g_media.prepared == XIAOTAI_VIDEO_OFF && g_media.down == XIAOTAI_VIDEO_H264);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(sub_video == 11U);
    assert(g_cloud.rtc_cmd_calls == 1U && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL);
    closed_event(g_cloud.last_rtc_gen);
}

int main(int argc, char **argv)
{
    assert(xiaotai_cloud_ai_submit(&ai_submit) == XIAOTAI_OK);
    assert(xiaotai_cloud_ai_end(&ai_end) == XIAOTAI_OK);
#ifdef CONFIG_XIAOTAI_DESK_CONTACTS_MAX
    /* No other case fills the contacts book: its capacity changes nothing there. */
    const char *only = argc > 1 ? argv[1] : "book_capacity";
#else
    const char *only = argc > 1 ? argv[1] : NULL;
#endif
    if (only && !strcmp(only, "busy")) test_progress_init();
    assert(xiaotai_signal_init(&s_settled) == XIAOTAI_OK);
    if (!only || !strcmp(only, "call_caps")) test_contact_video_directions();
    if (!only || !strcmp(only, "wx_receive")) test_wechat_receive_only();
    if (!only || !strcmp(only, "view_enqueue")) test_view_enqueue();
    if (!only || !strcmp(only, "p0_2_vol")) test_issue_160_p0_2_default_volume_60();
    if (!only || !strcmp(only, "p0_3_passive")) test_issue_160_p0_3_passive_view_listen();
    if (!only || !strcmp(only, "r2_p0_1")) test_issue_160_r2_p0_1_and_p2_1_passive_reconcile();
    if (!only || !strcmp(only, "r2_p1_1")) test_issue_160_r2_p1_1_answer_busy_view_media_lease();
    if (!only || !strcmp(only, "ringtone")) test_media_ringtone();
    if (!only || !strcmp(only, "listen_rejected")) test_listen_after_rejected_call();
    if (!only || !strcmp(only, "listen_missed")) test_listen_after_missed_call();
    if (!only || !strcmp(only, "listen_answered")) test_listen_restarts_once_after_answered_call();
    if (!only || !strcmp(only, "revoke_wx")) test_revoked_confirmation();
    if (!only || !strcmp(only, "duplex_in")) test_incoming_duplex();
    if (!only || !strcmp(only, "ai_wx_reset")) test_reset_ringing_with_ai_before_ready();
    if (!only || !strcmp(only, "reject_wx")) test_offline_reject();
    if (!only || !strcmp(only, "reject_overlap")) test_reject_overlap();
    if (!only || !strcmp(only, "reject_deadline")) test_reject_deadline();
    if (!only || !strcmp(only, "reject_system")) test_reject_system();
    if (!only || !strcmp(only, "busy_wx")) test_drain_reset(WX_REJECT);
    if (!only || !strcmp(only, "redial_wx")) test_wechat_redial_during_cancel();
    if (!only || !strcmp(only, "offline_wx")) test_offline_cancel();
    if (!only || !strcmp(only, "extensions")) {
        test_answering_revision();
        test_extensions();
        test_drain_reset(WX_DIAL);
        test_drain_reset(WX_CANCEL);
        test_drain_reset(ROOM_SYNC);
    }
    if (!only || !strcmp(only, "mqtt")) test_device_answer(true);
    if (!only || !strcmp(only, "wire")) test_device_answer(false);
    if (!only || !strcmp(only, "modes")) test_video_modes();
    if (!only || !strcmp(only, "handshake")) test_handshake_abort();
    if (!only || !strcmp(only, "ring_link")) test_ringing_across_link_drop();
    if (!only || !strcmp(only, "ring_link_wechat")) test_wechat_ringing_ends_with_link();
    if (!only || !strcmp(only, "ring_link_again")) test_second_link_drop_has_own_limit();
    if (!only || !strcmp(only, "ring_link_late")) test_late_online_notice_keeps_link_limit();
    if (!only || !strcmp(only, "ring_link_reset")) test_reset_drops_the_link_limit();
    if (!only || !strcmp(only, "ring_link_answered")) test_answered_wechat_survives_link_drop();
    if (!only || !strcmp(only, "ring_link_installed")) test_ringing_link_drop_installed();
    if (!only || !strcmp(only, "closed")) test_view_closed();
    if (!only || !strcmp(only, "reset_call")) test_view_reset(CALL_PREPARE);
    if (!only || !strcmp(only, "reset_prepare")) test_view_reset(VIEW_PREPARE);
    if (!only || !strcmp(only, "reset_owner")) {
        boot_env(300, 300);
        pause_at = VIEW_REENTRANT;
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        pause_at = VIEW_NONE;
        assert(xiaotai_lease_idle() && g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 1);
        boot_env(300, 300);
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        g_cloud.busy_once = true;
        xiaotai_live_reset();
        assert(xiaotai_lease_idle() && g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 2);
    }
    if (!only || !strcmp(only, "reset_room")) test_view_reset(ROOM_HANDSHAKE);
    if (!only || !strcmp(only, "reset_media")) test_view_reset(VIEW_MEDIA);
    if (!only || !strcmp(only, "reset_pump")) test_view_reset(VIEW_PUMP);
    if (!only || !strcmp(only, "reset_rollback")) test_view_reset(VIEW_ROLLBACK);
    if (!only || !strcmp(only, "reset_drain")) test_drain_reset(VIEW_DRAIN);
    if (only && !strcmp(only, "call_http")) {
        test_device_terminals();
        test_early_device_terminal();
        test_call_http_races();
        test_answer_hangup_before_connected();
        test_drain_reset(CALL_INFO);
        test_drain_reset(CALL_REQUEST);
    }
    if (!only || !strcmp(only, "cancel_reset")) test_drain_reset(CALL_CANCEL);
    if (!only || !strcmp(only, "call_end")) test_call_end_slow_platform();
    if (!only || !strcmp(only, "reject_output")) test_rejected_output();
    if (!only || !strcmp(only, "reject_start")) test_rejected_session_start();
    if (!only || !strcmp(only, "call_end_held")) test_call_end_held_start();
    if (!only || !strcmp(only, "call_end_link")) test_call_end_link_still_held();
    if (!only || !strcmp(only, "call_end_listen")) test_call_end_while_listening();
    if (!only || !strcmp(only, "call_end_reject")) test_call_end_slow_reject();
    if (!only || !strcmp(only, "call_end_next")) test_call_end_next_call();
    if (!only || !strcmp(only, "call_end_system")) test_call_end_system_action();
    if (!only || !strcmp(only, "room_busy")) {
        test_room_busy_retry_without_reset(ROOM_PTT);
        test_drain_reset(ROOM_PTT);
        test_drain_reset(ROOM_LEAVE);
    }
    if (!only || !strcmp(only, "view")) test_view_start();
    if (!only || !strcmp(only, "view_intercom")) test_view_downlink_intercom();
    if (!only || !strcmp(only, "p1_1")) test_p1_1_view_async_nonblocking_owner();
    if (!only || !strcmp(only, "p1_2")) test_p1_2_view_no_stream10_before_sub14();
    if (!only || !strcmp(only, "p1_3")) test_p1_3_real_entry_preemption();
    if (!only || !strcmp(only, "p1_4")) test_p1_4_strict_teardown_order();
    if (!only || !strcmp(only, "p0_hangup")) test_p0_answer_preempt_view_busy_hangup();
    if (!only || !strcmp(only, "end_side")) test_call_end_names_the_side();
    if (!only || !strcmp(only, "rel_a")) test_rel_a_closed_preempt_replay_busy();
    if (!only || !strcmp(only, "rel_b")) test_owner_post_deadline();
    if (!only || !strcmp(only, "rel_b")) test_rel_b_view_io_done_queue_full_delivery();
    if (!only || !strcmp(only, "call_length")) test_call_length_after_hangup();
    if (!only || !strcmp(only, "failed_dial")) test_failed_dial_target();
    if (!only || !strcmp(only, "call_memory")) test_call_memory_flag();
    if (!only || !strcmp(only, "p0_watchdog_reset")) test_p0_watchdog_reentrant_reset();
    if (!only || !strcmp(only, "frames")) test_view_frames();
    if (!only) {
        test_config_and_validation();
        test_ai_answer_three_conditions_and_second_busy();
        test_dual_timeouts_and_stale_rejection();
        test_issue_144_media_failure_rollback_and_cleanup_errors();
        test_room_invite_and_local_password_projection();
        test_device_lookup_external_gate_and_setup_states();
    }
    if (!only || !strcmp(only, "p0_1")) test_p0_1_old_rtc_drain_busy_waits_for_closed();
    if (!only || !strcmp(only, "p0_1b")) test_p0_1_lost_rtc_closed_recheck_and_recovery();
    if (!only || !strcmp(only, "p0_2")) test_p0_2_ai_during_ringing_monotonic_rtc_generation();
    if (!only || !strcmp(only, "p0_3")) test_p0_3_deadline_enforcement_and_timer_start_failure();
    if (!only || !strcmp(only, "p0_4")) test_p0_4_room_requires_cloud_and_real_assignment();
    if (!only || !strcmp(only, "wire")) test_live_assembly_install_and_wiring();
    if (!only || !strcmp(only, "reg_ai")) test_reg_ai_connect_reject_ended_fail_and_0x2100();
    if (!only || !strcmp(only, "reg_ai_async")) {
        atomic_store(&s_has_external_ram, false);
        test_reg_ai_start_nonblocking_owner();
        atomic_store(&s_has_external_ram, true);
        test_reg_ai_start_nonblocking_owner();
        atomic_store(&s_has_external_ram, false);
    }
    if (!only || !strcmp(only, "reg_online")) test_reg_wifi_ip_does_not_forge_cloud_online();
    if (!only || !strcmp(only, "wifi_contacts")) test_wifi_loss_drops_contacts();
    if (!only || !strcmp(only, "wifi_dial_waiting")) {
        test_waiting_dial(false);
        test_waiting_dial(true);
    }
    if (!only || !strcmp(only, "wifi_in_room")) test_wifi_loss_keeps_open_room();
    if (!only || !strcmp(only, "reg_p0_1")) test_reg_p0_1_hangup_during_subscribe_drains_and_no_start_session();
    if (!only || !strcmp(only, "reg_p0_1_ready")) test_reg_p0_1_ready_business_busy_drains_without_worker();
    if (!only || !strcmp(only, "reg_p0_1_retry")) test_reg_p0_1_retry_ai_during_busy_does_not_clear_draining();
    if (!only || !strcmp(only, "reg_p0_2")) test_reg_p0_2_oom_fail_delivery();
    if (!only || !strcmp(only, "call_marks")) test_ended_call_drops_live_marks();
    if (!only || !strcmp(only, "reg_p0_3")) test_reg_p0_3_reset_waits_for_slow_ai_io();
    if (!only || !strcmp(only, "ai_io")) test_ai_io_admission();
    if (!only || !strcmp(only, "ai_voice_313")) test_issue_313_ai_voice_control();
    if (!only || !strcmp(only, "book_capacity")) test_issue_161_book_capacity();
    if (!only || !strcmp(only, "handoff_book")) test_handoff_book_refresh();
    if (!only || !strcmp(only, "wechat_routes")) test_issue_161_wechat_routes();
    if (!only || !strcmp(only, "ai_voice_313_reg")) test_issue_313_p0_p1_regressions();
    if (!only || !strcmp(only, "ai_voice_313_c3")) test_issue_313_commit3_regressions();
    if (!only || !strcmp(only, "actions_25_27")) test_issue_313_actions_25_26_27_full();
    if (!only || !strcmp(only, "b2_2_lease")) test_b2_2_resource_lease_arbitration();
    if (only && (!strcmp(only, "busy") || !strcmp(only, "cancel_reset"))) test_cancel_info_post(true);
    if (only && (!strcmp(only, "busy") || !strcmp(only, "cancel_hangup"))) test_cancel_info_post(false);
    if (only && !strcmp(only, "busy")) {
        test_dial_start_failure();
        test_busy_dial_and_commands();
        test_busy_platform_only_delays();
        test_busy_wait_stops_with_session();
        test_busy_wait_limit_and_other_errors();
        test_busy_talk_key_keeps_room();
        test_busy_talk_key_in_next_room();
        test_busy_members_are_read_again();
    }
    if (!only || !strcmp(only, "b2_2_memo1")) test_b2_2_memo1_wx_early_answer_business_busy();
    if (!only || !strcmp(only, "b2_2_memo2")) test_b2_2_memo2_bus_backlog_gt80ms_terminal_order();
    if (!only || !strcmp(only, "b2_2_memo3")) test_b2_2_memo3_room_closed_or_cancel_during_token_window();
    if (!only || !strcmp(only, "b2_2_memo7")) test_b2_2_memo7_actions25_26_drain_and_late_call_guard();
    if (!only || !strcmp(only, "b2_2_c2_p0")) test_b2_2_c2_p0_worker_drain_keeps_fg_lease_and_gates_call_lease();
    if (!only || !strcmp(only, "b2_2_c2_p1_1")) test_b2_2_c2_p1_1_answer_reads_authoritative_returning_snapshot();
    if (!only || !strcmp(only, "b2_2_c2_p1_2")) test_b2_2_c2_p1_2_ai_stop_holds_lease_until_end_and_idle();
    if (!only || !strcmp(only, "v3_contract")) test_v3_contract_actions_and_subviews();
    if (!only || !strcmp(only, "wx_0x1105")) test_wechat_video_pull_and_voip_profile();
    if (!only || !strcmp(only, "duplex_mjpeg")) test_device_call_video_profiles();
    if (!only || !strcmp(only, "room_members")) test_room_member_storage();
    if (!only) {
        assert(atomic_load(&s_live_ai_io_task_creates) > 0U);
        assert(atomic_load(&s_live_ai_io_noext_creates) > 0U);
        assert(atomic_load(&s_live_ai_io_ext_creates) > 0U);
    }
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_settled);
    puts("live_business: OK");
    return 0;
}
