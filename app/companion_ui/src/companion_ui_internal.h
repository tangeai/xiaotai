// SPDX-License-Identifier: MIT
#pragma once
/* Private internal header shared exclusively among app/companion_ui sources.
 * Strictly Layer-1: consumes only ui_contract.h, view.h, framework.h, ui.h,
 * key_gesture.h, live_types.h, and standard C11 headers. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../ui_core/transient_notice.h"
#include "companion_actions.h"
#include "companion_modes.h"
#include "companion_ota.h"
#include "companion_room_input.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/framework.h"
#include "xiaotai/key_gesture.h"
#include "xiaotai/live_types.h"
#include "xiaotai/port/err.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/view.h"
#if XIAOTAI_ENABLE_LUA_UI
#include "companion_lua_host.h"
#else
static inline xiaotai_err_t companion_lua_host_init(void) { return XIAOTAI_OK; }
static inline bool companion_lua_host_project_if_active(void *state) { (void)state; return false; }
static inline bool companion_lua_host_dispatch_key(const xiaotai_key_gesture_event_t *ev) { (void)ev; return false; }
static inline bool companion_lua_host_poll_rescue(void *state, uint32_t raw_keys, uint32_t now_ms)
{
    (void)state; (void)raw_keys; (void)now_ms;
    return false;
}
static inline void companion_lua_host_reset(void) {}
#endif

#define COMPANION_TAG "companion_ui"
/* Leave room for full UTF-8 names and navigation in the small display arena. */
#define COMPANION_CONTACT_PAGE_SIZE 6U
#define COMPANION_MAX_RECENT 16U

/* The upright touch layout with room for the shared LCD home and clock. */
static inline bool companion_portrait_home(uint16_t width, uint16_t height)
{
    return width == 368U && height == 448U;
}

/* Nonnegative int32_t view values. Dial: 26-bit serial + 5-bit cache
 * index (local to the visible page). Call: 31-bit local serial, never a
 * truncated generation. Zero is inert, including missing intent args. */
#define COMP_DIAL_ROWS 32U
#define COMP_DIAL_SERIAL_MAX ((uint32_t)INT32_MAX / COMP_DIAL_ROWS)
_Static_assert(COMPANION_CONTACT_PAGE_SIZE <= COMP_DIAL_ROWS && COMPANION_MAX_RECENT <= COMP_DIAL_ROWS,
               "dial rows must fit in five bits");

static inline int32_t companion_ticket_value(uint32_t ticket)
{
    return ticket <= (uint32_t)INT32_MAX ? (int32_t)ticket : 0;
}

static inline int32_t companion_dial_value(uint32_t serial, uint32_t row)
{
    if (!serial || serial > COMP_DIAL_SERIAL_MAX || row >= COMP_DIAL_ROWS) return 0;
    return companion_ticket_value(serial * COMP_DIAL_ROWS + row);
}

#define COMPANION_MAX_ROOM_MEMBERS 32U
#define COMPANION_ROOM_PAGE_SIZE 3U
#define COMPANION_WECHAT_QR_DEFAULT "https://mp.weixin.qq.com/a/~qe5WPpw0XeKHTgYHErGQtw~~"

