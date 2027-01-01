// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/console.h"
#include "xiaotai/json.h"
#include <limits.h>
#include <stdio.h>

#ifdef CLOUD_INTERLEAVING_TEST
void cloud_test_probe(const char *point);
#define PROBE(point) cloud_test_probe(point)
#else
#define PROBE(point) ((void)0)
#endif

enum { FRAME = 2048, DEPTH = 8, SLOT_LIMIT = 3 };
static atomic_uint occupied;
typedef enum { DIAL, SUBSCRIBE, LISTEN, SEND, ACKED } Phase;
typedef struct {
    int64_t at;
    Phase operation;
    xiaotai_mqtt_event_kind_t kind;
    int32_t id;
    bool accepted, invalid;
    size_t offset, size, total;
    char bytes[FRAME];
} Event;

typedef struct Attempt Attempt;
struct Binding {
    xiaotai_api_binding_t credentials;
    char fingerprint[18];
    Identity supplied, baseline;
    uint32_t identity_generation; // Zero denotes ordinary binding, even when signed.
    Grant ref;
    bool delivered, confirmed, closed, consumed, expiry_known;
    int64_t expires, expires_at_unix_s;
    Reason fault;
    Attempt *current;
};

typedef struct {
    /* Pure-data payload in XIAOTAI_MEM_BULK (no kernel sync primitives). */
    char cmd[96], ack[96];
    Event ring[DEPTH];
    char message[FRAME];
} AttemptData;

// One context per immutable connection generation. Only the worker touches
// the client. Only the port owner produces entries, in callback entry order.
// Control header stays in XIAOTAI_MEM_INTERNAL so kernel sync primitives
// (worker, lock, changed, work) never reside in PSRAM.
struct Attempt {
    Session *session;
    AttemptData *data;
    Binding *binding;
    const char *uri;
    uint32_t interval;
    xiaotai_mqtt_t *client;
    xiaotai_task_t worker;
    xiaotai_mutex_t lock;
    xiaotai_signal_t changed, work;
    // Each owner entry reserves two units before touching the ring. The low
    // bit is the one-shot SEND commit. Only the owner publishes head.
    atomic_uint ingress, head, tail;
    atomic_int phase;
    atomic_bool lost, discard, finished;
    size_t used, total;
    int32_t sub_id, pub_id;
    bool started, sub_id_known, ready, received, requested, submitted, accepted, terminal;
    int64_t deadline;
    xiaotai_err_t result;
    Delivery delivery;
};
static void lock(Attempt *a)
{
    xiaotai_mutex_lock(&a->lock, XIAOTAI_WAIT_FOREVER);
}
static void unlock(Attempt *a)
{
    xiaotai_mutex_unlock(&a->lock);
}

// Normalize the whole field, including bytes after NUL. Never branch on
// equality of one field before comparing the other.
static unsigned difference(const char *a, const char *b, size_t cap)
{
    unsigned live_a = 1, live_b = 1, na = 0, nb = 0;
    volatile unsigned diff = 0;
    for (size_t i = 0; i < cap; i++) {
        unsigned x = (unsigned char)a[i], y = (unsigned char)b[i];
        live_a &= x != 0;
        live_b &= y != 0;
        na += live_a;
        nb += live_b;
        diff |= (x & (0u - live_a)) ^ (y & (0u - live_b));
    }
    return diff | (na ^ nb);
}
static bool equal(const Identity *a, const Identity *b)
{
    unsigned d = difference(a->device_id, b->device_id, sizeof a->device_id);
    d |= difference(a->device_key, b->device_key, sizeof a->device_key);
    return d == 0;
}
static bool valid_ref(Binding *b, Grant ref)
{
    return b && !b->closed && b->delivered && ref.opaque[0] == b->ref.opaque[0] &&
           ref.opaque[1] == b->ref.opaque[1];
}

static void owner(void *ctx, const xiaotai_mqtt_event_t *in)
{
    Attempt *a = ctx;
    unsigned ticket = atomic_fetch_add(&a->ingress, 2);
    if (atomic_load(&a->discard))
        return;
    int64_t now = xiaotai_time_us();
    PROBE("entry");
    unsigned head = atomic_load(&a->head);
    if (head - atomic_load(&a->tail) >= DEPTH) {
        atomic_store(&a->lost, true);
    } else {
        Event *e = &a->data->ring[head % DEPTH];
        e->at = now;
        e->operation = (ticket & 1u) ? SEND : atomic_load(&a->phase);
        e->kind = in->kind;
        e->id = in->message_id;
        if (in->kind == XIAOTAI_MQTT_SUBSCRIBED)
            e->accepted = in->granted_count == 1 && in->granted && in->granted[0] == 1;
        if (in->kind == XIAOTAI_MQTT_ERROR)
            e->invalid = in->error == XIAOTAI_MQTT_ERROR_PROTOCOL;
        if (in->kind == XIAOTAI_MQTT_DATA) {
            if (!in->topic || in->topic_size != strlen(a->data->cmd) ||
                memcmp(in->topic, a->data->cmd, in->topic_size)) {
                // Preserve the reservation even for an unrelated topic.
                e->kind = XIAOTAI_MQTT_WAKE;
                goto ready;
            }
            e->invalid = in->retained || !in->total || in->total > FRAME || in->offset > in->total ||
                         in->size > in->total - in->offset || (!in->data && in->size);
            e->offset = in->offset;
            e->total = in->total;
            e->size = in->size;
            if (!e->invalid && in->size)
                memcpy(e->bytes, in->data, in->size);
        }
    ready:
        atomic_store(&a->head, head + 1);
    }
    xiaotai_signal_give(&a->work);
}

