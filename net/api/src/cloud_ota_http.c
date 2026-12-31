// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
#include "cloud_ota_internal.h"
#include "xiaotai/json.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/hash.h"

/* Only the authenticated device-service origin is configured. Never
 * reconstruct a TLS address from a normalized discovery endpoint. */
#ifndef XIAOTAI_OTA_DEVICE_ORIGIN
#define XIAOTAI_OTA_DEVICE_ORIGIN ""
#endif
static const char device[] = XIAOTAI_OTA_DEVICE_ORIGIN;
static const char query_url[] = XIAOTAI_OTA_DEVICE_ORIGIN "/v1/device/ota/check";

/* Same optional discovery entry as the HAL adapters. Not referenced by
 * builds without the selected transfer capability. */
extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

static bool origin(const char *base)
{
    return cloud_ota_https_url(base) && !strpbrk(base + 8, "/?");
}

bool cloud_ota_trusted_device(const char *body, size_t bytes)
{
    if (sizeof(device) <= 9U || !origin(device) || !body || bytes > XIAOTAI_DISCOVERY_DOCUMENT_MAX) return false;
    if (bytes >= 3 && !memcmp(body, "\xEF\xBB\xBF", 3)) {
        body += 3;
        bytes -= 3;
    }
    /* Size the table to the original document. First-match string lookup
     * alone would not let us reject a duplicate device service. */
    size_t count;
    if (xiaotai_json_parse(body, bytes, NULL, 0, &count, NULL) || !count) return false;
    xiaotai_json_token_t *tokens = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, sizeof *tokens);
    if (!tokens) return false;
    xiaotai_json_doc_t doc;
    bool found = false;
    if (!xiaotai_json_parse(body, bytes, tokens, count, &count, &doc) &&
        tokens[0].type == XIAOTAI_JSON_OBJECT) {
        for (size_t i = 1; i < count; ++i) {
            if (tokens[i].parent != 0 || !xiaotai_json_equals(&doc, (int)i, "device-srv")) continue;
            if (found || !xiaotai_json_equals(&doc, (int)i + 1, device)) {
                found = false;
                break;
            }
            found = true;
        }
    }
    xiaotai_mem_free(tokens);
    return found;
}

static OtaResult response_status(const xiaotai_http_response_t *reply)
{
    if (reply->redirect || (reply->status >= 300 && reply->status < 400)) return XIAOTAI_CLOUD_OTA_NOT_ALLOWED;
    return reply->status == 200 ? XIAOTAI_CLOUD_OTA_OK : XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
}

static bool current(const OtaOffer *offer);

/* The request may wait for the HTTP client or the digest backend after
 * preflight. Check once more when the port claims it, before transport. */
static bool stop_before_io(void *ctx)
{
    OtaTransfer *t = ctx;
    return cloud_ota_cancelled(t->session) || (t->chunk && !current(t->offer));
}

static OtaResult perform(OtaTransfer *t, xiaotai_http_request_t *req, xiaotai_http_response_t *reply,
                         uint64_t version)
{
    xiaotai_http_t *client = NULL;
    xiaotai_err_t err = xiaotai_http_create(NULL, &client);
    if (err) return err == XIAOTAI_ERR_NO_MEM ? XIAOTAI_CLOUD_OTA_NO_MEM : XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
    if (!cloud_ota_attach(t->session, client)) {
        xiaotai_http_destroy(client);
        return XIAOTAI_CLOUD_OTA_CANCELLED;
    }
    req->cancelled = stop_before_io;
    req->cancel_ctx = t;
    req->timeout_ms = left_ms(t->deadline);
    req->io_timeout_ms = req->timeout_ms > 5000U ? 5000U : req->timeout_ms;
    if (t->chunk && !current(t->offer)) err = XIAOTAI_ERR_INVALID_STATE;
    else err = req->timeout_ms ? xiaotai_http_perform(client, req, reply) : XIAOTAI_ERR_TIMEOUT;
    if (!err && !t->chunk && (reply->status == 401 || reply->status == 410)) {
        CloudRefreshHttp refresh = {.client = client, .token_url = XIAOTAI_OTA_DEVICE_ORIGIN XIAOTAI_API_PATH_TOKEN,
                                    .cancelled = stop_before_io, .ctx = t};
        err = cloud_http_auth_result(&t->session->ticket, version, t->deadline, reply, &refresh);
    }
    cloud_ota_detach(t->session);
    xiaotai_http_destroy(client);
    if (err == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) return (OtaResult)XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND;
    if (err == XIAOTAI_ERR_INVALID_STATE && t->chunk && !current(t->offer))
        return XIAOTAI_CLOUD_OTA_MISMATCH;
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_CLOUD_OTA_TIMEOUT;
    if (err == XIAOTAI_ERR_NOT_SUPPORTED) return XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    if (err == XIAOTAI_ERR_NO_MEM) return XIAOTAI_CLOUD_OTA_NO_MEM;
    const OtaResult status = response_status(reply);
    if (status == XIAOTAI_CLOUD_OTA_NOT_ALLOWED || (reply->status && reply->status != 200)) return status;
    if (err == XIAOTAI_ERR_INVALID_SIZE) return XIAOTAI_CLOUD_OTA_MISMATCH;
    return err ? XIAOTAI_CLOUD_OTA_TRANSFER_FAILED : status;
}