/* Intent namespace owned by companion_ui. */
#define COMP_INTENT_AI_START            "companion.ai.start"
#define COMP_INTENT_AI_INTERRUPT        "companion.ai.interrupt"
#define COMP_INTENT_AI_STOP             "companion.ai.stop"
#define COMP_INTENT_ABOUT "companion.nav.about"
#define COMP_INTENT_UPGRADE "companion.ota.submit"
#define COMP_INTENT_FACES "companion.nav.faces"
#define COMP_INTENT_PREVIEW "companion.face.preview"
#define COMP_INTENT_APPLY "companion.face.apply"
#define COMP_INTENT_CLOCK "companion.nav.clock"
#define COMP_INTENT_NAV_HOME            "companion.nav.home"
#define COMP_INTENT_NAV_MENU            "companion.nav.menu"
#define COMP_INTENT_NAV_CONTACTS        "companion.nav.contacts"
#define COMP_INTENT_NAV_RECENT          "companion.nav.recent"
#define COMP_INTENT_NAV_ROOM_MENU       "companion.nav.room_menu"
#define COMP_INTENT_NAV_ROOM_INVITE     "companion.nav.room_invite"
#define COMP_INTENT_NAV_SETTINGS        "companion.nav.settings"
#define COMP_INTENT_NAV_NETWORK         "companion.nav.network"
#define COMP_INTENT_NAV_DIAG            "companion.nav.diag"
#define COMP_INTENT_NAV_BACK            "companion.nav.back"
#define COMP_INTENT_CALL_WECHAT         "companion.call.wechat"
#define COMP_INTENT_CALL_DEVICE         "companion.call.device"
#define COMP_INTENT_CALL_REDIAL         "companion.call.redial"
#define COMP_INTENT_CALL_WECHAT_GUIDE   "companion.call.wx_guide"
#define COMP_INTENT_CALL_ANSWER         "companion.call.answer"
#define COMP_INTENT_CALL_REJECT         "companion.call.reject"
#define COMP_INTENT_CALL_HANGUP         "companion.call.hangup"
#define COMP_INTENT_CALL_MIC_TOGGLE     "companion.call.mic_toggle"
#define COMP_INTENT_CALL_CAM_TOGGLE     "companion.call.cam_toggle"
#define COMP_INTENT_CALL_ROTATE         "companion.call.rotate"
#define COMP_INTENT_CONTACTS_PREV       "companion.contacts.prev"
#define COMP_INTENT_CONTACTS_NEXT       "companion.contacts.next"
#define COMP_INTENT_CONTACTS_REFRESH    "companion.contacts.refresh"
#define COMP_INTENT_ROOM_CREATE_OPEN    "companion.room.create_open"
#define COMP_INTENT_ROOM_CREATE_PROT    "companion.room.create_prot"
#define COMP_INTENT_ROOM_JOIN_ASSIGNED  "companion.room.join_assigned"
#define COMP_INTENT_ROOM_INVITE_CODE    "companion.room.invite_code"
#define COMP_INTENT_ROOM_INVITE_PASS    "companion.room.invite_pass"
#define COMP_INTENT_ROOM_INVITE_SUBMIT  "companion.room.invite_submit"
#define COMP_INTENT_ROOM_PTT            "companion.room.ptt"
#define COMP_INTENT_ROOM_PREV "companion.room.prev"
#define COMP_INTENT_ROOM_KEY "companion.room.key"
#define COMP_INTENT_ROOM_PAGE_NEXT      "companion.room.page_next"
#define COMP_INTENT_ROOM_DISCONNECT     "companion.room.disconnect"
#define COMP_INTENT_ROOM_LEAVE_ASK      "companion.room.leave_ask"
#define COMP_INTENT_ROOM_LEAVE_CONFIRM  "companion.room.leave_confirm"
#define COMP_INTENT_DETAIL_AUDIO        "companion.detail.audio"
#define COMP_INTENT_DETAIL_VIDEO        "companion.detail.video"
#define COMP_INTENT_CALL_QUICK          "companion.call.quick"
#define COMP_INTENT_VIEW_TB_STOP        "companion.view.tb_stop"
#define COMP_INTENT_VIEW_CLOSE          "companion.view.close"
#define COMP_INTENT_BIND_REPLAY         "companion.bind.replay"
#define COMP_INTENT_BIND_CONFIRM        "companion.bind.confirm"
#define COMP_INTENT_BIND_RETRY          "companion.bind.retry"
#define COMP_INTENT_BIND_CANCEL         "companion.bind.cancel"
#define COMP_INTENT_BIND_QR_TOGGLE      "companion.bind.qr_toggle"
#define COMP_INTENT_SETTING_VOLUME      "companion.set.volume"
#define COMP_INTENT_SETTING_SPEAKER     "companion.set.speaker"
#define COMP_INTENT_SETTING_MIC         "companion.set.mic"
#define COMP_INTENT_SETTING_MIC_SENS    "companion.set.mic_sens"
#define COMP_INTENT_SETTING_VOICE_GUIDE "companion.set.voice_guide"
#define COMP_INTENT_SETTING_VOICE_WAKE  "companion.set.voice_wake"
#define COMP_INTENT_SETTING_BRIGHTNESS  "companion.set.brightness"
#define COMP_INTENT_SETTING_AUTO_SLEEP  "companion.set.auto_sleep"
#define COMP_INTENT_SETTING_ACK_TONE    "companion.set.ack_tone"
#define COMP_INTENT_SETTING_AI_VISION   "companion.set.ai_vision"
#define COMP_INTENT_SYS_REPROVISION_ASK "companion.sys.reprov_ask"
#define COMP_INTENT_SYS_REPROVISION_GO  "companion.sys.reprov_go"
#define COMP_INTENT_SYS_RESET_ASK       "companion.sys.reset_ask"
#define COMP_INTENT_SYS_RESET_GO        "companion.sys.reset_go"
#define COMP_INTENT_OVERLAY_DISMISS     "companion.overlay.dismiss"