/* signal_lock protects the publication and the client's lifetime. Never
 * acquire the attempt lock under it or retain a Binding across HTTP I/O.
 * Revocation stays latched on the old request even if the same code returns. */
typedef struct BindDownload {
    Session *session;
    int64_t end, unix_s;
} BindDownload;

static bool revoke_tts(Session *s, xiaotai_err_t reason)
{
    signal_lock(s);
    s->tts.waiting = NULL;
    if (s->tts.active && !s->tts.revoked) {
        s->tts.revoked = reason;
        if (s->tts.client)
            xiaotai_http_cancel(s->tts.client);
    }
    bool drained = !s->tts.active;
    signal_unlock(s);
    return drained;
}

bool cloud_tts_drain(Session *s)
{
    return revoke_tts(s, XIAOTAI_ERR_INVALID_STATE);
}

static int64_t bind_deadline(const Binding *b)
{
    if (b->expires_at_unix_s > 0 && xiaotai_clock_synced()) {
        const int64_t now = xiaotai_time_us();
        const int64_t remaining = b->expires_at_unix_s * 1000LL - xiaotai_clock_unix_ms();
        if (remaining <= 0)
            return now;
        if (remaining < left_ms(b->expires))
            return now + remaining * 1000LL;
    }
    return b->expires;
}

static bool tts_expired(const BindDownload *d)
{
    return !left_ms(d->end) || (d->unix_s > 0 && xiaotai_clock_synced() &&
                                xiaotai_clock_unix_ms() >= d->unix_s * 1000LL);
}

static bool tts_cancelled(void *ctx)
{
    BindDownload *d = ctx;
    signal_lock(d->session);
    bool stop = d->session->tts.revoked || tts_expired(d);
    signal_unlock(d->session);
    return stop;
}

static xiaotai_err_t admit_tts(BindDownload *d, const char *code, char *authorization)
{
    Session *s = d->session;
    signal_lock(s);
    Binding *b = s->tts.waiting;
    xiaotai_err_t e = XIAOTAI_OK;
    if (atomic_load(&s->gate) & DRAINING)
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (s->tts.active)
        e = XIAOTAI_ERR_BUSY;
    else if (!b || !b->credentials.temp_token[0] || strcmp(code, b->credentials.code))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        const int64_t deadline = bind_deadline(b);
        if (deadline < d->end)
            d->end = deadline;
        d->unix_s = b->expires_at_unix_s;
        if (!left_ms(deadline))
            e = XIAOTAI_ERR_INVALID_STATE;
        else {
            strcpy(authorization, "Bearer ");
            strcpy(authorization + sizeof("Bearer ") - 1, b->credentials.temp_token);
            s->tts.active = true;
            s->tts.revoked = XIAOTAI_OK;
        }
    }
    signal_unlock(s);
    return e;
}

static bool is_pcm_content_type(const char *value)
{
    while (*value == ' ' || *value == '\t')
        ++value;
    for (const char *p = "audio/pcm"; *p; ++p) {
        char c = *value++;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        if (c != *p)
            return false;
    }
    while (*value == ' ' || *value == '\t')
        ++value;
    return !*value || *value == ';';
}

