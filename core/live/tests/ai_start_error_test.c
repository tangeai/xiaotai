// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

static xiaotai_signal_t synced;
static _Thread_local xiaotai_err_t post_error;
static _Thread_local bool contended;
static xiaotai_err_t lease_error, rtc_error;
static xiaotai_media_status_t media_status;
static uint64_t rtc_generation;
static uint32_t command_word;

bool __real_xiaotai_mutex_lock(xiaotai_mutex_t *, uint32_t);
bool __wrap_xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t timeout)
{
    if (contended && !timeout) return false;
    return __real_xiaotai_mutex_lock(mutex, timeout);
}

xiaotai_err_t __real_xiaotai_run(void (*fn)(void *), void *ctx);
xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    return post_error ? post_error : __real_xiaotai_run(fn, ctx);
}

xiaotai_err_t __real_xiaotai_lease_request(const xiaotai_lease_request_t *, xiaotai_lease_key_t *);
xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *req, xiaotai_lease_key_t *key)
{
    if (lease_error && !strcmp(req->name, "ai")) return lease_error;
    return __real_xiaotai_lease_request(req, key);
}

static xiaotai_err_t rtc_start(xiaotai_cloud_service_session *session, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t generation)
{
    assert(session && generation);
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) return XIAOTAI_OK;
    assert(mode == XIAOTAI_CLOUD_SERVICE_RTC_DIAL && !xiaotai_on_owner());
    rtc_generation = generation;
    return rtc_error;
}

static xiaotai_media_status_t start_media(uint64_t generation)
{
    assert(generation && xiaotai_on_owner());
    return media_status;
}

static xiaotai_err_t send_command(xiaotai_cloud_service_session *session, uint64_t generation,
                                  uint32_t word, const uint8_t *data, size_t size)
{
    command_word = word;
    assert(session && generation == rtc_generation && data && size);
    return XIAOTAI_OK;
}

/* Supply an accepted handshake at the cloud service boundary. */
xiaotai_err_t __wrap_xiaotai_cloud_ai_read(const char *text, size_t size, const char *id,
                                            xiaotai_cloud_ai_audio_t audio, xiaotai_cloud_ai_scratch_t *scratch,
                                            xiaotai_cloud_ai_message *out, xiaotai_cloud_ai_packet *interrupt)
{
    (void)audio;
    assert(text && size && id && *id && scratch && interrupt);
    out->kind = XIAOTAI_CLOUD_AI_ACCEPTED;
    return XIAOTAI_OK;
}

static xiaotai_err_t init(void)
{
    const xiaotai_live_config_t config = {.version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof config,
                                          .ring_timeout_ms = 300, .answer_timeout_ms = 300};
    return xiaotai_live_register(&config);
}

static void barrier(void *ctx) { xiaotai_signal_give(ctx); }

static xiaotai_ui_snapshot_t snapshot(void)
{
    /* Drain dispatch, then the worker, then its owner-side completion. */
    for (unsigned i = 0; i < 2; ++i) {
        assert(!xiaotai_run(barrier, &synced));
        assert(xiaotai_signal_take(&synced, 3000));
        if (!i) assert(!xiaotai_live_wait_workers_idle(3000));
    }
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    assert(!xiaotai_ui_snapshot(&s));
    return s;
}

static const xiaotai_ui_request_t start = {
    .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof start, .action = XIAOTAI_UI_AI_START,
};

static void check_failure(xiaotai_ui_snapshot_t before, xiaotai_ui_ai_start_error_t reason)
{
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(after.ai.state == XIAOTAI_UI_SESSION_IDLE);
    if (after.ai_start_error != reason)
        fprintf(stderr, "AI start error: expected %u, got %u, sequence %u -> %u\n",
                (unsigned)reason, after.ai_start_error, before.ai_start_error_seq, after.ai_start_error_seq);
    assert(after.ai_start_error == reason);
    assert(after.ai_start_error_seq == (before.ai_start_error_seq == UINT8_MAX ? 1 : before.ai_start_error_seq + 1));
    assert(after.revision > before.revision + (before.ai_start_error != XIAOTAI_UI_AI_START_ERROR_NONE));
    assert(xiaotai_lease_idle());
}

static void failed_start(xiaotai_ui_ai_start_error_t reason)
{
    const xiaotai_ui_snapshot_t before = snapshot();
    assert(!xiaotai_ui_post(&start));
    check_failure(before, reason);
}

