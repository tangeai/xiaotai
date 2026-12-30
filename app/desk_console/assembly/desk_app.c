// SPDX-License-Identifier: MIT
/* The desktop command-line application (xiaotai/app_start.h) that the
 * Linux and Windows samples share: the text front end of this directory on the
 * desk business (xiaotai/desk_assembly.h), one command per line on stdin. On
 * one business task an AI conversation and a phone-like call over the loopback
 * transport share the microphone, driven by JSON protocol frames: a call while
 * the AI speaks waits as a notice, rejecting keeps the AI and answering pauses
 * it; the talking call carries PCMA 8 kHz audio through the loopback. The
 * boards run the same script at boot.
 *
 * Commands: ai | speak | ring | answer | reject | hangup | media | wait |
 * frame <json> | key | touch <x> <y> | status | mqtt <json> | online |
 * contacts | bridge | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL | quit. key,
 * touch and status drive the live status the boards draw on their screens;
 * mqtt, online, contacts and bridge run the signalling chain in process; the
 * AT lines are the read-only field diagnostics (common/at).
 * tools/run_linux_sample.py and tools/run_win_sample.py build it and check a
 * fixed script. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/app_start.h"
#include "xiaotai/at_diag.h"
#include "xiaotai/desk_assembly.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/mem.h"
#include "../src/desk_console_internal.h"

static void print_line(const char *line, void *ctx)
{
    (void)ctx;
    puts(line);
    fflush(stdout);
}

static bool complete(const xiaotai_app_info_t *info)
{
    return info && info->heading && info->product && info->tier && info->interaction && info->board &&
           info->board_title && info->board_revision && info->chip && info->version;
}

int xiaotai_app_run_console(const xiaotai_app_info_t *info)
{
    if (!complete(info)) {
        puts("启动失败：产品信息不全");
        return 1;
    }
    /* The signalling bridge in process: what it sends is printed
     * ("  [发布] ..."), the device profile carries the build's version and the
     * virtual board's revision. */
    const xiaotai_desk_front_t front = {.say = xiaotai_desk_console_say, .publish = xiaotai_desk_console_publish};
    xiaotai_desk_chat_entry_t chat;
    if (xiaotai_desk_console_contacts() != XIAOTAI_OK) {
        puts("启动失败：信令桥或联系人");
        return 1;
    }
    xiaotai_err_t err = xiaotai_desk_assembly_start(info, &front, &chat);
    if (err != XIAOTAI_OK) {
        /* INVALID_ARG: the bridge refused the device profile. */
        puts(err == XIAOTAI_ERR_INVALID_ARG ? "启动失败：信令桥或联系人" : "启动失败");
        return 1;
    }
    int result = 1;
    if (xiaotai_desk_console_init(print_line, NULL) != XIAOTAI_OK) {
        puts("启动失败");
        goto cleanup;
    }
    /* A virtual board has no parts to probe; its manifest satisfies the
     * product's needs (the generator checks that). One memory stage: the
     * lowest internal free RAM up to here. */
    const xiaotai_desk_console_diag_t diag = {
        .version = info->version, .build = info->build, .board = info->board, .hw_rev = info->board_revision,
        .needs = info->needs, .present = info->needs,
    };
    xiaotai_mem_stats_t internal;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    if (xiaotai_desk_console_diag(&diag) != XIAOTAI_OK ||
        xiaotai_at_diag_mem_stage("framework start", internal.minimum_free) != XIAOTAI_OK) {
        puts("启动失败：诊断控制台");
        goto cleanup;
    }
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", info->product, info->board, info->tier,
           (unsigned)info->needs);
    printf("firmware: %s (build %u), board revision %s\n", info->version, (unsigned)info->build,
           info->board_revision);
    printf("ai chat: %s (profile %s, product %s), %s\n", chat.name, chat.profile, info->interaction, chat.start);
    printf("%s：ai | speak | ring | answer | reject | hangup | media | wait | frame JSON帧 | key | touch X Y | status | "
           "mqtt JSON帧 | online | contacts | bridge | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL | quit\n",
           info->heading);
    static char line[XIAOTAI_DESK_CONSOLE_LINE_MAX + 3];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        printf("> %s\n", line);
        if (!strcmp(line, "quit")) break;
        if (!xiaotai_desk_console_run(line)) puts("  不认识的命令");
    }
    result = 0;
cleanup:
    xiaotai_framework_reset();
    xiaotai_desk_console_deinit();
    if (result == 0) puts("已退出");
    return result;
}
