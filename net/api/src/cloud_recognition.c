// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_recognition.h"

/* Opt in at assembly. Unselected targets need neither the parser nor
 * active HTTP cancellation in their minimum port contract. */
#if defined(XIAOTAI_CLOUD_RECOGNITION) && XIAOTAI_CLOUD_RECOGNITION
/* Session admission happens once. A request owns its authorized transport
 * until the caller has joined the worker and released the completed reply. */
#include "recognition_internal.h"
#include "cloud_internal.h"
#include "xiaotai/discovery.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/sys.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_cloud_recognition_request Request;
typedef xiaotai_cloud_recognition_query Query;
typedef xiaotai_cloud_recognition_id RequestId;

enum rec_phase { REC_OPEN, REC_PRE_CANCELLED, REC_RUNNING, REC_CANCELLING, REC_FINISHING, REC_COMPLETE };

typedef struct {
    char head[1280], tail[80], type[128];
    size_t first, last, pos;
    Request *request;
    const void *pcm;
    size_t bytes;
} Form;

typedef struct {
    Query query;
    CloudTicket *ticket;
    uint64_t version;
    char url[768], device[sizeof(((SessionData *)0)->device)];
    char bearer[sizeof(((SessionData *)0)->token) + sizeof("Bearer ") - 1];
    RecReply reply;
    Form form;
} Storage;

struct xiaotai_cloud_recognition_request {
    Storage *store;
    xiaotai_http_t *http;
    xiaotai_mutex_t lock;
    xiaotai_signal_t cancel_done;
    unsigned cancel_pins;
    atomic_uint phase;
    atomic_uint progress;
};

static void rec_lock(Request *r)
{
    (void)xiaotai_mutex_lock(&r->lock, XIAOTAI_WAIT_FOREVER);
}

static void rec_unlock(Request *r)
{
    xiaotai_mutex_unlock(&r->lock);
}

static xiaotai_err_t validate(const Query *q)
{
    if (!q || !q->id.epoch || !q->id.serial || (unsigned)q->op > XIAOTAI_RECOGNITION_SPEECH)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!memchr(q->request_id, 0, sizeof(q->request_id)) || !memchr(q->item_id, 0, sizeof(q->item_id)))
        return XIAOTAI_ERR_INVALID_SIZE;
    if ((q->op == XIAOTAI_RECOGNITION_CONFIG ? q->request_id[0] != 0 : !rec_key(q->request_id)) ||
        (q->op == XIAOTAI_RECOGNITION_SPEECH ? !rec_key(q->item_id) : q->item_id[0] != 0) ||
        (q->op == XIAOTAI_RECOGNITION_SUBMIT) != (q->config_revision != 0))
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static bool token_ok(const char *token, size_t capacity)
{
    for (size_t i = 0; i < capacity; ++i) {
        unsigned char c = (unsigned char)token[i];
        if (!c) return i != 0;
        if (c < 0x20u || c == 0x7fu) return false;
    }
    return false;
}

static bool recognition_origin(const char *url)
{
    if (strncmp(url, "http://", 7)) return false;
    /* The legacy endpoint grammar allows an empty userinfo component.
     * Reject it here without changing discovery for other services. */
    const char *host = url + 7;
    return *host && *host != '/' && !memchr(host, '@', strcspn(host, "/"));
}

