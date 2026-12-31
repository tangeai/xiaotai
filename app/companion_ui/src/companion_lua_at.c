// SPDX-License-Identifier: MIT
/* AT+LUA unattended serial verification commands for app/companion_ui.
 * Compiled ONLY when XIAOTAI_ENABLE_LUA_UI is enabled. */
#include "companion_lua_internal.h"
#include "companion_ui_internal.h"

#include <inttypes.h>
#include <limits.h>
#include <string.h>

#include "xiaotai/at_command.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui.h"

#define LUA_AT_WAIT_MS 2000U

typedef enum {
    AT_WAIT_LOAD = 0,
    AT_WAIT_FAULT,
    AT_WAIT_STOP,
    AT_WAIT_RESCUE,
    AT_WAIT_COVER,
} lua_at_wait_kind_t;

typedef struct {
    uint32_t seq;
    lua_at_wait_kind_t kind;
    char label[24];
} lua_at_wait_t;

static lua_at_wait_t s_at_wait;

static const char *cover_reason_name(ui_cover_t sw_cover, bool manual)
{
    if (manual) return "manual";
    switch (sw_cover) {
    case UI_COVER_CALL: return "call";
    case UI_COVER_SETUP: return "setup";
    case UI_COVER_BINDING: return "binding";
    default: return "none";
    }
}

static bool at_wait_next(void *ctx, const xiaotai_reply_t *reply)
{
    const lua_at_wait_t *w = ctx;
    if (!companion_lua_host_wait_seq(w->seq, LUA_AT_WAIT_MS)) {
        (void)xiaotai_at_fail(reply, XIAOTAI_ERR_TIMEOUT, "LUA_UI_TIMEOUT");
        return false;
    }

    companion_lua_status_t st = {0};
    companion_lua_host_get_status(&st);
    const uint32_t covers = st.switch_covers + st.manual_covers;

    switch (w->kind) {
    case AT_WAIT_LOAD:
        xiaotai_at_printf(reply, "+LUA-LOAD: script=%s ok=%u fault=%u fault_name=%s ms=%" PRIu32,
                          w->label, st.last_ok ? 1U : 0U, (unsigned)st.fault,
                          lua_ui_err_name(st.fault), st.last_load_ms);
        break;
    case AT_WAIT_FAULT:
        xiaotai_at_printf(reply, "+LUA-FAULT: kind=%s fault=%u fault_name=%s fallbacks=%" PRIu32 " active=%u",
                          w->label, (unsigned)st.fault, lua_ui_err_name(st.fault),
                          st.fallbacks, st.lua_active ? 1U : 0U);
        break;
    case AT_WAIT_STOP:
        xiaotai_at_printf(reply, "+LUA-STOP: active=%u", st.lua_active ? 1U : 0U);
        break;
    case AT_WAIT_RESCUE:
        xiaotai_at_printf(reply, "+LUA-RESCUE: fallbacks=%" PRIu32 " active=%u fault=%u",
                          st.fallbacks, st.lua_active ? 1U : 0U, (unsigned)st.fault);
        break;
    case AT_WAIT_COVER:
        xiaotai_at_printf(reply, "+LUA-COVER: covered=%u reason=%s covers=%" PRIu32,
                          (st.manual_covered || st.switch_cover != UI_COVER_NONE) ? 1U : 0U,
                          cover_reason_name(st.switch_cover, st.manual_covered), covers);
        break;
    }
    return false;
}

