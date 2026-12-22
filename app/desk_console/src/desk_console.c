// SPDX-License-Identifier: MIT
#include "xiaotai/desk_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/at_diag.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/cloud.h"
#include "xiaotai/contacts.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/port/os.h"

#define HANDLED_WAIT_MS 2000U

static xiaotai_signal_t s_done;
static xiaotai_desk_console_write_fn s_write;
static void *s_write_ctx;
/* What the desk said and the bridge sent since the last command, for the
 * self-tests. */
static char s_heard[1024];
/* The bridge's counters when the signalling script began ("bridge" prints
 * what changed since; zero before it ran). */
static xiaotai_bridge_stats_t s_bridge_base;
/* The read-only diagnostics (xiaotai_desk_console_diag): the masks it shows
 * and the contacts book's counts, taken when the book was loaded. */
static bool s_diag;
static uint32_t s_diag_needs, s_diag_present;
static size_t s_contacts[XIAOTAI_CONTACT_SOURCES + 1U]; /* device, WeChat, all */

/* Real protocol frames (xiaotai/protocol.h), as the AI service and the call
 * signalling send them. */
#define CAPTION "frame {\"type\":\"ai.caption\",\"caption_type\":1,"
#define CALL "frame {\"type\":\"call."

static const struct {
    const char *command, *expected;
} k_script[XIAOTAI_DESK_CONSOLE_STEPS] = {
    /* The AI answers in caption frames: a part of a sentence is only said,
     * complete sentences become subtitles, the first with its emotion. */
    {"ai", "AI 开始听你说"},
    {CAPTION "\"text\":\"Hello\",\"is_final\":false}", "AI 字幕（句中）：Hello"},
    {CAPTION "\"text\":\"Hello, I am Xiaotai.\",\"is_final\":true,\"emotion\":\"开心\"}", "AI 情绪：happy"},
    {CAPTION "\"text\":\"How can I help?\",\"is_final\":true}", "AI 字幕：How can I help?"},
    /* Call waiting, in call frames: while the AI speaks a call becomes a
     * notice; reject keeps the AI speaking, accept pauses it and takes its audio. */
    {CALL "incoming\",\"session\":0,\"peer\":\"desk peer\"}", "来电提醒"},
    {CALL "reject\",\"session\":0}", "AI 对话继续"},
    {CALL "incoming\",\"session\":0,\"peer\":\"desk peer\"}", "来电提醒"},
    {CALL "accept\",\"session\":0}", "通话中"},
    {"ai", "BUSY"},
    {CALL "incoming\",\"session\":0,\"peer\":\"second peer\"}", "忙音"},
    /* The talking call's media: 16 kHz tone -> PCMA 8 kHz -> loopback -> back. */
    {"media", "收 25/25 帧，丢 0"},
    {CALL "hangup\",\"session\":0}", "设备空闲"},
    {"media", "媒体不通"},
    /* Into an idle device a call rings, and ends by itself. */
    {CALL "incoming\",\"session\":0,\"peer\":\"desk peer\"}", "来电响铃"},
    {"wait", "响铃超时"},
    {"answer", "没有来电可接"},
    {"ai", "AI 开始听你说"},
    /* Frames that are not frames change nothing. */
    {CALL "accept\",\"session\":0", "协议帧被拒"},
    {CAPTION "\"text\":\"hi\",\"is_final\":true,\"emotion\":\"angry\"}", "协议帧被拒"},
    {"frame {\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"any\",\"board_model\":\"desk\"},"
     "\"firmware_version\":\"3.0.0\",\"build_number\":1000}",
     "设备档案：any / desk"},
};

/* The signalling script: frames as the presence connection hands them on
 * ("mqtt"), with the sample contacts (xiaotai_desk_console_contacts). */
#define MQTT_CALL "mqtt {\"type\":\"call."