xiaotai_err_t xiaotai_cloud_recognition_open(Session *s, const Query *query, Request **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = validate(query);
    if (rc) return rc;
    rc = cloud_enter(s, BUSINESS);
    if (rc) return rc;
    const char *url = service(s, "recognition");
    if (!url || !url[0]) return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NOT_SUPPORTED);
    if (!s->data->device[0] || !memchr(s->data->device, 0, sizeof(s->data->device)))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_RESPONSE);
    Request *request = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*request));
    if (!request) return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    Storage *data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*data));
    if (!data) {
        xiaotai_mem_free(request);
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    }
    /* Discovery deliberately canonicalizes both schemes to http://. Keep
     * its validated authority, port and base path, but recognition always
     * requires TLS. Reserve the extra byte for the longer scheme. */
    if (xiaotai_endpoint_http(url, true, data->url + 1, sizeof(data->url) - 1) ||
        !recognition_origin(data->url + 1)) {
        xiaotai_mem_free(data);
        xiaotai_mem_free(request);
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_RESPONSE);
    }
    memcpy(data->url, "https://", 8);
    rc = xiaotai_mutex_init(&request->lock);
    if (rc) {
        xiaotai_mem_free(data);
        xiaotai_mem_free(request);
        return cloud_leave(s, BUSINESS, rc);
    }
    rc = xiaotai_signal_init(&request->cancel_done);
    if (rc) {
        xiaotai_mutex_deinit(&request->lock);
        xiaotai_mem_free(data);
        xiaotai_mem_free(request);
        return cloud_leave(s, BUSINESS, rc);
    }
    request->store = data;
    atomic_init(&request->phase, REC_OPEN);
    atomic_init(&request->progress, 0);
    data->query = *query;
    data->reply.info.id = query->id;
    data->reply.info.op = query->op;
    memcpy(data->device, s->data->device, sizeof(data->device));
    memcpy(data->bearer, "Bearer ", sizeof("Bearer ") - 1);
    data->ticket = &s->ticket;
    char *token = data->bearer + sizeof("Bearer ") - 1;
    data->version = cloud_token_copy(s, token);
    if (!token_ok(token, XIAOTAI_API_TOKEN_MAX)) {
        (void)xiaotai_cloud_recognition_close(&request);
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_RESPONSE);
    }
    cloud_leave(s, BUSINESS, XIAOTAI_OK);
    rc = xiaotai_http_create(NULL, &request->http);
    if (rc) {
        (void)xiaotai_cloud_recognition_close(&request);
        return rc;
    }
    *out = request;
    return XIAOTAI_OK;
}

static bool current(const Request *r, RequestId id)
{
    return r->store->query.id.epoch == id.epoch && r->store->query.id.serial == id.serial;
}

xiaotai_err_t xiaotai_cloud_recognition_progress(const Request *r, RequestId id, size_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = 0;
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    if (!current(r, id)) return XIAOTAI_ERR_NOT_FOUND;
    *out = atomic_load(&r->progress);
    return XIAOTAI_OK;
}

static bool cancelled(void *ctx)
{
    Request *r = ctx;
    return atomic_load(&r->phase) == REC_CANCELLING;
}

xiaotai_err_t xiaotai_cloud_recognition_cancel(Request *r, RequestId id)
{
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    if (!current(r, id)) return XIAOTAI_ERR_NOT_FOUND;
    xiaotai_http_t *http = NULL;
    rec_lock(r);
    unsigned phase = atomic_load(&r->phase);
    if (phase == REC_OPEN) {
        atomic_store(&r->phase, REC_PRE_CANCELLED);
    } else if (phase == REC_RUNNING) {
        atomic_store(&r->phase, REC_CANCELLING);
        http = r->http;
        if (http) ++r->cancel_pins;
    }
    rec_unlock(r);
    if (http) {
        xiaotai_http_cancel(http);
        rec_lock(r);
        if (--r->cancel_pins == 0U && atomic_load(&r->phase) == REC_FINISHING)
            xiaotai_signal_give(&r->cancel_done);
        rec_unlock(r);
    }
    return XIAOTAI_OK;
}

