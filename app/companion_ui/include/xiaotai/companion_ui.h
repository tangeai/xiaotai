// SPDX-License-Identifier: MIT
#pragma once
/* Layer-1 pure C11 stateless companion UI projector.
 *
 * Projects read-only ui_contract.h v3 snapshots and revision-gated subviews
 * into xiaotai/view.h templates (rendered by app/ui_core + app/ui_themes) and
 * maps touch, navigation, and 3.0 three-channel physical key gestures back to
 * ui_contract.h actions. Holds no authoritative business state.
 *
 * When config.full_ui_capable is false, xiaotai_companion_ui_app() delegates
 * directly to app/status_panel (via xiaotai_live_ui_app()) so minimal or
 * low-resource targets retain full fallback coverage. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    XIAOTAI_COMPANION_PAGE_AUTO = 0,     /* snapshot-driven priority page */
    XIAOTAI_COMPANION_PAGE_HOME,         /* idle standby face / home */
    XIAOTAI_COMPANION_PAGE_MENU,         /* top-level feature menu */
    XIAOTAI_COMPANION_PAGE_CONTACTS,     /* WeChat multi-contact + device book */
    XIAOTAI_COMPANION_PAGE_RECENT_CALLS, /* recent call history */
    XIAOTAI_COMPANION_PAGE_ROOM_MENU,    /* group intercom entry */
    XIAOTAI_COMPANION_PAGE_ROOM_INVITE,  /* 6-digit code + optional 4-digit password */
    XIAOTAI_COMPANION_PAGE_SETTINGS,     /* device settings + reprovision + reset */
    XIAOTAI_COMPANION_PAGE_NETWORK,      /* Wi-Fi / IP / MAC / cloud info */
    XIAOTAI_COMPANION_PAGE_DIAG          /* firmware / memory / runtime diagnostics */
} xiaotai_companion_ui_page_t;

typedef enum {
    XIAOTAI_COMPANION_GROUP_STARTUP_BIND = 1, /* startup / idle / provisioning / bind */
    XIAOTAI_COMPANION_GROUP_AI_CHAT,          /* AI conversation */
    XIAOTAI_COMPANION_GROUP_CALL,             /* WeChat & device 1:1 calls / contacts */
    XIAOTAI_COMPANION_GROUP_ROOM,             /* group intercom room */
    XIAOTAI_COMPANION_GROUP_LIVE_VIEW,        /* H5 live view & talkback */
    XIAOTAI_COMPANION_GROUP_SETTINGS,         /* settings + reprovision + reset */
    XIAOTAI_COMPANION_GROUP_NET_DIAG          /* network & diagnostics */
} xiaotai_companion_ui_group_t;

typedef struct {
    uint8_t display;         /* display index; 0 for primary */
    bool full_ui_capable;    /* false -> delegate to app/status_panel fallback */
    bool has_touch;          /* false with declared_keys != 0 keeps call/room enabled */
    uint32_t declared_keys;  /* XIAOTAI_LIVE_KEY_* bitmask for board's physical keys */
    const char *bind_url;    /* optional display URL (default "https://xiaotai.chat") */
    const char *wechat_qr;   /* optional QR payload for WeChat mini-program guidance */
} xiaotai_companion_ui_config_t;

typedef struct {
    bool initialized;
    bool using_status_panel;
    bool has_touch;
    uint8_t active_page;     /* xiaotai_companion_ui_page_t */
    uint8_t active_group;    /* xiaotai_companion_ui_group_t */
    char page_id[32];
    char overlay_id[32];
    uint64_t last_snapshot_rev;
    uint64_t settings_rev;
    uint64_t network_rev;
    uint64_t diag_rev;
    uint64_t wechat_contacts_rev;
    uint64_t recent_calls_rev;
    uint32_t settings_fetches;
    uint32_t network_fetches;
    uint32_t diag_fetches;
    uint32_t wechat_contacts_fetches;
    uint32_t recent_calls_fetches;
    uint32_t projections;
} xiaotai_companion_ui_info_t;

/* Pure decision helper: returns true when config selects status_panel fallback. */
bool xiaotai_companion_ui_should_use_status_panel(const xiaotai_companion_ui_config_t *config);

/* [glue, init] Configure projector before framework start. Passing NULL resets
 * to defaults (full_ui_capable = true, has_touch = true, display = 0). */
xiaotai_err_t xiaotai_companion_ui_configure(const xiaotai_companion_ui_config_t *config);

/* [glue] Optional exclusive RGB565 display. Configure first, then install
 * before selecting xiaotai_companion_ui_app in live options. Include the UI
 * engine and matching theme modules. Copies both tables. Callback contexts
 * must live through uninstall. A NULL video source disables video.
 * After framework shutdown (also on startup failure), uninstall stops the
 * UI engine, clears its registrations and resets the projector. */
xiaotai_err_t xiaotai_companion_ui_install(const xiaotai_live_display_t *display,
                                          const xiaotai_live_video_source_t *video);
void xiaotai_companion_ui_uninstall(void);

/* [glue, init] Produce the framework application descriptor. When configured
 * with full_ui_capable == false, delegates directly to xiaotai_live_ui_app()
 * in app/status_panel so minimal screens keep full fallback behavior. */
xiaotai_err_t xiaotai_companion_ui_app(xiaotai_application_t *out);

/* [owner] Pull latest ui_contract.h snapshot, refresh any revision-changed
 * on-demand subviews needed by the active page, and project to xiaotai_view_show(). */
xiaotai_err_t xiaotai_companion_ui_sync(void);

/* [owner] Feed 3.0 three-channel physical key edges through shared key_gesture
 * engine and dispatch resulting ui_contract.h actions or UI navigation intents. */
xiaotai_err_t xiaotai_companion_ui_poll_keys(uint32_t raw_keys, uint32_t now_ms, size_t *out_actions);

/* [owner] Switch user-navigated subpage and immediately re-project. */
xiaotai_err_t xiaotai_companion_ui_navigate(xiaotai_companion_ui_page_t page);

/* [any] Thread-safe read-only inspection of projector state and revision caches. */
xiaotai_err_t xiaotai_companion_ui_inspect(xiaotai_companion_ui_info_t *out);

/* Host tests: clear projector state, caches, and configuration. */
void xiaotai_companion_ui_reset(void);

#ifdef __cplusplus
}
#endif