static xiaotai_err_t fetch_pcm(BindDownload *d, const char *url, const char *authorization,
                               xiaotai_http_response_t *response)
{
    char type[96] = {0};
    xiaotai_http_capture_t capture = {.name = "Content-Type", .value = type, .capacity = sizeof type};
    response->captures = &capture;
    response->capture_count = 1;
    xiaotai_http_header_t header = {"Authorization", authorization};
    xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_GET, .url = url, .headers = &header,
                                  .header_count = 1, .cancelled = tts_cancelled, .cancel_ctx = d};
    xiaotai_http_t *client = NULL;
    xiaotai_err_t e = xiaotai_http_create(NULL, &client);
    if (e)
        return e == XIAOTAI_ERR_NO_MEM ? e : XIAOTAI_FAIL;
    signal_lock(d->session);
    d->session->tts.client = client;
    signal_unlock(d->session);
    req.timeout_ms = left_ms(d->end);
    e = req.timeout_ms ? xiaotai_http_perform(client, &req, response) : XIAOTAI_ERR_TIMEOUT;
    signal_lock(d->session);
    d->session->tts.client = NULL;
    signal_unlock(d->session);
    xiaotai_http_destroy(client);
    if (e == XIAOTAI_ERR_NO_MEM || e == XIAOTAI_ERR_TIMEOUT)
        return e;
    if (e && e != XIAOTAI_ERR_INVALID_SIZE)
        return XIAOTAI_FAIL;
    if (response->status != 200 || response->redirect || capture.count != 1 ||
        capture.truncated || !is_pcm_content_type(type))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (e == XIAOTAI_ERR_INVALID_SIZE || response->size > response->capacity)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (!response->size || response->size % XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_BYTES)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_bind_fetch_tts(Session *s, const char *code, uint32_t ms,
                                                   xiaotai_cloud_service_bind_pcm *out)
{
    if (out)
        out->size = 0;
    if (!s || !code || !ms || !out || !out->data || !out->capacity)
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS; ++i)
        if (code[i] < '0' || code[i] > '9')
            return XIAOTAI_ERR_INVALID_ARG;
    if (code[XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS])
        return XIAOTAI_ERR_INVALID_ARG;

    BindDownload d = {.session = s, .end = after_ms(ms > 600000U ? 600000U : ms)};
    char authorization[XIAOTAI_API_TOKEN_MAX + sizeof("Bearer ")];
    xiaotai_err_t e = admit_tts(&d, code, authorization);
    if (e)
        return e;
    char url[XIAOTAI_ENDPOINT_URL_MAX + sizeof("/v1/device/tts?code=000000")];
    snprintf(url, sizeof url, "%s/v1/device/tts?code=%s", service(s, "device"), code);
    xiaotai_http_response_t response = {.body = out->data, .capacity = out->capacity};
    if (response.capacity > XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES)
        response.capacity = XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES;
    e = fetch_pcm(&d, url, authorization, &response);
    erase(authorization, sizeof authorization);
    erase(url, sizeof url);

    signal_lock(s);
    if (s->tts.revoked)
        e = s->tts.revoked;
    else if (tts_expired(&d))
        e = XIAOTAI_ERR_TIMEOUT;
    if (!e)
        out->size = response.size;
    s->tts.active = false;
    signal_unlock(s);
    if (e)
        erase(out->data, response.size > response.capacity ? response.capacity : response.size);
    return e;
}

static void finish(Attempt *a, xiaotai_err_t result)
{
    bool expired = result == XIAOTAI_ERR_TIMEOUT && !left_ms(bind_deadline(a->binding));
    revoke_tts(a->session, expired ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_STATE);
    a->result = result;
    a->terminal = true;
    atomic_store(&a->discard, true);
    xiaotai_signal_give(&a->work);
    xiaotai_signal_give(&a->changed);
}
static void reject(Attempt *a, Reason reason)
{
    a->binding->fault = reason;
    finish(a, XIAOTAI_ERR_INVALID_RESPONSE);
}
static bool duplicate(const xiaotai_json_doc_t *d, size_t count, int parent, const char *key)
{
    unsigned hits = 0;
    for (size_t i = 1; i < count; i++)
        if (d->tokens[i].parent == parent && xiaotai_json_equals(d, (int)i, key))
            hits++;
    return hits > 1;
}

