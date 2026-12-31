// SPDX-License-Identifier: MIT
/* HTTP port on ESP-IDF (xiaotai/port/http.h), on the platform's blocking
 * esp_http_client: one native client per origin, blocking socket operations
 * bounded by the request's I/O budget. No custom transport and no polling of
 * a non-blocking TLS socket: the TLS record layer stays inside esp-tls, which
 * reads with the socket timeout esp_http_client sets.
 *
 * The shared rules (port/common/http_rules.c) validate the request, read the
 * captured headers and bound the body, as on the host. Between socket
 * operations the client checks the cancellation and the whole request's
 * deadline; each operation waits at most what is left of both (io_timeout_ms
 * or the rest of timeout_ms).
 *
 * Known limits of the platform client: resolve and connect are one stage
 * (timing.resolve_ms stays 0, timing.connect_ms holds both), and a response
 * that has neither Content-Length nor chunked framing is read as empty.
 * Stack: a request runs the platform's HTTP and TLS frames; give the calling
 * task at least 6 KB, 8 KB for https://. */
#include "xiaotai/port/http.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "http_rules.h"
#include "sdkconfig.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include "lwip/sockets.h"

enum { IDLE, RUNNING, CANCELLED };
#define RX_DEFAULT 2048U
#define TX_DEFAULT 1024U
#define READ_PIECE 512U
#define INC(field) atomic_fetch_add_explicit(&s_totals.field, 1, memory_order_relaxed)

static struct {
    atomic_uint requests, completed, failed, timeouts, oversize, cancelled, connections, reused;
} s_totals;

struct xiaotai_http {
    atomic_uint state;
    xiaotai_http_options_t options;
    esp_http_client_handle_t native;
    http_origin_t origin;        /* of native */
    bool kept;                   /* native holds an open connection for the next request */
    /* The running request, for the header callback. */
    xiaotai_http_response_t *response;
    bool peer_closes;
};

static uint32_t since_ms(int64_t start) { return (uint32_t)((xiaotai_time_us() - start) / 1000); }

static esp_err_t on_event(esp_http_client_event_t *event)
{
    xiaotai_http_t *client = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER && client && client->response)
        http_rules_header(client->response, event->header_key, event->header_value, &client->peer_closes);
    return ESP_OK;
}

static void drop_native(xiaotai_http_t *client)
{
    if (client->native) {
        (void)esp_http_client_close(client->native);
        (void)esp_http_client_cleanup(client->native);
    }
    client->native = NULL;
    client->kept = false;
}

xiaotai_err_t xiaotai_http_create(const xiaotai_http_options_t *options, xiaotai_http_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    xiaotai_http_t *client = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*client));
    if (!client) return XIAOTAI_ERR_NO_MEM;
    if (options) client->options = *options;
    if (!client->options.rx_buffer_bytes) client->options.rx_buffer_bytes = RX_DEFAULT;
    if (!client->options.tx_buffer_bytes) client->options.tx_buffer_bytes = TX_DEFAULT;
    atomic_init(&client->state, IDLE);
    *out = client;
    return XIAOTAI_OK;
}

void xiaotai_http_destroy(xiaotai_http_t *client)
{
    if (!client) return;
    drop_native(client);
    xiaotai_mem_free(client);
}

static esp_http_client_method_t native_method(xiaotai_http_method_t method)
{
    switch (method) {
    case XIAOTAI_HTTP_POST: return HTTP_METHOD_POST;
    case XIAOTAI_HTTP_PUT: return HTTP_METHOD_PUT;
    case XIAOTAI_HTTP_DELETE: return HTTP_METHOD_DELETE;
    default: return HTTP_METHOD_GET;
    }
}

/* What is left for the next socket operation, at least 1 ms; 0 when the
 * request's time is up. */
static int budget_ms(const xiaotai_http_request_t *request, int64_t start)
{
    return (int)http_rules_io_budget(request, since_ms(start));
}

/* XIAOTAI_OK while the request may go on; when timeout_ms is non-NULL,
 * receives the positive per-operation budget from the same clock reading. */
static xiaotai_err_t still_running_budget(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                          int64_t start, int *timeout_ms)
{
    if (atomic_load_explicit(&client->state, memory_order_acquire) == CANCELLED) return XIAOTAI_ERR_INVALID_STATE;
    const int ms = budget_ms(request, start);
    if (ms <= 0) return XIAOTAI_ERR_TIMEOUT;
    if (timeout_ms) *timeout_ms = ms;
    return XIAOTAI_OK;
}

/* XIAOTAI_OK while the request may go on. */
static xiaotai_err_t still_running(xiaotai_http_t *client, const xiaotai_http_request_t *request, int64_t start)
{
    return still_running_budget(client, request, start, NULL);
}

/* A native client for the request's origin; reuses the kept one when the
 * origin and scheme match. */
