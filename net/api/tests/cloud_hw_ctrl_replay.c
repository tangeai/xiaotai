// SPDX-License-Identifier: MIT
/* No media bridge, subscriptions or frames. Drive the actual LISTEN owner
 * and framework queue with a process-local transport. */
#include "xiaotai/cloud_hw_ctrl.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai_http_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static xiaotai_cloud_service_session *session;
static xiaotai_rtc_upcalls_t up;
static atomic_uint sent, received, handled, stage, installed, closed, uninitialized;
static bool connected, no_subscriber;
static unsigned end_at; /* 1: during start, 2: during a later poll */
static const char *const actions[] = {"click", "hold_start", "hold_ping", "hold_ping", "hold_ping",
                                      "hold_stop", "click", "click"};
enum { CONN = 9, GEN = 23 };
static xiaotai_hw_ctrl_ack_t custom;

bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1800000000000LL; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    const char *body = strstr(q->url, "/services")
        ? "{\"device-srv\":\"http://dev.test\",\"tirtc\":\"http://rtc.test\"}"
        : "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    reply->body = (const uint8_t *)body;
    reply->body_size = strlen(body);
}

static void wait_for(atomic_uint *counter, unsigned target)
{
    for (unsigned i = 0; i < 3000 && *counter < target; ++i) xiaotai_delay_ms(1);
    assert(*counter == target);
}

static void check(const xiaotai_hw_ctrl_cmd_t *cmd, unsigned n)
{
    char id[16];
    snprintf(id, sizeof id, "req-%u", n);
    assert(xiaotai_on_owner() && connected && cmd->generation == GEN && cmd->seq == n);
    assert(cmd->slot == XIAOTAI_HW_CTRL_SLOT_K3 && !strcmp(cmd->control, "k3"));
    assert(!strcmp(cmd->req_id, id) && !strcmp(cmd->field, "方向") && cmd->ts_ms == 1798500000000ULL + n);
    assert(!strcmp(cmd->value, n == 6 ? "stop" : "v"));
    const unsigned action = n == 2 ? 2 : n >= 3 && n <= 5 ? 3 : n == 6 ? 4 : 1;
    assert(cmd->action == action);
}

static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC)) {
        const xiaotai_cloud_service_rtc_event *ev = e->data;
        assert(ev->generation == GEN && !ev->result);
        connected = ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
        if (end_at && ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED)
            assert(received == end_at && handled == end_at && sent == end_at - 1);
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) ++closed;
    } else {
        assert(e->size == sizeof(xiaotai_hw_ctrl_cmd_t));
        const xiaotai_event_meta_t meta = xiaotai_event_meta(e);
        assert(meta.id == 61 && meta.payload_type == 24);
        check(e->data, received + 1);
        ++received;
        /* Hold the owner between the public event and its handler until
         * the RTC backend has finished teardown. */
        if (received == end_at) wait_for(&uninitialized, 1);
    }
}

static bool handler(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd)
{
    assert(ctx == session);
    check(cmd, (end_at ? 1 : 7) + handled);
    assert(xiaotai_cloud_service_set_hw_ctrl_handler(session, NULL, NULL) == XIAOTAI_ERR_BUSY);
    custom = (xiaotai_hw_ctrl_ack_t){.generation = cmd->generation, .message = "拒绝\""};
    strcpy(custom.control, cmd->control);
    strcpy(custom.req_id, cmd->req_id);
    assert(xiaotai_cloud_service_send_hw_ctrl_ack(session, &custom) == XIAOTAI_ERR_BUSY);
    ++handled;
    return cmd->seq == 8;
}

static void install(void *ctx)
{
    assert(!xiaotai_cloud_service_set_hw_ctrl_handler(session, ctx ? handler : NULL, ctx));
    ++installed;
}

static xiaotai_err_t subscribe(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL));
    if (no_subscriber) return XIAOTAI_OK;
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_HW_CTRL, event, NULL);
}

