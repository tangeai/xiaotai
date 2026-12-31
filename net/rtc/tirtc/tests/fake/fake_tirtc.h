// SPDX-License-Identifier: MIT
#pragma once
/* Controls of the host fake TiRTC (fake_tirtc.c). */
#include <stdint.h>
#include <stdarg.h>

#include "tirtc/tiRTC.h"

typedef struct {
    char log[512]; /* the calls in order, space separated */
    int init_result, option_result, jitter_result, start_result, stop_result;
    int connect_result, disconnect_result, send_result, key_result;
    int jitter_arg, links;
    unsigned inits, uninits, stops, disconnects, sends, key_requests;
    int start_inline; /* fire SYS_STARTED inside TiRtcStart() */
    char device[64], peer[64];
    const TIRTCCALLBACKS *cbs;
    TIRTCCONNECTCALLBACK connect_cb;
    void *connect_user;
    tirtc_conn_t last_disconnect;
    TIRTCFRAMEINFO sent;
    uint8_t key_stream;
    /* Services: TiRtcWhipConnect, TiRtcSendCommand, TiRtc(Un)SubscribeAudio. */
    int whip_result, command_result, subscribe_result;
    char service[64];
    int request_result;
    const char *inline_body;
    int inline_null; /* Distinguish cb(NULL) from no callback. */
    void (*reply)(const char *, void *);
    void *reply_ctx;
    int get, device_auth;
    char path[64], body[64], token[64];
    unsigned commands, subscribes;
    uint32_t command_word;
    uint8_t command_data[64];
    uint32_t command_size;
    uint8_t subscribe_stream;
    int subscribe_on;
    uint32_t secret_length; /* bytes TiRtcSetOption got for the secret */
    uint32_t endpoint_length;
    uint32_t client_id_length;
    char endpoint_value[64];
    char secret_value[64];
    char client_id_value[64];
    uint32_t max_send_buffer;
    unsigned max_send_buffer_calls;
    int send_buffer_option_result;
    TIRTCLOGCALLBACK log_cb;
    int log_level, transport_level;
    void (*transport_cb)(const char *, va_list);
    unsigned dials, defer_stop;
    void (*on_stop)(void);
    unsigned log_cb_calls;
    unsigned log_level_calls;
} fake_tirtc_t;

extern fake_tirtc_t fake_tirtc;

void fake_tirtc_reset(void);
