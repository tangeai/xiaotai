// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/cloud_recognition.h"
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
#include "cloud_ota_internal.h"
#endif
#include "xiaotai/json.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/sys.h"
#include <stdio.h>
#include <limits.h>

static atomic_uint sequence;

// OTA pins the login but never borrows the scheduler's mutable room state.
// A long download must not starve heartbeats or room renewal.
xiaotai_err_t cloud_enter(Session *s, enum admission mode)
{
    if (!s)
        return XIAOTAI_ERR_INVALID_ARG;
    unsigned old = atomic_load(&s->gate);
    for (;;) {
        if (old & DRAINING)
            return mode == OTA_REQUEST || mode == OTA_CONTROL ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
        // A short timer inspection must never surface as a spurious BUSY.
        const unsigned regular = old & ~(unsigned)(OTA_REQUEST | OTA_CONTROL);
        if ((regular == TICK && mode != TICK && mode != OTA_REQUEST && mode != OTA_CONTROL) ||
            (mode == OTA_CONTROL && (old & OTA_CONTROL))) {
            xiaotai_delay_ms(1);
            old = atomic_load(&s->gate);
            continue;
        }
        if ((mode == TICK && regular) || (mode == EXCLUSIVE && old) ||
            (mode == OTA_REQUEST && (old & OTA_CONTROL)) || (old & (EXCLUSIVE | mode)))
            return XIAOTAI_ERR_BUSY;
        if (atomic_compare_exchange_weak(&s->gate, &old, old | mode))
            break;
    }
    if (mode != EXCLUSIVE && !s->data->token[0])
        return cloud_leave(s, mode, XIAOTAI_ERR_INVALID_STATE);
    return XIAOTAI_OK;
}
xiaotai_err_t cloud_leave(Session *s, enum admission mode, xiaotai_err_t result)
{
    atomic_fetch_and(&s->gate, ~(unsigned)mode);
    return result;
}

void xiaotai_cloud_service_identity_clear(Identity *id)
{
    if (id)
        erase(id, sizeof *id);
}

static xiaotai_err_t discover(Session *s, char *body, uint32_t ms)
{
    if (atomic_load(&s->discovery) == DISCOVERY_READY)
        return XIAOTAI_OK;
    const char *required[] = {"device"};
    xiaotai_discovery_result_t r;
    xiaotai_err_t err =
        xiaotai_discovery_fetch(s->data->url, ms, required, 1, body, XIAOTAI_DISCOVERY_DOCUMENT_MAX,
                                &s->data->services, &r);
    if (err == XIAOTAI_ERR_NOT_FOUND)
        err = XIAOTAI_ERR_INVALID_RESPONSE;
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
    if (!err) s->ota_trusted = cloud_ota_trusted_device(body, r.body_bytes);
#endif
    atomic_store(&s->discovery, err ? DISCOVERY_FAILED : DISCOVERY_READY);
    return err;
}

static int b64url_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

static bool parse_jwt_exp(const char *token, int64_t *out_exp)
{
    if (!token || !out_exp) return false;
    const char *dot1 = strchr(token, '.');
    if (!dot1 || dot1 == token) return false;
    const char *p = dot1 + 1;
    const char *dot2 = strchr(p, '.');
    if (!dot2 || dot2 == p || !dot2[1] || strchr(dot2 + 1, '.')) return false;
    size_t enc_len = (size_t)(dot2 - p);
    while (enc_len > 0U && p[enc_len - 1U] == '=') --enc_len;
    if (enc_len < 2U || (enc_len & 3U) == 1U) return false;
    char decoded[512];
    size_t out_len = 0U;
    uint32_t acc = 0U;
    int bits = 0;
    for (size_t i = 0U; i < enc_len; ++i) {
        int v = b64url_val(p[i]);
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out_len >= sizeof decoded) return false;
            decoded[out_len++] = (char)((acc >> bits) & 0xFFU);
        }
    }
    xiaotai_json_token_t tokens[32];
    xiaotai_json_doc_t doc;
    size_t count = 0U;
    int64_t exp_val = 0;
    bool ok = xiaotai_json_parse(decoded, out_len, tokens, 32, &count, &doc) == XIAOTAI_OK &&
              tokens[0].type == XIAOTAI_JSON_OBJECT &&
              xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "exp"), &exp_val) == XIAOTAI_OK &&
              exp_val > 0;
    erase(decoded, sizeof decoded);
    if (ok) *out_exp = exp_val;
    return ok;
}