static bool current(const OtaOffer *offer)
{
    if (offer->expiry.unix_s)
        return xiaotai_clock_synced() && xiaotai_clock_unix_ms() / 1000 < offer->expiry.unix_s;
    return !offer->expiry.ttl_s ||
           xiaotai_time_us() - offer->issued_us < (int64_t)offer->expiry.ttl_s * 1000000LL;
}

typedef struct {
    char bearer[sizeof(((SessionData *)0)->token) + sizeof("Bearer ")];
    char request[512];
    char reply[4096];
} QueryBuffers;

static OtaResult query(OtaTransfer *t, QueryBuffers *buf)
{
    char *token = buf->bearer + 7;
    uint64_t version = cloud_token_copy(t->session, token);
    const size_t size = strnlen(token, sizeof t->session->data->token);
    if (!size || size == sizeof t->session->data->token) return XIAOTAI_CLOUD_OTA_INVALID_STATE;
    for (size_t i = 0; i < size; ++i)
        if ((unsigned char)token[i] <= 32 || (unsigned char)token[i] >= 127)
            return XIAOTAI_CLOUD_OTA_INVALID_STATE;
    memcpy(buf->bearer, "Bearer ", 7);
    const OtaQuery *in = &t->offer->input;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, buf->request, sizeof buf->request);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "board_model", in->board_model);
    xiaotai_json_put_string(&w, "chip_model", in->chip_model);
    xiaotai_json_put_string(&w, "firmware_family", in->firmware_family);
    xiaotai_json_put_string(&w, "firmware_version", in->firmware_version);
    xiaotai_json_put_int(&w, "build_number", in->build_number);
    xiaotai_json_object_end(&w);
    size_t bytes = 0;
    if (xiaotai_json_writer_end(&w, &bytes)) return XIAOTAI_CLOUD_OTA_INVALID_ARG;
    const xiaotai_http_header_t headers[] = {{"Authorization", buf->bearer}, {"Content-Type", "application/json"}};
    xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_POST, .url = query_url, .headers = headers,
                                  .header_count = 2, .body = (uint8_t *)buf->request, .body_size = bytes};
    xiaotai_http_response_t reply = {.body = (uint8_t *)buf->reply, .capacity = sizeof buf->reply};
    t->offer->issued_us = xiaotai_time_us();
    OtaResult result = perform(t, &req, &reply, version);
    if (result) return result;
    result = cloud_ota_parse(in, buf->reply, reply.size, &t->offer->snapshot,
                             t->offer->url, sizeof t->offer->url, &t->offer->expiry);
    if (result != XIAOTAI_CLOUD_OTA_AVAILABLE) return result;
    return current(t->offer) ? result : XIAOTAI_CLOUD_OTA_MISMATCH;
}

typedef struct {
    OtaTransfer *transfer;
    xiaotai_http_response_t reply;
    const xiaotai_hash_ops_t *ops;
    xiaotai_hash_t *hash;
    uint32_t limit, offset;
    OtaResult failure;
} Stream;

