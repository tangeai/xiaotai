// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef enum { CALL, VIEW } demo_tirtc_owner_e;
typedef void *tirtc_conn_t;
typedef struct { unsigned length; } TIRTCFRAMEINFO;
enum { TIRTC_E_INVALID_HANDLE = -1, TIRTC_E_INVALID_PARAMETER = -2 };

int TiRtcSendCommand(tirtc_conn_t, uint32_t, const void *, uint32_t);
int TiRtcSendAudioStream(tirtc_conn_t, const TIRTCFRAMEINFO *, const void *);
int TiRtcSubscribeAudio(tirtc_conn_t, uint8_t);
size_t TiRtcGetSendBufferUsed(tirtc_conn_t);
int TiRtcSendVideoStream(tirtc_conn_t, const TIRTCFRAMEINFO *, const void *);
int TiRtcSubscribeVideo(tirtc_conn_t, uint8_t);
int TiRtcUnsubscribeVideo(tirtc_conn_t, uint8_t);

int demo_tirtc_send_command(demo_tirtc_owner_e, uint32_t, uint32_t, const void *, uint32_t);
int demo_tirtc_send_audio(demo_tirtc_owner_e, uint32_t, const TIRTCFRAMEINFO *, const void *);
int demo_tirtc_subscribe_audio(demo_tirtc_owner_e, uint32_t, uint8_t);
int demo_tirtc_get_send_buffer_used(demo_tirtc_owner_e, uint32_t, size_t *);
int demo_tirtc_send_video(demo_tirtc_owner_e, uint32_t, const TIRTCFRAMEINFO *, const void *);
int demo_tirtc_subscribe_video(demo_tirtc_owner_e, uint32_t, uint8_t);
int demo_tirtc_unsubscribe_video(demo_tirtc_owner_e, uint32_t, uint8_t);
