// SPDX-License-Identifier: MIT
/* Layer-1 live_console + real common/at integration test:
 *   - Verifies live_console lifecycle initializes and starts common/at so
 *     serial input drives AT and business commands (AT+ROOM / AT+CALL /
 *     AT+BIND / AT+AI / AT+VIEW) end-to-end.
 *   - Verifies console engine startup failure degrades cleanly without
 *     blocking framework startup and leaves zero memory leaks. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "live_commands.h"
#include "xiaotai/at.h"
#include "xiaotai/eventlog.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_console_host.h"

static xiaotai_ui_snapshot_t g_snap;
static char g_device_ids[2][65];
static xiaotai_ui_request_t g_last_ext;
static atomic_uint g_ext_count;
static atomic_uint g_local_post_calls;
static atomic_uint g_local_pw_calls;
static atomic_bool g_fail_at_task;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (config && config->name && strcmp(config->name, "at") == 0 && atomic_load(&g_fail_at_task)) {
        return XIAOTAI_ERR_NO_MEM;
    }
    return __real_xiaotai_task_create(config, task);
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    *out = g_snap;
    out->version = XIAOTAI_UI_CONTRACT_VERSION;
    out->size = sizeof *out;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    (void)generation;
    (void)index;
    (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_find_device(uint64_t book_generation, const xiaotai_ui_device_id_t *id, uint16_t *out_index)
{
    if (!id || !out_index || !book_generation) return XIAOTAI_ERR_INVALID_ARG;
    if (book_generation != g_snap.contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
    const size_t len = strnlen(id->text, sizeof id->text);
    if (!len || len == sizeof id->text) return XIAOTAI_ERR_INVALID_ARG;
    for (uint16_t i = 0U; i < g_snap.device_count && i < 2U; ++i) {
        if (strcmp(g_device_ids[i], id->text) == 0) {
            *out_index = i;
            return XIAOTAI_OK;
        }
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out)
{
    (void)room_generation;
    if (out) memset(out, 0, sizeof *out);
    atomic_fetch_add(&g_local_pw_calls, 1U);
    return XIAOTAI_ERR_NOT_ALLOWED;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    (void)request;
    atomic_fetch_add(&g_local_post_calls, 1U);
    return XIAOTAI_ERR_NOT_ALLOWED;
}

xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request)
{
    if (!request) return XIAOTAI_ERR_INVALID_ARG;
    if (request->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (request->size != sizeof *request) return XIAOTAI_ERR_INVALID_SIZE;
    if (request->action == XIAOTAI_UI_BIND_CONFIRM || request->action == XIAOTAI_UI_BIND_RETRY ||
        request->action == XIAOTAI_UI_BIND_CANCEL) {
        return XIAOTAI_ERR_NOT_ALLOWED;
    }
    g_last_ext = *request;
    atomic_fetch_add(&g_ext_count, 1U);
    return XIAOTAI_OK;
}

static bool wait_for_output(char *buf, size_t cap, const char *needle, uint32_t timeout_ms)
{
    size_t used = 0U;
    buf[0] = '\0';
    for (uint32_t elapsed = 0U; elapsed < timeout_ms; elapsed += 5U) {
        if (used + 1U < cap) {
            const size_t got = xiaotai_console_host_take(buf + used, cap - 1U - used);
            used += got;
            buf[used] = '\0';
        }
        if (strstr(buf, needle) != NULL) return true;
        xiaotai_delay_ms(5U);
    }
    return strstr(buf, needle) != NULL;
}

static void feed_line(const char *line)
{
    const size_t len = strlen(line);
    assert(xiaotai_console_host_feed(line, len) == len);
}

static void test_serial_at_roundtrip(void)
{
    xiaotai_framework_reset();
    xiaotai_at_reset();
    xiaotai_eventlog_reset();
    xiaotai_console_host_pipe();

    atomic_store(&g_fail_at_task, false);
    atomic_store(&g_ext_count, 0U);
    atomic_store(&g_local_post_calls, 0U);
    atomic_store(&g_local_pw_calls, 0U);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.contacts_generation = 12U;
    g_snap.device_count = 2U;
    snprintf(g_device_ids[0], sizeof g_device_ids[0], "dev-living");
    snprintf(g_device_ids[1], sizeof g_device_ids[1], "dev-study");
    g_snap.room.generation = 21U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snprintf(g_snap.room_code, sizeof g_snap.room_code, "012345");
    g_snap.binding.generation = 41U;
    g_snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;

    xiaotai_application_t console_app = {0};
    assert(xiaotai_live_console_app(&console_app) == XIAOTAI_OK);
    const xiaotai_application_t *apps[] = {&console_app};
    const xiaotai_framework_config_t cfg = {
        .applications = apps,
        .application_count = 1U,
    };
    assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);
    assert(xiaotai_at_active());

    char rx[2048];
    assert(wait_for_output(rx, sizeof rx, "+READY: at=1 source=platform locked=0\r\n", 1000U));

    /* Basic AT ping over serial. */
    feed_line("AT\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));

    /* Built-in AT+STATE confirms common/at engine is live and frozen. */
    feed_line("AT+STATE\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(strstr(rx, "+STATE: started=1") != NULL);

    /* Business command AT+ROOM JOIN dispatches through ui_contract external path without echoing password. */
    feed_line("AT+ROOM JOIN 012345,0078\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(strstr(rx, "+ROOM: state=active code=012345") != NULL);
    assert(strstr(rx, "0078") == NULL);
    assert(atomic_load(&g_ext_count) == 1U);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_JOIN_INVITE);
    assert(strcmp(g_last_ext.invite.code, "012345") == 0);
    assert(strcmp(g_last_ext.invite.password, "0078") == 0);

    /* Business command AT+CALL DIAL dispatches through external path. */
    feed_line("AT+CALL DIAL dev-study\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(strstr(rx, "+CALL: ") != NULL);
    assert(atomic_load(&g_ext_count) == 2U);
    assert(g_last_ext.action == XIAOTAI_UI_DIAL && g_last_ext.value == 1U);

    /* Business command AT+BIND CONFIRM is refused over external serial console. */
    feed_line("AT+BIND CONFIRM\r\n");
    assert(wait_for_output(rx, sizeof rx, "ERROR: NOT_ALLOWED\r\n", 1000U));
    assert(atomic_load(&g_local_post_calls) == 0U && atomic_load(&g_local_pw_calls) == 0U);

    /* Business commands AT+AI START and AT+VIEW OPEN. */
    feed_line("AT+AI START\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(g_last_ext.action == XIAOTAI_UI_AI_START);

    feed_line("AT+VIEW OPEN\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(g_last_ext.action == XIAOTAI_UI_VIEW_OPEN);

    const char *aliases[] = {"device-call 0", "device-call dev-study", "room-join 012345 0078",
                             "room-talk-start", "room-talk-stop", "room-leave"};
    const unsigned actions[] = {XIAOTAI_UI_DIAL, XIAOTAI_UI_DIAL, XIAOTAI_UI_ROOM_JOIN_INVITE,
                                XIAOTAI_UI_ROOM_TALK, XIAOTAI_UI_ROOM_LISTEN, XIAOTAI_UI_ROOM_LEAVE};
    for (unsigned i = 0; i < sizeof actions / sizeof *actions; ++i) {
        char line[64];
        snprintf(line, sizeof line, "%s\r\n", aliases[i]);
        feed_line(line);
        assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
        assert(g_last_ext.action == actions[i]);
        if (i < 2) assert(g_last_ext.value == i);
    }
    feed_line("room-sync\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_SYNC && !g_last_ext.generation);
    feed_line("wechat-call\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(g_last_ext.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    feed_line("wechat-call audio\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    assert(g_last_ext.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    /* Clean teardown and second start/stop verifies idempotency and zero leaks. */
    xiaotai_err_t ready_err = XIAOTAI_FAIL;
    assert(xiaotai_live_console_at_ready(&ready_err) && ready_err == XIAOTAI_OK);
    xiaotai_framework_reset();
    xiaotai_live_console_reset();
    assert(!xiaotai_at_active());

    /* Second full lifecycle starts cleanly after reset. */
    xiaotai_console_host_pipe();
    assert(xiaotai_live_console_app(&console_app) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);
    assert(xiaotai_at_active());
    assert(wait_for_output(rx, sizeof rx, "+READY: at=1 source=platform locked=0\r\n", 1000U));
    feed_line("AT\r\n");
    assert(wait_for_output(rx, sizeof rx, "OK\r\n", 1000U));
    xiaotai_framework_reset();
    xiaotai_live_console_reset();
    assert(!xiaotai_at_active());
}

static void capture_cmd_reply(void *ctx, const char *text)
{
    char *buf = (char *)ctx;
    const size_t used = strlen(buf);
    snprintf(buf + used, 256U - used, "%s\n", text);
}

static void test_console_init_failure_degrades_gracefully(void)
{
    xiaotai_framework_reset();
    xiaotai_live_console_reset();
    xiaotai_console_host_pipe();

    /* Force AT reader task creation failure; framework startup MUST NOT fail. */
    atomic_store(&g_fail_at_task, true);

    xiaotai_application_t console_app = {0};
    assert(xiaotai_live_console_app(&console_app) == XIAOTAI_OK);
    const xiaotai_application_t *apps[] = {&console_app};
    const xiaotai_framework_config_t cfg = {
        .applications = apps,
        .application_count = 1U,
    };
    assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_active());
    assert(!xiaotai_at_active());
    xiaotai_err_t ready_err = XIAOTAI_OK;
    assert(!xiaotai_live_console_at_ready(&ready_err) && ready_err == XIAOTAI_ERR_NO_MEM);

    /* Registered business commands remain callable on framework even in degraded console mode. */
    char out[256] = {0};
    const xiaotai_reply_t reply = {.write = capture_cmd_reply, .ctx = out};
    assert(xiaotai_command_run("AT+ROOM", &reply, 1000U) == XIAOTAI_OK);
    assert(strstr(out, "+ROOM: ") != NULL);

    xiaotai_framework_reset();
    xiaotai_live_console_reset();
    atomic_store(&g_fail_at_task, false);
}

int main(void)
{
    test_serial_at_roundtrip();
    test_console_init_failure_degrades_gracefully();
    puts("live_console_at: OK");
    return 0;
}