static void parse_bind_expiry(const char *body, size_t body_bytes, const char *temp_token, CloudBindExpiry *out)
{
    if (!out) return;
    *out = (CloudBindExpiry){.known = false};
    int64_t abs_exp = 0;
    int64_t rel_s = 0;
    if (body && body_bytes > 0U) {
        xiaotai_json_token_t tokens[XIAOTAI_API_REPLY_TOKENS];
        xiaotai_json_doc_t doc;
        size_t count = 0U;
        if (xiaotai_json_parse(body, body_bytes, tokens, XIAOTAI_API_REPLY_TOKENS, &count, &doc) == XIAOTAI_OK &&
            tokens[0].type == XIAOTAI_JSON_OBJECT) {
            int data = xiaotai_json_get(&doc, 0, "data");
            if (data >= 0 && tokens[data].type == XIAOTAI_JSON_OBJECT) {
                int64_t v = 0;
                if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, data, "expires_at"), &v) == XIAOTAI_OK && v > 0)
                    abs_exp = v;
                else if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, data, "exp"), &v) == XIAOTAI_OK && v > 0)
                    abs_exp = v;
                else if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, data, "expires_in"), &v) == XIAOTAI_OK &&
                         v > 0 && v <= 86400)
                    rel_s = v;
                else if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, data, "ttl"), &v) == XIAOTAI_OK &&
                         v > 0 && v <= 86400)
                    rel_s = v;
            }
        }
    }
    if (abs_exp <= 0 && rel_s <= 0 && temp_token) {
        (void)parse_jwt_exp(temp_token, &abs_exp);
    }
    if (abs_exp > 0 && abs_exp <= INT64_MAX / 1000LL) {
        if (xiaotai_clock_synced()) {
            const int64_t now_ms = xiaotai_clock_unix_ms();
            const int64_t exp_ms = abs_exp * 1000LL;
            if (exp_ms > now_ms && (exp_ms - now_ms) <= 86400000LL) {
                out->known = true;
                out->expires_at_unix_s = abs_exp;
                out->remaining_ms = (uint32_t)(exp_ms - now_ms);
            }
        }
    } else if (rel_s > 0 && rel_s <= 86400) {
        out->known = true;
        out->expires_at_unix_s = 0;
        out->remaining_ms = (uint32_t)rel_s * 1000U;
    }
}

