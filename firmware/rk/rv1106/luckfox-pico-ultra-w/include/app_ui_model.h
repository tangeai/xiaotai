#ifndef APP_UI_MODEL_H
#define APP_UI_MODEL_H
#include <stdint.h>
#include "device_action_scope.h"
#include "vision_alarm.h"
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
typedef struct {
    uint64_t revision;
    AppUiPhase phase;
    AppUiSession session;
    int bound, online, incoming, connected, talking;
    uint64_t media_generation;
    DeviceActionScope action_scope;
    int microphone_muted, camera_muted;
    int ai_vision_enabled;
    int volume, brightness;
    char status[160], error[160], peer[96];
    char binding_code[16];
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
    APP_UI_ACT_AI_START, APP_UI_ACT_AI_INTERRUPT,
    APP_UI_ACT_ACCEPT, APP_UI_ACT_REJECT, APP_UI_ACT_HANGUP,
    APP_UI_ACT_CONTACTS_REFRESH, APP_UI_ACT_CALL, APP_UI_ACT_WXCALL,
    APP_UI_ACT_ROOM_CREATE, APP_UI_ACT_ROOM_JOIN, APP_UI_ACT_ROOM_LEAVE,
    APP_UI_ACT_PTT_START, APP_UI_ACT_PTT_STOP,
    APP_UI_ACT_VOLUME, APP_UI_ACT_BRIGHTNESS, APP_UI_ACT_RECONNECT,
    APP_UI_ACT_EXPRESSION_SELECT,
    APP_UI_ACT_MICROPHONE_MUTE, APP_UI_ACT_CAMERA_MUTE,
    APP_UI_ACT_AI_VISION,
    APP_UI_ACT_ROOM_SWITCH, APP_UI_ACT_ROOM_REFRESH
} AppUiAction;
typedef struct {
    AppUiAction action;
    int index, video, value;
    uint64_t media_generation;
    DeviceActionScope action_scope;
    uint64_t room_generation;
    uint64_t contact_owner_epoch;
    char expected_room_code[7];
    char text[96], secret[65];
} AppUiRequest;
/* Ordinary UI actions use snapshots and nonblocking commands, never SDK calls. */
void app_ui_snapshot(AppUiSnapshot *out);
int app_ui_submit(const AppUiRequest *request);
/* -ENOENT means a confirmed empty WeChat list. -ENODATA requests a
 * refresh without retaining any intent to dial on a later response. */
int app_model_quick_wechat(uint64_t owner_epoch);
/* Nonblocking page intent. Leaving pauses room media, not cloud membership. */
void app_model_set_room_page_visible(int visible);
/* Dedicated monitoring preference confirmation: success means the choice is
 * durably saved. OFF stops capture before saving; ON saves before capture.
 * This one small-file fsync is synchronous; no SDK calls are made by the UI.
 * -EIO means persistence was not confirmed and the caller must show an error. */
int app_model_set_monitor_enabled(int enabled);
typedef struct {
    int armed;
    VisionAlarmStatus status;
    unsigned kind;
    char name[96];
} AppVisionAlarmSnapshot;
void app_model_vision_enable(int enabled);
void app_model_vision_leave(void);
int app_model_vision_alarm_arm(const char *id, uint64_t contact_owner_epoch);
void app_model_vision_alarm_disarm(void);
void app_model_vision_alarm_snapshot(AppVisionAlarmSnapshot *out);
int app_ui_start(void);
void app_ui_stop(void);
#endif