static void inject(unsigned n)
{
    char body[256];
    int len = snprintf(body, sizeof body, "{\"control\":\"k3\",\"req_id\":\"req-%u\",\"field\":\"方向\","
                       "\"action\":\"%s\",%s\"seq\":%u,\"ts\":179850000000%u}",
                       n, actions[n-1], n == 6 ? "" : "\"value\":\"v\",", n, n);
    assert(len > 0 && (size_t)len < sizeof body);
    up.on_command(up.ctx, CONN, XIAOTAI_HW_CTRL_CMD_ID, (const uint8_t *)body, (size_t)len);
}

static xiaotai_err_t start(void *ctx, const xiaotai_rtc_start_t *opts,
                           const xiaotai_rtc_upcalls_t *callbacks, int *detail)
{
    (void)ctx; (void)opts; (void)detail;
    up = *callbacks;
    up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    up.on_inbound(up.ctx, CONN);
    inject(1); /* same batch, before CONNECTED */
    if (end_at == 1) up.on_ended(up.ctx, CONN, XIAOTAI_RTC_END_REMOTE, 0);
    return XIAOTAI_OK;
}

static unsigned poll_backend(void *ctx)
{
    (void)ctx;
    unsigned n = atomic_exchange(&stage, 0);
    if ((no_subscriber || end_at == 2) && n == 2) {
        /* End in the same poll. Even a queued default must not reach the backend. */
        inject(2);
        up.on_ended(up.ctx, CONN, XIAOTAI_RTC_END_REMOTE, 0);
    } else if (n == 2) {
        static const char *const bad[] = {
            "{\"watch_grant\":\"secret-key\"", "{}",
            ("{\"control\":\"k9\",\"action\":\"click\",\"value\":\"v\",\"field\":\"f\","
            "\"req_id\":\"secret-key\",\"seq\":4,\"ts\":5}")};
        for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i)
            up.on_command(up.ctx, CONN, XIAOTAI_HW_CTRL_CMD_ID, (const uint8_t *)bad[i], strlen(bad[i]));
        uint8_t large[XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX + 1] = {0};
        up.on_command(up.ctx, CONN, XIAOTAI_HW_CTRL_CMD_ID, large, sizeof large);
        up.on_command(up.ctx, CONN + 1, XIAOTAI_HW_CTRL_CMD_ID, NULL, 0);
        inject(2);
        if (XIAOTAI_FEATURE_AI_TALK) {
            for (unsigned i = 3; i <= 6; ++i) inject(i);
        }
    } else if (n) inject(n);
    return n != 0;
}

static xiaotai_err_t command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word,
                             const uint8_t *data, size_t size, int *detail)
{
    (void)ctx; (void)detail;
    assert(!xiaotai_on_owner() && conn == CONN && word == XIAOTAI_HW_CTRL_ACK_ID);
    unsigned n = sent + 1;
    char expected[256];
    int len = snprintf(expected, sizeof expected, "{\"control\":\"k3\",\"req_id\":\"req-%u\","
                       "\"active\":%s,\"ok\":%s%s}", n,
                       n >= 2 && n <= 5 ? "true" : "false", n == 8 ? "false" : "true",
                       n == 8 ? ",\"message\":\"拒绝\\\"\"" : "");
    assert(n <= 8 && size == (size_t)len && !memcmp(data, expected, size));
    ++sent;
    return XIAOTAI_OK;
}

static xiaotai_err_t disconnect_peer(void *ctx, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)ctx; (void)detail;
    assert(conn == CONN);
    inject(1); /* already draining */
    up.on_closed(up.ctx, conn);
    return XIAOTAI_OK;
}

static xiaotai_err_t stop(void *ctx, int *detail)
{
    (void)ctx; (void)detail;
    up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void uninit(void *ctx) { (void)ctx; ++uninitialized; }

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *cfg)
{
    assert(cfg->accept_inbound);
    static const xiaotai_rtc_backend_ops_t ops = {.start = start, .poll = poll_backend, .command = command,
        .disconnect = disconnect_peer, .stop = stop, .uninit = uninit};
    return (xiaotai_rtc_backend_t){.ops = &ops};
}