xiaotai_err_t cloud_auth(Session *s, const Identity *id, const char *fingerprint, uint32_t ms,
                         xiaotai_api_binding_t *report, CloudBindExpiry *expiry_out)
{
    if (expiry_out)
        *expiry_out = (CloudBindExpiry){.known = false};
    int64_t end = after_ms(ms);
    if (!ms)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = field(fingerprint, 18, true);
    if (!err && id)
        err = field(id->device_id, sizeof id->device_id, true);
    if (!err && id)
        err = field(id->device_key, sizeof id->device_key, true);
    if (err)
        return err;
    if (id && !xiaotai_clock_synced())
        return XIAOTAI_ERR_INVALID_STATE;
    char *body = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_DISCOVERY_DOCUMENT_MAX);
    if (!body)
        return XIAOTAI_ERR_NO_MEM;
    err = discover(s, body, ms);
    xiaotai_api_auth_t auth = {.fingerprint = fingerprint};
    if (!err && id) {
        if (!xiaotai_clock_synced())
            err = XIAOTAI_ERR_INVALID_STATE;
        else {
            auth.device_id = id->device_id;
            auth.device_key = id->device_key;
            auth.unix_s = (uint64_t)(xiaotai_clock_unix_ms() / 1000);
            auth.nonce_high = xiaotai_random();
            auth.nonce_low = xiaotai_random();
        }
    }
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = body,
                         .capacity = XIAOTAI_DISCOVERY_DOCUMENT_MAX,
                         .timeout_ms = left_ms(end)};
    if (!err && !api.timeout_ms)
        err = XIAOTAI_ERR_TIMEOUT;
    if (!err) {
        if (report) {
            xiaotai_api_result_t rep_res = {.path = NULL};
            err = xiaotai_api_report(&api, service(s, "device"), &auth, report, &rep_res);
            if (!err && expiry_out)
                parse_bind_expiry(body, rep_res.body_bytes, report->temp_token, expiry_out);
        } else {
            char token[1024] = {0};
            err = xiaotai_api_login(&api, service(s, "device"), &auth, token, sizeof token, NULL);
            if (!err) {
                memcpy(s->data->token, token, sizeof token);
                strcpy(s->data->device, id->device_id);
                erase(s->data->device_secret, sizeof s->data->device_secret);
                strcpy(s->data->device_secret, id->device_key);
                invalidate_access(s);
                cloud_set_wechat_cache(s, NULL, 0);
                s->wechat_cache_gen = 0;
                ++s->login_generation;
                s->heartbeat_s = 0;
                s->next_room = 0;
            }
            erase(token, sizeof token);
        }
    }
    erase(body, XIAOTAI_DISCOVERY_DOCUMENT_MAX);
    xiaotai_mem_free(body);
    return err;
}

static void clear_signals(Signals *state)
{
    cloud_clear_invitation(&state->incoming);
    cloud_clear_invitation(&state->secondary);
    cloud_clear_invitation(&state->outgoing);
    erase(state, sizeof *state);
}

xiaotai_err_t xiaotai_cloud_service_session_login(Session *s, const xiaotai_cloud_service_login_fields *in,
                                                  uint32_t timeout_ms)
{
    return xiaotai_cloud_service_session_login_with_client_id(s, in, NULL, timeout_ms);
}

xiaotai_err_t xiaotai_cloud_service_session_login_with_client_id(
    Session *s, const xiaotai_cloud_service_login_fields *in, const char *client_id, uint32_t timeout_ms)
{
    if (!in)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    cloud_rtc_collect(s);
    if (s->online || s->binding || s->rtc)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_BUSY);
    size_t length = client_id ? strnlen(client_id, sizeof s->data->rtc_client_id) : 0;
    if (length == sizeof s->data->rtc_client_id)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_INVALID_SIZE);
    e = cloud_auth(s, &in->identity, in->fingerprint, timeout_ms, NULL, NULL);
    /* Commit with the rest of the login generation before reopening admission. */
    if (!e) {
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
        cloud_ota_reset(s, false);
#endif
        clear_signals(&s->data->signals);
        memset(&s->data->no_video, 0, sizeof s->data->no_video);
        erase(s->data->rtc_client_id, sizeof s->data->rtc_client_id);
        if (length)
            memcpy(s->data->rtc_client_id, client_id, length);
    }
    return cloud_leave(s, EXCLUSIVE, e);
}

