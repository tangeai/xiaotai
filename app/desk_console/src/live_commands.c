// SPDX-License-Identifier: MIT
/* Layer-1 live console commands: parses AT+ROOM / AT+CALL (FIND/DIAL/VIDEO/
 * ANSWER/REJECT/HANGUP) / AT+BIND / AT+AI / AT+VIEW and submits every action
 * strictly through xiaotai_ui_post_external(). Depends ONLY on
 * common/framework/include/xiaotai/ui_contract.h and standard C headers. */
#include "live_commands.h"

#include <stdio.h>
#include <string.h>

static void wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

static char to_upper_ascii(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static bool is_space_ascii(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool same_word(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (to_upper_ascii(*a++) != to_upper_ascii(*b++)) return false;
    }
    return *a == '\0' && *b == '\0';
}

static bool next_token(const char **cursor, char *out, size_t cap)
{
    const char *p = *cursor;
    while (*p && is_space_ascii(*p)) ++p;
    if (!*p) {
        if (out && cap) out[0] = '\0';
        *cursor = p;
        return false;
    }
    const char *start = p;
    while (*p && !is_space_ascii(*p)) ++p;
    const size_t len = (size_t)(p - start);
    if (out && cap) {
        if (len >= cap) {
            out[0] = '\0';
            *cursor = p;
            return false;
        }
        memcpy(out, start, len);
        out[len] = '\0';
    }
    *cursor = p;
    return true;
}

static bool has_more_tokens(const char *cursor)
{
    while (*cursor && is_space_ascii(*cursor)) ++cursor;
    return *cursor != '\0';
}

static size_t bounded_len(const char *s, size_t max)
{
    size_t n = 0U;
    while (n < max && s[n] != '\0') ++n;
    return n;
}

static bool parse_room_invite(const char *arg, xiaotai_ui_room_invite_t *out)
{
    if (!arg || !out) return false;
    const size_t len = bounded_len(arg, 16U);
    if (len != XIAOTAI_UI_ROOM_CODE_DIGITS + 1U + XIAOTAI_UI_ROOM_PASSWORD_DIGITS) return false;
    if (arg[XIAOTAI_UI_ROOM_CODE_DIGITS] != ',') return false;
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_CODE_DIGITS; ++i) {
        if (arg[i] < '0' || arg[i] > '9') return false;
    }
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_PASSWORD_DIGITS; ++i) {
        const char ch = arg[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U + i];
        if (ch < '0' || ch > '9') return false;
    }
    memcpy(out->code, arg, XIAOTAI_UI_ROOM_CODE_DIGITS);
    out->code[XIAOTAI_UI_ROOM_CODE_DIGITS] = '\0';
    memcpy(out->password, arg + XIAOTAI_UI_ROOM_CODE_DIGITS + 1U, XIAOTAI_UI_ROOM_PASSWORD_DIGITS);
    out->password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] = '\0';
    return true;
}

static void emit(xiaotai_live_commands_write_fn write, void *ctx, const char *line)
{
    if (write && line) write(line, ctx);
}

static const char *err_label(xiaotai_err_t err)
{
    switch (err) {
    case XIAOTAI_ERR_INVALID_ARG: return "INVALID_ARG ARGUMENTS";
    case XIAOTAI_ERR_INVALID_SIZE: return "INVALID_SIZE";
    case XIAOTAI_ERR_NOT_ALLOWED: return "NOT_ALLOWED";
    case XIAOTAI_ERR_NOT_FOUND: return "NOT_FOUND";
    case XIAOTAI_ERR_BUSY: return "BUSY RUNNING";
    case XIAOTAI_ERR_INVALID_STATE: return "INVALID_STATE NOT_RUNNING";
    case XIAOTAI_ERR_NOT_SUPPORTED: return "NOT_SUPPORTED NO_SERVICE";
    default: return "FAIL REQUEST";
    }
}

static const char *session_state_name(uint8_t state)
{
    switch ((xiaotai_ui_session_state_t)state) {
    case XIAOTAI_UI_SESSION_CONNECTING: return "connecting";
    case XIAOTAI_UI_SESSION_ACTIVE: return "active";
    case XIAOTAI_UI_SESSION_ENDING: return "ending";
    default: return "idle";
    }
}

