// SPDX-License-Identifier: MIT
/* Host fake of the TiRTC calls the backend makes: records the order of the
 * calls and their arguments, returns what the test scripted, and lets the
 * test fire the SDK's callbacks as if from its threads. */
#include "fake_tirtc.h"

#include <stdio.h>
#include <string.h>

fake_tirtc_t fake_tirtc;

static void log_call(const char *name)
{
    size_t used = strlen(fake_tirtc.log);
    snprintf(fake_tirtc.log + used, sizeof fake_tirtc.log - used, "%s%s", used ? " " : "", name);
}

void fake_tirtc_reset(void)
{
    memset(&fake_tirtc, 0, sizeof fake_tirtc);
}

const char *TiRtcGetVersion(void) { return "2.6.3-fake"; }

int TiRtcInit(void)
{
    log_call("init");
    if (fake_tirtc.init_result) return fake_tirtc.init_result;
    ++fake_tirtc.inits;
    return 0;
}

void TiRtcUninit(void)
{
    log_call("uninit");
    ++fake_tirtc.uninits;
}

int TiRtcSetOption(TIRTCOPTION opt, const void *data, uint32_t len)
{
    log_call(opt == TIRTC_OPT_SERVICE_ENDPOINT ? "opt:endpoint"
             : opt == TIRTC_OPT_DEVICE_SECRET_KEY ? "opt:secret"
             : opt == TIRTC_OPT_MAX_CONNECTIONS   ? "opt:links"
                                                  : "opt:?");
    if (opt == TIRTC_OPT_MAX_CONNECTIONS && len == sizeof(int)) memcpy(&fake_tirtc.links, data, sizeof(int));
    return fake_tirtc.option_result;
}

#ifndef FAKE_TIRTC_NO_JITTER
int TiRtcEnableAudioJitterBuffer(int enable)
{
    log_call(enable ? "jitter:1" : "jitter:0");
    fake_tirtc.jitter_arg = enable;
    return fake_tirtc.jitter_result;
}
#endif

int TiRtcStart(const char *deviceId, const TIRTCCALLBACKS *cbs)
{
    log_call("start");
    if (fake_tirtc.start_result) return fake_tirtc.start_result;
    snprintf(fake_tirtc.device, sizeof fake_tirtc.device, "%s", deviceId);
    fake_tirtc.cbs = cbs;
    if (fake_tirtc.start_inline && cbs->on_event) cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    return 0;
}

int TiRtcStop(void)
{
    log_call("stop");
    if (fake_tirtc.stop_result) return fake_tirtc.stop_result;
    ++fake_tirtc.stops;
    return 0;
}

int TiRtcConnect(const char *remote_id, const char *token, TIRTCCONNECTCALLBACK cb, void *user_data)
{
    log_call(token ? "connect:token" : "connect:cached");
    if (fake_tirtc.connect_result) return fake_tirtc.connect_result;
    snprintf(fake_tirtc.peer, sizeof fake_tirtc.peer, "%s", remote_id);
    fake_tirtc.connect_cb = cb;
    fake_tirtc.connect_user = user_data;
    return 0;
}

int TiRtcDisconnect(tirtc_conn_t hconn)
{
    log_call("disconnect");
    fake_tirtc.last_disconnect = hconn;
    ++fake_tirtc.disconnects;
    return fake_tirtc.disconnect_result;
}

static int fake_send(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, const void *frame)
{
    (void)hconn;
    (void)frame;
    fake_tirtc.sent = *fi;
    ++fake_tirtc.sends;
    return fake_tirtc.send_result ? fake_tirtc.send_result : (int)fi->length;
}

int TiRtcSendMessageStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame)
{
    log_call("send:message");
    return fake_send(hconn, pFi, frame);
}

int TiRtcSendAudioStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame)
{
    log_call("send:audio");
    return fake_send(hconn, pFi, frame);
}

int TiRtcSendVideoStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame)
{
    log_call("send:video");
    return fake_send(hconn, pFi, frame);
}

int TiRtcRequestKeyFrame(tirtc_conn_t hconn, uint8_t stream_id)
{
    (void)hconn;
    log_call("request:key");
    if (fake_tirtc.key_result) return fake_tirtc.key_result;
    fake_tirtc.key_stream = stream_id;
    ++fake_tirtc.key_requests;
    return 0;
}