// One scheduler for online and room renewals. Never borrow the caller's stack.
static void scheduler(void *ctx)
{
    Session *s = ctx;
    xiaotai_signal_take(&s->tick, XIAOTAI_WAIT_FOREVER);
    while (!atomic_load(&s->quit)) {
        uint32_t delay = 100;
        if (!cloud_enter(s, TICK)) {
            if (s->online_ready) {
                xiaotai_presence_stats_t st;
                xiaotai_presence_stats(s->online, &st);
                if (!st.connected)
                    s->next_online = 0;
                else if (!s->next_online || s->online_count != st.online) {
                    s->online_count = st.online;
                    s->next_online = after_ms(30000);
                } else if (!left_ms(s->next_online)) {
                    xiaotai_presence_heartbeat(s->online);
                    s->next_online = after_ms(30000);
                }
            }
            if (s->online_ready && !atomic_exchange(&s->signal_busy, true)) {
                if (*s->data->signals.closed_room && !strcmp(s->data->signals.closed_room, s->data->joined.room.id) &&
                    s->data->signals.version >= s->data->joined.room.version) {
                    s->next_room = 0;
                    ++s->room_generation;
                    erase(&s->data->joined, sizeof s->data->joined);
                    s->data->signals.closed_room[0] = 0;
                }
                if (s->voip_access_id && s->voip_access_id != s->data->signals.incoming.id &&
                    s->voip_access_id != s->data->signals.outgoing.id)
                    invalidate_access(s);
                signal_unlock(s);
            }
            if (cloud_collect_room(s) && s->next_room && !left_ms(s->next_room))
                cloud_repeat_room(s);
            if (!s->online && !s->next_room && !s->renewal)
                delay = XIAOTAI_WAIT_FOREVER;
            cloud_leave(s, TICK, 0);
        }
        xiaotai_signal_take(&s->tick, delay);
    }
    atomic_store(&s->finished, true);
    xiaotai_task_exit();
}