static void logs(FILE *capture)
{
    rewind(capture);
    unsigned debug = 0, warn = 0;
    char line[1024];
    while (fgets(line, sizeof line, capture)) {
        assert(!strstr(line, "watch_grant") && !strstr(line, "secret-key"));
        if (!strstr(line, "hw_ctrl")) continue;
        assert(strstr(line, "gen=23"));
        if (*line == 'W') {
            assert(strstr(line, "err="));
            ++warn;
        } else {
            assert(*line == 'D' && ++debug <= 8);
            char expected[200];
            snprintf(expected, sizeof expected, "control=k3 field=\"方向\" action=%s value=\"%s\" seq=%u "
                     "req_id=\"req-%u\" ts=179850000000%u", actions[debug-1], debug == 6 ? "stop" : "v",
                     debug, debug, debug);
            assert(strstr(line, expected));
        }
    }
    if (end_at) assert(debug == end_at && !warn);
    else if (no_subscriber) assert(debug == 2 && !warn);
    else assert(debug == 8 && warn == 4);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "early_end")) end_at = 1;
    if (argc == 2 && !strcmp(argv[1], "poll_end")) end_at = 2;
    no_subscriber = argc == 2 && !strcmp(argv[1], "unsubscribed");
    unsetenv("XIAOTAI_HOST_LOG_QUIET");
    assert(!xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_DEBUG));
    xiaotai_http_host_set_responder(respond, NULL, false);
    const xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    const xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(!xiaotai_cloud_service_session_create(&opts, &session));
    assert(!xiaotai_cloud_service_session_login(session, &login, 500));
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    assert(!xiaotai_framework_start(&config));
    if (end_at) {
        assert(!xiaotai_run(install, session));
        wait_for(&installed, 1);
    }
    FILE *capture = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(capture && saved >= 0 && dup2(fileno(capture), STDERR_FILENO) >= 0);
    assert(!xiaotai_cloud_service_rtc_start(session, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, GEN));
    if (end_at != 1) {
        wait_for(&sent, 1);
        stage = 2;
    }
    if (end_at) {
        wait_for(&closed, 1);
        assert(received == end_at && handled == end_at && sent == end_at - 1);
    } else if (no_subscriber) {
        wait_for(&closed, 1);
        assert(sent == 1 && !received && !handled);
    } else {
        if (!XIAOTAI_FEATURE_AI_TALK) {
            /* Real hold cadence on the pruned product, back-to-back on the full one. */
            for (unsigned i = 3; i <= 6; ++i) {
                wait_for(&sent, i - 1);
                xiaotai_delay_ms(250);
                stage = i;
            }
        }
        wait_for(&sent, 6);
        wait_for(&received, 6);
        assert(!xiaotai_run(install, session));
        wait_for(&installed, 1);
        stage = 7;
        wait_for(&sent, 7);
        stage = 8;
        wait_for(&handled, 2);
        wait_for(&received, 8);
        assert(sent == 7);
        --custom.generation;
        assert(xiaotai_cloud_service_send_hw_ctrl_ack(session, &custom) == XIAOTAI_ERR_INVALID_STATE);
        ++custom.generation;
        assert(!xiaotai_cloud_service_send_hw_ctrl_ack(session, &custom) && sent == 8);
        assert(!xiaotai_run(install, NULL));
        wait_for(&installed, 2);
        assert(xiaotai_cloud_service_rtc_start(session, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, GEN) == XIAOTAI_ERR_BUSY);
        wait_for(&closed, 1);
        assert(xiaotai_cloud_service_send_hw_ctrl_ack(session, &custom) == XIAOTAI_ERR_INVALID_STATE);
        assert(sent == 8 && received == 8 && handled == 2);
    }
    assert(!xiaotai_cloud_service_session_destroy(&session));
    xiaotai_framework_reset();
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    logs(capture);
    fclose(capture);
    return 0;
}