static int multipart(Form *f, const Query *job)
{
    const uint16_t one = 1;
    if (*(const uint8_t *)&one != 1) return -ENOTSUP;
    char b[64];
    snprintf(b, sizeof(b), "xt-%08x%08x%08x%08x", (unsigned)xiaotai_random(), (unsigned)xiaotai_random(),
             (unsigned)xiaotai_random(), (unsigned)xiaotai_random());
    snprintf(f->type, sizeof(f->type), "multipart/form-data; boundary=%s", b);
#define PART(k, v) "--%s\r\nContent-Disposition: form-data; name=\"" k "\"\r\n\r\n" v "\r\n"
    int n = snprintf(
        f->head, sizeof(f->head),
        PART("request_id", "%s") PART("config_revision", "%llu") PART("media_type", "audio")
            PART("audio_format", "pcm_s16le") PART("sample_rate", "16000") PART(
                "channels", "1") "--%s\r\nContent-Disposition: form-data; name=\"files\"; filename=\"audio.pcm\"\r\n"
                                 "Content-Type: application/octet-stream\r\n\r\n",
        b, job->request_id, b, (unsigned long long)job->config_revision, b, b, b, b, b);
#undef PART
    if (n < 0 || (size_t)n >= sizeof(f->head)) return -EINVAL;
    f->first = (size_t)n;
    n = snprintf(f->tail, sizeof(f->tail), "\r\n--%s--\r\n", b);
    if (n < 0 || (size_t)n >= sizeof(f->tail)) return -EINVAL;
    f->last = (size_t)n;
    return 0;
}
static xiaotai_err_t provide(void *ctx, uint8_t *dst, size_t capacity, size_t *size)
{
    Form *f = ctx;
    if (cancelled(f->request)) return XIAOTAI_ERR_INVALID_STATE;
    const uint8_t *chunks[3] = {(const uint8_t *)f->head, f->pcm, (const uint8_t *)f->tail};
    size_t lengths[3] = {f->first, f->bytes, f->last};
    size_t at = 0;
    *size = 0;
    for (unsigned i = 0; i < 3 && capacity; ++i) {
        if (f->pos < at + lengths[i]) {
            size_t offset = f->pos - at, n = lengths[i] - offset;
            if (n > capacity) n = capacity;
            memcpy(dst + *size, chunks[i] + offset, n);
            f->pos += n;
            capacity -= n;
            *size += n;
            if (i == 1) atomic_store(&f->request->progress, (unsigned)(offset + n));
        }
        at += lengths[i];
    }
    return 0;
}
/* Exactly one winner. After this handoff, cancel cannot change the
 * disposition of the response or straddle ownership of the WAV buffer,
 * and any in-flight xiaotai_http_cancel() must finish before teardown. */
static xiaotai_err_t finish_transfer(Request *r, xiaotai_err_t rc)
{
    rec_lock(r);
    const unsigned prev = atomic_exchange(&r->phase, REC_FINISHING);
    while (r->cancel_pins) {
        rec_unlock(r);
        (void)xiaotai_signal_take(&r->cancel_done, XIAOTAI_WAIT_FOREVER);
        rec_lock(r);
    }
    rec_unlock(r);
    return prev == REC_CANCELLING ? XIAOTAI_ERR_INVALID_STATE : rc;
}

static xiaotai_err_t transmit(Request *r, const void *pcm, size_t bytes, uint32_t timeout_ms)
{
    int64_t deadline = after_ms(timeout_ms);
    Storage *store = r->store;
    RecReply *reply = &store->reply;
    const Query *q = &store->query;
    const bool upload = q->op == XIAOTAI_RECOGNITION_SUBMIT;
    const bool speech = q->op == XIAOTAI_RECOGNITION_SPEECH;
    const bool config = q->op == XIAOTAI_RECOGNITION_CONFIG;
    const char *suffix = config ? "config" : upload ? "requests" : "requests/";
    size_t base = strlen(store->url);
    int n = snprintf(store->url + base, sizeof(store->url) - base, "/v1/recognition/%s%s%s%s", suffix,
                     config || upload ? "" : q->request_id, speech ? "/audio/" : "", speech ? q->item_id : "");
    if (n < 0 || (size_t)n >= sizeof(store->url) - base) return finish_transfer(r, XIAOTAI_ERR_INVALID_SIZE);
    Form *form = &store->form;
    if (upload && multipart(form, q)) return finish_transfer(r, XIAOTAI_ERR_INVALID_ARG);
    size_t capacity = speech ? XIAOTAI_RECOGNITION_WAV_BYTES_MAX : 256u * 1024;
    uint8_t *body = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, capacity);
    if (!body) return finish_transfer(r, XIAOTAI_ERR_NO_MEM);
    xiaotai_http_header_t headers[] = {{"Authorization", store->bearer},
                                       {"Accept", speech ? "audio/wav" : "application/json"},
                                       {"Content-Type", form->type}};
    xiaotai_http_request_t http = {.url = store->url,
                                   .method = upload ? XIAOTAI_HTTP_POST : XIAOTAI_HTTP_GET,
                                   .headers = headers,
                                   .header_count = upload ? 3 : 2,
                                   .timeout_ms = timeout_ms,
                                   /* Speech synthesis may use the entire remaining request budget. */
                                   .io_timeout_ms = 0,
                                   .cancelled = cancelled,
                                   .cancel_ctx = r};
    if (upload) {
        form->request = r;
        form->pcm = pcm;
        form->bytes = bytes;
        http.source = provide;
        http.source_ctx = form;
        http.source_size = form->first + bytes + form->last;
    }
    xiaotai_http_response_t response = {.body = body, .capacity = capacity};
    xiaotai_err_t rc = xiaotai_http_perform(r->http, &http, &response);
    form->pcm = NULL;
    form->request = NULL;
    reply->info.uploaded = atomic_load(&r->progress);
    reply->info.http_status = response.status;
    reply->info.started = reply->info.uploaded || response.stage >= XIAOTAI_HTTP_STAGE_SEND;
    if (!rc && !cancelled(r) && (response.status == 401 || response.status == 410)) {
        CloudRefreshHttp refresh = {.client = r->http, .cancelled = cancelled, .ctx = r};
        rc = cloud_http_auth_result(store->ticket, store->version, deadline, &response, &refresh);
    }
    rc = finish_transfer(r, rc);
    if (!rc) {
        if (response.size > capacity) {
            rc = XIAOTAI_ERR_INVALID_SIZE;
        } else if (speech) {
            /* Inspect only the envelope. Sample format and playback belong
             * to the decoder. Never expose an error body as audio. */
            if (response.status == 200 && response.size >= 44 && !memcmp(body, "RIFF", 4) &&
                !memcmp(body + 8, "WAVE", 4)) {
                reply->wav = body;
                reply->size = response.size;
                return XIAOTAI_OK;
            }
            rc = XIAOTAI_ERR_INVALID_RESPONSE;
        } else {
            int result = rec_parse_response((const char *)body, response.size, store->device, q->request_id, reply);
            if (result == -ENOMEM)
                rc = XIAOTAI_ERR_NO_MEM;
            else if (result == -E2BIG)
                rc = XIAOTAI_ERR_INVALID_SIZE;
            else if (result)
                rc = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }
    erase(body, response.size < capacity ? response.size : capacity);
    xiaotai_mem_free(body);
    return rc;
}