static xiaotai_err_t finish_or_stream(const xiaotai_reply_t *reply, lua_at_wait_kind_t kind,
                                      uint32_t seq, const char *label, const char *queued_prefix)
{
    if (xiaotai_at_reply_is_console(reply)) {
        s_at_wait.seq = seq;
        s_at_wait.kind = kind;
        companion_copy(s_at_wait.label, sizeof s_at_wait.label, label ? label : "-");
        const xiaotai_at_stream_t stream = {.next = at_wait_next, .ctx = &s_at_wait};
        return xiaotai_at_stream(reply, &stream);
    }
    xiaotai_at_printf(reply, "+%s: target=%s queued=1 seq=%" PRIu32,
                      queued_prefix, label ? label : "-", seq);
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_status(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    xiaotai_ui_info_t ui_info = {0};
    const bool has_ui = (xiaotai_ui_inspect(0U, &ui_info) == XIAOTAI_OK);
    const size_t saves = companion_lua_saves_count();

    companion_lua_status_t st = {0};
    companion_lua_host_get_status(&st);
    const uint32_t ui_stack_free = st.ui_stack_free ? st.ui_stack_free : (has_ui ? ui_info.stack_free : 0U);

    xiaotai_at_printf(reply,
        "+LUA: active=%u mounted=%u script=%s fault=%u fault_name=%s covered=%u cover_reason=%s "
        "mem=%" PRIu32 " peak=%" PRIu32 " nodes=%" PRIu32 " turns_peak=%" PRIu32 " "
        "switches=%" PRIu32 " fallbacks=%" PRIu32 " covers=%" PRIu32 " last_ms=%" PRIu32 " "
        "last_fb_ms=%" PRIu32 " ui_stack_free=%" PRIu32 " saves=%zu",
        st.lua_active ? 1U : 0U, st.mounted ? 1U : 0U, st.script_name[0] ? st.script_name : "-",
        (unsigned)st.fault, lua_ui_err_name(st.fault),
        (st.manual_covered || st.switch_cover != UI_COVER_NONE) ? 1U : 0U,
        cover_reason_name(st.switch_cover, st.manual_covered),
        st.stats.memory, st.stats.memory_peak, st.stats.nodes, st.stats.turns_peak,
        st.switches, st.fallbacks, st.switch_covers + st.manual_covers, st.last_load_ms,
        st.last_fallback_ms, ui_stack_free, saves);

    if (st.last_msg[0] || st.last_log[0]) {
        char msg_hex[2U * 96U + 1U];
        char log_hex[2U * 96U + 1U];
        char short_msg[96];
        companion_copy(short_msg, sizeof short_msg, st.last_msg);
        (void)xiaotai_at_text_encode(short_msg, msg_hex, sizeof msg_hex);
        (void)xiaotai_at_text_encode(st.last_log, log_hex, sizeof log_hex);
        xiaotai_at_printf(reply, "+LUA-INFO: msg_hex=%s log_hex=%s", msg_hex, log_hex);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_list(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    xiaotai_at_printf(reply, "+LUA-LIST: scripts=hello,rig,tour,water,focus,habits");
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_load(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    const int idx = companion_lua_find_sample(argv[0]);
    if (idx < 0) return xiaotai_at_fail(reply, XIAOTAI_ERR_INVALID_ARG, "UNKNOWN_SCRIPT");

    uint32_t seq = 0U;
    const xiaotai_err_t err = companion_lua_host_cmd_load(idx, &seq);
    if (err != XIAOTAI_OK) return err;
    const companion_lua_sample_t *sc = companion_lua_sample_at(idx);
    return finish_or_stream(reply, AT_WAIT_LOAD, seq, sc ? sc->name : argv[0], "LUA-LOAD");
}

static xiaotai_err_t at_lua_stop(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    uint32_t seq = 0U;
    bool wait_close = false;
    const xiaotai_err_t err = companion_lua_host_cmd_stop(&seq, &wait_close);
    if (err != XIAOTAI_OK) return err;
    if (!wait_close) {
        xiaotai_at_printf(reply, "+LUA-STOP: active=0");
        return XIAOTAI_OK;
    }
    return finish_or_stream(reply, AT_WAIT_STOP, seq, "stop", "LUA-STOP");
}

static xiaotai_err_t at_lua_rescue(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    uint32_t seq = 0U, fallbacks = 0U;
    lua_ui_err_t fault = LUA_UI_OK;
    bool wait_rescue = false;
    const xiaotai_err_t err = companion_lua_host_cmd_rescue(&seq, &wait_rescue, &fallbacks, &fault);
    if (err != XIAOTAI_OK) return err;
    if (!wait_rescue) {
        xiaotai_at_printf(reply, "+LUA-RESCUE: fallbacks=%" PRIu32 " active=0 fault=%u",
                          fallbacks, (unsigned)fault);
        return XIAOTAI_OK;
    }
    return finish_or_stream(reply, AT_WAIT_RESCUE, seq, "rescue", "LUA-RESCUE");
}

static xiaotai_err_t at_lua_fault(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    const int kind = companion_lua_find_fault(argv[0]);
    if (kind < 0) return xiaotai_at_fail(reply, XIAOTAI_ERR_INVALID_ARG, "UNKNOWN_FAULT");

    uint32_t seq = 0U;
    const xiaotai_err_t err = companion_lua_host_cmd_fault(kind, &seq);
    if (err != XIAOTAI_OK) return err;
    return finish_or_stream(reply, AT_WAIT_FAULT, seq, companion_lua_fault_name(kind), "LUA-FAULT");
}

static xiaotai_err_t at_lua_cover(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    bool on = false;
    if (!xiaotai_at_parse_flag(argv[0], &on)) return XIAOTAI_ERR_INVALID_ARG;
    uint32_t seq = 0U;
    const xiaotai_err_t err = companion_lua_host_cmd_cover(on, &seq);
    if (err != XIAOTAI_OK) return err;
    return finish_or_stream(reply, AT_WAIT_COVER, seq, on ? "1" : "0", "LUA-COVER");
}

static xiaotai_err_t at_lua_key(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    static const char *const k_keys[] = {"main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2", NULL};
    static const char *const k_evs[] = {"tap", "double", "long", "press", "release", NULL};
    const int k = xiaotai_at_keyword(argv[0], k_keys);
    const int e = xiaotai_at_keyword(argv[1], k_evs);
    if (k < 0 || e < 0) return XIAOTAI_ERR_INVALID_ARG;
    const bool queued = companion_lua_host_enqueue_key((lua_ui_key_t)k, (lua_ui_key_event_t)e);
    xiaotai_at_printf(reply, "+LUA-KEY: key=%s ev=%s queued=%u", argv[0], argv[1], queued ? 1U : 0U);
    return queued ? XIAOTAI_OK : XIAOTAI_ERR_BUSY;
}

static xiaotai_err_t at_lua_saves(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    companion_lua_saves_flush_owner();
    char s0[XIAOTAI_SETTING_TEXT_MAX] = {0};
    char s1[XIAOTAI_SETTING_TEXT_MAX] = {0};
    companion_lua_saves_read_slots(s0, sizeof s0, s1, sizeof s1);
    xiaotai_at_printf(reply, "+LUA-SAVES: count=%zu s0=%s s1=%s",
                      companion_lua_saves_count(), s0[0] ? s0 : "-", s1[0] ? s1 : "-");
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_save(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    if (argc == 1 && strcmp(argv[0], "CLEAR") == 0) {
        companion_lua_saves_clear();
        xiaotai_at_printf(reply, "+LUA-SAVE: cleared=1");
        return XIAOTAI_OK;
    }
    if (argc != 2) return XIAOTAI_ERR_INVALID_ARG;
    int32_t v = 0;
    if (!companion_lua_saves_valid_key(argv[0]) || !xiaotai_at_parse_i32(argv[1], INT32_MIN, INT32_MAX, &v)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (!companion_lua_saves_put(argv[0], v)) return XIAOTAI_ERR_NO_MEM;
    xiaotai_at_printf(reply, "+LUA-SAVE: key=%s value=%" PRId32 " ok=1", argv[0], v);
    return XIAOTAI_OK;
}

static const xiaotai_at_verb_t k_lua_verbs[] = {
    {.run = at_lua_status},
    {.word = "STATUS", .run = at_lua_status},
    {.word = "LIST", .run = at_lua_list},
    {.word = "LOAD", .min_args = 1, .max_args = 1, .run = at_lua_load, .usage = "<hello|rig|tour|water|focus|habits>"},
    {.word = "STOP", .run = at_lua_stop},
    {.word = "RESCUE", .run = at_lua_rescue},
    {.word = "FAULT", .min_args = 1, .max_args = 1, .run = at_lua_fault, .usage = "<script|steps|mem|time|size>"},
    {.word = "COVER", .min_args = 1, .max_args = 1, .run = at_lua_cover, .usage = "<0|1>"},
    {.word = "KEY", .min_args = 2, .max_args = 2, .run = at_lua_key, .usage = "<key> <tap|double|long|press|release>"},
    {.word = "SAVES", .run = at_lua_saves},
    {.word = "SAVE", .min_args = 1, .max_args = 2, .run = at_lua_save, .usage = "<key> <i32> | CLEAR"},
};

xiaotai_err_t companion_lua_at_register(void)
{
    return xiaotai_at_verbs_register("AT+LUA", k_lua_verbs, sizeof k_lua_verbs / sizeof k_lua_verbs[0]);
}
