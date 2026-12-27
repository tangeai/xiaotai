// SPDX-License-Identifier: MIT
#pragma once
#include "terminal_transport.h"

typedef enum { CALL, VIEW } demo_tirtc_owner_e;

int demo_tirtc_send_command(demo_tirtc_owner_e, uint32_t, uint32_t, const void *, uint32_t);
int demo_tirtc_send_audio(demo_tirtc_owner_e, uint32_t, const xt_rtc_frame_t *, const void *);
int demo_tirtc_subscribe_audio(demo_tirtc_owner_e, uint32_t, uint8_t);
int demo_tirtc_get_send_buffer_used(demo_tirtc_owner_e, uint32_t, size_t *);
int demo_tirtc_send_video(demo_tirtc_owner_e, uint32_t, const xt_rtc_frame_t *, const void *);
int demo_tirtc_subscribe_video(demo_tirtc_owner_e, uint32_t, uint8_t);
int demo_tirtc_unsubscribe_video(demo_tirtc_owner_e, uint32_t, uint8_t);
