#ifndef XIAOTAI_DESKTOP_TIRTC_H
#define XIAOTAI_DESKTOP_TIRTC_H

#include "desktop_thing_session.h"

typedef struct desktop_tirtc desktop_tirtc_t;

desktop_tirtc_t *desktop_tirtc_create(const char *library);
bool desktop_tirtc_find_library(char *out, size_t capacity);
bool desktop_tirtc_restart_required(void);
bool desktop_tirtc_check_abi(desktop_tirtc_t *rtc);
desktop_thing_rtc_port_t desktop_tirtc_port(desktop_tirtc_t *rtc);
void desktop_tirtc_end_watch(desktop_tirtc_t *rtc, desktop_thing_session_t *session);
void desktop_tirtc_poll(desktop_tirtc_t *rtc, desktop_thing_session_t *session, uint32_t now_ms);
bool desktop_tirtc_visit(desktop_tirtc_t *rtc, uint32_t generation,
                         const uint8_t *out, uint8_t in[14], uint32_t now);
void desktop_tirtc_destroy(desktop_tirtc_t *rtc);

#endif
