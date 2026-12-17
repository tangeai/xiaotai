// SPDX-License-Identifier: MIT
#include "xiaotai/desk_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/bridge.h"
#include "xiaotai/contacts.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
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
    char line[160];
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
    return err == XIAOTAI_OK ? xiaotai_desk_contacts(&book) : err;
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

bool xiaotai_desk_console_run(const char *line)
{
    if (!line) return false;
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
                                            "reject", "hangup", "media", "contacts"};
        bool found = false;
        for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i) found = found || !strcmp(line, known[i]);
        char intent[24];
        if (!found || snprintf(intent, sizeof intent, "desk.%s", line) >= (int)sizeof intent) return false;
        if (xiaotai_intent_post(intent, NULL) != XIAOTAI_OK) return false;
    }
    handled_so_far();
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