static const struct {
    const char *command, *expected;
} k_signal[XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS] = {
    {"contacts", "联系人 4 个：设备 2，微信 2"},
    /* Online: the device profile goes out with the build's real version. */
    {"online", "[发布] {\"type\":\"device.profile\""},
    /* A device contact calls by dial number while the AI listens: named, a
     * notice; accepted from the service, the device confirms; hung up. */
    {MQTT_CALL "incoming\",\"session\":51,\"peer\":\"8001\"}", "来电联系人：Kitchen（设备 8001）"},
    {MQTT_CALL "accept\",\"session\":0}", "[发布] {\"type\":\"call.accept\""},
    {MQTT_CALL "hangup\",\"session\":0}", "[发布] {\"type\":\"call.hangup\""},
    /* A WeChat contact calls into the idle desk and is rejected. */
    {MQTT_CALL "incoming\",\"session\":52,\"peer\":\"wx-alice\"}", "来电联系人：Alice（微信）"},
    {MQTT_CALL "reject\",\"session\":0}", "\"reason\":\"user\"}"},
    /* The AI answers through the same connection. */
    {"ai", "AI 开始听你说"},
    {"mqtt {\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"Nice to meet you.\",\"is_final\":true,"
     "\"emotion\":\"温和\"}",
     "AI 情绪：gentle"},
    /* A frame the protocol layer refuses changes nothing. */
    {MQTT_CALL "incoming\",\"session\":53}", "信令帧被拒"},
    {"bridge", "信令桥：收 6 拒 1 发 4（档案 1） 失败 0"},
};

/* The intercom script (core/intercom through the desk's "room" commands). */
static const struct {
    const char *command, *expected;
} k_room[XIAOTAI_DESK_CONSOLE_ROOM_STEPS] = {
    /* One audio lease: no room while the AI chat holds it. */
    {"room join family", "进不了对讲（AI 对话占着麦克风）"},
    {"ai stop", "AI 对话已结束"},
    {"room join family", "对讲：在房间 family 里听（成员 0）"},
    {"room member bob on", "对讲：bob 进入房间（成员 1）"},
    /* Push to talk; a member who starts meanwhile collides. */
    {"ptt", "对讲：你在说话"},
    {"room talk bob on", "抢麦冲突，话筒还在你手里"},
    {"unptt", "对讲：在房间 family 里听（成员 1）"},
    /* The member talks: the floor is his. */
    {"room talk bob on", "对讲：bob 正在说话"},
    {"ptt", "bob 正在说话，抢麦失败"},
    /* A call in the room: a notice; rejected, the room goes on. */
    {"ring", "对讲中有来电，已转为来电提醒（对讲继续）"},
    {"reject", "已拒接来电，对讲继续"},
    /* Answered: the room gives the audio up; hung up: back in the room. */
    {"ring", "已转为来电提醒"},
    {"answer", "对讲被来电打断，已让出麦克风"},
    {"hangup", "通话结束，回到对讲：bob 正在说话"},
    {"status", "ROOM RX BOB  MEMBERS 1"},
    {"room leave", "对讲：已离开房间（left）"},
};

static void write_line(const char *line)
{
    if (s_write) s_write(line, s_write_ctx);
}

static void done(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_done);
}

xiaotai_err_t xiaotai_desk_console_init(xiaotai_desk_console_write_fn write, void *ctx)
{
    s_write = write;
    s_write_ctx = ctx;
    return xiaotai_signal_init(&s_done);
}

void xiaotai_desk_console_say(const char *text, void *ctx)
{
    (void)ctx;
    char line[256];
    snprintf(line, sizeof line, "  [主任务] %s", text);
    write_line(line);
    const size_t used = strlen(s_heard);
    snprintf(s_heard + used, sizeof s_heard - used, "%s\n", text);
}

/* Appends text and a line end, cut to what is left. */
static void heard(const char *text)
{
    const size_t used = strlen(s_heard);
    const size_t room = sizeof s_heard - used - 1U;
    size_t length = strlen(text);
    if (length > room) length = room;
    memcpy(s_heard + used, text, length);
    if (length < room) s_heard[used + length++] = '\n';
    s_heard[used + length] = '\0';
}