typedef enum {
    COMP_OVERLAY_NONE = 0,
    COMP_OVERLAY_ROOM_LEAVE,
    COMP_OVERLAY_REPROVISION,
    COMP_OVERLAY_FACTORY_RESET,
    COMP_OVERLAY_CONTACT,
    COMP_OVERLAY_WECHAT_OPEN,
    COMP_OVERLAY_WECHAT_GUIDE,
    COMP_OVERLAY_WECHAT_WAITING
} companion_overlay_kind_t;

typedef struct {
    char name[sizeof(((xiaotai_ui_contact_t *)0)->name)];
    uint16_t index; /* channel-local index in the book, never a ticket row */
    bool wechat;
    uint8_t dir;
    companion_presence_t presence;
} companion_contact_t;

typedef struct {
    companion_contact_t rows[COMPANION_CONTACT_PAGE_SIZE];
    uint32_t offset, total; /* combined counts can exceed UINT16_MAX */
    uint16_t count;
    uint64_t generation, revision;
} companion_contacts_t;

typedef struct {
    xiaotai_companion_ui_config_t cfg;
    char bind_url[96];
#if XIAOTAI_FEATURE_WECHAT
    char wechat_qr[96];
#endif
    bool configured;
    bool started;
    bool using_status_panel;

    /* Owner-only transient UI navigation state (never authoritative business state). */
    xiaotai_companion_ui_page_t user_page;
    companion_overlay_kind_t overlay;
#if COMPANION_PHONE
    uint16_t detail_row;
    uint8_t detail_channel;
    bool detail_id_valid, detail_pending;
    xiaotai_ui_contact_id_t detail_id;
    uint32_t dial_serial;
    uint32_t quick_ticket;
    uint64_t quick_book_gen, quick_revision;
    uint64_t notified_call_gen;
    uint32_t call_ticket;
    uint64_t projected_call_gen;
#endif
    enum { MENU_ROOT, MENU_ABOUT, MENU_FACES, MENU_PREVIEW } menu;
    uint8_t face, ota_action;
    uint32_t ota_ticket;
    uint64_t ota_generation, ota_revision;
    uint32_t bind_ticket, system_ticket;
    bool bind_show_qr;
#if XIAOTAI_FEATURE_ROOM
    uint64_t ptt_generation;
    uint32_t ptt_tail_timer;
    bool listen_pending;
#endif
    xiaotai_ui_pointer_sample_t touch_origin;
    struct {
        uint64_t generation;
        uint32_t key, gone_ms;
        bool ai, gone;
        xiaotai_ui_pointer_sample_t touch;
    } ended;
    enum { HOME_FACE, HOME_CLOCK } home;
#if XIAOTAI_FEATURE_ROOM
    uint32_t room_ticket;
    char projected_room_code[sizeof(((xiaotai_ui_snapshot_t *)0)->room_code)];
    uint16_t room_page_offset;
    uint64_t room_page_gen;
#endif
    companion_room_input_t room_input;
    char invite_code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
    char invite_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];

    /* Latest snapshot + revision-gated on-demand subview caches (owner-only). */
    xiaotai_ui_snapshot_t snap;
    bool has_snap;
#if XIAOTAI_FEATURE_AI_TALK
    ui_transient_notice_t ai_notice;
#endif

    xiaotai_ui_settings_view_t settings_cache;
    uint64_t settings_rev;
    uint32_t settings_fetches;

    xiaotai_ui_network_view_t network_cache;
    uint64_t network_rev;
    uint32_t network_fetches;

    xiaotai_ui_diag_view_t diag_cache;
    uint64_t diag_rev;
    uint32_t diag_fetches;

#if COMPANION_PHONE
    companion_contacts_t contacts;
    uint32_t wechat_contacts_fetches;

    xiaotai_ui_recent_call_t recent_cache[COMPANION_MAX_RECENT];
    uint16_t recent_cache_count;
    uint64_t recent_calls_rev;
    uint64_t recent_book_gen;
    uint32_t recent_calls_fetches;
#endif

#if XIAOTAI_FEATURE_ROOM
    xiaotai_ui_room_member_t member_cache[COMPANION_MAX_ROOM_MEMBERS];
    uint16_t member_cache_count;
    uint64_t member_cache_rev;
#endif

    /* Shared 3.0 three-channel physical key gesture state (owner-only). */
    xiaotai_key_gesture_state_t key_state;

    /* Last projected identifiers & telemetry (mirrored under leaf lock). */
    uint8_t active_page;
    uint8_t active_group;
    char page_id[32];
    char overlay_id[32];
    uint32_t projections;
} companion_ui_state_t;

companion_ui_state_t *companion_ui_state(void);

