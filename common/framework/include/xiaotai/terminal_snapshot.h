// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "xiaotai/terminal_network.h"
#include "xiaotai/video_view.h"
#include "xiaotai/monitor_view.h"
#include "xiaotai/terminal_actions.h"

/* The ticket belongs to the snapshot the user actually saw. */
typedef struct {
    uint64_t runtime_epoch, generation, ticket_generation, media_generation;
    unsigned kind, pending;
    char session_id[128];
} XtActionScope;
#define APP_UI_CONTACTS_MAX 48
#define APP_UI_ROOM_MEMBERS_MAX 100
typedef enum { APP_UI_STARTING, APP_UI_OFFLINE, APP_UI_TIME_SYNC,
    APP_UI_CONNECTING, APP_UI_BINDING, APP_UI_ONLINE, APP_UI_ERROR } AppUiPhase;
typedef enum { APP_UI_IDLE, APP_UI_AI, APP_UI_STREAM, APP_UI_CALL,
    APP_UI_WECHAT, APP_UI_ROOM } AppUiSession;
typedef enum { APP_UI_SPEAKER_NONE, APP_UI_SPEAKER_USER,
    APP_UI_SPEAKER_ASSISTANT } AppUiAiSpeaker;
typedef struct {
    int index, wechat, online;
    char name[96];
    char id[96];
} AppUiContact;

/* Product snapshots contain no SDK handles or borrowed protocol objects. */
typedef enum { APP_UI_ROOM_IDLE, APP_UI_ROOM_ASSIGNED, APP_UI_ROOM_CONNECTING,
    APP_UI_ROOM_CONNECTED, APP_UI_ROOM_PAUSED, APP_UI_ROOM_RECOVERING,
    APP_UI_ROOM_PENDING, APP_UI_ROOM_ERROR } AppUiRoomPhase;
typedef struct {
    char id[65], name[96];
    int online, speaking, is_self;
} AppUiRoomMember;
typedef struct {
    uint64_t revision, action_generation;
    AppUiRoomPhase phase;
    int known, assigned, foreground, connected, talking, pending, error_code;
    int total_members, member_count, members_truncated;
    char code[7], status[160], error[160];
    AppUiRoomMember members[APP_UI_ROOM_MEMBERS_MAX];
} AppUiRoomSnapshot;
#define APP_UI_INCOMING_MAX 4
typedef struct {
    XtActionScope scope;
    char peer[96];
    int wechat, video;
} AppRinging;
typedef struct {
    uint64_t revision;
    uint64_t call_generation; /* Same ticket as the standard live UI. */
    unsigned incoming_count;
    AppRinging ringing[APP_UI_INCOMING_MAX];
    AppUiPhase phase;
    AppUiSession session;
    int bound, online, incoming, connected, talking, answering;
    uint64_t book_generation, binding_generation;
    uint64_t media_generation;
    XtActionScope action_scope;
    int microphone_muted, camera_muted;
    int ai_vision_enabled;
    int volume, brightness;
    char status[160], error[160], peer[96];
    char binding_code[17];
    int binding_saving;
    uint32_t binding_ticket; /* nonzero only pending local confirmation */
    int64_t binding_expires;
    char ai_text[512];
    AppUiAiSpeaker ai_speaker;
    uint64_t ai_session_epoch;
    uint64_t contact_owner_epoch;
    AppUiContact contacts[APP_UI_CONTACTS_MAX];
    int contact_count, contacts_loading;
    char room_id[32];
    int room_members;
    AppUiRoomSnapshot room;
    char expression_key[32];
    int expression_variant;
} AppUiSnapshot;
typedef enum {
#define XT_ACTION(tag, name, urgent) APP_UI_ACT_##tag,
    XT_FOR_EACH_ACTION(XT_ACTION)
#undef XT_ACTION
    APP_UI_ACTION_COUNT,
    /* Local admission operations. These never name new framework intents. */
    APP_UI_ACT_QUICK_WECHAT, APP_UI_ACT_EXIT
} AppUiAction;
typedef struct {
    AppUiAction action;
    int index, video, value;
    uint64_t media_generation;
    XtActionScope action_scope;
    uint64_t room_generation;
    uint64_t contact_owner_epoch;
    char expected_room_code[7];
    char text[96], secret[65];
} AppUiRequest;

typedef struct {
    int armed;
    VisionAlarmStatus status;
    unsigned kind;
    char name[96];
} AppVisionAlarmSnapshot;
