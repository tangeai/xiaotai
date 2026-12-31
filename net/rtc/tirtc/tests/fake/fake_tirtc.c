// SPDX-License-Identifier: MIT
/* Host fake of the TiRTC calls the backend makes: records the order of the
 * calls and their arguments, returns what the test scripted, and lets the
 * test fire the SDK's callbacks as if from its threads. */
#include "fake_tirtc.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef FAKE_TIRTC_LISTEN_ONLY
#include <stdlib.h>

/* A listen-only startup must never request outbound video capacity. */
size_t TiRtcGetSendBufferUsed(tirtc_conn_t conn)
{
    (void)conn;
    abort();
}
#endif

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

void TiRtcLogSetCallback(TIRTCLOGCALLBACK cb)
{
    log_call("log:cb");
    fake_tirtc.log_cb = cb;
    ++fake_tirtc.log_cb_calls;
}

void TiRtcLogSetLevel(int level)
{
    log_call("log:level");
    fake_tirtc.log_level = level;
    ++fake_tirtc.log_level_calls;
}

void tgtrp_set_log_level(int level) { fake_tirtc.transport_level = level; }
void tgtrp_set_log_callback(void (*cb)(const char *, va_list)) { fake_tirtc.transport_cb = cb; }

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
             : opt == TIRTC_OPT_MAX_SEND_BUFFER   ? "opt:sendbuf"
             : opt == TIRTC_OPT_CLIENT_ID         ? "opt:client"
                                                  : "opt:?");
    if (opt == TIRTC_OPT_SERVICE_ENDPOINT) {
        fake_tirtc.endpoint_length = len;
        size_t copy = len < sizeof fake_tirtc.endpoint_value - 1U ? len : sizeof fake_tirtc.endpoint_value - 1U;
        if (data && copy) memcpy(fake_tirtc.endpoint_value, data, copy);
        fake_tirtc.endpoint_value[copy] = '\0';
    }
    if (opt == TIRTC_OPT_DEVICE_SECRET_KEY) {
        fake_tirtc.secret_length = len;
        size_t copy = len < sizeof fake_tirtc.secret_value - 1U ? len : sizeof fake_tirtc.secret_value - 1U;
        if (data && copy) memcpy(fake_tirtc.secret_value, data, copy);
        fake_tirtc.secret_value[copy] = '\0';
    }
    if (opt == TIRTC_OPT_CLIENT_ID) {
        fake_tirtc.client_id_length = len;
        size_t copy = len < sizeof fake_tirtc.client_id_value - 1U ? len : sizeof fake_tirtc.client_id_value - 1U;
        if (data && copy) memcpy(fake_tirtc.client_id_value, data, copy);
        fake_tirtc.client_id_value[copy] = '\0';
    }
    if (opt == TIRTC_OPT_MAX_CONNECTIONS && len == sizeof(int)) memcpy(&fake_tirtc.links, data, sizeof(int));
    if (opt == TIRTC_OPT_MAX_SEND_BUFFER) {
        ++fake_tirtc.max_send_buffer_calls;
        if (data && len == sizeof(uint32_t)) memcpy(&fake_tirtc.max_send_buffer, data, sizeof(uint32_t));
        if (fake_tirtc.send_buffer_option_result) return fake_tirtc.send_buffer_option_result;
    }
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
#ifdef FAKE_TIRTC_LISTEN_ONLY
    fake_tirtc.start_inline = 1;
#endif
    if (fake_tirtc.start_inline && cbs->on_event) cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    return 0;
}

int TiRtcStop(void)
{
    log_call("stop");
    if (fake_tirtc.stop_result) return fake_tirtc.stop_result;
    ++fake_tirtc.stops;
    if (fake_tirtc.on_stop) fake_tirtc.on_stop();
#ifdef FAKE_TIRTC_LISTEN_ONLY
    if (!fake_tirtc.defer_stop) fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
#endif
    return 0;
}

int TiRtcServiceRequest(const char *path, const char *json, const char *token,
                        void (*cb)(const char *, void *), void *ctx)
{
    assert(cb && path && *path);
    fake_tirtc.get = !json;
    fake_tirtc.device_auth = !token;
    snprintf(fake_tirtc.path, sizeof fake_tirtc.path, "%s", path);
    snprintf(fake_tirtc.body, sizeof fake_tirtc.body, "%s", json ? json : "");
    snprintf(fake_tirtc.token, sizeof fake_tirtc.token, "%s", token ? token : "");
    fake_tirtc.reply = cb;
    fake_tirtc.reply_ctx = ctx;
    if (fake_tirtc.inline_body || fake_tirtc.inline_null) cb(fake_tirtc.inline_body, ctx);
    return fake_tirtc.request_result;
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

int TiRtcWhipConnect(const char *service_desc, const char *token, TIRTCCONNECTCALLBACK cb, void *user_data)
{
    (void)token;
    log_call("whip");
    ++fake_tirtc.dials;
    if (fake_tirtc.whip_result) return fake_tirtc.whip_result;
    snprintf(fake_tirtc.service, sizeof fake_tirtc.service, "%s", service_desc);
    fake_tirtc.connect_cb = cb;
    fake_tirtc.connect_user = user_data;
    return 0;
}

int TiRtcSendCommand(tirtc_conn_t hconn, uint32_t cmdw, const void *data, uint32_t length)
{
    (void)hconn;
    log_call("command");
    if (fake_tirtc.command_result) return fake_tirtc.command_result;
    ++fake_tirtc.commands;
    fake_tirtc.command_word = cmdw;
    fake_tirtc.command_size = length;
    if (data && length <= sizeof fake_tirtc.command_data) memcpy(fake_tirtc.command_data, data, length);
    return (int)length;
}

static int subscribe(tirtc_conn_t hconn, uint8_t stream_id, int on)
{
    (void)hconn;
    log_call(on ? "subscribe" : "unsubscribe");
    if (fake_tirtc.subscribe_result) return fake_tirtc.subscribe_result;
    ++fake_tirtc.subscribes;
    fake_tirtc.subscribe_stream = stream_id;
    fake_tirtc.subscribe_on = on;
    return 0;
}

int TiRtcSubscribeAudio(tirtc_conn_t hconn, uint8_t stream_id) { return subscribe(hconn, stream_id, 1); }
int TiRtcUnsubscribeAudio(tirtc_conn_t hconn, uint8_t stream_id) { return subscribe(hconn, stream_id, 0); }

int TiRtcSubscribeVideo(tirtc_conn_t c, uint8_t id) { return subscribe(c, id, 1); }
int TiRtcUnsubscribeVideo(tirtc_conn_t c, uint8_t id) { return subscribe(c, id, 0); }