xiaotai_err_t xiaotai_cloud_service_session_create(const xiaotai_cloud_service_session_options *opts,
                                                   Session **out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!opts || !opts->bind_budget_ms || !opts->cleanup_margin_ms)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = field(opts->override_base, sizeof opts->override_base, false);
    if (!e)
        e = field(opts->builtin_url, sizeof opts->builtin_url, false);
    if (e)
        return e;
    Session *s = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *s);
    if (!s)
        return XIAOTAI_ERR_NO_MEM;
    s->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *s->data);
    if (!s->data) {
        xiaotai_mem_free(s);
        return XIAOTAI_ERR_NO_MEM;
    }
    atomic_init(&s->discovery, DISCOVERY_NEW);
    s->data->opts = *opts;
    if (!s->data->opts.http_ms)
        s->data->opts.http_ms = XIAOTAI_API_TIMEOUT_MS;
    unsigned serial = atomic_load(&sequence);
    do {
        if (serial == UINT_MAX) {
            erase(s->data, sizeof *s->data);
            xiaotai_mem_free(s->data);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
    } while (!atomic_compare_exchange_weak(&sequence, &serial, serial + 1));
    atomic_init(&s->signal_busy, false);
    atomic_init(&s->receiving, false);
    atomic_init(&s->bind_close_epoch, 0);
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
    atomic_init(&s->ota_lock, false);
#endif
    s->serial = serial + 1;
    e = xiaotai_discovery_url(opts->override_base, opts->builtin_url, s->data->url, sizeof s->data->url, NULL);
    if (!e)
        e = xiaotai_signal_init(&s->tick);
    if (!e) {
        /* The scheduler wakes presence and launches room_renew; the latter
         * owns the HTTP request and its separate stack. */
        xiaotai_task_config_t cfg = {.name = "cloud_renew",
                                     .entry = scheduler,
                                     .arg = s,
                                     .stack_bytes = xiaotai_mem_has_external() ? 12288U : 6144U,
                                     .stack = XIAOTAI_MEM_BULK,
                                     .priority = 4,
                                     .core = XIAOTAI_CORE_ANY};
        e = xiaotai_task_create(&cfg, &s->timer);
        if (e)
            xiaotai_signal_deinit(&s->tick);
    }
    if (e) {
        erase(s->data, sizeof *s->data);
        xiaotai_mem_free(s->data);
        erase(s, sizeof *s);
        xiaotai_mem_free(s);
    } else
        *out = s;
    return e;
}
static xiaotai_err_t stop_online(Session *s)
{
    if (!s->online)
        return XIAOTAI_OK;
    atomic_store(&s->receiving, false);
    signal_lock(s);
    s->online_ready = false;
    signal_unlock(s);
    xiaotai_err_t e = XIAOTAI_OK;
    if (!s->online_stopped) {
        e = xiaotai_presence_stop(s->online);
        if (!e)
            s->online_stopped = true;
    }
    if (!e)
        e = xiaotai_presence_destroy(s->online);
    if (!e) {
        if (s->voip_access_id) invalidate_access(s);
        signal_lock(s);
        xiaotai_cloud_service_room assignment = s->data->signals.room;
        clear_signals(&s->data->signals);
        s->data->signals.room = assignment;
        signal_unlock(s);
        s->online = NULL;
        s->online_stopped = false;
        s->next_online = 0;
    }
    return e;
}
xiaotai_err_t xiaotai_cloud_service_online_stop(Session *s)
{
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    return cloud_leave(s, EXCLUSIVE, stop_online(s));
}
xiaotai_err_t xiaotai_cloud_service_online_start(Session *s, uint32_t timeout_ms)
{
    if (!timeout_ms)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    if (!s->data->token[0] || s->online)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_INVALID_STATE);
    if (!service(s, "mqtt"))
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_NOT_FOUND);
    if (strpbrk(s->data->device, "/+#"))
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_INVALID_ARG);
    int64_t end = after_ms(timeout_ms);
    char id[68], up[96], cmd[96], notify[96], ack[96];
    snprintf(id, sizeof id, "sn_%s", s->data->device);
    snprintf(up, sizeof up, "device/%s/up", id);
    snprintf(cmd, sizeof cmd, "device/%s/cmd", id);
    snprintf(notify, sizeof notify, "device/%s/notify", id);
    snprintf(ack, sizeof ack, "device/%s/ack", id);
    xiaotai_presence_config_t c = {.uri = service(s, "mqtt"),
                                   .client_id = id,
                                   .username = s->data->device,
                                   .password = s->data->token,
                                   .status_topic = up,
                                   .frame_topic = cmd,
                                   .signal_topic = notify,
                                   .reply_topic = ack};
    if (s->online_epoch == UINT32_MAX)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_NO_MEM);
    /* No next epoch until stop and destroy have joined this receiver. */
    signal_lock(s);
    ++s->online_epoch;
    signal_unlock(s);
    c.task_stack_bytes = 12288;
    e = presence_create_receiver(&c, &s->online, cloud_signal, s);
    if (!e) {
        s->online_stopped = false;
        atomic_store(&s->receiving, true);
    }
    if (!e)
        e = xiaotai_presence_start(s->online);
    while (!e) {
        xiaotai_presence_stats_t st;
        xiaotai_presence_stats(s->online, &st);
        if (!left_ms(end)) {
            e = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (st.connected && st.online - st.offline == 1U) {
            s->next_online = after_ms(30000);
            s->online_count = st.online;
            signal_lock(s);
            s->online_ready = true;
            signal_unlock(s);
            break;
        }
        xiaotai_delay_ms(1);
    }
    if (e)
        stop_online(s);
    else
        xiaotai_signal_give(&s->tick);
    return cloud_leave(s, EXCLUSIVE, e);
}
xiaotai_err_t xiaotai_cloud_service_session_destroy(Session **ptr)
{
    if (!ptr)
        return XIAOTAI_ERR_INVALID_ARG;
    Session *s = *ptr;
    if (!s)
        return XIAOTAI_OK;
    unsigned g = atomic_fetch_or(&s->gate, DRAINING);
    if (!cloud_tts_drain(s))
        return XIAOTAI_ERR_BUSY;
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
    if (g & (OTA_REQUEST | OTA_CONTROL)) {
        cloud_ota_drain(s);
        return XIAOTAI_ERR_BUSY;
    }
#endif
    if (g & TICK) {
        while (atomic_load(&s->gate) & TICK)
            xiaotai_delay_ms(1);
    } else if (g & ~DRAINING)
        return XIAOTAI_ERR_BUSY;
    if (atomic_fetch_or(&s->gate, EXCLUSIVE) & EXCLUSIVE)
        return XIAOTAI_ERR_BUSY;
    if (!cloud_rtc_drain(s) || !cloud_collect_room(s))
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_BUSY);
    atomic_store(&s->quit, true);
    xiaotai_signal_give(&s->tick);
    xiaotai_err_t e = cloud_release_binding(s);
    if (!e)
        e = stop_online(s);
    if (e)
        return cloud_leave(s, EXCLUSIVE, e);
    while (!atomic_load(&s->finished))
        xiaotai_delay_ms(1);
    invalidate_access(s);
    cloud_set_wechat_cache(s, NULL, 0);
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
    cloud_ota_reset(s, true);
