// SPDX-License-Identifier: MIT
/* What the desk's text front end shows of the business, through its public
 * interface only: AT+STATUS names the activity that holds the audio and every
 * state on the way through an AI chat, a call and a room; key and touch print
 * their line; a refused frame says why; the counters and the parts read as
 * reported. Prints every line, so two builds can be compared word for word. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/intercom.h"

static char s_out[4096]; /* the last command's lines, each ended by '|' */

static void keep(const char *line, void *ctx)
{
    (void)ctx;
    puts(line);
    fflush(stdout);
    const size_t used = strlen(s_out);
    snprintf(s_out + used, sizeof s_out - used, "%s|", line);
}

static void run(const char *line)
{
    printf("> %.60s\n", line);
    s_out[0] = '\0';
    assert(xiaotai_desk_console_run(line));
}

static void said(const char *line, const char *expected)
{
    run(line);
    if (!strstr(s_out, expected)) {
        printf("missing: %s\n", expected);
        assert(!"expected words missing");
    }
}

/* AT+STATUS after the line: the activity, the call, the AI chat, the room. */
static void status(const char *line, const char *activity, const char *call, const char *ai, const char *room)
{
    run(line);
    said("AT+STATUS", activity);
    assert(strstr(s_out, call) && strstr(s_out, ai) && strstr(s_out, room));
}

#define CAPTION "frame {\"type\":\"ai.caption\",\"caption_type\":1,"
#define NO_ROOM "+STATUS-INTERCOM: state=idle members=0 talker=0 paused_by_call=0 rooms=0|"

static void start(void)
{
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(), xiaotai_intercom_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL), xiaotai_bridge_module()};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 5};
    const xiaotai_bridge_config_t bridge = {.send = xiaotai_desk_console_publish, .version = "3.0.0-rc.2",
                                            .chip = "host", .board = "desk-test", .hw_rev = "v3", .family = "xiaotai"};
    assert(xiaotai_bridge_configure(&bridge) == XIAOTAI_OK);
    assert(xiaotai_desk_use_loopback() == XIAOTAI_OK);
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    assert(xiaotai_desk_console_init(keep, NULL) == XIAOTAI_OK);
    const xiaotai_desk_console_diag_t diag = {.version = "3.0.0-rc.2", .build = 2, .board = "desk-test",
                                              .hw_rev = "v3", .needs = 0x3, .present = 0x1};
    assert(xiaotai_desk_console_diag(&diag) == XIAOTAI_OK);
}

