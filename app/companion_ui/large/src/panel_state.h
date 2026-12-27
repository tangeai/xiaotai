// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
/* Renderer-private view models. No application state or public API here. */
#include "xiaotai/ui_contract.h"
#include "panel_network.h"
#include "xiaotai/ui_surface.h"
#include "panel_monitor.h"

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
/* Optional local-display metadata. Names and dial targets are read using
 * ui_contract.h v3. A selection token is local to this binding, never an
 * address or a credential. A long alias only supplements the v3 name. */
typedef struct {
    uint64_t token;
    uint16_t index;
    uint8_t wechat, online;
    char long_alias[96];
} AppUiContactMeta;
typedef struct {
    int online, is_self;
    char long_alias[96];
} AppUiMemberMeta;

/* Product snapshots contain no SDK handles or borrowed protocol objects. */
typedef enum { APP_UI_ROOM_IDLE, APP_UI_ROOM_ASSIGNED, APP_UI_ROOM_CONNECTING,
    APP_UI_ROOM_CONNECTED, APP_UI_ROOM_PAUSED, APP_UI_ROOM_RECOVERING,
    APP_UI_ROOM_PENDING, APP_UI_ROOM_ERROR } AppUiRoomPhase;
typedef struct {
    uint64_t revision, action_generation;
    AppUiRoomPhase phase;
    int known, assigned, foreground, connected, talking, pending, error_code;
    int total_members, member_count, members_truncated;
    char code[7], status[160], error[160];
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
    uint64_t binding_ticket; /* nonzero only pending local confirmation */
    int64_t binding_expires;
    char ai_text[512];
    uint64_t ai_session_epoch;
    uint64_t contact_owner_epoch;
    int contact_count, contacts_loading;
    char room_id[32];
    int room_members;
    AppUiRoomSnapshot room;
    char expression_key[32];
    int expression_variant;
} AppUiSnapshot;

typedef struct {
    int armed;
    VisionAlarmStatus status;
    unsigned kind;
    char name[96];
} AppVisionAlarmSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

/* Optional full-color copy into a renderer-owned surface. The caller sets
 * generation, session and the last sequence. An updated snapshot replaces
 * sequence and visible. The pixels are valid only for this call. */
typedef struct {
    xiaotai_ui_surface_buffer_t buffer;
    AppUiSession session;
    uint64_t generation, sequence;
    bool visible;
} AppUiVideo;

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
    AppUiVideo *video;
} AppUiRead;
int panel_companion_read(const AppUiRead *read);

/* Nonblocking, one row at a time. Retry with the next snapshot on contention
 * or stale generation. Output is untouched on failure. */
xiaotai_err_t panel_contact_meta(uint64_t generation, uint16_t row, AppUiContactMeta *out);
xiaotai_err_t panel_room_member_meta(uint64_t revision, uint16_t index, AppUiMemberMeta *out);

/* Copy one result on the renderer or console thread. No borrowed pointers.
 * A changed binding or result set invalidates the complete previous page.
 * A failed lookup leaves out untouched. */
int panel_recognition_result(uint64_t revision, unsigned index, AppRecognitionResult *out);

/* Query even a hidden network by exact identity. No credentials are returned. */
int panel_network_known(const char *ssid, AppWifiSecurity security);

/* Local-only additions without a v3 representation. Submit on the panel or
 * console owner. Inputs are copied before return. Zero means accepted,
 * -EAGAIN means busy, -ESTALE means select again. No cloud command is sent
 * directly. Standard calls, settings and rooms use xiaotai_ui_post. */
int panel_decide_other_ring(const XtActionScope *shown, bool answer);
/* -ENOENT: confirmed empty. -ENODATA: refresh only, no delayed dial. */
int panel_quick_wechat(uint64_t contact_epoch);
int panel_interrupt(const XtActionScope *shown);
int panel_ai_camera(const XtActionScope *shown, bool active);
/* Set an exact privacy state, as distinct from toggling a call control. */
int panel_set_privacy(const XtActionScope *shown, uint64_t media_generation,
                           bool camera, bool muted);
int panel_expression(const char *key, int variant);
int panel_reconnect(void);
void panel_request_exit(void);

/* Opening an idle online room refreshes assignment only. Hiding the page
 * releases active PTT only. The renderer disconnects the displayed generation
 * separately, without cancelling assignment. Reconnection requires a tap. */
int panel_room_page(bool visible);
int panel_release_ptt(void);
/* A null invite cancels an assignment without a live session. Otherwise
 * move from the given assignment to the supplied room in one operation.
 * The owner compares both the generation and the displayed code. */
int panel_change_assignment(uint64_t generation, const char *code,
                                 const xiaotai_ui_room_invite_t *invite);

/* Only the local provisioning form handles a password. It must erase its
 * own copy after posting. No password is included in a snapshot. */
typedef enum {
    UI_WIFI_SCAN, UI_WIFI_CONNECT, UI_WIFI_SAVED, UI_WIFI_FORGET
} AppWifiOperation;
int panel_provision(AppWifiOperation op, const char *ssid, AppWifiSecurity mode,
                          bool option, const char *password, uint64_t shown);

/* Optional local recognition features. The recipient of an alarm is a row
 * in the displayed WeChat directory, never a caller-supplied address. */
typedef enum {
    UI_MONITOR_VISION, UI_MONITOR_VISION_LEAVE, UI_MONITOR_ALARM_DISARM,
    UI_MONITOR_SOUND, UI_MONITOR_COOLDOWN, UI_MONITOR_SPEECH, UI_MONITOR_REPLAY,
    UI_MONITOR_STOP_SPEECH, UI_MONITOR_RECOGNITION_PAGE, UI_MONITOR_RECOGNITION_REFRESH,
    UI_MONITOR_WAKEWORD
} AppMonitorControl;
int panel_monitor(AppMonitorControl control, int value);
int panel_replay_result(uint64_t revision, uint16_t row);
int panel_arm_alarm(int index, uint64_t contact_epoch, uint64_t generation);

#ifdef __cplusplus
}
#endif