#if XIAOTAI_FEATURE_AI_TALK
#define COMP_AI_NOTICE_ID "ai.start.error"
void companion_update_ai_notice(companion_ui_state_t *st, uint32_t now);
void companion_dismiss_ai_notice(companion_ui_state_t *st);
#endif

/* Keep the guard through asynchronous teardown, but never block a new caller. */
static inline bool companion_guard_touch(const companion_ui_state_t *st, uint32_t now)
{
    const bool new_call = st->snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                          (st->ended.ai || st->snap.call.generation != st->ended.generation);
    return st->ended.generation && !st->ended.key && !new_call &&
           (!st->ended.gone || now - st->ended.gone_ms < XIAOTAI_KEY_DOUBLE_WINDOW_MS);
}

/* Helpers in companion_ui.c */
void companion_copy(char *dst, size_t cap, const char *src);
const char *companion_emotion_name(uint8_t index);
void companion_ensure_settings_cache(companion_ui_state_t *st);
void companion_ensure_network_cache(companion_ui_state_t *st);
void companion_ensure_diag_cache(companion_ui_state_t *st);
bool companion_current_contacts(const companion_ui_state_t *st);
bool companion_ensure_contacts_cache(companion_ui_state_t *st, uint32_t position);
void companion_ensure_recent_cache(companion_ui_state_t *st);
void companion_ensure_members_cache(companion_ui_state_t *st);
void companion_show_view(companion_ui_state_t *st, const xiaotai_view_t *view,
                         xiaotai_companion_ui_group_t group);
void companion_show_overlay(companion_ui_state_t *st, const xiaotai_view_t *view);
void companion_dismiss_overlay(companion_ui_state_t *st);

static inline bool companion_wide_layout(const xiaotai_ui_info_t *display)
{
    return display->width > display->height || !strcmp(display->theme, "lcd480-square");
}

/* Page-group projectors (zero heap, owner-serialized static staging). */
void companion_project_provisioning(companion_ui_state_t *st);
void companion_project_binding(companion_ui_state_t *st);
void companion_apply_clock_policy(void);
void companion_project_home(companion_ui_state_t *st);
void companion_project_menu(companion_ui_state_t *st);
void companion_project_ai_talk(companion_ui_state_t *st);

void companion_reset_contacts(companion_ui_state_t *st);
void companion_open_wechat_guide(companion_ui_state_t *st);
bool companion_quick_call(companion_ui_state_t *st);
bool companion_detail_intent(const char *intent);
bool companion_contact_intent(companion_ui_state_t *st, const char *intent, const xiaotai_args_t *args);
void companion_clear_detail(companion_ui_state_t *st);
bool companion_detail_retryable(const companion_ui_state_t *st);
xiaotai_err_t companion_refresh_detail(companion_ui_state_t *st);
void companion_project_detail(companion_ui_state_t *st);
void companion_project_contacts(companion_ui_state_t *st);
void companion_project_recent_calls(companion_ui_state_t *st);
void companion_project_call(companion_ui_state_t *st, bool as_overlay);
void companion_project_room_menu(companion_ui_state_t *st);
void companion_project_room_invite(companion_ui_state_t *st);
void companion_project_room_active(companion_ui_state_t *st);
void companion_project_live_view(companion_ui_state_t *st);

xiaotai_err_t companion_register_wechat_code(const companion_ui_state_t *st);
void companion_project_settings(companion_ui_state_t *st);
void companion_project_network(companion_ui_state_t *st);
void companion_project_diag(companion_ui_state_t *st);
void companion_project_confirm_overlay(companion_ui_state_t *st);

xiaotai_err_t companion_ui_install(const xiaotai_live_display_t *display,
                                   const xiaotai_live_video_source_t *video,
                                   const xiaotai_ui_surface_accel_t *accel, void *accel_ctx);
xiaotai_err_t companion_live_install(const xiaotai_live_display_t *display,
                                     const xiaotai_live_video_source_t *video, bool touch,
                                     const xiaotai_ui_surface_accel_t *accel, void *accel_ctx);
/* Serialized with panel install and framework startup on the glue task.
 * Standalone companion displays have no live provider binding. */
typedef enum { COMPANION_UNBOUND, COMPANION_BOUND, COMPANION_FACTORY_CALLED } companion_binding_t;
extern companion_binding_t companion_binding;

bool companion_live_installed(void);
bool companion_video_available(void);
void companion_live_start(void);
void companion_retry_listen(void);
void companion_retry_contacts(void);
void companion_live_foreground(bool active);
void companion_live_sync(const xiaotai_ui_snapshot_t *snap);

void companion_project_extra(companion_ui_state_t *st);