static OtaResult accept(Stream *s, const uint8_t *data, size_t n)
{
    OtaTransfer *t = s->transfer;
    const uint32_t expected = t->offer->snapshot.image_bytes;
    OtaResult rc = response_status(&s->reply);
    if (rc) return rc;
    if ((s->reply.content_length >= 0 && s->reply.content_length != expected) ||
        n > expected - s->offset) return XIAOTAI_CLOUD_OTA_MISMATCH;
    while (n) {
        if (cloud_ota_cancelled(t->session)) return XIAOTAI_CLOUD_OTA_CANCELLED;
        uint32_t part = n > s->limit ? s->limit : (uint32_t)n;
        if (s->ops->update(s->hash, data, part)) return XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
        rc = cloud_ota_deliver(t, s->offset, data, part);
        if (rc) return rc;
        data += part;
        s->offset += part;
        n -= part;
    }
    return XIAOTAI_CLOUD_OTA_OK;
}

static xiaotai_err_t sink(void *ctx, const uint8_t *data, size_t n)
{
    Stream *s = ctx;
    if (!s->failure) s->failure = accept(s, data, n);
    return s->failure ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static OtaResult download(OtaTransfer *t)
{
    const OtaOffer *offer = t->offer;
    if (!cloud_ota_https_url(offer->url)) return XIAOTAI_CLOUD_OTA_NOT_ALLOWED;
    if (!current(offer) || !offer->snapshot.image_bytes ||
        offer->snapshot.image_bytes > offer->input.max_image_bytes) return XIAOTAI_CLOUD_OTA_MISMATCH;
    const xiaotai_chip_cap_t *discovery = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!discovery || discovery->struct_size < sizeof *discovery ||
        discovery->id != XIAOTAI_CHIP_DISCOVERY || discovery->major != XIAOTAI_CHIP_API_VERSION_MAJOR ||
        discovery->minor < 5U) return XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_HASH);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_HASH ||
        cap->major != XIAOTAI_HASH_API_VERSION_MAJOR || !(cap->features & XIAOTAI_HASH_SHA256) ||
        !cap->limit || !cap->ops || cap->ops_size < sizeof(xiaotai_hash_ops_t))
        return XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    Stream stream = {.transfer = t, .ops = cap->ops, .limit = cap->limit};
    const xiaotai_hash_ops_t *ops = stream.ops;
    if (!ops->begin || !ops->update || !ops->finish || !ops->abort) return XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    const xiaotai_err_t err = ops->begin(&stream.hash);
    if (err) return err == XIAOTAI_ERR_NO_MEM ? XIAOTAI_CLOUD_OTA_NO_MEM : XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
    /* A separate request, never a reused authenticated connection. */
    xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_GET, .url = offer->url};
    stream.reply = (xiaotai_http_response_t){.sink = sink, .sink_ctx = &stream,
                                             .sink_limit = offer->snapshot.image_bytes};
    OtaResult result = perform(t, &req, &stream.reply, 0);
    if (stream.failure) result = stream.failure;
    if (!result && stream.offset != offer->snapshot.image_bytes) result = XIAOTAI_CLOUD_OTA_MISMATCH;
    if (result) {
        (void)ops->abort(&stream.hash);
        return result;
    }
    uint8_t actual[32];
    if (ops->finish(&stream.hash, actual)) return XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
    return memcmp(actual, offer->snapshot.sha256, sizeof actual)
           ? XIAOTAI_CLOUD_OTA_MISMATCH : XIAOTAI_CLOUD_OTA_OK;
}

OtaResult cloud_ota_request(OtaTransfer *t)
{
    if (!device[0]) return XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    if (!t->session->ota_trusted) return XIAOTAI_CLOUD_OTA_NOT_ALLOWED;
    if (t->chunk) return download(t);
    QueryBuffers *buf = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *buf);
    if (!buf) return XIAOTAI_CLOUD_OTA_NO_MEM;
    OtaResult rc = query(t, buf);
    erase(buf, sizeof *buf);
    xiaotai_mem_free(buf);
    return rc;
}
#endif
