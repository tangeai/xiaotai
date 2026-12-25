// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ui_contract.h"

typedef struct {
    uint64_t generation;
    uint8_t action, muted;
} UiStamp;
typedef struct {
    AppUiSnapshot details;
    uint64_t cached_book;
    xiaotai_ui_room_password_t password;
    xiaotai_ui_video_view_t video;
    xiaotai_ui_room_member_t members[APP_UI_ROOM_MEMBERS_MAX];
    uint16_t member_count;
    uint8_t guide;
    xiaotai_ui_network_view_t network;
    xiaotai_ui_diag_view_t diag;
    struct {
        xiaotai_ui_wechat_contact_t contact;
        char id[96]; /* private routing key, never part of a v3 contact */
    } wechat[XT_C_MAX_PEOPLE];
    struct {
        xiaotai_ui_contact_t contact;
        char id[96];
    } devices[XT_C_MAX_PEOPLE];
} UiPublication;

/* The richer touch interface and versioned value API are published under
 * one lock. No references to business-owned state escape to readers. */
const AppUiSnapshot *model_try_read(const UiPublication **shared);
void model_end_read(void);
void ui_publish(UiPublication *shared);
void ui_dispatch(const AppUiRequest *request,const UiStamp *stamp);
void ui_describe(xiaotai_ui_snapshot_t *out);
void ui_call_result(uint64_t ticket,xiaotai_ui_call_reason_t reason);
int intents_versioned(const AppUiRequest *q,UiStamp stamp);
void model_set_output(int percent,bool muted);