int main(void)
{
    start();

    /* Nothing reported yet, no contacts book. */
    said("AT+STATUS", "+STATUS: net=unknown net_gen=0 ups=0 downs=0 activity=none revision=1|"
                      "+STATUS-CALL: state=idle gen=0|+STATUS-AI: state=idle gen=0 paused_by_call=0|"
                      "+STATUS-CONTACTS: count=0 device=0 wechat=0|" NO_ROOM "OK|");
    said("contacts", "没有联系人簿");
    said("AT+HAL", "+HAL-READY: count=0 parts=-|+HAL-FAILED: count=0 parts=-|OK|");

    /* The AI chat holds the audio, speaks, gives it up to a call, gets it back. */
    status("ai", "activity=ai ", "+STATUS-CALL: state=idle gen=0|", "+STATUS-AI: state=listening gen=0 paused_by_call=0|",
           NO_ROOM);
    status(CAPTION "\"text\":\"Hello.\",\"is_final\":true}", "activity=ai ", "+STATUS-CALL: state=idle gen=0|",
           "+STATUS-AI: state=speaking gen=1 paused_by_call=0|", NO_ROOM);
    status("ring", "activity=call ", "+STATUS-CALL: state=waiting gen=1|",
           "+STATUS-AI: state=speaking gen=1 paused_by_call=0|", NO_ROOM);
    status("answer", "activity=call ", "+STATUS-CALL: state=talking gen=1|",
           "+STATUS-AI: state=paused gen=1 paused_by_call=1|", NO_ROOM);
    status("hangup", "activity=none ", "+STATUS-CALL: state=idle gen=1|",
           "+STATUS-AI: state=paused gen=1 paused_by_call=1|", NO_ROOM);
    status("ai stop", "activity=none ", "+STATUS-CALL: state=idle gen=1|", "+STATUS-AI: state=idle gen=1 ", NO_ROOM);
    status("ring", "activity=call ", "+STATUS-CALL: state=ringing gen=2|", "+STATUS-AI: state=idle ", NO_ROOM);
    status("reject", "activity=none ", "+STATUS-CALL: state=idle gen=2|", "+STATUS-AI: state=idle ", NO_ROOM);

    /* The room: listening, talking, another member, suspended by a call. */
#define IDLE_CALL "+STATUS-CALL: state=idle gen="
#define IDLE_AI "+STATUS-AI: state=idle "
    status("room join family", "activity=room ", IDLE_CALL, IDLE_AI,
           "+STATUS-INTERCOM: state=listening members=0 talker=0 paused_by_call=0 rooms=0|");
    status("ptt", "activity=room ", IDLE_CALL, IDLE_AI,
           "+STATUS-INTERCOM: state=talking members=0 talker=0 paused_by_call=0 rooms=0|");
    run("unptt");
    run("room member bob on");
    status("room talk bob on", "activity=room ", IDLE_CALL, IDLE_AI,
           "+STATUS-INTERCOM: state=receiving members=1 talker=1 paused_by_call=0 rooms=0|");
    run("ring");
    status("answer", "activity=call ", "+STATUS-CALL: state=talking gen=3|", IDLE_AI,
           "+STATUS-INTERCOM: state=suspended members=1 ");
    said("AT+STATUS", " paused_by_call=1 rooms=0|OK|");
    run("hangup");
    status("room leave", "activity=none ", "+STATUS-CALL: state=idle gen=3|", IDLE_AI,
           "+STATUS-INTERCOM: state=idle members=0 talker=0 paused_by_call=0 rooms=1|");

    /* Reported inputs: only their own line comes back; a place out of range is no command. */
    run("key");
    assert(!strcmp(s_out, "  [状态] KEY --  PRESSES 1|"));
    run("touch 120 65535");
    assert(!strcmp(s_out, "  [状态] TOUCH --  1 AT 120,65535|"));
    assert(!xiaotai_desk_console_run("touch 1 65536") && !xiaotai_desk_console_run("touch 1"));
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_AUDIO, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_TOUCH, XIAOTAI_DESK_PART_ABSENT) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_KEY, XIAOTAI_DESK_PART_FAILED) == XIAOTAI_OK);
    said("AT+HAL", "+HAL-READY: count=1 parts=audio|+HAL-FAILED: count=1 parts=key|OK|");
    assert(xiaotai_desk_report_board("desk test") == XIAOTAI_OK);
    said("status", "  [状态] XIAOTAI 3.0 DESK TEST|  [状态] WI-FI  --|  [状态] UP 0  DOWN 0|"
                   "  [状态] DISPLAY --  AUDIO OK  CAMERA --|  [状态] KEY FAIL  PRESSES 1|"
                   "  [状态] TOUCH NONE  1 AT 120,65535|  [状态] CALL IDLE  ENDED 3  UPD ");
    assert(strstr(s_out, "|  [状态] AI IDLE|  [状态] SAYS HELLO.|"));

    /* A refused frame says why and changes nothing. */
    said("frame {\"type\":\"call.accept\"", "协议帧被拒（格式或字段不对）|");
    said("frame {\"type\":\"no.such\"}", "协议帧被拒（不认识的类型）|");
    static char huge[4096] = "frame ";
    memset(huge + 6, ' ', sizeof huge - 7);
    said(huge, "协议帧被拒（超长）|");

    /* The bridge's own counters, before any script ran. */
    said("online", "[发布] {\"type\":\"device.profile\"");
    said("mqtt {\"type\":\"call.incoming\",\"session\":53}", "信令帧被拒（桥只计数）|");
    said("bridge", "信令桥：收 0 拒 1 发 ");
    assert(strstr(s_out, "（档案 1） 失败 0|"));

    /* Started again with the sample book, which is given before the framework
     * starts: the counts follow. */
    xiaotai_framework_reset();
    assert(xiaotai_desk_console_contacts() == XIAOTAI_OK);
    start();
    said("contacts", "联系人 4 个：设备 2，微信 2");
    said("AT+STATUS", "+STATUS-CONTACTS: count=4 device=2 wechat=2|");
    said("api", "API 回环：绑定码 482913（上报 2 次）→授权→登录→档案→联系人 4 个（设备 2，微信 2）；"
                "故障 16/16 安全拒绝，请求 21 拒 0|");
    static char too_long[300];
    memset(too_long, 'x', sizeof too_long - 1);
    xiaotai_desk_console_api_config(&(xiaotai_desk_console_api_t){.device_base = too_long});
    said("api", "API 回环未通过：绑定码");
    /* An unusable call address keeps the device's stages and fails at the contacts. */
    xiaotai_desk_console_api_config(&(xiaotai_desk_console_api_t){.call_base = too_long});
    said("api", "API 回环未通过：联系人");
    xiaotai_desk_console_api_config(&(xiaotai_desk_console_api_t){.call_base = ""});
    said("api", "API 回环未通过：联系人");
    xiaotai_desk_console_api_config(&(xiaotai_desk_console_api_t){.device_base = ""});
    said("api", "API 回环未通过：绑定码");
    /* A name that would be valid once cut must not run cut: the profile fails. */
    too_long[60] = '\0';
    xiaotai_desk_console_api_config(&(xiaotai_desk_console_api_t){.board = too_long});
    said("api", "API 回环未通过：档案");
    too_long[47] = '\0';
    said("api", "API 回环：绑定码 482913");

    xiaotai_framework_reset();
    puts("desk_console_status: ok");
    return 0;
}
