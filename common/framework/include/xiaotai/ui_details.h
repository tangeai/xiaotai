// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
/* Additional local panel data for multi-ring selection, full-length captions,
 * room rosters and optional monitoring. Embed the actual v3 hot state and
 * settings so display and owner use the same generations and values. */
#include "xiaotai/ui_contract.h"
#include "xiaotai/provisioning_types.h"
#include "xiaotai/video_view.h"
#include "xiaotai/monitor_view.h"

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
    xiaotai_ui_snapshot_t live;
    xiaotai_ui_settings_view_t settings;
    unsigned incoming_count;
    AppRinging ringing[APP_UI_INCOMING_MAX];
    AppUiPhase phase;
    AppUiSession session;
    int bound, incoming, connected, talking, answering;
    uint64_t media_generation;
    XtActionScope action_scope;
    int microphone_muted, camera_muted;
    int ai_vision_enabled;
    char status[160], error[160], peer[96];
    int binding_saving;
    uint32_t binding_ticket; /* nonzero only pending local confirmation */
    int64_t binding_expires;
    char ai_text[512];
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
    APP_UI_ACT_AI_START,
    APP_UI_ACT_AI_INTERRUPT,
    APP_UI_ACT_ACCEPT,
    APP_UI_ACT_REJECT,
    APP_UI_ACT_HANGUP,
    APP_UI_ACT_CONTACTS_REFRESH,
    APP_UI_ACT_CALL,
    APP_UI_ACT_WXCALL,
    APP_UI_ACT_ROOM_CREATE,
    APP_UI_ACT_ROOM_JOIN,
    APP_UI_ACT_ROOM_LEAVE,
    APP_UI_ACT_PTT_START,
    APP_UI_ACT_PTT_STOP,
    APP_UI_ACT_VOLUME,
    APP_UI_ACT_BRIGHTNESS,
    APP_UI_ACT_RECONNECT,
    APP_UI_ACT_EXPRESSION_SELECT,
    APP_UI_ACT_MICROPHONE_MUTE,
    APP_UI_ACT_CAMERA_MUTE,
    APP_UI_ACT_AI_VISION,
    APP_UI_ACT_ROOM_SWITCH,
    APP_UI_ACT_ROOM_REFRESH,
    APP_UI_ACT_VISION,
    APP_UI_ACT_VISION_LEAVE,
    APP_UI_ACT_ALARM_ARM,
    APP_UI_ACT_ALARM_DISARM,
    APP_UI_ACT_SOUND,
    APP_UI_ACT_COOLDOWN,
    APP_UI_ACT_SPEECH,
    APP_UI_ACT_REPLAY,
    APP_UI_ACT_STOP_SPEECH,
    APP_UI_ACT_RECOGNITION_PAGE,
    APP_UI_ACT_RECOGNITION_REFRESH,
    APP_UI_ACT_WAKEWORD,
    APP_UI_ACT_ROOM_PAGE,
    APP_UI_ACT_WIFI_SCAN,
    APP_UI_ACT_WIFI_CONNECT,
    APP_UI_ACT_WIFI_SAVED,
    APP_UI_ACT_WIFI_FORGET,
    APP_UI_ACT_BIND_CONFIRM,
    APP_UI_ACT_BIND_DECLINE,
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

#ifdef __cplusplus
extern "C" {
#endif

/* Extension to ui_contract.h for full-panel fields only. All non-null
 * destinations receive copies. No pointer is retained. Each publisher is
 * sampled once, without holding another publisher's lock. Request unrelated
 * services separately when their availability matters. */
typedef struct {
    AppUiSnapshot *state;
    AppVisionAlarmSnapshot *alarm;
    AppRecognitionSnapshot *recognition;
    AppWakewordSnapshot *wake;
    VisionMonitorSnapshot *vision;
    AppNetworkSnapshot *network;
} AppUiRead;
int xiaotai_ui_companion_read(const AppUiRead *read);

/* Query even a hidden network by exact identity. No credentials are returned. */
int xiaotai_ui_network_known(const char *ssid, AppWifiSecurity security);

/* Submit one local extension with the ticket the user saw. Storage is
 * borrowed until return. Quick WeChat returns -ENOENT for confirmed empty,
 * -ENODATA for refresh without a future dial. Hiding the room page pauses
 * media without leaving. Releasing PTT is unconditional under backpressure. */
int xiaotai_ui_companion_post(const AppUiRequest *request);

#ifdef __cplusplus
}
#endif