static const char *call_state_name(uint8_t state)
{
    switch ((xiaotai_ui_call_state_t)state) {
    case XIAOTAI_UI_CALL_RINGING: return "ringing";
    case XIAOTAI_UI_CALL_DIALING: return "dialing";
    case XIAOTAI_UI_CALL_ANSWERING: return "answering";
    case XIAOTAI_UI_CALL_CONNECTING: return "connecting";
    case XIAOTAI_UI_CALL_TALKING: return "talking";
    default: return "idle";
    }
}

static const char *bind_state_name(uint8_t state)
{
    switch ((xiaotai_ui_bind_state_t)state) {
    case XIAOTAI_UI_BIND_WAITING: return "waiting";
    case XIAOTAI_UI_BIND_PENDING_CONFIRM: return "pending_confirm";
    case XIAOTAI_UI_BIND_SAVING: return "saving";
    case XIAOTAI_UI_BIND_SAVE_FAILED: return "save_failed";
    case XIAOTAI_UI_BOUND: return "bound";
    case XIAOTAI_UI_BIND_FAILED: return "failed";
    default: return "unbound";
    }
}

static const char *delivery_name(uint8_t d)
{
    switch ((xiaotai_ui_delivery_t)d) {
    case XIAOTAI_UI_DELIVERY_UNKNOWN: return "unknown";
    case XIAOTAI_UI_DELIVERY_CONFIRMED: return "confirmed";
    default: return "not_sent";
    }
}

static xiaotai_err_t read_snapshot(xiaotai_ui_snapshot_t *snap)
{
    memset(snap, 0, sizeof *snap);
    snap->version = XIAOTAI_UI_CONTRACT_VERSION;
    snap->size = sizeof *snap;
    return xiaotai_ui_snapshot(snap);
}

static xiaotai_err_t post_ext(uint8_t action, uint64_t generation, uint16_t value)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = (uint8_t)action,
        .value = value,
        .generation = generation,
    };
    return xiaotai_ui_post_external(&req);
}

static void reply_status(xiaotai_live_commands_write_fn write, void *ctx, xiaotai_err_t err)
{
    if (err == XIAOTAI_OK) {
        emit(write, ctx, "OK");
    } else {
        char buf[64];
        snprintf(buf, sizeof buf, "ERROR: %s", err_label(err));
        emit(write, ctx, buf);
    }
}

