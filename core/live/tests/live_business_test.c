// SPDX-License-Identifier: MIT
/* Host regression suite for core/desk live business (ui_contract.h +
 * live_business.h): serial generation arbitration, AI + incoming call handover
 * via ③, atomic three-condition TALKING commit, dual independent timeouts,
 * second incoming busy-reject, stale generation rejection, external origin
 * gating, 6+4 room invite vs local room creation password projection,
 * book-generation 64B device lookup, 48B provisioning persistence states,
 * A0 callback slots, and #144 playback failure rollback with independent
 * cleanup error retention. */
#include "../../../tests/host/support/host_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>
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
static atomic_uint s_worker_nomem_posts;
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
    if (atomic_load(&s_worker_nomem_posts) > 0U && !xiaotai_on_owner() &&
        !pthread_equal(pthread_self(), s_test_main_tid) && fn != on_settled) {
        unsigned rem = atomic_load(&s_worker_nomem_posts);
        while (rem > 0U && !atomic_compare_exchange_weak(&s_worker_nomem_posts, &rem, rem - 1U)) {}
        if (rem > 0U) return XIAOTAI_ERR_NO_MEM;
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
    atomic_uint hangup_busy, hangup_failures;
    xiaotai_err_t hangup_error;
    atomic_bool ending;      /* teardown owns the business slot */
    atomic_bool close_during_idle;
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
    if (g_cloud.hangup_failures) {
        pause_view(CALL_HANGUP);
        --g_cloud.hangup_failures;
        return g_cloud.hangup_error;
    }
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

#ifdef TEST_PRODUCT_POLICY
static void close_during_idle(uint64_t generation);
#endif

static xiaotai_err_t fc_rtc_start(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                                  uint64_t generation)
{
    g_cloud.last_rtc_mode = mode;
    g_cloud.last_rtc_gen = generation;
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) {
        vt_push(VT_RTC_IDLE);
#ifdef TEST_PRODUCT_POLICY
        if (atomic_exchange(&g_cloud.close_during_idle, false)) close_during_idle(generation);
#endif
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

/* Observe the generation at the transport boundary independently of
 * pump teardown. A blocked unsubscribe or AI end must already be safe. */
static atomic_uint_fast64_t held_audio_gen;
static atomic_bool check_unsubscribe, check_reply, retry_resume;
static atomic_uint_fast64_t check_revoked;

void __real_live_sess_revoke_owner(void);
void __wrap_live_sess_revoke_owner(void)
{
    const uint64_t g = atomic_exchange(&check_revoked, 0);
    if (g) assert(atomic_load(&held_audio_gen) == g);
    __real_live_sess_revoke_owner();
}

xiaotai_err_t __wrap_xiaotai_cloud_service_rtc_resume_audio(uint64_t generation, uint64_t ticket)
{
    assert(generation == atomic_load(&held_audio_gen) && ticket == 1);
    if (atomic_exchange(&retry_resume, false)) return XIAOTAI_ERR_BUSY;
    atomic_store(&held_audio_gen, 0);
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_cloud_service_rtc_hold_audio(uint64_t generation, uint64_t *ticket)
{
    assert(generation && ticket);
    atomic_store(&held_audio_gen, generation);
    *ticket = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t fc_rtc_subscribe_audio(xiaotai_cloud_service_session *s, uint64_t generation,
                                            uint8_t stream, bool on)
{
    (void)s;
    (void)generation;
    ++g_cloud.rtc_sub_audio_calls;
    g_cloud.last_sub_audio_stream = stream;
    g_cloud.last_sub_audio_on = on;
    if (!on && atomic_load(&check_unsubscribe)) assert(atomic_load(&held_audio_gen) == generation);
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

#ifdef TEST_PRODUCT_POLICY
#include "policy/observe_fixture.h"
static atomic_uint skills;
static void on_skill(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(!strcmp(event->args.text, "read_message") && event->size && event->data);
    ++skills;
}
#endif

static xiaotai_err_t attach_view(void)
{
#ifdef TEST_PRODUCT_POLICY
    assert(!xiaotai_event_subscribe("product.custom_skill", on_skill, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, observe_return, NULL));
#endif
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

#ifdef TEST_PRODUCT_POLICY
static const xiaotai_priority_t *policy_priorities;
#endif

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

    (void)xiaotai_live_cloud_ops_production(); /* Bind the wrapped transport gate. */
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
#ifdef TEST_PRODUCT_POLICY
        .priorities = policy_priorities ? policy_priorities : k_priorities,
#else
        .priorities = k_priorities,
#endif
        .modules = modules, .module_count = 2U,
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

    /* Padding after a terminator is immaterial. A presence change retires the old generation. */
    book[2].name[32] = 'X';
    assert(!xiaotai_live_set_contacts(book, 3U));
    assert(snap_now().contacts_generation == gen1);
    book[1].online = false;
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

    for (uint8_t fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK; fault <= XIAOTAI_LIVE_NET_FAULT_ERROR; ++fault) {
        g_live_asm.net = (xiaotai_live_network_t){.net_fault = fault};
        assert(!xiaotai_live_refresh_net_snapshot());
        const xiaotai_ui_snapshot_t blocked = snap_now();
        assert(blocked.net_fault == fault && !blocked.online);
        assert(!xiaotai_live_refresh_net_snapshot());
        assert(snap_now().revision == blocked.revision);
    }

    /* OPENING and OPEN both mean WAITING. The QR address may arrive later. */
    g_live_asm.net = (xiaotai_live_network_t){.provisioning = XIAOTAI_UI_SETUP_WAITING};
    assert(!xiaotai_live_refresh_net_snapshot());
    const xiaotai_ui_snapshot_t opening = snap_now();
    assert(!opening.net_fault && !opening.setup_address[0]);
    strcpy(g_live_asm.net.setup_address, "setup");
    assert(!xiaotai_live_refresh_net_snapshot());
    const xiaotai_ui_snapshot_t open = snap_now();
    assert(open.revision != opening.revision && !strcmp(open.setup_address, "setup"));

    /* Wi-Fi up + IPv4 ready WITHOUT cloud MQTT online MUST keep snap.online == 0. */
    g_live_asm.net = (xiaotai_live_network_t){.generation = 1U, .up = true, .ipv4 = true, .provisioning = XIAOTAI_UI_SETUP_OFF};
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(snap_now().net_fault == XIAOTAI_LIVE_NET_FAULT_NONE);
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
        live_view_record_locked(&(xiaotai_ui_recent_call_t){.contact_index_valid = 1U}, peer.id);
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
        } else if (!strcmp(req->name, "standby") ||
                   (!strcmp(req->name, "view") && req->resources != XIAOTAI_RESOURCE_LINK)) {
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

#include "live_call_lifecycle.inc"
#include "live_view_session.inc"
#include "live_ai_actions_and_arbitration.inc"

#include "live_v3_fixture.h"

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
#include "ai_audio_dial.inc"
#include "local_guide.inc"

#include "call_video_fixture.h"
#include "device_call_end.inc"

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
     *    stream = (H264, NONE), voip = (H264, MJPEG), call = ([H264, MJPEG], [MJPEG]). */
    xiaotai_cloud_service_profile_fields pf = {0};
    live_profile_scenes(&pf, full_caps);
    assert(pf.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(pf.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           pf.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
    ASSERT_HOST(pf.call.up_video == XIAOTAI_CLOUD_SERVICE_VIDEO_SET(XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 |
               XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG) &&
           pf.call.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);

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
    ASSERT_HOST(pf.call.up_video == XIAOTAI_CLOUD_SERVICE_VIDEO_SET(XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 |
               XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG) &&
           pf.call.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);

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
     *    device calls publish both decoders; WeChat publishes only H264. */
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
    ASSERT_HOST(pf.call.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           pf.call.down_video == XIAOTAI_CLOUD_SERVICE_VIDEO_SET(XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 |
               XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG));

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

#include "remote_unbind_test.inc"

typedef struct {
    ai_delivery_t delivery;
    xiaotai_cloud_service_call_signal answer;
} fast_answer_t;

/* Keep the owner in this job while the real dial worker finishes. A rejected
 * completion post leaves READY, a successful one queues behind this signal. */
static void fast_answer_owner(void *ctx)
{
    const fast_answer_t *test = ctx;
    xiaotai_signal_give(&view_resume);
    assert(wait_until(dial_result_queued, 1000));
    atomic_store(&s_fail_worker_run, false);
    live_lock_acquire();
    assert(g_live.ai.target == test->delivery && !g_live.call_room[0]);
    assert(g_live.ai.handoff_target_biz_gen == live_snap_locked()->call.generation);
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING);
    live_lock_release();
    assert(!xiaotai_live_feed_call_signal(&test->answer));
}

static bool dial_connected(void) { return snap_now().call.cloud_connected; }

enum answer_case { MATCHING_ANSWER, STALE_ONLINE, WRONG_ROOM, FAILED_DIAL };

static void test_fast_video_answer(ai_delivery_t delivery, enum answer_case scenario)
{
    boot_env(5000, 5000);
    if (scenario == STALE_ONLINE) assert(!xiaotai_live_set_online(true, 2));
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264, .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 2, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    fast_answer_t test = {delivery, device_video_answer()};
    if (scenario == WRONG_ROOM) live_copy_utf8(test.answer.room_id, sizeof test.answer.room_id, "out-room-10");
    if (scenario == FAILED_DIAL) g_cloud.call_request_err = XIAOTAI_FAIL;
    assert(!xiaotai_signal_init(&view_entered));
    assert(!xiaotai_signal_init(&view_resume));
    pause_at = CALL_REQUEST;
    post_owner(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    assert(xiaotai_signal_take(&view_entered, 1000));
    const uint64_t gen = snap_now().call.generation;
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, delivery == AI_READY);
    assert(!xiaotai_run(fast_answer_owner, &test));
    assert(wait_until(scenario == FAILED_DIAL ? dial_failed : dial_connected, 1000));
    settle();
    pause_at = VIEW_NONE;
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    if (scenario == FAILED_DIAL) {
        assert(call_idle() && !g_cloud.rtc_start_calls && !g_media.start_calls && xiaotai_lease_idle());
        return;
    }
    assert(g_cloud.rtc_start_calls == 1);
    if (scenario != MATCHING_ANSWER) {
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        assert(call_dialing() && !g_media.start_calls && !sub_video);
        xiaotai_cloud_service_call_signal answer = device_video_answer();
        if (scenario == STALE_ONLINE) answer.online_generation = 2;
        assert(!xiaotai_live_feed_call_signal(&answer));
    }
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    const xiaotai_ui_snapshot_t s = snap_now();
    if (s.call.state == XIAOTAI_UI_CALL_DIALING)
        fprintf(stderr, "%s: video call still DIALING after answer and RTC confirmation\n",
                delivery == AI_READY ? "AI_READY" : "AI_QUEUED");
    assert(s.call.generation == gen && s.call.state == XIAOTAI_UI_CALL_TALKING);
    assert(s.call.video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV && sub_video == 11);
    live_lock_acquire();
    assert(g_live.ai.target == AI_EMPTY && !strcmp(g_live.call_room, "out-room-1"));
    live_lock_release();
    closed_event(g_cloud.last_rtc_gen);
}

static bool handoff_failure_pending(void)
{
    live_lock_acquire();
    const bool pending = g_live.ai.failure == AI_FAIL_STOP_RTC;
    live_lock_release();
    return pending;
}

static void signal_during_failed_handoff(void *ctx)
{
    xiaotai_signal_give(&g_ai313_release);
    assert(wait_until(handoff_failure_pending, 1000));
    assert(!xiaotai_live_feed_call_signal(ctx));
    /* Check before the queued failure job can hide a missed flush. */
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_IDLE);
}

static void test_failed_handoff_signal(xiaotai_cloud_service_signal_kind kind)
{
    ai313_setup(false);
    const uint64_t rtc = ai313_start_active_ai();
    assert(!xiaotai_signal_init(&g_ai313_entered));
    assert(!xiaotai_signal_init(&g_ai313_release));
    g_ai313_pause_handoff_cmd = true;
    ai313_timeout_call(rtc);
    assert(xiaotai_signal_take(&g_ai313_entered, 1000));
    xiaotai_cloud_service_call_signal sig = device_video_answer();
    sig.kind = kind;
    assert(!xiaotai_run(signal_during_failed_handoff, &sig));
    settle();
    assert(call_idle() && !g_cloud.last_dial_peer[0] && !snap_now().recent_calls_count && xiaotai_lease_idle());
    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
}

#include "live_drain_handover.inc"

#ifdef TEST_PRODUCT_POLICY
#include "product_policy_test.inc"
#include "policy_ai_ring.inc"
#endif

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
#ifdef TEST_PRODUCT_POLICY
    if (!only) only = "policy_calls";
    if (!strcmp(only, "ai_ring")) test_policy_ai_ring();
    if (!strcmp(only, "policy_calls")) test_policy_calls();
    if (!strcmp(only, "policy_video")) test_policy_video();
    if (!strcmp(only, "policy_room")) {
        test_room_call_policy();
        test_policy_room(RESUME_READY);
    }
    if (!strcmp(only, "resume_abort")) {
        test_policy_room(RESUME_UNBOUND);
        test_policy_room(RESUME_NO_CONNECT);
    }
    if (!strcmp(only, "standby")) test_policy_standby();
    if (!strncmp(only, "standby_", 8)) test_standby_entry(only + 8);
    if (!strcmp(only, "view_priority")) test_view_priority();
    if (!strcmp(only, "policy_voice")) test_policy_voice();
#endif
    if (only && !strcmp(only, "ai_audio_dial")) {
        test_ai_audio_route(false, 0);
        test_ai_audio_route(false, 2);
        test_ai_audio_route(true, 0);
        test_ai_audio_route(true, 1);
        test_ai_audio_rejections();
        test_ai_audio_conflicts();
    }
    if (only && !strcmp(only, "local_guide")) test_local_guide();
    if (only && !strcmp(only, "guide_revoke")) test_guide_exit(0);
    if (only && !strcmp(only, "guide_reconfigure")) test_guide_exit(XIAOTAI_UI_REPROVISION);
    if (only && !strcmp(only, "guide_factory")) test_guide_exit(XIAOTAI_UI_FACTORY_RESET);
    if (only && !strcmp(only, "ai_audio_queue")) test_ai_audio_queue();
    if (only && !strcmp(only, "remote_unbind")) test_remote_unbind();
    if (only && !strcmp(only, "unbind_device")) test_unbind_during_dial(false);
    if (only && !strcmp(only, "unbind_wechat")) test_unbind_during_dial(true);
    if (!only || !strcmp(only, "call_caps")) test_contact_video_directions();
    if (!only || !strcmp(only, "wx_receive")) test_wechat_receive_only();
    if (!only || !strcmp(only, "video_during_ring")) test_video_during_voice_ring();
    if (!only || !strcmp(only, "wx_incoming_video")) test_wechat_incoming_video();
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
    if (only && !strcmp(only, "call_rollback")) test_device_end_rollback();
    if (only && !strcmp(only, "call_disconnect")) test_device_end_disconnect();
    if (only && !strcmp(only, "call_dial_end")) test_device_end_dial();
    if (only && !strcmp(only, "call_answer_end")) test_device_end_answer();
    if (only && !strcmp(only, "call_reset_end")) test_device_end_reset();
    if (only && !strcmp(only, "call_reset_timeout")) test_notice_reset_timeout();
    if (only && !strncmp(only, "call_reconnect_", 15)) test_device_end_reconnect(only + 15);
    if (only && !strcmp(only, "call_delivery")) test_device_end_delivery();
    if (only && !strcmp(only, "call_http")) {
        test_fast_video_answer(AI_QUEUED, MATCHING_ANSWER);
        test_fast_video_answer(AI_READY, MATCHING_ANSWER);
        test_fast_video_answer(AI_READY, STALE_ONLINE);
        test_fast_video_answer(AI_QUEUED, WRONG_ROOM);
        test_fast_video_answer(AI_QUEUED, FAILED_DIAL);
        test_failed_handoff_signal(XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED);
        test_failed_handoff_signal(XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL);
        test_idle_start_crosses_invitation(false);
        test_idle_start_crosses_invitation(true);
        test_answer_first_stop();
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
    if (!only || !strcmp(only, "contact_ids") || !strcmp(only, "book_capacity")) test_contact_ids();
    if (!only || !strcmp(only, "recent_same")) test_recent_contacts(false, false);
    if (!only || !strcmp(only, "recent_move")) test_recent_contacts(true, false);
    if (!only || !strcmp(only, "recent_remove")) test_recent_contacts(false, true);
    if (!only || !strcmp(only, "v3_contract")) test_v3_contract_actions_and_subviews();
    if (!only || !strcmp(only, "wx_0x1105")) test_wechat_video_pull_and_voip_profile();
    if (!only || !strcmp(only, "duplex_mjpeg")) test_device_call_video_profiles();
    if (!only || !strcmp(only, "room_members")) test_room_member_storage();
    if (!only || !strcmp(only, "drain_handover")) test_live_drain_handover_all();
    if (only && !strcmp(only, "dh_1")) test_dh_1_closed_error_result_does_not_fail_handover();
    if (only && !strcmp(only, "dh_2")) test_dh_2_ai_handoff_busy_drain_reset_race();
    if (only && !strcmp(only, "dh_3")) test_dh_3_call_connect_concurrent_draining_rtc_arms_retry();
    if (only && !strcmp(only, "dh_4")) test_dh_4_drain_closed_else_branch_probes_busy();
    if (only && !strcmp(only, "dh_5")) test_dh_5_call_subscribe_owner_queue_full_retries();
    if (only && !strcmp(only, "dh_6")) test_dh_6_room_mic_fail_owner_queue_full_retries();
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