static void grant(Attempt *a)
{
    Binding *b = a->binding;
    xiaotai_json_token_t tokens[XIAOTAI_API_REPLY_TOKENS];
    xiaotai_json_doc_t doc;
    size_t n;
    Identity id = {.device_id = ""};
    if (memchr(a->data->message, 0, a->used) ||
        xiaotai_json_parse(a->data->message, a->used, tokens, XIAOTAI_API_REPLY_TOKENS, &n, &doc) ||
        tokens[0].type != XIAOTAI_JSON_OBJECT || duplicate(&doc, n, 0, "type"))
        goto malformed;
    int type = xiaotai_json_get(&doc, 0, "type");
    if (type < 0 || tokens[type].type != XIAOTAI_JSON_STRING)
        goto malformed;
    if (!xiaotai_json_equals(&doc, type, "auth_grant"))
        return;
    int payload = xiaotai_json_get(&doc, 0, "payload");
    if (duplicate(&doc, n, 0, "payload") ||
        (payload >= 0 && (duplicate(&doc, n, payload, "device_id") || duplicate(&doc, n, payload, "device_key"))))
        goto malformed;
    xiaotai_api_grant_t kind = xiaotai_api_grant_parse("auth_grant", a->data->message, a->used,
                                                       id.device_id, sizeof id.device_id,
                                                       id.device_key, sizeof id.device_key);
    if (kind == XIAOTAI_API_GRANT_KEEP && b->identity_generation)
        id = b->supplied;
    else if (kind != XIAOTAI_API_GRANT_IDENTITY)
        goto malformed;
    if (b->baseline.device_id[0] && !equal(&b->baseline, &id)) {
        reject(a, XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
    } else {
        revoke_tts(a->session, XIAOTAI_ERR_INVALID_STATE);
        if (!b->baseline.device_id[0])
            b->baseline = id;
        a->received = true;
        xiaotai_signal_give(&a->changed);
        PROBE("grant_ready");
    }
    xiaotai_cloud_service_identity_clear(&id);
    return;
malformed:
    xiaotai_cloud_service_identity_clear(&id);
    reject(a, XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
}

static void fragment(Attempt *a, const Event *e)
{
    if (e->invalid || e->offset != a->used || (a->used && a->total != e->total)) {
        reject(a, XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
        return;
    }
    a->total = e->total;
    memcpy(a->data->message + a->used, e->bytes, e->size);
    a->used += e->size;
    if (a->used == a->total) {
        grant(a);
        erase(a->data->message, a->used);
        a->used = a->total = 0;
    }
}

static xiaotai_err_t start(Attempt *a)
{
    xiaotai_api_binding_t *cred = &a->binding->credentials;
    xiaotai_mqtt_config_t cfg = {.uri = a->uri,
                                 .client_id = cred->temp_client_id,
                                 .username = cred->temp_client_id,
                                 .password = cred->temp_token,
                                 .handler = owner,
                                 .ctx = a};
    xiaotai_mqtt_create_options_t opts = {.struct_size = sizeof opts,
                                          .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED};
    xiaotai_err_t e = xiaotai_mqtt_create_with_options(&cfg, &opts, &a->client);
    if (e == XIAOTAI_ERR_NOT_SUPPORTED) {
        if (a->interval > INT_MAX)
            return XIAOTAI_ERR_INVALID_ARG;
        cfg.reconnect_ms = a->interval;
        e = xiaotai_mqtt_create(&cfg, &a->client);
    }
    if (!e && atomic_load(&a->discard))
        return XIAOTAI_ERR_TIMEOUT;
    if (!e)
        e = xiaotai_mqtt_start(a->client);
    a->started = !e;
    return e;
}

static void subscribe(Attempt *a)
{
    if (atomic_load(&a->phase) != DIAL) {
        finish(a, XIAOTAI_FAIL);
        return;
    }
    atomic_store(&a->phase, SUBSCRIBE);
    xiaotai_mqtt_topic_t topic = {.topic = a->data->cmd, .qos = 1};
    unlock(a);
    xiaotai_err_t e = xiaotai_mqtt_subscribe(a->client, &topic, 1, &a->sub_id);
    lock(a);
    if (!a->terminal && (e || a->sub_id <= 0))
        finish(a, e ? e : XIAOTAI_FAIL);
    else if (!a->terminal)
        a->sub_id_known = true;
}

static void consume(Attempt *a, const Event *e)
{
    if (e->at >= a->deadline) {
        if (e->kind == XIAOTAI_MQTT_WAKE)
            PROBE("marker");
        finish(a, XIAOTAI_ERR_TIMEOUT);
        return;
    }
    switch (e->kind) {
    case XIAOTAI_MQTT_CONNECTED:
        subscribe(a);
        break;
    case XIAOTAI_MQTT_SUBSCRIBED:
        if (e->operation == SUBSCRIBE && !a->ready && e->id > 0 && e->id == a->sub_id) {
            if (!e->accepted)
                reject(a, XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
            else {
                a->ready = true;
                atomic_store(&a->phase, LISTEN);
                xiaotai_signal_give(&a->changed);
            }
        }
        break;
    case XIAOTAI_MQTT_ERROR:
        if (e->invalid && e->id > 0) {
            // The port associates positive protocol-error IDs with SUBACK only.
            if (e->operation == SUBSCRIBE && !a->ready && e->id == a->sub_id)
                reject(a, XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
        } else
            finish(a, XIAOTAI_FAIL);
        break;
    case XIAOTAI_MQTT_DISCONNECTED:
        finish(a, XIAOTAI_FAIL);
        break;
    case XIAOTAI_MQTT_DATA:
        if (a->ready)
            fragment(a, e);
        break;
    case XIAOTAI_MQTT_PUBLISHED:
        if (e->operation == SEND && e->id > 0 && e->id == a->pub_id && a->submitted) {
            a->delivery = XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED;
            a->binding->confirmed = true;
            atomic_store(&a->phase, ACKED);
            finish(a, XIAOTAI_OK);
        }
        break;
    case XIAOTAI_MQTT_WAKE:
        break;
    }
}

static void publish(Attempt *a)
{
    static const char body[] = "{\"ack\":true}";
    a->submitted = true;
    a->delivery = XIAOTAI_CLOUD_SERVICE_UNKNOWN;
    atomic_store(&a->phase, SEND);
    unlock(a);
    xiaotai_err_t e =
        xiaotai_mqtt_publish(a->client, a->data->ack, body, sizeof body - 1, 1, XIAOTAI_MQTT_SEND_NOW, &a->pub_id);
    lock(a);
    if (a->terminal)
        return;
    if (e == XIAOTAI_ERR_NO_MEM || e == XIAOTAI_ERR_INVALID_ARG || e == XIAOTAI_ERR_INVALID_STATE) {
        a->delivery = XIAOTAI_CLOUD_SERVICE_NOT_SENT;
        finish(a, e == XIAOTAI_ERR_INVALID_STATE ? XIAOTAI_FAIL : e);
    } else if (e || a->pub_id <= 0)
        finish(a, XIAOTAI_FAIL);
    else
        a->accepted = true;
}

// The port executor owns a submitted stop until wait_stopped reports a
// terminal result. A timeout only ends one wait. The port decides retry safety.
static void cleanup(Attempt *a)
{
    xiaotai_mqtt_stop_ticket_t ticket = 0;
    bool stopped = !a->started, reported = false;
    int64_t warn = after_ms(2000);
    while (a->client) {
        xiaotai_err_t e;
        if (stopped) {
            e = xiaotai_mqtt_destroy(a->client);
            if (!e)
                break;
        } else if (!ticket) {
            e = xiaotai_mqtt_request_stop(a->client, &ticket);
            if (!e)
                continue;
        } else {
            e = xiaotai_mqtt_wait_stopped(a->client, ticket, 100);
            if (!e) {
                stopped = true;
                continue;
            }
            if (e == XIAOTAI_FAIL)
                ticket = 0;
        }
        if (!reported && !left_ms(warn)) {
            static const char fault[] = "Cloud cleanup stalled. Please restart device.\n";
            xiaotai_console_write(fault, sizeof fault - 1);
            reported = true;
        }
        /* A wait timeout leaves the stop ticket live. Only submission,
         * destruction or terminal failures need a separate retry backoff. */
        if (stopped || !ticket || e != XIAOTAI_ERR_TIMEOUT)
            (void)xiaotai_signal_take(&a->work, reported ? 1000 : 10);
    }
    // Successful destruction fences callbacks. No reader borrows a ring
    // entry beyond consume(), even if the logical grant survives for retry.
    erase(a->data->ring, sizeof a->data->ring);
    erase(a->data->message, sizeof a->data->message);
    atomic_fetch_sub(&occupied, 1);
    atomic_store(&a->finished, true);
    xiaotai_task_exit();
}

// The attempt lock transfers the single consumer role. Only the worker
// handles DIAL (subscribe temporarily releases the lock). The valid ID
// becomes visible under this lock before retiring CONNECTED. No handoff
// occurs during either transport call or before advancing the ring tail.
static void consume_next(Attempt *a, unsigned tail)
{
    Event *event = &a->data->ring[tail % DEPTH];
    consume(a, event);
    erase(event, sizeof *event);
    atomic_store(&a->tail, tail + 1);
}

static void seal_deadline(Attempt *a)
{
    // Snapshot a finite prefix. Never wait for a stalled producer, or
    // search past a disconnect/conflict for an otherwise matching ACK.
    unsigned end = atomic_load(&a->head);
    if (a->accepted || (a->sub_id_known && !a->submitted)) {
        for (unsigned tail = atomic_load(&a->tail); tail != end && !a->terminal; ++tail) {
            if (atomic_load(&a->lost)) {
                finish(a, XIAOTAI_FAIL);
                return;
            }
            consume_next(a, tail);
        }
    }
    if (!a->terminal)
        finish(a, XIAOTAI_ERR_TIMEOUT);
}

static void worker(void *ctx)
{
    Attempt *a = ctx;
    xiaotai_err_t e = start(a);
    lock(a);
    if (e && !a->terminal)
        finish(a, e);
    bool wake_pending = false;
    while (!a->terminal) {
        if (atomic_load(&a->lost)) {
            finish(a, XIAOTAI_FAIL);
            break;
        }
        unsigned tail = atomic_load(&a->tail);
        if (tail != atomic_load(&a->head)) {
            consume_next(a, tail);
#ifdef CLOUD_INTERLEAVING_TEST
            if (a->sub_id > 0 && !a->ready && !a->terminal) {
                unlock(a);
                PROBE("subscription");
                lock(a);
            }
#endif
            continue;
        }
        uint32_t wait = left_ms(a->deadline);
        if (!wait && !wake_pending) {
            // Only the timestamped WAKE callback (or another ordered event)
            // marks the cutoff. Enqueue success says nothing about delivery.
            wake_pending = true;
            unlock(a);
            e = xiaotai_mqtt_wake(a->client);
            PROBE("wake");
            lock(a);
            if (!a->terminal && e)
                finish(a, XIAOTAI_ERR_TIMEOUT);
            continue;
        }
        if (!wait) {
            PROBE("await_marker");
            wait = XIAOTAI_WAIT_FOREVER;
        } else if (a->requested && !a->submitted) {
            PROBE("commit");
            // The lock serializes cancellation. CAS orders submission against
            // callback entry, including a producer that has not published head.
            unsigned drained = tail * 2u;
            if (atomic_compare_exchange_strong(&a->ingress, &drained, drained | 1u)) {
                publish(a);
#ifdef CLOUD_INTERLEAVING_TEST
                unlock(a);
                PROBE("published");
                lock(a);
#endif
                continue;
            }
            PROBE("deferred");
            // The producer signals work after publishing or marking loss.
        }
        unlock(a);
        xiaotai_signal_take(&a->work, wait);
        lock(a);
    }
    unlock(a);
    cleanup(a);
}

static void dispose(Attempt *a)
{
    if (a->data) {
        erase(a->data, sizeof *a->data);
        xiaotai_mem_free(a->data);
        a->data = NULL;
    }
    xiaotai_signal_deinit(&a->changed);
    xiaotai_signal_deinit(&a->work);
    xiaotai_mutex_deinit(&a->lock);
    erase(a, sizeof *a);
    xiaotai_mem_free(a);
}
static bool reap(Binding *b)
{
    if (!b->current)
        return true;
    if (!atomic_load(&b->current->finished))
        return false;
    dispose(b->current);
    b->current = NULL;
    return true;
}
static xiaotai_err_t launch(Session *s, int64_t end)
{
    Binding *b = s->binding;
    if (!service(s, "mqtt"))
        return XIAOTAI_ERR_NOT_FOUND;
    if (strpbrk(b->credentials.temp_client_id, "/+#"))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (atomic_fetch_add(&occupied, 1) >= SLOT_LIMIT) {
        atomic_fetch_sub(&occupied, 1);
        return XIAOTAI_ERR_BUSY;
    }
    Attempt *a = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *a);
    xiaotai_err_t e = XIAOTAI_ERR_NO_MEM;
    if (!a)
        goto fail;
    a->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *a->data);
    if (!a->data)
        goto fail;
    a->binding = b;
    a->session = s;
    a->deadline = end;
    a->uri = service(s, "mqtt");
    uint64_t interval = (uint64_t)s->data->opts.bind_budget_ms + s->data->opts.cleanup_margin_ms;
    a->interval = interval > INT_MAX ? UINT_MAX : (uint32_t)interval;
    snprintf(a->data->cmd, sizeof a->data->cmd, "device/%s/cmd", b->credentials.temp_client_id);
    snprintf(a->data->ack, sizeof a->data->ack, "device/%s/ack", b->credentials.temp_client_id);
    if ((e = xiaotai_mutex_init(&a->lock)))
        goto fail;
    if ((e = xiaotai_signal_init(&a->work)))
        goto mutex;
    if ((e = xiaotai_signal_init(&a->changed)))
        goto work;
    xiaotai_task_config_t cfg = {.name = "bind_guest",
                                 .entry = worker,
                                 .arg = a,
                                 .stack_bytes = 12288,
                                 .stack = XIAOTAI_MEM_BULK,
                                 .priority = 4,
                                 .core = XIAOTAI_CORE_ANY};
    e = xiaotai_task_create(&cfg, &a->worker);
    if (!e) {
        b->current = a;
        b->consumed = true;
        return 0;
    }
    xiaotai_signal_deinit(&a->changed);
work:
    xiaotai_signal_deinit(&a->work);
mutex:
    xiaotai_mutex_deinit(&a->lock);
fail:
    if (a) {
        if (a->data) {
            erase(a->data, sizeof *a->data);
            xiaotai_mem_free(a->data);
        }
        erase(a, sizeof *a);
        xiaotai_mem_free(a);
    }
    atomic_fetch_sub(&occupied, 1);
    return e;
}

// Public calls hold EXCLUSIVE. The attempt lock arbitrates the deadline with
// callback consumption, but never spans a blocking transport operation.
typedef enum { OPEN, RECEIVE, CONFIRM, RETRY } Action;
enum { ABORT_POLL_MS = 100 };
static xiaotai_err_t operate(Session *s, Action op, Grant ref, Grant *out, const Identity *expected,
                             xiaotai_cloud_service_save_state saved, uint32_t ms, Delivery *delivery,
                             Reason *reason)
{
    if (reason)
        *reason = XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (delivery)
        *delivery = XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (out)
        *out = (Grant){.opaque = {0}};
    if (!reason || !ms || (op == RECEIVE && !out) || (op >= CONFIRM && !delivery))
        return XIAOTAI_ERR_INVALID_ARG;
    int64_t end = after_ms(ms);
    // Snapshot before admission: a competing receive must never clear a pending close.
    unsigned epoch = s ? atomic_load(&s->bind_close_epoch) : 0;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    Binding *b = s->binding;
    if (!b || b->closed)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_INVALID_STATE);
    if (b->expires < end)
        end = b->expires;
    Attempt *a = b->current;
    if (a)
        lock(a);
    if (op >= CONFIRM && !valid_ref(b, ref))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (b->fault) {
        *reason = b->fault;
        e = XIAOTAI_ERR_INVALID_RESPONSE;
    } else if (op >= CONFIRM && b->confirmed)
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (op == RETRY) {
        if (!expected || (saved != XIAOTAI_CLOUD_SERVICE_SAVED && saved != XIAOTAI_CLOUD_SERVICE_SAVE_PENDING))
            e = XIAOTAI_ERR_INVALID_ARG;
        else if ((e = field(expected->device_id, 65, true)) == 0 &&
                 (e = field(expected->device_key, 257, true)) == 0) {
            if (!equal(expected, &b->baseline)) {
                *reason = b->fault = XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH;
                if (a && !a->terminal)
                    finish(a, XIAOTAI_ERR_INVALID_RESPONSE);
                e = XIAOTAI_ERR_INVALID_RESPONSE;
            } else if (a && !atomic_load(&a->finished))
                e = XIAOTAI_ERR_BUSY;
        }
    } else if (op == OPEN && (b->consumed || a))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (op == RECEIVE && (!a || b->delivered))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (op == CONFIRM && (!a || a->requested))
        e = XIAOTAI_ERR_INVALID_STATE;
    if (a)
        unlock(a);
    if (e)
        return cloud_leave(s, EXCLUSIVE, e);
    if (!left_ms(end))
        return cloud_leave(s, EXCLUSIVE,
                           b->expires <= xiaotai_time_us() ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT);
    if (op == OPEN || op == RETRY) {
        if (!reap(b))
            return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_BUSY);
        e = launch(s, end);
        if (e)
            return cloud_leave(s, EXCLUSIVE, e);
        a = b->current;
    }
    lock(a);
    if (!a->terminal) {
        a->deadline = end;
        xiaotai_signal_give(&a->work);
    }
    for (;;) {
        if (a->terminal) {
            e = a->result;
            break;
        }
        uint32_t wait = left_ms(end);
        if (!wait) {
            seal_deadline(a);
            PROBE("sealed");
            e = a->result;
            break;
        }
        if (op == OPEN && a->ready) {
            signal_lock(s);
            if (!a->received && atomic_load(&s->bind_close_epoch) == epoch)
                s->tts.waiting = b;
            signal_unlock(s);
            break;
        }
        if (op == RECEIVE) {
            if (atomic_load(&s->bind_close_epoch) != epoch) {
                finish(a, XIAOTAI_ERR_INVALID_STATE);
                e = a->result;
                break;
            }
            if (wait > ABORT_POLL_MS)
                wait = ABORT_POLL_MS;
        }
        if (a->received) {
            if (op == RECEIVE) {
                b->delivered = true;
                *out = b->ref;
                break;
            }
            if (op == RETRY && saved == XIAOTAI_CLOUD_SERVICE_SAVE_PENDING)
                break;
            if (op >= CONFIRM && !a->requested) {
                a->requested = true;
                xiaotai_signal_give(&a->work);
            }
        }
        unlock(a);
        PROBE("wait");
        if (!xiaotai_signal_take(&a->changed, wait)) {
            if (!left_ms(end))
                PROBE("elapsed");
        } else {
            PROBE("notified");
        }
        lock(a);
    }
    if (!a->terminal) {
        a->deadline = b->expires;
        xiaotai_signal_give(&a->work);
    }
    if (delivery)
        *delivery = a->delivery;
    *reason = b->fault;
    unlock(a);
    return cloud_leave(s, EXCLUSIVE, e);
}

xiaotai_err_t cloud_release_binding(Session *s)
{
    Binding *b = s->binding;
    if (!b)
        return 0;
    revoke_tts(s, XIAOTAI_ERR_INVALID_STATE);
    b->closed = true;
    if (!reap(b)) {
        Attempt *a = b->current;
        lock(a);
        if (!a->terminal)
            finish(a, XIAOTAI_ERR_INVALID_STATE);
        /* finish already woke the worker. Repeated close polls must not
         * defeat the backoff of a quarantined stop or destroy. */
        unlock(a);
        return XIAOTAI_ERR_BUSY;
    }
    erase(b, sizeof *b);
    xiaotai_mem_free(b);
    s->binding = NULL;
    return 0;
}
xiaotai_err_t xiaotai_cloud_service_bind_close(Session *s)
{
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e == XIAOTAI_ERR_BUSY) {
        atomic_fetch_add(&s->bind_close_epoch, 1);
        revoke_tts(s, XIAOTAI_ERR_INVALID_STATE);
    }
    if (e)
        return e;
    return cloud_leave(s, EXCLUSIVE, cloud_release_binding(s));
}