static void stop(xiaotai_ui_snapshot_t current)
{
    const xiaotai_ui_request_t request = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof request,
                                           .action = XIAOTAI_UI_AI_STOP, .generation = current.ai.generation};
    assert(!xiaotai_ui_post(&request));
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(after.ai.state == XIAOTAI_UI_SESSION_IDLE && !after.ai_start_error);
    assert(after.ai_start_error_seq == current.ai_start_error_seq);
}

static void event(uint64_t generation, xiaotai_cloud_service_rtc_state state)
{
    const xiaotai_cloud_service_rtc_event ev = {.generation = generation, .state = state};
    assert(!xiaotai_live_feed_rtc_event(&ev));
}

static bool link_up;

static xiaotai_err_t network_snapshot(xiaotai_live_network_t *net)
{
    net->up = net->ipv4 = link_up;
    return XIAOTAI_OK;
}

static void check_ended(bool net_connected, bool cloud_online)
{
    link_up = true;
    if (xiaotai_live_refresh_net_snapshot() || xiaotai_live_set_online(true, 2) || xiaotai_ui_post(&start))
        abort();
    const xiaotai_ui_snapshot_t before = snapshot();
    if (before.ai.state != XIAOTAI_UI_SESSION_CONNECTING) abort();
    xiaotai_cloud_service_rtc_event ended = {
        .generation = rtc_generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    if (!log || saved < 0 || dup2(fileno(log), STDERR_FILENO) < 0) abort();

    if (net_connected && !cloud_online && xiaotai_live_set_online(false, 0)) abort();
    link_up = net_connected;
    if (xiaotai_live_refresh_net_snapshot() || xiaotai_live_feed_rtc_event(&ended)) abort();
    const xiaotai_ui_snapshot_t first = snapshot();
    /* A late disconnect and duplicate terminal event cannot replace the first failure. */
    link_up = false;
    ended.result = XIAOTAI_ERR_TIMEOUT;
    if (xiaotai_live_refresh_net_snapshot() || xiaotai_live_feed_rtc_event(&ended)) abort();
    const xiaotai_ui_snapshot_t after = snapshot();
    if (fflush(stderr) || dup2(saved, STDERR_FILENO) < 0) abort();
    close(saved);

    const unsigned reason = net_connected ? XIAOTAI_UI_AI_START_ERROR_CONNECT : XIAOTAI_UI_AI_START_ERROR_OFFLINE;
    if (first.ai.state != XIAOTAI_UI_SESSION_IDLE || first.ai_start_error != reason ||
        first.ai_start_error_seq == before.ai_start_error_seq || after.ai_start_error != reason ||
        after.ai_start_error_seq != first.ai_start_error_seq) abort();
    char expected[192], line[512];
    snprintf(expected, sizeof expected, "ai rtc_ended failed: gen=%llu rtc_gen=%llu err=-1 "
             "ai_start_error=%u net_connected=%d cloud_online=%d",
             (unsigned long long)before.ai.generation, (unsigned long long)ended.generation,
             reason, net_connected, cloud_online);
    rewind(log);
    unsigned reports = 0;
    while (fgets(line, sizeof line, log)) {
        if (!strstr(line, "ai rtc_ended failed:")) continue;
        if (!strstr(line, expected)) {
            fprintf(stderr, "expected %s, got %s", expected, line);
            abort();
        }
        ++reports;
    }
    fclose(log);
    if (reports != 1) abort();
}

static xiaotai_ui_snapshot_t start_cloud(void)
{
    assert(!xiaotai_ui_post(&start));
    assert(snapshot().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    event(rtc_generation, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    assert(snapshot().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    const xiaotai_cloud_service_rtc_command_event ack = {.generation = rtc_generation, .word = command_word, .size = 1};
    assert(!xiaotai_live_feed_rtc_command(&ack));
    const xiaotai_ui_snapshot_t active = snapshot();
    assert(active.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !active.ai_start_error);
    return active;
}

static void disconnect_after_active(void)
{
    const xiaotai_ui_snapshot_t active = start_cloud();
    const xiaotai_cloud_service_rtc_event ended = {
        .generation = rtc_generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(!xiaotai_live_feed_rtc_event(&ended));
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(after.ai.state == XIAOTAI_UI_SESSION_IDLE && after.last_failures == active.last_failures + 1);
    assert(after.ai_start_error == XIAOTAI_UI_AI_START_ERROR_NONE);
    assert(after.ai_start_error_seq == active.ai_start_error_seq);
}

static void hold_link(void *ctx)
{
    const xiaotai_lease_request_t req = {
        .name = "low", .generation = 1, .resources = XIAOTAI_RESOURCE_LINK, .deadline_us = INT64_MAX,
    };
    assert(!xiaotai_lease_request(&req, ctx));
}

static void quiesce_pending_start(void *ctx)
{
    const xiaotai_lease_key_t holder = *(xiaotai_lease_key_t *)ctx;
    xiaotai_lease_snapshot_t lease;
    assert(!xiaotai_lease_snapshot(holder, &lease) && lease.returning == XIAOTAI_RESOURCE_LINK);
    uint32_t ticket;
    assert(!xiaotai_quiesce_begin("maintenance", &ticket));
    assert(!xiaotai_lease_confirm_return(holder, XIAOTAI_RESOURCE_LINK));
    xiaotai_quiesce_end(ticket);
}

static void canceled_lease(void)
{
    xiaotai_lease_key_t holder;
    assert(!xiaotai_run(hold_link, &holder));
    const xiaotai_ui_snapshot_t before = snapshot();
    assert(!xiaotai_ui_post(&start));
    assert(!xiaotai_run(quiesce_pending_start, &holder));
    check_failure(before, XIAOTAI_UI_AI_START_ERROR_RESOURCE);
}

static void drop_link_during_drain(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    assert(g_live.held_start.active && g_live.held_start.item.req.action == XIAOTAI_UI_AI_START);
    live_lock_release();
    assert(!xiaotai_live_set_online(false, 0));
    live_sess_run_waiting_owner();
    live_lock_acquire();
    g_live.call.lease.active = false;
    g_live.call.lease_draining_rtc_gen = 0;
    live_lock_release();
}

static void offline_held_start(void)
{
    /* Model the previous call retaining the link after the call UI went idle. */
    const xiaotai_ui_snapshot_t before = snapshot();
    live_lock_acquire();
    g_live.call.lease.active = true;
    g_live.call.lease_draining_rtc_gen = 1;
    live_lock_release();
    assert(!xiaotai_ui_post(&start));
    assert(!xiaotai_run(drop_link_during_drain, NULL));
    check_failure(before, XIAOTAI_UI_AI_START_ERROR_OFFLINE);
    assert(!xiaotai_live_set_online(true, 3));
}

int main(void)
{
    static const xiaotai_module_t module = {.name = "live", .init = init};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_priority_t priorities[] = {{"ai", 5}, {"low", 1}, {NULL, 0}};
    const xiaotai_framework_config_t fw = {.modules = modules, .module_count = 1, .priorities = priorities};
    const xiaotai_live_media_ops_t media = {.start = start_media};
    xiaotai_live_cloud_ops_t cloud = {.rtc_start = rtc_start};
    assert(!xiaotai_signal_init(&synced));
    xiaotai_live_set_media(&media);
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&rtc_generation, &cloud);
    assert(!xiaotai_framework_start(&fw));
    assert(!xiaotai_live_set_device_id("test-device"));
    const xiaotai_ui_snapshot_t initial = snapshot();
    assert(!initial.ai_start_error && !initial.ai_start_error_seq);
    failed_start(XIAOTAI_UI_AI_START_ERROR_OFFLINE);
    assert(!xiaotai_live_set_online(true, 1));

    /* The framework's allocation-free run queue reports NO_MEM when full. */
    const xiaotai_ui_snapshot_t offline = snapshot();
    post_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_ui_post_external(&start) == XIAOTAI_ERR_BUSY);
    post_error = XIAOTAI_OK;
    check_failure(offline, XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    for (unsigned i = 1; i < UINT8_MAX; ++i) {
        const xiaotai_ui_snapshot_t before = snapshot();
        contended = true;
        assert(xiaotai_ui_post_external(&start) == XIAOTAI_ERR_BUSY);
        contended = false;
        check_failure(before, XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    }
    assert(snapshot().ai_start_error_seq == 1);
    contended = true;
    assert(xiaotai_ui_post(&start) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_ui_post(&start) == XIAOTAI_ERR_BUSY);
    contended = false;
    assert(snapshot().ai_start_error_seq == 3);
    lease_error = XIAOTAI_ERR_BUSY;
    failed_start(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    lease_error = XIAOTAI_ERR_INVALID_ARG;
    failed_start(XIAOTAI_UI_AI_START_ERROR_OTHER);
    lease_error = XIAOTAI_OK;
    media_status = XIAOTAI_MEDIA_NO_MEMORY;
    failed_start(XIAOTAI_UI_AI_START_ERROR_NO_MEMORY);
    media_status = XIAOTAI_MEDIA_BUSY;
    failed_start(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    media_status = XIAOTAI_MEDIA_IO;
    failed_start(XIAOTAI_UI_AI_START_ERROR_MEDIA);
    media_status = XIAOTAI_MEDIA_OK;
    rtc_error = XIAOTAI_ERR_NO_MEM;
    failed_start(XIAOTAI_UI_AI_START_ERROR_NO_MEMORY);
    rtc_error = XIAOTAI_FAIL;
    failed_start(XIAOTAI_UI_AI_START_ERROR_CONNECT);
    failed_start(XIAOTAI_UI_AI_START_ERROR_CONNECT);
    rtc_error = XIAOTAI_OK;

    const xiaotai_ui_snapshot_t previous = snapshot();
    assert(!xiaotai_ui_post_external(&start));
    const xiaotai_ui_snapshot_t connecting = snapshot();
    assert(connecting.ai.state == XIAOTAI_UI_SESSION_CONNECTING && !connecting.ai_start_error);
    assert(connecting.ai_start_error_seq == previous.ai_start_error_seq && connecting.revision > previous.revision);
    const uint64_t canceled = rtc_generation;
    stop(connecting);
    assert(!xiaotai_ui_post(&start));
    const xiaotai_ui_snapshot_t retry = snapshot();
    event(canceled, XIAOTAI_CLOUD_SERVICE_RTC_CLOSED);
    assert(snapshot().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    /* The service adapter has no command sender. */
    event(rtc_generation, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    check_failure(retry, XIAOTAI_UI_AI_START_ERROR_OTHER);

    assert(!xiaotai_ui_post(&start));
    const xiaotai_ui_snapshot_t lost = snapshot();
    assert(!xiaotai_live_set_online(false, 0));
    event(rtc_generation, XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
    check_failure(lost, XIAOTAI_UI_AI_START_ERROR_OFFLINE);

    live_lock_acquire();
    g_live.net_snapshot_fn = network_snapshot;
    live_lock_release();
    check_ended(true, true);
    check_ended(true, false);
    check_ended(false, false);
    live_lock_acquire();
    g_live.net_snapshot_fn = NULL;
    live_lock_release();
    assert(!xiaotai_live_set_online(true, 2));

    xiaotai_live_set_ai_connect_timeout_ms(200);
    assert(!xiaotai_ui_post(&start));
    const xiaotai_ui_snapshot_t waiting = snapshot();
    assert(waiting.ai.state == XIAOTAI_UI_SESSION_CONNECTING && !waiting.ai_start_error);
    for (unsigned i = 0; i < 100 && snapshot().ai.state == XIAOTAI_UI_SESSION_CONNECTING; ++i)
        (void)xiaotai_signal_take(&synced, 10);
    check_failure(waiting, XIAOTAI_UI_AI_START_ERROR_TIMEOUT);
    const xiaotai_ui_snapshot_t timed_out = snapshot();
    event(rtc_generation, XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
    assert(snapshot().ai_start_error_seq == timed_out.ai_start_error_seq);

    xiaotai_live_set_ai_connect_timeout_ms(0);
    cloud.rtc_send_command = send_command;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&rtc_generation, &cloud);
    const xiaotai_ui_snapshot_t active = start_cloud();
    assert(active.ai_start_error_seq == timed_out.ai_start_error_seq);
    stop(active);
    disconnect_after_active();
    offline_held_start();
    canceled_lease();
    const xiaotai_ui_snapshot_t before_local = snapshot();
    xiaotai_live_set_cloud(NULL, NULL);
    assert(!xiaotai_ui_post(&start));
    const xiaotai_ui_snapshot_t local = snapshot();
    assert(local.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !local.ai_start_error);
    assert(local.ai_start_error_seq == before_local.ai_start_error_seq);
    stop(local);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&synced);
    return 0;
}
