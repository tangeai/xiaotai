// SPDX-License-Identifier: MIT
#pragma once
#include "companion_actions.h"
#include <stdbool.h>
#include <stdio.h>

static inline bool companion_ota_read(xiaotai_ui_ota_snapshot_t *ota)
{
    *ota = (xiaotai_ui_ota_snapshot_t){.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof(*ota)};
    return xiaotai_ui_ota_snapshot(ota) == XIAOTAI_OK && ota->revision && ota->generation;
}

static inline uint8_t companion_ota_action(const xiaotai_ui_ota_snapshot_t *ota)
{
    uint8_t action;
    switch (ota->stage) {
    case XIAOTAI_UI_OTA_IDLE:
    case XIAOTAI_UI_OTA_NO_UPDATE:
    case XIAOTAI_UI_OTA_CANCELLED:
    case XIAOTAI_UI_OTA_CONFIRMED: action = XIAOTAI_UI_OTA_CHECK; break;
    case XIAOTAI_UI_OTA_AVAILABLE:
        if (!ota->candidate_version[0]) return 0;
        action = XIAOTAI_UI_OTA_CONFIRM_INSTALL;
        break;
    case XIAOTAI_UI_OTA_DOWNLOADING: action = XIAOTAI_UI_OTA_CANCEL; break;
    case XIAOTAI_UI_OTA_FAILED: action = XIAOTAI_UI_OTA_RECHECK; break;
    default: return 0;
    }
    return (ota->actions & (UINT64_C(1) << action)) ? action : 0;
}

static inline const char *companion_ota_label(uint8_t action)
{
    switch (action) {
    case XIAOTAI_UI_OTA_CHECK: return "检查更新";
    case XIAOTAI_UI_OTA_CONFIRM_INSTALL: return "确认安装";
    case XIAOTAI_UI_OTA_CANCEL: return "取消下载";
    case XIAOTAI_UI_OTA_RECHECK: return "重新检查";
    default: return NULL;
    }
}

static inline void companion_ota_text(const xiaotai_ui_ota_snapshot_t *ota, char *text, size_t size)
{
    static const char *const stages[] = {
        "待检查", "检查中", "已是最新版本", "发现新版本", "准备中", "下载中", "校验中",
        "安装中", "等待重启", "试运行中", "升级成功", "已取消", "升级失败"
    };
    static const char *const failures[] = {
        "升级失败", "设备暂忙", "网络断开", "数据不符", "请求超时", "传输失败", "写入失败",
        "校验失败", "安装失败", "重启失败", "已回退"
    };
    const char *status = ota->stage < sizeof stages / sizeof *stages ? stages[ota->stage] : "状态未知";
    if (ota->stage == XIAOTAI_UI_OTA_FAILED && ota->failure < sizeof failures / sizeof *failures)
        status = failures[ota->failure];
    char percent[12] = "";
    if (ota->stage == XIAOTAI_UI_OTA_DOWNLOADING)
        snprintf(percent, sizeof percent, " %u%%", (unsigned)ota->progress_percent);
    snprintf(text, size, "当前版本 %.23s\n%s%s%s%.23s", ota->current_version[0] ? ota->current_version : "--",
             status, percent, ota->candidate_version[0] ? "\n目标版本 " : "", ota->candidate_version);
}

static inline bool companion_ota_submit(uint64_t generation, uint8_t action)
{
    xiaotai_ui_ota_snapshot_t now;
    return action && companion_ota_read(&now) && now.generation == generation &&
           companion_ota_action(&now) == action && companion_post_action(action, generation, 0, 0, NULL) == XIAOTAI_OK;
}