#endif
    erase(s->data, sizeof *s->data);
    xiaotai_mem_free(s->data);
    s->data = NULL;
    xiaotai_signal_deinit(&s->tick);
    erase(s, sizeof *s);
    xiaotai_mem_free(s);
    *ptr = NULL;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_online_generation(Session *s, uint64_t *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = 0;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    if (s->online_ready)
        *out = online_generation(s);
    else
        e = XIAOTAI_ERR_INVALID_STATE;
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_online_snapshot(Session *s, xiaotai_cloud_service_online_stats *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_online_stats){.connected = false};
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    if (!s->online_ready)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    /* Presence flips connected before incrementing the transition counter. */
    for (unsigned i = 0; i < 8; i++) {
        xiaotai_presence_stats_t p, q;
        xiaotai_presence_stats(s->online, &p);
        xiaotai_presence_stats(s->online, &q);
        if (p.online - p.offline != (unsigned)p.connected || p.connected != q.connected ||
            p.online != q.online || p.offline != q.offline || p.heartbeats != q.heartbeats ||
            p.heartbeats_skipped != q.heartbeats_skipped || p.publish_failures != q.publish_failures)
            continue;
        *out = (xiaotai_cloud_service_online_stats){
            p.connected, p.online, p.offline, p.heartbeats, p.heartbeats_skipped, p.publish_failures};
        return cloud_leave(s, BUSINESS, XIAOTAI_OK);
    }
    return cloud_leave(s, BUSINESS, XIAOTAI_ERR_BUSY);
}

/* Keep the classification independent of the optional HTTP worker. */
xiaotai_cloud_service_request_result xiaotai_cloud_recognition_classify(
    xiaotai_cloud_recognition_op op, xiaotai_err_t result, const xiaotai_cloud_recognition_info *info)
{
#define REQUEST(name) XIAOTAI_CLOUD_SERVICE_REQUEST_##name
    if ((unsigned)op > XIAOTAI_RECOGNITION_SPEECH || (info && info->op != op))
        return REQUEST(UNKNOWN);
    if (!result) return info && !info->error ? REQUEST(OK) : REQUEST(UNKNOWN);

    const bool submit = op == XIAOTAI_RECOGNITION_SUBMIT;
    const bool temporary = result == XIAOTAI_ERR_BUSY || result == XIAOTAI_ERR_TIMEOUT ||
                           result == XIAOTAI_ERR_NO_MEM || result == XIAOTAI_FAIL;
    if (!info || !info->started)
        return (submit ? result == XIAOTAI_ERR_BUSY : temporary) ? REQUEST(RETRYABLE) : REQUEST(PERMANENT);

    const int status = info->http_status;
    if (submit) {
        /* A lost reply may hide an accepted upload. Only the service's
         * explicit refusals allow the caller to discard the original task. */
        if (!info->error) return REQUEST(UNCONFIRMED);
        if ((status >= 400 && status < 500 && status != 408) || status == 503 ||
            (status == 200 && info->service_code && info->service_code != 200))
            return REQUEST(PERMANENT);
        return REQUEST(UNCONFIRMED);
    }
    if ((op == XIAOTAI_RECOGNITION_STATUS || op == XIAOTAI_RECOGNITION_SPEECH) &&
        (status == 404 || result == XIAOTAI_ERR_NOT_FOUND))
        return REQUEST(NOT_FOUND);
    if (status == 408 || status == 429 || (status >= 500 && status < 600)) return REQUEST(RETRYABLE);
    if (status >= 400 || (status == 200 && info->service_code && info->service_code != 200))
        return REQUEST(PERMANENT);
    return temporary ? REQUEST(RETRYABLE) : REQUEST(PERMANENT);
#undef REQUEST
}