static xiaotai_err_t prepare_native(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                    const http_origin_t *origin, int timeout_ms)
{
    if (client->native && !http_rules_same_origin(&client->origin, origin)) drop_native(client);
    if (client->native && !client->kept) drop_native(client);
    if (!client->native) {
#if !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        if (origin->tls) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
        const esp_http_client_config_t config = {
            .url = request->url,
            .method = native_method(request->method),
            .timeout_ms = timeout_ms,
            .disable_auto_redirect = true,
            .max_redirection_count = 0,
            .max_authorization_retries = -1,
            .event_handler = on_event,
            .user_data = client,
            .buffer_size = client->options.rx_buffer_bytes,
            .buffer_size_tx = client->options.tx_buffer_bytes,
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
            .crt_bundle_attach = origin->tls ? esp_crt_bundle_attach : NULL,
#endif
        };
        client->native = esp_http_client_init(&config);
        if (!client->native) return XIAOTAI_ERR_NO_MEM;
        client->origin = *origin;
        return XIAOTAI_OK;
    }
    if (esp_http_client_set_url(client->native, request->url) != ESP_OK ||
        esp_http_client_set_method(client->native, native_method(request->method)) != ESP_OK ||
        esp_http_client_set_timeout_ms(client->native, timeout_ms) != ESP_OK)
        return XIAOTAI_FAIL;
    return XIAOTAI_OK;
}

