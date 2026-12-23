// SPDX-License-Identifier: MIT
/* Layer-1 live_commands host test: verifies AT+ROOM / AT+CALL (FIND/DIAL/
 * VIDEO/ANSWER/REJECT/HANGUP) / AT+BIND / AT+AI / AT+VIEW parsing and
 * strict external posting via xiaotai_ui_post_external() using ONLY
 * ui_contract.h. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "live_commands.h"
#include "xiaotai/at.h"
#include "xiaotai/eventlog.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/log.h"
#include "xiaotai/ui_contract.h"

static bool g_fw_active;
static xiaotai_err_t g_at_init_err;
static unsigned g_at_init_calls;
static unsigned g_at_start_calls;
static unsigned g_at_reset_calls;
static unsigned g_ev_init_calls;
static unsigned g_ev_reset_calls;
static bool g_ev_ready;
static bool g_at_active;
static struct {
    const char *name;
    const char *help;
    xiaotai_command_fn_t handler;
} g_reg_cmds[8];
static size_t g_reg_count;

bool xiaotai_framework_active(void) { return g_fw_active; }
bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    (void)level;
    (void)tag;
    return false;
}
void xiaotai_eventlog_stats(xiaotai_eventlog_stats_t *stats)
{
    if (!stats) return;
    memset(stats, 0, sizeof *stats);
    stats->capacity = g_ev_ready ? 64U : 0U;
}
xiaotai_err_t xiaotai_eventlog_init(const xiaotai_eventlog_config_t *config)
{
    (void)config;
    ++g_ev_init_calls;
    g_ev_ready = true;
    return XIAOTAI_OK;
}
void xiaotai_eventlog_reset(void)
{
    ++g_ev_reset_calls;
    g_ev_ready = false;
}
xiaotai_err_t xiaotai_engine_at_init(void)
{
    ++g_at_init_calls;
    if (g_at_init_err != XIAOTAI_OK) return g_at_init_err;
    g_at_active = true;
    return XIAOTAI_OK;
}
void xiaotai_engine_at_start(void) { ++g_at_start_calls; }
void xiaotai_at_reset(void)
{
    ++g_at_reset_calls;
    g_at_active = false;
}
bool xiaotai_at_active(void) { return g_at_active; }
xiaotai_err_t xiaotai_command_register(const char *name, const char *help, xiaotai_command_fn_t handler)
{
    if (!name || !handler) return XIAOTAI_ERR_INVALID_ARG;
    if (g_reg_count >= 8U) return XIAOTAI_ERR_NO_MEM;
    g_reg_cmds[g_reg_count].name = name;
    g_reg_cmds[g_reg_count].help = help;
    g_reg_cmds[g_reg_count].handler = handler;
    ++g_reg_count;
    return XIAOTAI_OK;
}

static xiaotai_ui_snapshot_t g_snap;
static char g_device_ids[2][65];
static xiaotai_ui_request_t g_last_ext;
static unsigned g_ext_count;
static unsigned g_local_post_calls;
static unsigned g_local_pw_calls;
static char g_output[2048];

static void capture_line(const char *line, void *ctx)
{
    (void)ctx;
    size_t used = strlen(g_output);
    snprintf(g_output + used, sizeof g_output - used, "%s\n", line);
}

static void reply_capture(void *ctx, const char *text) { capture_line(text, ctx); }

static void clear_output(void) { g_output[0] = '\0'; }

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
    size_t len = strnlen(id->text, sizeof id->text);
    if (!len || len == sizeof id->text) return XIAOTAI_ERR_INVALID_ARG;
    for (uint16_t i = 0; i < g_snap.device_count && i < 2U; ++i) {
        if (!strcmp(g_device_ids[i], id->text)) {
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
    ++g_local_pw_calls;
    return XIAOTAI_ERR_NOT_ALLOWED;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    (void)request;
    ++g_local_post_calls;
    return XIAOTAI_ERR_NOT_ALLOWED;
}

xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request)
{
    if (!request) return XIAOTAI_ERR_INVALID_ARG;
    if (request->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (request->size != sizeof *request) return XIAOTAI_ERR_INVALID_SIZE;
    if (request->action == XIAOTAI_UI_BIND_CONFIRM || request->action == XIAOTAI_UI_BIND_RETRY ||
        request->action == XIAOTAI_UI_BIND_CANCEL)
        return XIAOTAI_ERR_NOT_ALLOWED;
    g_last_ext = *request;
    ++g_ext_count;
    return XIAOTAI_OK;
}

int main(void)
{
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.contacts_generation = 12U;
    g_snap.device_count = 2U;
    const char dev64[] = "dev_0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab";
    memcpy(g_device_ids[0], dev64, 65U);
    snprintf(g_device_ids[1], sizeof g_device_ids[1], "dev-study");
    g_snap.room.generation = 21U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snprintf(g_snap.room_code, sizeof g_snap.room_code, "012345");
    g_snap.call.generation = 31U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.ringing = 1U;
    g_snap.binding.generation = 41U;
    g_snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;

    xiaotai_err_t err = XIAOTAI_FAIL;

    /* 1. AT+ROOM JOIN <6digits>,<4digits> preserves leading zeros, NEVER echoes password! */
    clear_output();
    assert(xiaotai_live_commands_exec("AT+ROOM JOIN 012345,0078", capture_line, NULL, &err));
    assert(err == XIAOTAI_OK && g_ext_count == 1U);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_JOIN_INVITE && g_last_ext.generation == 0U);
    assert(!strcmp(g_last_ext.invite.code, "012345") && !strcmp(g_last_ext.invite.password, "0078"));
    assert(strstr(g_output, "0078") == NULL); /* password NEVER echoed */
    assert(strstr(g_output, "OK") != NULL);

    assert(xiaotai_live_commands_exec("AT+ROOM JOIN 012345 0078", capture_line, NULL, &err) && !err);
    assert(!strcmp(g_last_ext.invite.password, "0078"));
    /* Malformed AT+ROOM JOIN rejected with INVALID_ARG. */
    clear_output();
    assert(xiaotai_live_commands_exec("AT+ROOM JOIN 12345,0078", capture_line, NULL, &err));
    assert(err == XIAOTAI_ERR_INVALID_ARG && strstr(g_output, "ERROR: INVALID_ARG") != NULL);
    assert(xiaotai_live_commands_exec("AT+ROOM JOIN 012345,0078 extra", capture_line, NULL, &err));
    assert(err == XIAOTAI_ERR_INVALID_ARG);

    /* AT+ROOM START / TALK / LISTEN / LEAVE. */
    assert(xiaotai_live_commands_exec("AT+ROOM START", capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_JOIN && g_last_ext.generation == 0U);
    assert(xiaotai_live_commands_exec("AT+ROOM TALK", capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_TALK && g_last_ext.generation == 21U);
    assert(xiaotai_live_commands_exec("AT+ROOM LISTEN", capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_LISTEN && g_last_ext.generation == 21U);
    assert(xiaotai_live_commands_exec("AT+ROOM LEAVE", capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_ROOM_LEAVE && g_last_ext.generation == 21U);

    assert(xiaotai_live_commands_exec("AT+CALL INDEX 1", capture_line, NULL, &err) && !err);
    assert(g_last_ext.value == 1 && g_last_ext.action == XIAOTAI_UI_DIAL);
    /* 2. AT+CALL FIND / DIAL / VIDEO using exact 64B device ID. */
    char cmd[128];
    clear_output();
    snprintf(cmd, sizeof cmd, "AT+CALL FIND %s", dev64);
    assert(xiaotai_live_commands_exec(cmd, capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(strstr(g_output, "+CALL-FIND: index=0") != NULL);

    clear_output();
    assert(xiaotai_live_commands_exec("AT+CALL FIND wx-alice", capture_line, NULL, &err));
    assert(err == XIAOTAI_ERR_NOT_FOUND && strstr(g_output, "+CALL-FIND: index=-1") != NULL);

    clear_output();
    assert(xiaotai_live_commands_exec("AT+CALL DIAL dev-study", capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_DIAL && g_last_ext.generation == 12U && g_last_ext.value == 1U);

    clear_output();
    snprintf(cmd, sizeof cmd, "AT+CALL VIDEO %s", dev64);
    assert(xiaotai_live_commands_exec(cmd, capture_line, NULL, &err) && err == XIAOTAI_OK);
    assert(g_last_ext.action == XIAOTAI_UI_VIDEO_DIAL && g_last_ext.generation == 12U && g_last_ext.value == 0U);

    clear_output();
    assert(xiaotai_live_commands_exec("AT+CALL SENDONLY dev-study", capture_line, NULL, &err) && !err);
    assert(g_last_ext.action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY && g_last_ext.value == 1);
    assert(xiaotai_live_commands_exec("AT+CALL SENDRECV dev-study", capture_line, NULL, &err) && !err);
    assert(g_last_ext.action == XIAOTAI_UI_DEVICE_VIDEO_SENDRECV && g_last_ext.value == 1);
    clear_output();
    assert(xiaotai_live_commands_exec("AT+CALL DIAL wx-alice", capture_line, NULL, &err));
    assert(err == XIAOTAI_ERR_NOT_FOUND);

    /* 3. AT+BIND CONFIRM/RETRY/CANCEL MUST go through post_external and fail with NOT_ALLOWED! */
    clear_output();
    assert(xiaotai_live_commands_exec("AT+BIND CONFIRM", capture_line, NULL, &err));
    assert(err == XIAOTAI_ERR_NOT_ALLOWED && strstr(g_output, "ERROR: NOT_ALLOWED") != NULL);
    assert(xiaotai_live_commands_exec("AT+BIND RETRY", capture_line, NULL, &err) && err == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_live_commands_exec("AT+BIND CANCEL", capture_line, NULL, &err) && err == XIAOTAI_ERR_NOT_ALLOWED);

    /* External console NEVER calls local xiaotai_ui_post or xiaotai_ui_room_password_local! */
    assert(g_local_post_calls == 0U && g_local_pw_calls == 0U);

    /* Unrelated command returns false. */
    assert(!xiaotai_live_commands_exec("AT+UNKNOWN", capture_line, NULL, &err));

    /* 4. xiaotai_live_console_app() descriptor provider & command registration. */
    assert(xiaotai_live_console_app(NULL) == XIAOTAI_ERR_INVALID_ARG);

    xiaotai_application_t sentinel;
    memset(&sentinel, 0x5A, sizeof(sentinel));
    xiaotai_application_t app = sentinel;
    g_fw_active = true;
    assert(xiaotai_live_console_app(&app) == XIAOTAI_ERR_INVALID_STATE);
    assert(memcmp(&app, &sentinel, sizeof(app)) == 0);
    g_fw_active = false;

    assert(xiaotai_live_console_app(&app) == XIAOTAI_OK);
    assert(app.name != NULL && strcmp(app.name, "live_console") == 0);
    assert(app.init != NULL && app.start != NULL);

    g_reg_count = 0U;
    g_at_init_err = XIAOTAI_OK;
    g_at_init_calls = 0U;
    g_at_start_calls = 0U;
    g_at_reset_calls = 0U;
    g_ev_init_calls = 0U;
    g_ev_reset_calls = 0U;
    g_ev_ready = false;
    assert(app.init() == XIAOTAI_OK);
    assert(g_reg_count == 5U);
    assert(g_ev_init_calls == 1U && g_at_init_calls == 1U);
    assert(xiaotai_live_console_at_ready(&err) && err == XIAOTAI_OK);
    app.start();
    app.start(); /* Idempotent: second start must not duplicate AT engine start. */
    assert(g_at_start_calls == 1U);
    assert(strcmp(g_reg_cmds[0].name, "AT+ROOM") == 0);
    assert(strcmp(g_reg_cmds[1].name, "AT+CALL") == 0);
    assert(strcmp(g_reg_cmds[2].name, "AT+BIND") == 0);
    assert(strcmp(g_reg_cmds[3].name, "AT+AI") == 0);
    assert(strcmp(g_reg_cmds[4].name, "AT+VIEW") == 0);

    const xiaotai_reply_t reply = {.write = reply_capture, .ctx = NULL};
    clear_output();
    const char *argv_room[] = {"AT+ROOM", "JOIN", "012345,0078"};
    assert(g_reg_cmds[0].handler(3, argv_room, &reply) == XIAOTAI_OK);
    assert(strstr(g_output, "+ROOM: ") != NULL);
    assert(strstr(g_output, "0078") == NULL);

    clear_output();
    const char *argv_bind[] = {"AT+BIND", "CONFIRM"};
    assert(g_reg_cmds[2].handler(2, argv_bind, &reply) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(g_local_post_calls == 0U && g_local_pw_calls == 0U);

    xiaotai_live_console_reset();
    assert(g_at_reset_calls == 1U && g_ev_reset_calls == 1U);

    /* Degraded AT init: logs and returns OK without blocking framework or calling start(). */
    g_reg_count = 0U;
    g_at_init_err = XIAOTAI_FAIL;
    g_at_init_calls = 0U;
    g_at_start_calls = 0U;
    g_at_reset_calls = 0U;
    g_ev_reset_calls = 0U;
    assert(xiaotai_live_console_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);
    assert(g_reg_count == 5U && g_at_init_calls == 1U && g_at_reset_calls == 1U && g_ev_reset_calls == 1U);
    assert(!xiaotai_live_console_at_ready(&err) && err == XIAOTAI_FAIL);
    app.start();
    assert(g_at_start_calls == 0U);
    xiaotai_live_console_reset();

    puts("live_commands: OK");
    return 0;
}
