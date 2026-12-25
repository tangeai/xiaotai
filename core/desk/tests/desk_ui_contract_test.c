// SPDX-License-Identifier: MIT
/* Compile only, with the framework's and the port's public headers and no
 * header of ②: the contract stands alone in C11 and C++17. */
#include "xiaotai/desk_ui_contract.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif

CHECK(XIAOTAI_DESK_UI_CONTRACT_VERSION == 1 && XIAOTAI_DESK_UI_CONTRACT_MINOR == 0 &&
      XIAOTAI_DESK_UI_CONTRACT_PATCH == 0, "version");
CHECK(XIAOTAI_DESK_PARTS == 5 && XIAOTAI_DESK_PART_ABSENT == 3, "parts");
CHECK(sizeof(xiaotai_desk_status_line_t) == XIAOTAI_DESK_STATUS_LINE_MAX + 1U, "a line and its tone");
CHECK(XIAOTAI_DESK_TONE_TITLE == 0 && XIAOTAI_DESK_TONE_QUIET == 4, "tones");
CHECK(sizeof(((xiaotai_desk_status_t *)0)->ai_text) == 97, "the last sentence");

/* Both macros are string literals of the names the bridge follows. */
CHECK(sizeof("" XIAOTAI_BRIDGE_EVENT_FRAME) == sizeof("presence.frame"), "frame event");
CHECK(sizeof("" XIAOTAI_BRIDGE_EVENT_CHANGED) == sizeof("presence.changed"), "changed event");

/* The fields the front ends read, by width: a renamed or narrowed one fails. */
#define WIDTH(type, field, bytes) CHECK(sizeof(((type *)0)->field) == (bytes), #type "." #field)
WIDTH(xiaotai_desk_status_t, call, 1);
WIDTH(xiaotai_desk_status_t, ai, 1);
WIDTH(xiaotai_desk_status_t, intercom, 1);
WIDTH(xiaotai_desk_ui_names_t, activity, sizeof(const char *));
WIDTH(xiaotai_desk_ui_names_t, call, sizeof(const char *));
WIDTH(xiaotai_desk_ui_names_t, ai, sizeof(const char *));
WIDTH(xiaotai_desk_ui_names_t, intercom, sizeof(const char *));
WIDTH(xiaotai_bridge_stats_t, frames_in, 4);
WIDTH(xiaotai_bridge_stats_t, frames_refused, 4);
WIDTH(xiaotai_bridge_stats_t, frames_out, 4);
WIDTH(xiaotai_bridge_stats_t, profiles, 4);
WIDTH(xiaotai_bridge_stats_t, send_failures, 4);
WIDTH(xiaotai_desk_ui_contacts_t, total, 2);
WIDTH(xiaotai_desk_ui_contacts_t, device, 2);
WIDTH(xiaotai_desk_ui_contacts_t, wechat, 2);
WIDTH(xiaotai_desk_ui_api_config_t, device_base, sizeof(const char *));
WIDTH(xiaotai_desk_ui_api_config_t, call_base, sizeof(const char *));
WIDTH(xiaotai_desk_ui_api_config_t, version, sizeof(const char *));
WIDTH(xiaotai_desk_ui_api_config_t, chip, sizeof(const char *));
WIDTH(xiaotai_desk_ui_api_config_t, board, sizeof(const char *));
WIDTH(xiaotai_desk_ui_api_report_t, demo_code, 4);
WIDTH(xiaotai_desk_ui_api_report_t, bind_reports, 1);
WIDTH(xiaotai_desk_ui_api_report_t, faults_safe, 1);
WIDTH(xiaotai_desk_ui_api_report_t, faults_total, 1);
WIDTH(xiaotai_desk_ui_api_report_t, requests, 4);
WIDTH(xiaotai_desk_ui_api_report_t, refused, 4);

/* Require declarations from the header before checking their C signatures. */
#define DECLARED(fn) CHECK(sizeof(&(fn)) > 0, #fn)
DECLARED(xiaotai_desk_status_get);
DECLARED(xiaotai_desk_part_name);
DECLARED(xiaotai_desk_ui_names);
DECLARED(xiaotai_desk_status_lines);
DECLARED(xiaotai_desk_report_key);
DECLARED(xiaotai_desk_report_touch);
DECLARED(xiaotai_desk_frame);
DECLARED(xiaotai_bridge_stats);
DECLARED(xiaotai_desk_ui_sample_contacts);
DECLARED(xiaotai_desk_ui_api_selftest);

/* Conflicting types or missing C linkage must fail here. */
#ifdef __cplusplus
extern "C" {
#endif
void xiaotai_desk_status_get(xiaotai_desk_status_t *);
const char *xiaotai_desk_part_name(xiaotai_desk_part_t);
void xiaotai_desk_ui_names(const xiaotai_desk_status_t *, xiaotai_desk_ui_names_t *);
void xiaotai_desk_status_lines(const xiaotai_desk_status_t *, xiaotai_desk_status_line_t[XIAOTAI_DESK_STATUS_LINES]);
xiaotai_err_t xiaotai_desk_report_key(const char *);
xiaotai_err_t xiaotai_desk_report_touch(uint16_t, uint16_t);
xiaotai_err_t xiaotai_desk_frame(const char *, size_t);
void xiaotai_bridge_stats(xiaotai_bridge_stats_t *);
xiaotai_err_t xiaotai_desk_ui_sample_contacts(xiaotai_desk_ui_contacts_t *);
xiaotai_err_t xiaotai_desk_ui_api_selftest(const xiaotai_desk_ui_api_config_t *, xiaotai_desk_ui_api_report_t *);
#ifdef __cplusplus
}
#endif
