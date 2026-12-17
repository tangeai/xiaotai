// SPDX-License-Identifier: MIT
#pragma once
/* Controls of the host fake TiRTC (fake_tirtc.c). */
#include <stdint.h>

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
} fake_tirtc_t;

extern fake_tirtc_t fake_tirtc;

void fake_tirtc_reset(void);