static xiaotai_err_t send_body(xiaotai_http_t *client, const xiaotai_http_request_t *request, int64_t start)
{
    if (request->body) {
        const char *data = request->body;
        size_t left = request->body_size;
        while (left) {
            int ms = 0;
            const xiaotai_err_t running = still_running_budget(client, request, start, &ms);
            if (running != XIAOTAI_OK) return running;
            (void)esp_http_client_set_timeout_ms(client->native, ms);
            const int piece = left > INT32_MAX ? INT32_MAX : (int)left;
            const int sent = esp_http_client_write(client->native, data, piece);
            if (sent <= 0) return XIAOTAI_FAIL;
            data += sent;
            left -= (size_t)sent;
        }
        return XIAOTAI_OK;
    }
    if (!request->source) return XIAOTAI_OK;
    uint8_t chunk[HTTP_CHUNK_MAX];
    size_t left = request->source_size;
    while (left) {
        const xiaotai_err_t running = still_running(client, request, start);
        if (running != XIAOTAI_OK) return running;
        size_t size = 0;
        const xiaotai_err_t produced = http_rules_source(request, chunk, left, &size);
        if (produced != XIAOTAI_OK) return produced;
        size_t done = 0;
        while (done < size) {
            int ms = 0;
            const xiaotai_err_t write_running = still_running_budget(client, request, start, &ms);
            if (write_running != XIAOTAI_OK) return write_running;
            (void)esp_http_client_set_timeout_ms(client->native, ms);
            const int sent = esp_http_client_write(client->native, (const char *)chunk + done, (int)(size - done));
            if (sent <= 0) return XIAOTAI_FAIL;
            done += (size_t)sent;
        }
        left -= size;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t receive_body(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                  xiaotai_http_response_t *response, int64_t start)
{
    char piece[READ_PIECE];
    for (;;) {
        int ms = 0;
        const xiaotai_err_t running = still_running_budget(client, request, start, &ms);
        if (running != XIAOTAI_OK) return running;
        (void)esp_http_client_set_timeout_ms(client->native, ms);
        const int got = esp_http_client_read(client->native, piece, (int)sizeof(piece));
        if (got > 0) {
            const xiaotai_err_t consumed = http_rules_consume(response, (const uint8_t *)piece, (size_t)got);
            if (consumed != XIAOTAI_OK) return consumed;
            continue;
        }
        if (got == -ESP_ERR_HTTP_EAGAIN) return XIAOTAI_ERR_TIMEOUT;
        if (got == 0 && esp_http_client_is_complete_data_received(client->native)) return XIAOTAI_OK;
        response->receive_fault =
            response->size ? XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED : XIAOTAI_HTTP_RECEIVE_FAULT_BODY;
        response->platform_error = esp_http_client_get_errno(client->native);
        return XIAOTAI_FAIL;
    }
}

/* Runs one exchange on client->native; fills the stage and timing. */
static xiaotai_err_t exchange(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                              xiaotai_http_response_t *response, int64_t start)
{
    for (size_t i = 0; i < request->header_count; ++i) {
        if (esp_http_client_set_header(client->native, request->headers[i].name, request->headers[i].value) !=
            ESP_OK)
            return XIAOTAI_ERR_NO_MEM;
    }
    const size_t body = request->body ? request->body_size : request->source_size;
    if (body > INT32_MAX) return XIAOTAI_ERR_INVALID_ARG;

    response->stage = XIAOTAI_HTTP_STAGE_CONNECT;
    int64_t mark = xiaotai_time_us();
    const bool reusing = client->kept;
    client->kept = false;
    esp_err_t err = esp_http_client_open(client->native, (int)body);
    if (err != ESP_OK) {
        response->platform_error = esp_http_client_get_errno(client->native);
        return still_running(client, request, start) == XIAOTAI_ERR_TIMEOUT ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
    }
    response->reused = reusing;
    if (reusing) INC(reused);
    else {
        INC(connections);
        response->timing.connect_ms = since_ms(mark);
    }

    response->stage = XIAOTAI_HTTP_STAGE_SEND;
    mark = xiaotai_time_us();
    xiaotai_err_t result = send_body(client, request, start);
    response->timing.send_ms = since_ms(mark);
    if (result != XIAOTAI_OK) return result;

    response->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    mark = xiaotai_time_us();
    int ms = 0;
    result = still_running_budget(client, request, start, &ms);
    if (result != XIAOTAI_OK) return result;
    (void)esp_http_client_set_timeout_ms(client->native, ms);
    const int64_t length = esp_http_client_fetch_headers(client->native);
    response->timing.wait_ms = since_ms(mark);
    if (length == -ESP_ERR_HTTP_EAGAIN) return XIAOTAI_ERR_TIMEOUT;
    response->status = esp_http_client_get_status_code(client->native);
    if (length < 0 || response->status <= 0) {
        response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
        response->platform_error = esp_http_client_get_errno(client->native);
        return XIAOTAI_FAIL;
    }
    response->content_length = esp_http_client_is_chunked_response(client->native) ? -1 : length;
    if (response->content_length >= 0 && (uint64_t)response->content_length > http_rules_receive_limit(response) &&
        (response->body || response->sink))
        return XIAOTAI_ERR_INVALID_SIZE;

    mark = xiaotai_time_us();
    result = receive_body(client, request, response, start);
    response->timing.receive_ms = since_ms(mark);
    if (result == XIAOTAI_OK) response->stage = XIAOTAI_HTTP_STAGE_DONE;
    return result;
}

xiaotai_err_t xiaotai_http_perform(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                   xiaotai_http_response_t *response)
{
    if (!client || !request || !response) return XIAOTAI_ERR_INVALID_ARG;
    http_rules_reset(response);
    http_origin_t origin;
    xiaotai_err_t result = http_rules_validate(request, response, &origin);
    if (result != XIAOTAI_OK) return result;
    unsigned idle = IDLE;
    if (!atomic_compare_exchange_strong(&client->state, &idle, RUNNING)) return XIAOTAI_ERR_INVALID_STATE;
    if (request->cancelled && request->cancelled(request->cancel_ctx)) {
        atomic_store(&client->state, IDLE);
        drop_native(client);
        INC(cancelled);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const int64_t start = xiaotai_time_us();
    INC(requests);
    client->response = response;
    client->peer_closes = false;
    result = prepare_native(client, request, &origin, budget_ms(request, start));
    if (result == XIAOTAI_OK) result = exchange(client, request, response, start);
    if (client->native) {
        for (size_t i = 0; i < request->header_count; ++i)
            (void)esp_http_client_delete_header(client->native, request->headers[i].name);
    }
    response->timing.total_ms = since_ms(start);
    client->response = NULL;

    const bool cancelled = atomic_exchange(&client->state, IDLE) == CANCELLED;
    if (cancelled && result == XIAOTAI_OK) {
        /* The response is complete; the cancellation came too late to matter. */
    } else if (cancelled || result == XIAOTAI_ERR_INVALID_STATE) {
        result = XIAOTAI_ERR_INVALID_STATE;
    }
    const bool keep = result == XIAOTAI_OK && request->keep_alive && !client->peer_closes && !response->redirect &&
                      esp_http_client_is_persistent_connection(client->native);
    if (keep) {
        client->kept = true;
        response->kept = true;
    } else {
        drop_native(client);
    }
    switch (result) {
    case XIAOTAI_OK: INC(completed); break;
    case XIAOTAI_ERR_TIMEOUT: INC(timeouts); INC(failed); break;
    case XIAOTAI_ERR_INVALID_SIZE: INC(oversize); INC(failed); break;
    case XIAOTAI_ERR_INVALID_STATE: INC(cancelled); INC(failed); break;
    default: INC(failed); break;
    }
    return result;
}

bool xiaotai_http_idle_connection(xiaotai_http_t *client)
{
    if (!client || !client->kept || !client->native) return false;
    /* Open and quiet: nothing to read, no end of stream, no error. */
    const int fd = esp_http_client_get_socket(client->native);
    char byte;
    const int peeked = fd < 0 ? 0 : lwip_recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    if (peeked < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
    drop_native(client);
    return false;
}

void xiaotai_http_close(xiaotai_http_t *client)
{
    if (client) drop_native(client);
}

void xiaotai_http_cancel(xiaotai_http_t *client)
{
    if (!client) return;
    unsigned running = RUNNING;
    (void)atomic_compare_exchange_strong(&client->state, &running, CANCELLED);
}

void xiaotai_http_stats(xiaotai_http_stats_t *stats)
{
    if (!stats) return;
    stats->requests = atomic_load(&s_totals.requests);
    stats->completed = atomic_load(&s_totals.completed);
    stats->failed = atomic_load(&s_totals.failed);
    stats->timeouts = atomic_load(&s_totals.timeouts);
    stats->oversize = atomic_load(&s_totals.oversize);
    stats->cancelled = atomic_load(&s_totals.cancelled);
    stats->connections = atomic_load(&s_totals.connections);
    stats->reused = atomic_load(&s_totals.reused);
}