static bool live_commands_exec_core(const char *line, xiaotai_live_commands_write_fn write, void *ctx,
                                    xiaotai_err_t *out_err, bool emit_status)
{
    if (!line) return false;
    const char *cursor = line;
    char word[16] = {0};
    if (!next_token(&cursor, word, sizeof word)) return false;

    const bool is_room = same_word(word, "AT+ROOM");
    const bool is_call = same_word(word, "AT+CALL");
    const bool is_bind = same_word(word, "AT+BIND");
    const bool is_ai = same_word(word, "AT+AI");
    const bool is_view = same_word(word, "AT+VIEW");
    if (!is_room && !is_call && !is_bind && !is_ai && !is_view) return false;

    char arg[24] = {0};
    char extra[72] = {0};
    const bool has_arg = next_token(&cursor, arg, sizeof arg);
    const bool has_extra = has_arg && next_token(&cursor, extra, sizeof extra);
    bool has_trailing = has_extra && has_more_tokens(cursor);
    if (is_room && same_word(arg, "JOIN") && has_trailing && strlen(extra) == XIAOTAI_UI_ROOM_CODE_DIGITS) {
        extra[XIAOTAI_UI_ROOM_CODE_DIGITS] = ',';
        if (next_token(&cursor, extra + XIAOTAI_UI_ROOM_CODE_DIGITS + 1U, sizeof extra - XIAOTAI_UI_ROOM_CODE_DIGITS - 1U))
            has_trailing = has_more_tokens(cursor);
    }

    xiaotai_ui_snapshot_t snap;
    xiaotai_err_t err = read_snapshot(&snap);
    char out_line[192];

    if (err == XIAOTAI_OK && is_room) {
        if (has_arg) {
            if (same_word(arg, "JOIN")) {
                if (!has_extra || has_trailing) {
                    err = XIAOTAI_ERR_INVALID_ARG;
                } else {
                    xiaotai_ui_request_t req = {
                        .version = XIAOTAI_UI_CONTRACT_VERSION,
                        .size = sizeof req,
                        .action = XIAOTAI_UI_ROOM_JOIN_INVITE,
                    };
                    if (!parse_room_invite(extra, &req.invite)) {
                        err = XIAOTAI_ERR_INVALID_ARG;
                    } else {
                        err = xiaotai_ui_post_external(&req);
                    }
                    wipe_bytes(&req, sizeof req);
                }
            } else if (has_extra) {
                err = XIAOTAI_ERR_INVALID_ARG;
            } else if (same_word(arg, "REFRESH")) {
                err = post_ext(XIAOTAI_UI_ROOM_SYNC, 0, 0);
            } else if (same_word(arg, "START")) {
                err = post_ext(XIAOTAI_UI_ROOM_JOIN, 0U, 0U);
            } else if (same_word(arg, "TALK")) {
                err = snap.room.generation ? post_ext(XIAOTAI_UI_ROOM_TALK, snap.room.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else if (same_word(arg, "LISTEN")) {
                err = snap.room.generation ? post_ext(XIAOTAI_UI_ROOM_LISTEN, snap.room.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else if (same_word(arg, "LEAVE")) {
                err = snap.room.generation ? post_ext(XIAOTAI_UI_ROOM_LEAVE, snap.room.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else {
                err = XIAOTAI_ERR_INVALID_ARG;
            }
        }
        /* Never expose room password over the external console. */
        snprintf(out_line, sizeof out_line, "+ROOM: state=%s code=%s up=%u down=%u signal=%u",
                 session_state_name(snap.room.state), snap.room_code, (unsigned)snap.room_up,
                 (unsigned)snap.room_down, (unsigned)snap.room_signal);
        emit(write, ctx, out_line);
    } else if (err == XIAOTAI_OK && is_call) {
        if (has_arg) {
            if (same_word(arg, "WECHAT")) {
                const bool audio = has_extra && same_word(extra, "AUDIO");
                if (has_trailing || (has_extra && !audio && !same_word(extra, "VIDEO")))
                    err = XIAOTAI_ERR_INVALID_ARG;
                else if (!snap.contacts_generation) err = XIAOTAI_ERR_INVALID_STATE;
                else err = post_ext(audio ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_WECHAT_VIDEO_DIAL,
                                    snap.contacts_generation, 0);
            } else if (same_word(arg, "INDEX")) {
                unsigned idx = 0;
                if (!has_extra || has_trailing) err = XIAOTAI_ERR_INVALID_ARG;
                for (const char *p = extra; !err && *p; ++p) {
                    if (*p < '0' || *p > '9') err = XIAOTAI_ERR_INVALID_ARG;
                    else if ((idx = idx * 10U + (unsigned)(*p - '0')) >= snap.device_count)
                        err = XIAOTAI_ERR_INVALID_ARG;
                }
                if (!err) err = post_ext(XIAOTAI_UI_DIAL, snap.contacts_generation, (uint16_t)idx);
            } else if (same_word(arg, "FIND")) {
                if (!has_extra || has_trailing) {
                    err = XIAOTAI_ERR_INVALID_ARG;
                } else {
                    xiaotai_ui_device_id_t id = {0};
                    const size_t n = bounded_len(extra, sizeof id.text);
                    if (n == 0U || n >= sizeof id.text) {
                        err = XIAOTAI_ERR_INVALID_ARG;
                    } else {
                        memcpy(id.text, extra, n + 1U);
                        uint16_t idx = 0U;
                        err = xiaotai_ui_find_device(snap.contacts_generation, &id, &idx);
                        snprintf(out_line, sizeof out_line, "+CALL-FIND: index=%d",
                                 err == XIAOTAI_OK ? (int)idx : -1);
                        emit(write, ctx, out_line);
                    }
                }
            } else if (same_word(arg, "DIAL") || same_word(arg, "VIDEO") ||
                       same_word(arg, "SENDONLY") || same_word(arg, "SENDRECV")) {
                if (!has_extra || has_trailing) {
                    err = XIAOTAI_ERR_INVALID_ARG;
                } else {
                    xiaotai_ui_device_id_t id = {0};
                    const size_t n = bounded_len(extra, sizeof id.text);
                    if (n == 0U || n >= sizeof id.text) {
                        err = XIAOTAI_ERR_INVALID_ARG;
                    } else {
                        memcpy(id.text, extra, n + 1U);
                        uint16_t idx = 0U;
                        err = xiaotai_ui_find_device(snap.contacts_generation, &id, &idx);
                        if (err == XIAOTAI_OK) {
                            const uint8_t action = same_word(arg, "SENDONLY") ? XIAOTAI_UI_DEVICE_VIDEO_SENDONLY :
                                                   same_word(arg, "SENDRECV") ? XIAOTAI_UI_DEVICE_VIDEO_SENDRECV :
                                                   same_word(arg, "VIDEO") ? XIAOTAI_UI_VIDEO_DIAL : XIAOTAI_UI_DIAL;
                            err = post_ext(action, snap.contacts_generation, idx);
                        }
                    }
                }
            } else if (has_extra) {
                err = XIAOTAI_ERR_INVALID_ARG;
            } else if (same_word(arg, "ANSWER")) {
                err = snap.call.generation ? post_ext(XIAOTAI_UI_ANSWER, snap.call.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else if (same_word(arg, "REJECT")) {
                err = snap.call.generation ? post_ext(XIAOTAI_UI_REJECT, snap.call.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else if (same_word(arg, "HANGUP")) {
                err = snap.call.generation ? post_ext(XIAOTAI_UI_HANGUP, snap.call.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else {
                err = XIAOTAI_ERR_INVALID_ARG;
            }
        }
        snprintf(out_line, sizeof out_line, "+CALL: state=%s ringing=%u busy_rejects=%u",
                 call_state_name(snap.call.state), (unsigned)snap.call.ringing, (unsigned)snap.call.busy_rejects);
        emit(write, ctx, out_line);
    } else if (err == XIAOTAI_OK && is_bind) {
        if (has_arg) {
            if (has_extra) {
                err = XIAOTAI_ERR_INVALID_ARG;
            } else if (same_word(arg, "CONFIRM")) {
                const uint64_t g = snap.binding.generation ? snap.binding.generation : 1U;
                err = post_ext(XIAOTAI_UI_BIND_CONFIRM, g, 0U);
            } else if (same_word(arg, "RETRY")) {
                const uint64_t g = snap.binding.generation ? snap.binding.generation : 1U;
                err = post_ext(XIAOTAI_UI_BIND_RETRY, g, 0U);
            } else if (same_word(arg, "CANCEL")) {
                const uint64_t g = snap.binding.generation ? snap.binding.generation : 1U;
                err = post_ext(XIAOTAI_UI_BIND_CANCEL, g, 0U);
            } else {
                err = XIAOTAI_ERR_INVALID_ARG;
            }
        }
        snprintf(out_line, sizeof out_line, "+BIND: state=%s delivery=%s",
                 bind_state_name(snap.binding.state), delivery_name(snap.binding.delivery));
        emit(write, ctx, out_line);
    } else if (err == XIAOTAI_OK && is_ai) {
        if (has_arg) {
            if (has_extra) {
                err = XIAOTAI_ERR_INVALID_ARG;
            } else if (same_word(arg, "START")) {
                err = post_ext(XIAOTAI_UI_AI_START, 0U, 0U);
            } else if (same_word(arg, "SUBMIT")) {
                err = snap.ai.generation ? post_ext(XIAOTAI_UI_AI_SUBMIT, snap.ai.generation, 0U)
                                         : XIAOTAI_ERR_INVALID_STATE;
            } else if (same_word(arg, "STOP")) {
                err = snap.ai.generation ? post_ext(XIAOTAI_UI_AI_STOP, snap.ai.generation, 0U)
                                         : XIAOTAI_ERR_INVALID_STATE;
            } else {
                err = XIAOTAI_ERR_INVALID_ARG;
            }
        }
        snprintf(out_line, sizeof out_line, "+AI: state=%s rounds=%u last_failures=%u",
                 session_state_name(snap.ai.state), (unsigned)snap.rounds, (unsigned)snap.last_failures);
        emit(write, ctx, out_line);
    } else if (err == XIAOTAI_OK && is_view) {
        if (has_arg) {
            if (has_extra) {
                err = XIAOTAI_ERR_INVALID_ARG;
            } else if (same_word(arg, "OPEN")) {
                err = post_ext(XIAOTAI_UI_VIEW_OPEN, 0U, 0U);
            } else if (same_word(arg, "CLOSE")) {
                err = snap.view.generation ? post_ext(XIAOTAI_UI_VIEW_CLOSE, snap.view.generation, 0U)
                                           : XIAOTAI_ERR_INVALID_STATE;
            } else {
                err = XIAOTAI_ERR_INVALID_ARG;
            }
        }
        snprintf(out_line, sizeof out_line, "+VIEW: state=%s video=%u",
                 session_state_name(snap.view.state), (unsigned)snap.view_video);
        emit(write, ctx, out_line);
    }

    wipe_bytes(extra, sizeof extra);
    if (emit_status) reply_status(write, ctx, err);
    if (out_err) *out_err = err;
    return true;
}

bool xiaotai_live_commands_exec(const char *line, xiaotai_live_commands_write_fn write, void *ctx,
                                xiaotai_err_t *out_err)
{
    return live_commands_exec_core(line, write, ctx, out_err, true);
}

bool xiaotai_live_commands_run(const char *line, xiaotai_live_commands_write_fn write, void *ctx)
{
    return xiaotai_live_commands_exec(line, write, ctx, NULL);
}

static void reply_line_adapter(const char *line, void *ctx)
{
    const xiaotai_reply_t *reply = (const xiaotai_reply_t *)ctx;
    if (reply && reply->write && line) {
        reply->write(reply->ctx, line);
    }
}

static xiaotai_err_t live_console_cmd_handler(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    if (argc <= 0 || !argv || !argv[0]) return XIAOTAI_ERR_INVALID_ARG;
    char line[XIAOTAI_COMMAND_LINE_MAX];
    size_t pos = 0U;
    for (int i = 0; i < argc; ++i) {
        if (!argv[i]) {
            wipe_bytes(line, sizeof line);
            return XIAOTAI_ERR_INVALID_ARG;
        }
        const size_t wlen = bounded_len(argv[i], sizeof(line) - pos);
        const size_t sep = i > 0 ? 1U : 0U;
        if (wlen + sep >= sizeof(line) - pos) {
            wipe_bytes(line, sizeof line);
            return XIAOTAI_ERR_INVALID_SIZE;
        }
        if (sep) line[pos++] = ' ';
        memcpy(line + pos, argv[i], wlen);
        pos += wlen;
    }
    line[pos] = '\0';

    xiaotai_err_t err = XIAOTAI_ERR_NOT_FOUND;
    const bool handled = live_commands_exec_core(line, reply_line_adapter, (void *)reply, &err, false);
    wipe_bytes(line, sizeof line);
    return handled ? err : XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_live_commands_register(void)
{
    static const struct {
        const char *name;
        const char *help;
    } k_cmds[] = {
        {"AT+ROOM", "[REFRESH|START|JOIN <code>,<pin>|TALK|LISTEN|LEAVE]"},
        {"AT+CALL", "[WECHAT [AUDIO|VIDEO]|INDEX <n>|FIND <id>|DIAL <id>|VIDEO <id>|SENDONLY <id>|SENDRECV <id>|ANSWER|REJECT|HANGUP]"},
        {"AT+BIND", "[CONFIRM|RETRY|CANCEL]"},
        {"AT+AI", "[START|SUBMIT|STOP]"},
        {"AT+VIEW", "[OPEN|CLOSE]"},
    };
    for (size_t i = 0U; i < sizeof(k_cmds) / sizeof(k_cmds[0]); ++i) {
        const xiaotai_err_t err = xiaotai_command_register(k_cmds[i].name, k_cmds[i].help, live_console_cmd_handler);
        if (err != XIAOTAI_OK) return err;
    }
    return XIAOTAI_OK;
}