xiaotai_err_t xiaotai_desk_console_publish(const char *json, size_t length, void *ctx)
{
    (void)ctx;
    char line[XIAOTAI_DESK_CONSOLE_LINE_MAX + 16];
    snprintf(line, sizeof line, "  [发布] %.*s", (int)(length < XIAOTAI_DESK_CONSOLE_LINE_MAX ? length : 0U), json);
    write_line(line);
    heard(line + 2);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_desk_console_contacts(void)
{
    static const char list[] =
        "{\"code\":200,\"data\":{\"contacts\":["
        "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"online\":true,"
        "\"number\":\"8001\"},"
        "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"Alice\"},"
        "{\"type\":\"device\",\"device_id\":\"dev-study\",\"device_name\":\"Study\",\"online\":false},"
        "{\"type\":\"voip\",\"device_id\":\"wx-bob\",\"name\":\"Bob\"}]}}";
    static xiaotai_contact_t storage[4];
    static xiaotai_contacts_t book;
    static xiaotai_json_token_t tokens[48];
    xiaotai_err_t err = xiaotai_contacts_init(&book, storage, sizeof storage / sizeof storage[0]);
    if (err == XIAOTAI_OK) err = xiaotai_contacts_load(&book, list, sizeof list - 1U, tokens, 48);
    if (err != XIAOTAI_OK) return err;
    s_contacts[XIAOTAI_CONTACT_DEVICE] = xiaotai_contacts_count(&book, XIAOTAI_CONTACT_DEVICE);
    s_contacts[XIAOTAI_CONTACT_WECHAT] = xiaotai_contacts_count(&book, XIAOTAI_CONTACT_WECHAT);
    s_contacts[XIAOTAI_CONTACT_SOURCES] = xiaotai_contacts_count(&book, XIAOTAI_CONTACT_ANY);
    return xiaotai_desk_contacts(&book);
}

/* ------------------------------------------------- read-only diagnostics */

static const char *activity(const xiaotai_desk_status_t *status)
{
    if (status->call != XIAOTAI_CALL_IDLE) return "call";
    if (status->ai == XIAOTAI_AI_CHAT_LISTENING || status->ai == XIAOTAI_AI_CHAT_THINKING ||
        status->ai == XIAOTAI_AI_CHAT_SPEAKING)
        return "ai";
    if (status->intercom == XIAOTAI_INTERCOM_LISTENING || status->intercom == XIAOTAI_INTERCOM_TALKING ||
        status->intercom == XIAOTAI_INTERCOM_RECEIVING)
        return "room";
    return "none";
}

/* AT+STATUS: the link, which activity holds the audio, the call's and the AI
 * chat's state and generation (the call: its ordinal, the ended ones plus the
 * current one; the AI: the sentences it said), the contacts. Counts, states
 * and names of states only. */
static void diag_status(xiaotai_at_diag_out_t *out, void *ctx)
{
    (void)ctx;
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    xiaotai_at_diag_printf(out, "+STATUS: net=%s net_gen=%ld ups=%lu downs=%lu activity=%s revision=%lu",
                           !status.network_known ? "unknown" : status.network_up ? "up" : "down",
                           (long)status.network_generation, (unsigned long)status.network_ups,
                           (unsigned long)status.network_downs, activity(&status), (unsigned long)status.revision);
    xiaotai_at_diag_printf(out, "+STATUS-CALL: state=%s gen=%lu",
                           xiaotai_call_state_name((xiaotai_call_state_t)status.call),
                           (unsigned long)(status.calls_ended + (status.call != XIAOTAI_CALL_IDLE ? 1U : 0U)));
    xiaotai_at_diag_printf(out, "+STATUS-AI: state=%s gen=%lu paused_by_call=%d",
                           xiaotai_ai_chat_state_name((xiaotai_ai_chat_state_t)status.ai),
                           (unsigned long)status.ai_sentences, status.ai_paused_by_call ? 1 : 0);
    xiaotai_at_diag_printf(out, "+STATUS-CONTACTS: count=%lu device=%lu wechat=%lu",
                           (unsigned long)s_contacts[XIAOTAI_CONTACT_SOURCES],
                           (unsigned long)s_contacts[XIAOTAI_CONTACT_DEVICE],
                           (unsigned long)s_contacts[XIAOTAI_CONTACT_WECHAT]);
    xiaotai_at_diag_printf(out, "+STATUS-INTERCOM: state=%s members=%u talker=%d paused_by_call=%d rooms=%lu",
                           xiaotai_intercom_state_name((xiaotai_intercom_state_t)status.intercom),
                           (unsigned)status.intercom_members, status.intercom_talker[0] ? 1 : 0,
                           status.intercom_by_call ? 1 : 0, (unsigned long)status.intercom_rooms);
}

/* The parts in a state, as "a,b" ("-" for none); returns how many. */
static unsigned parts_in(const xiaotai_desk_status_t *status, xiaotai_desk_part_state_t state, char *out,
                         size_t capacity)
{
    unsigned count = 0;
    size_t used = 0;
    out[0] = '\0';
    for (unsigned i = 0; i < XIAOTAI_DESK_PARTS; ++i) {
        if (status->parts[i] != state) continue;
        const char *name = xiaotai_desk_part_name((xiaotai_desk_part_t)i);
        const int n = snprintf(out + used, capacity - used, "%s%s", count ? "," : "", name ? name : "?");
        if (n < 0 || (size_t)n >= capacity - used) break;
        used += (size_t)n;
        ++count;
    }
    if (!count) snprintf(out, capacity, "-");
    return count;
}

/* AT+HAL: what the product needs, what the board has and what it lacks
 * (XIAOTAI_NEED_* masks), and the parts the boot checks found ready or
 * failed. */
static void diag_hal(xiaotai_at_diag_out_t *out, void *ctx)
{
    (void)ctx;
    xiaotai_at_diag_printf(out, "+HAL: needs=0x%08lx present=0x%08lx missing=0x%08lx", (unsigned long)s_diag_needs,
                           (unsigned long)s_diag_present, (unsigned long)(s_diag_needs & ~s_diag_present));
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    char parts[64];
    unsigned count = parts_in(&status, XIAOTAI_DESK_PART_READY, parts, sizeof parts);
    xiaotai_at_diag_printf(out, "+HAL-READY: count=%u parts=%s", count, parts);
    count = parts_in(&status, XIAOTAI_DESK_PART_FAILED, parts, sizeof parts);
    xiaotai_at_diag_printf(out, "+HAL-FAILED: count=%u parts=%s", count, parts);
}

static void diag_write(void *ctx, const char *line, size_t length)
{
    (void)ctx;
    (void)length;
    write_line(line);
    heard(line);
}

xiaotai_err_t xiaotai_desk_console_diag(const xiaotai_desk_console_diag_t *config)
{
    if (!config) return XIAOTAI_ERR_INVALID_ARG;
    s_diag_needs = config->needs;
    s_diag_present = config->present;
    const xiaotai_at_diag_config_t diag = {.version = config->version,
                                           .build = config->build,
                                           .board = config->board,
                                           .hw_rev = config->hw_rev,
                                           .status = diag_status,
                                           .hal = diag_hal,
                                           .write = config->write ? config->write : diag_write,
                                           .write_ctx = config->write ? config->write_ctx : NULL};
    const xiaotai_err_t err = xiaotai_at_diag_configure(&diag);
    s_diag = err == XIAOTAI_OK;
    return err;
}

/* Writes status lines [first, last] as "  [状态] <line>". */
static void write_status(size_t first, size_t last)
{
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(&status, lines);
    char text[XIAOTAI_DESK_STATUS_LINE_MAX + 16];
    for (size_t i = first; i <= last && i < XIAOTAI_DESK_STATUS_LINES; ++i) {
        snprintf(text, sizeof text, "  [状态] %s", lines[i].text);
        write_line(text);
        heard(lines[i].text);
    }
}

/* "touch <x> <y>" with both in 0..65535. */
static bool touch_place(const char *line, uint16_t *x, uint16_t *y)
{
    if (strncmp(line, "touch ", 6)) return false;
    char *end;
    const long px = strtol(line + 6, &end, 10);
    if (end == line + 6 || *end != ' ') return false;
    const char *rest = end + 1;
    const long py = strtol(rest, &end, 10);
    if (end == rest || *end || px < 0 || py < 0 || px > 0xffff || py > 0xffff) return false;
    *x = (uint16_t)px;
    *y = (uint16_t)py;
    return true;
}

/* Queues done() behind whatever the job before it queued in turn. */
static void relay(void *ctx)
{
    (void)ctx;
    if (xiaotai_run(done, NULL) != XIAOTAI_OK) xiaotai_signal_give(&s_done);
}

static void handled_so_far(void)
{
    /* Return once the business task has handled everything queued so far,
     * and the events that handling queued (a call's outcome). */
    if (xiaotai_run(relay, NULL) == XIAOTAI_OK) (void)xiaotai_signal_take(&s_done, HANDLED_WAIT_MS);
}

/* ------------------------------------------------------- the API self-test */

static xiaotai_desk_console_api_t s_api = {.version = "3.0.0-dev", .chip = "host", .board = "virtual"};

void xiaotai_desk_console_api_config(const xiaotai_desk_console_api_t *config)
{
    if (!config) return;
    const xiaotai_desk_console_api_t defaults = s_api;
    s_api = *config;
    if (!s_api.version) s_api.version = defaults.version;
    if (!s_api.chip) s_api.chip = defaults.chip;
    if (!s_api.board) s_api.board = defaults.board;
}

/* Never run a diagnostic against a truncated address or profile. Empty
 * required fields let the service report the corresponding failed stage. */
static void diagnostic_field(char *dst, size_t cap, const char *value)
{
    if (value && strlen(value) < cap) strcpy(dst, value);
}

bool xiaotai_desk_console_api_selftest(void)
{
    xiaotai_cloud_options_t device = {0}, call = {0};
    xiaotai_cloud_profile_t profile = {0};
    diagnostic_field(device.override_base, sizeof device.override_base, s_api.device_base);
    diagnostic_field(call.override_base, sizeof call.override_base, s_api.call_base);
    diagnostic_field(profile.version, sizeof profile.version, s_api.version);
    diagnostic_field(profile.chip, sizeof profile.chip, s_api.chip);
    diagnostic_field(profile.board, sizeof profile.board, s_api.board);
    xiaotai_cloud_report_t r;
    const xiaotai_err_t err = xiaotai_cloud_selftest(s_api.device_base ? &device : NULL,
                                                     s_api.call_base ? &call : NULL, &profile, &r);
    if (err == XIAOTAI_ERR_NO_MEM) {
        xiaotai_desk_console_say("API 回环未通过：内存不足", NULL);
        return false;
    }
    char text[256];
    if (err == XIAOTAI_OK) {
        snprintf(text, sizeof text,
                 "API 回环：绑定码 %06u（上报 %u 次）→授权→登录→档案→联系人 %u 个（设备 %u，微信 %u）；"
                 "故障 %u/%u 安全拒绝，请求 %u 拒 %u",
                 (unsigned)r.demo_code, (unsigned)r.bind_reports, (unsigned)r.contacts, (unsigned)r.devices, (unsigned)r.wechat,
                 (unsigned)r.faults_safe, (unsigned)r.faults_total, (unsigned)r.requests, (unsigned)r.refused);
    } else {
        const char *step = !r.demo_code       ? "绑定码"
                           : !r.granted     ? "授权"
                           : !r.logged_in   ? "登录"
                           : !r.profiled    ? "档案"
                           : r.contacts != 4U ? "联系人"
                           : r.faults_safe != r.faults_total ? "故障"
                                                             : "校验";
        snprintf(text, sizeof text, "API 回环未通过：%s（故障 %u/%u，请求 %u 拒 %u）", step,
                 (unsigned)r.faults_safe, (unsigned)r.faults_total, (unsigned)r.requests, (unsigned)r.refused);
    }
    xiaotai_desk_console_say(text, NULL);
    return err == XIAOTAI_OK;
}

bool xiaotai_desk_console_run(const char *line)
{
    if (!line) return false;
    if ((line[0] == 'A' || line[0] == 'a') && (line[1] == 'T' || line[1] == 't')) {
        if (!s_diag) return false;
        handled_so_far();
        xiaotai_at_diag_line(line);
        return true;
    }
    uint16_t x = 0, y = 0;
    if (!strcmp(line, "status")) {
        handled_so_far();
        write_status(0, XIAOTAI_DESK_STATUS_LINES - 1U);
        return true;
    }
    if (!strcmp(line, "key") || touch_place(line, &x, &y)) {
        const bool key = line[0] == 'k';
        if ((key ? xiaotai_desk_report_key("console") : xiaotai_desk_report_touch(x, y)) != XIAOTAI_OK) return false;
        handled_so_far();
        write_status(key ? 4U : 5U, key ? 4U : 5U);
        return true;
    }
    if (!strncmp(line, "mqtt ", 5) || !strcmp(line, "online")) {
        xiaotai_bridge_stats_t before, after;
        xiaotai_bridge_stats(&before);
        const bool frame = line[0] == 'm';
        const xiaotai_args_t args = {.value = frame ? (int32_t)strlen(line + 5) : 1};
        const xiaotai_err_t err =
            frame ? xiaotai_event_emit(XIAOTAI_BRIDGE_EVENT_FRAME, &args, line + 5, strlen(line + 5))
                  : xiaotai_event_emit(XIAOTAI_BRIDGE_EVENT_CHANGED, &args, NULL, 0);
        if (err != XIAOTAI_OK) return false;
        /* The frame, the desk's frame event, the call's outcome, the reply. */
        for (int i = 0; i < 3; ++i) handled_so_far();
        xiaotai_bridge_stats(&after);
        if (after.frames_refused != before.frames_refused)
            xiaotai_desk_console_say("信令帧被拒（桥只计数）", NULL);
        return true;
    }
    if (!strncmp(line, "room ", 5) || !strcmp(line, "ptt") || !strcmp(line, "unptt") || !strcmp(line, "ai stop")) {
        xiaotai_args_t args = {0};
        const bool stop = !strcmp(line, "ai stop");
        snprintf(args.text, sizeof args.text, "%s",
                 !strcmp(line, "ptt") ? "press" : !strcmp(line, "unptt") ? "release" : stop ? "" : line + 5);
        if (xiaotai_intent_post(stop ? "desk.ai_stop" : "desk.room", &args) != XIAOTAI_OK) return false;
        /* The command, the room's events, and what a call's end set off. */
        for (int i = 0; i < 3; ++i) handled_so_far();
        return true;
    }
    if (!strcmp(line, "api")) {
        (void)xiaotai_desk_console_api_selftest();
        return true;
    }
    if (!strcmp(line, "bridge")) {
        handled_so_far();
        xiaotai_bridge_stats_t stats;
        xiaotai_bridge_stats(&stats);
        const xiaotai_bridge_stats_t *b = &s_bridge_base;
        char text[96];
        snprintf(text, sizeof text, "信令桥：收 %u 拒 %u 发 %u（档案 %u） 失败 %u",
                 (unsigned)(stats.frames_in - b->frames_in), (unsigned)(stats.frames_refused - b->frames_refused),
                 (unsigned)(stats.frames_out - b->frames_out), (unsigned)(stats.profiles - b->profiles),
                 (unsigned)(stats.send_failures - b->send_failures));
        xiaotai_desk_console_say(text, NULL);
        return true;
    }
    if (!strncmp(line, "frame ", 6)) {
        const xiaotai_err_t err = xiaotai_desk_frame(line + 6, strlen(line + 6));
        if (err != XIAOTAI_OK) {
            char text[96];
            snprintf(text, sizeof text, "协议帧被拒（%s）",
                     err == XIAOTAI_ERR_INVALID_SIZE    ? "超长"
                     : err == XIAOTAI_ERR_NOT_SUPPORTED ? "不认识的类型"
                     : err == XIAOTAI_ERR_INVALID_ARG   ? "格式或字段不对"
                                                        : "队列满");
            xiaotai_desk_console_say(text, NULL);
            return true;
        }
    } else if (!strcmp(line, "wait")) {
        xiaotai_delay_ms(XIAOTAI_DESK_CONSOLE_WAIT_MS);
    } else {
        static const char *const known[] = {"ai",     "speak", "ring",  "answer",
                                            "reject", "hangup", "media", "video", "contacts"};
        bool found = false;
        for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i) found = found || !strcmp(line, known[i]);
        char intent[24];
        if (!found || snprintf(intent, sizeof intent, "desk.%s", line) >= (int)sizeof intent) return false;
        if (xiaotai_intent_post(intent, NULL) != XIAOTAI_OK) return false;
    }
    /* The command, and the events its outcome set off (a call's end wakes the room). */
    for (int i = 0; i < 3; ++i) handled_so_far();
    return true;
}