static xiaotai_err_t report_binding(Session *s, const xiaotai_cloud_service_report_fields *in,
                                    uint32_t generation, uint32_t ms)
{
    if (!in || !ms)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    Binding *old = s->binding;
    if (old && (old->identity_generation != 0) != (generation != 0)) {
        Attempt *prior = old->current;
        bool draining = prior && atomic_load(&prior->discard) && !atomic_load(&prior->finished);
        return cloud_leave(s, EXCLUSIVE, old->closed || draining ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE);
    }
    // A retry can reap its old client and fail before launching a new one.
    // Its delivered grant still belongs to the logical binding.
    if (old && (old->delivered || (generation && old->current)))
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_BUSY);
    if (old && old->current) {
        // finished publishes the final state after callback quiescence.
        // EXCLUSIVE excludes any public borrower of this attempt.
        Attempt *prior = old->current;
        if (!atomic_load(&prior->finished) || !prior->result || prior->received ||
            old->fault == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH || !reap(old))
            return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_BUSY);
    }
    Binding *b = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *b);
    if (!b)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_NO_MEM);
    CloudBindExpiry exp = {.known = false};
    e = cloud_auth(s, in->identity, in->fingerprint, ms, &b->credentials, &exp);
    bool keep = e == XIAOTAI_ERR_BUSY && old && !old->closed && !old->consumed && left_ms(old->expires) &&
                old->identity_generation == generation &&
                !field(in->fingerprint, sizeof in->fingerprint, true) &&
                !strcmp(in->fingerprint, old->fingerprint) &&
                (in->identity ? equal(&old->supplied, in->identity) : !old->supplied.device_id[0]);
    if (!keep)
        cloud_release_binding(s);
    if (!e) {
        strcpy(b->fingerprint, in->fingerprint);
        b->identity_generation = generation;
        if (in->identity) {
            b->supplied = *in->identity;
            if (!generation)
                b->baseline = b->supplied;
        }
        b->expires = after_ms(s->data->opts.bind_budget_ms);
        if (exp.known) {
            b->expiry_known = true;
            b->expires_at_unix_s = exp.expires_at_unix_s;
            const int64_t server_end = after_ms(exp.remaining_ms);
            if (server_end < b->expires)
                b->expires = server_end;
        }
        b->ref = (Grant){{s->serial, ++s->grant_generation}};
        s->binding = b;
    } else {
        erase(b, sizeof *b);
        xiaotai_mem_free(b);
    }
    return cloud_leave(s, EXCLUSIVE, e);
}
xiaotai_err_t xiaotai_cloud_service_bind_report(Session *s, const xiaotai_cloud_service_report_fields *in,
                                                uint32_t ms)
{
    return report_binding(s, in, 0, ms);
}
xiaotai_err_t xiaotai_cloud_service_rebind_report(Session *s, const xiaotai_cloud_service_report_fields *in,
                                                  uint32_t generation, uint32_t ms)
{
    if (!generation || !in || !in->identity || !in->identity->device_id[0] || !in->identity->device_key[0])
        return XIAOTAI_ERR_INVALID_ARG;
    return report_binding(s, in, generation, ms);
}
xiaotai_err_t xiaotai_cloud_service_bind_code(Session *s, char *code, size_t cap,
                                              xiaotai_cloud_service_expiry *expiry)
{
    if (expiry)
        *expiry = (xiaotai_cloud_service_expiry){.known = false};
    if (code && cap)
        *code = 0;
    if (!code || !expiry)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    Binding *b = s->binding;
    uint32_t rem_ms = (b && !b->closed) ? left_ms(bind_deadline(b)) : 0U;
    if (!b || b->closed || !rem_ms || (b->current && atomic_load(&b->current->discard)))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (cap <= strlen(b->credentials.code))
        e = XIAOTAI_ERR_INVALID_SIZE;
    else {
        strcpy(code, b->credentials.code);
        if (b->expiry_known) {
            expiry->known = true;
            expiry->remaining_ms = rem_ms;
            expiry->expires_at_unix_s = b->expires_at_unix_s;
            expiry->remaining_s = (rem_ms + 999U) / 1000U;
        }
    }
    return cloud_leave(s, EXCLUSIVE, e);
}
xiaotai_err_t xiaotai_cloud_service_bind_open(Session *s, uint32_t ms, Reason *reason)
{
    return operate(s, OPEN, (Grant){.opaque = {0}}, NULL, NULL, XIAOTAI_CLOUD_SERVICE_SAVE_PENDING, ms, NULL, reason);
}
xiaotai_err_t xiaotai_cloud_service_bind_receive(Session *s, uint32_t ms, Grant *out, Reason *reason)
{
    return operate(s, RECEIVE, (Grant){.opaque = {0}}, out, NULL, XIAOTAI_CLOUD_SERVICE_SAVE_PENDING, ms, NULL, reason);
}
xiaotai_err_t xiaotai_cloud_service_bind_read_identity(Session *s, Grant ref, Identity *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_cloud_service_identity_clear(out);
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    Binding *b = s->binding;
    if (!valid_ref(b, ref) || b->identity_generation)
        e = XIAOTAI_ERR_INVALID_STATE;
    else
        *out = b->baseline;
    return cloud_leave(s, EXCLUSIVE, e);
}
xiaotai_err_t xiaotai_cloud_service_rebind_read_identity(Session *s, Grant ref, uint32_t generation,
                                                         Identity *out, bool *replace)
{
    if (out)
        xiaotai_cloud_service_identity_clear(out);
    if (replace)
        *replace = false;
    if (!generation || !out || !replace)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, EXCLUSIVE);
    if (e)
        return e;
    Binding *b = s->binding;
    if (!valid_ref(b, ref) || b->identity_generation != generation)
        return cloud_leave(s, EXCLUSIVE, XIAOTAI_ERR_INVALID_STATE);
    // A late grant can latch a fault after receive handed out the reference.
    Attempt *a = b->current;
    if (a)
        lock(a);
    if (b->fault)
        e = XIAOTAI_ERR_INVALID_RESPONSE;
    else if (!left_ms(b->expires))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        *out = b->baseline;
        *replace = !equal(&b->supplied, &b->baseline);
    }
    if (a)
        unlock(a);
    return cloud_leave(s, EXCLUSIVE, e);
}
xiaotai_err_t xiaotai_cloud_service_bind_confirm(Session *s, Grant ref, uint32_t ms, Delivery *out, Reason *reason)
{
    return operate(s, CONFIRM, ref, NULL, NULL, XIAOTAI_CLOUD_SERVICE_SAVED, ms, out, reason);
}
xiaotai_err_t xiaotai_cloud_service_bind_retry(Session *s, Grant ref, const Identity *expected,
                                               xiaotai_cloud_service_save_state saved, uint32_t ms, Delivery *out,
                                               Reason *reason)
{
    return operate(s, RETRY, ref, NULL, expected, saved, ms, out, reason);
}