xiaotai_err_t xiaotai_cloud_recognition_execute(Request *r, const void *pcm, size_t bytes, uint32_t timeout_ms)
{
    if (!r || !timeout_ms || timeout_ms > 600000U) return XIAOTAI_ERR_INVALID_ARG;
    if (r->store->query.op == XIAOTAI_RECOGNITION_SUBMIT) {
        if (!pcm) return XIAOTAI_ERR_INVALID_ARG;
        if (bytes < 32000 || bytes > 1920000 || bytes % 2) return XIAOTAI_ERR_INVALID_SIZE;
    } else if (pcm || bytes)
        return XIAOTAI_ERR_INVALID_ARG;
    rec_lock(r);
    unsigned phase = atomic_load(&r->phase);
    if (phase == REC_OPEN) {
        atomic_store(&r->phase, REC_RUNNING);
    } else if (phase == REC_PRE_CANCELLED) {
        atomic_store(&r->phase, REC_FINISHING);
    }
    rec_unlock(r);
    xiaotai_err_t rc;
    if (phase == REC_OPEN) {
        rc = transmit(r, pcm, bytes, timeout_ms);
    } else if (phase == REC_PRE_CANCELLED) {
        rc = XIAOTAI_ERR_INVALID_STATE;
    } else
        return XIAOTAI_ERR_INVALID_STATE;
    erase(r->store->bearer, sizeof(r->store->bearer));
    r->store->reply.info.error = rc;
    rec_lock(r);
    atomic_store(&r->phase, REC_COMPLETE);
    rec_unlock(r);
    return rc;
}

static const RecReply *finished(const Request *r)
{
    return atomic_load(&r->phase) == REC_COMPLETE ? &r->store->reply : NULL;
}