static unsigned run_script(const char *const *commands, const char *const *expected, unsigned steps)
{
    unsigned passed = 0;
    char line[XIAOTAI_DESK_CONSOLE_LINE_MAX + 96];
    for (unsigned i = 0; i < steps; ++i) {
        snprintf(line, sizeof line, "> %s", commands[i]);
        write_line(line);
        s_heard[0] = 0;
        const bool ran = xiaotai_desk_console_run(commands[i]);
        const bool ok = ran && strstr(s_heard, expected[i]) != NULL;
        passed += ok;
        snprintf(line, sizeof line, "  第 %2u 步 %-6s 期望「%s」：%s", i + 1, commands[i], expected[i],
                 ok ? "通过" : "不符");
        write_line(line);
    }
    snprintf(line, sizeof line, "%s：%u/%u 步符合预期", passed == steps ? "PASS" : "FAIL", passed, steps);
    write_line(line);
    return passed;
}

unsigned xiaotai_desk_console_selftest(void)
{
    const char *commands[XIAOTAI_DESK_CONSOLE_STEPS], *expected[XIAOTAI_DESK_CONSOLE_STEPS];
    for (unsigned i = 0; i < XIAOTAI_DESK_CONSOLE_STEPS; ++i) {
        commands[i] = k_script[i].command;
        expected[i] = k_script[i].expected;
    }
    return run_script(commands, expected, XIAOTAI_DESK_CONSOLE_STEPS);
}

unsigned xiaotai_desk_console_signal_selftest(void)
{
    xiaotai_bridge_stats(&s_bridge_base);
    const char *commands[XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS], *expected[XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS];
    for (unsigned i = 0; i < XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS; ++i) {
        commands[i] = k_signal[i].command;
        expected[i] = k_signal[i].expected;
    }
    return run_script(commands, expected, XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS);
}

unsigned xiaotai_desk_console_room_selftest(void)
{
    const char *commands[XIAOTAI_DESK_CONSOLE_ROOM_STEPS], *expected[XIAOTAI_DESK_CONSOLE_ROOM_STEPS];
    for (unsigned i = 0; i < XIAOTAI_DESK_CONSOLE_ROOM_STEPS; ++i) {
        commands[i] = k_room[i].command;
        expected[i] = k_room[i].expected;
    }
    return run_script(commands, expected, XIAOTAI_DESK_CONSOLE_ROOM_STEPS);
}