xiaotai_err_t xiaotai_cloud_recognition_read(const Request *r, xiaotai_cloud_recognition_info *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    const RecReply *reply = finished(r);
    if (!reply) return XIAOTAI_ERR_INVALID_STATE;
    *out = reply->info;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_recognition_scheme_at(const Request *r, uint32_t i,
                                                  xiaotai_cloud_recognition_scheme *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    const RecReply *p = finished(r);
    if (!p || p->info.error || p->info.op != XIAOTAI_RECOGNITION_CONFIG) return XIAOTAI_ERR_INVALID_STATE;
    if (i >= p->info.scheme_count) return XIAOTAI_ERR_NOT_FOUND;
    *out = p->data.scheme[i];
    return XIAOTAI_OK;
}

static bool task(const RecReply *p)
{
    return p->info.op == XIAOTAI_RECOGNITION_SUBMIT || p->info.op == XIAOTAI_RECOGNITION_STATUS;
}

xiaotai_err_t xiaotai_cloud_recognition_result_at(const Request *r, uint32_t i,
                                                  xiaotai_cloud_recognition_result *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    const RecReply *p = finished(r);
    if (!p || p->info.error || !task(p)) return XIAOTAI_ERR_INVALID_STATE;
    if (i >= p->info.result_count) return XIAOTAI_ERR_NOT_FOUND;
    *out = p->data.row[i].result;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_recognition_read_text(const Request *r, xiaotai_cloud_recognition_text field_id,
                                                  uint32_t i, uint32_t label, char *dst, size_t capacity,
                                                  size_t *needed)
{
    if (dst && capacity) dst[0] = 0;
    if (!needed) return XIAOTAI_ERR_INVALID_ARG;
    *needed = 0;
    if (!r || (!dst && capacity) || (unsigned)field_id > XIAOTAI_RECOGNITION_LABEL ||
        (field_id != XIAOTAI_RECOGNITION_LABEL && label) || (field_id < XIAOTAI_RECOGNITION_SUMMARY && i))
        return XIAOTAI_ERR_INVALID_ARG;
    const RecReply *p = finished(r);
    if (!p || (p->info.error && field_id != XIAOTAI_RECOGNITION_MESSAGE)) return XIAOTAI_ERR_INVALID_STATE;
    const char *value = NULL;
    if (field_id == XIAOTAI_RECOGNITION_MESSAGE)
        value = p->message;
    else if (field_id == XIAOTAI_RECOGNITION_REASON && p->info.op == XIAOTAI_RECOGNITION_CONFIG)
        value = p->reason;
    else if (!task(p) || field_id == XIAOTAI_RECOGNITION_REASON)
        return XIAOTAI_ERR_INVALID_STATE;
    else if (field_id == XIAOTAI_RECOGNITION_TASK_ERROR)
        value = p->task_error;
    else {
        if (i >= p->info.result_count) return XIAOTAI_ERR_NOT_FOUND;
        const RecRow *row = &p->data.row[i];
        switch (field_id) {
        case XIAOTAI_RECOGNITION_SUMMARY:
            value = row->summary;
            break;
        case XIAOTAI_RECOGNITION_UNCERTAINTY:
            value = row->uncertainty;
            break;
        case XIAOTAI_RECOGNITION_DETAILS:
            value = row->details;
            break;
        case XIAOTAI_RECOGNITION_RESULT_ERROR:
            value = row->error;
            break;
        case XIAOTAI_RECOGNITION_SPEECH_ERROR:
            value = row->speech_error;
            break;
        case XIAOTAI_RECOGNITION_LABEL:
            if (label >= row->result.label_count) return XIAOTAI_ERR_NOT_FOUND;
            value = row->labels[label];
            break;
        default:
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    if (!value) value = "";
    *needed = strlen(value) + 1;
    if (capacity < *needed) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(dst, value, *needed);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_recognition_take_audio(Request *r, uint8_t **wav, size_t *size)
{
    if (!r || !wav || !size || *wav) return XIAOTAI_ERR_INVALID_ARG;
    const RecReply *p = finished(r);
    if (!p || p->info.error || !p->wav) return XIAOTAI_ERR_INVALID_STATE;
    *wav = p->wav;
    *size = p->size;
    r->store->reply.wav = NULL;
    r->store->reply.size = 0;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_recognition_close(Request **owner)
{
    if (!owner) return XIAOTAI_ERR_INVALID_ARG;
    Request *r = *owner;
    if (!r) return XIAOTAI_OK;
    rec_lock(r);
    const unsigned phase = atomic_load(&r->phase);
    const bool busy = phase == REC_RUNNING || phase == REC_CANCELLING || phase == REC_FINISHING ||
                      r->cancel_pins != 0U;
    rec_unlock(r);
    if (busy) return XIAOTAI_ERR_BUSY;
    if (r->http) xiaotai_http_destroy(r->http);
    xiaotai_signal_deinit(&r->cancel_done);
    xiaotai_mutex_deinit(&r->lock);
    rec_dispose(&r->store->reply);
    erase(r->store, sizeof(*r->store));
    xiaotai_mem_free(r->store);
    xiaotai_mem_free(r);
    *owner = NULL;
    return XIAOTAI_OK;
}
#endif
