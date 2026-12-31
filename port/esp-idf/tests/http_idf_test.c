// SPDX-License-Identifier: MIT
/* port/esp-idf/http.c on the host, against a scripted esp_http_client
 * (http_idf/): results, stages and timing, the shared rules (captures, body
 * limits, sinks and sources), the request deadline and the I/O budget,
 * cancellation, connection reuse and closing, and that request headers do not
 * outlive their request. Time is the fake's: every native call advances it. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "lwip/sockets.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

/* ------------------------------------------------------------- port pieces */

static int64_t s_now_us;
int64_t xiaotai_time_us(void) { return s_now_us; }
void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    (void)kind;
    return calloc(count, size);
}
void xiaotai_mem_free(void *pointer) { free(pointer); }

/* ----------------------------------------------------------------- the fake */

#define HEADERS_MAX 4
typedef struct {
    int status;
    const char *names[HEADERS_MAX], *values[HEADERS_MAX];
    const char *body;
    size_t body_size;
    bool chunked;
    bool persistent;
    esp_err_t open_result;
    int64_t open_us;              /* time a new connection takes */
    bool fetch_timeout;
    size_t timeout_after;         /* body bytes delivered before a read times out; SIZE_MAX: never */
    size_t close_after;           /* body bytes before the peer closes; SIZE_MAX: never */
    int peek;                     /* idle peek: 1 data, 0 closed, -1 nothing (EAGAIN) */
    size_t write_chunk;           /* max bytes per write (0: full len) */
    int64_t write_us;             /* time a write takes (0: default 1000 us) */
    xiaotai_http_t *cancel_on_write;
} script_t;

static script_t s_script;
static struct {
    unsigned inits, cleanups, closes, connects, set_headers, deleted_headers;
    unsigned set_timeouts, writes;
    int last_timeout_ms;
    int write_timeouts[4];
    bool bundle_attached;
    char sent[256];
    size_t sent_size;
} s_seen;

struct esp_http_client {
    esp_http_client_config_t config;
    bool connected;
    size_t offset;
    int headers;
    bool complete;
};

esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}

static void reset_fake(void)
{
    memset(&s_seen, 0, sizeof(s_seen));
    s_script = (script_t){.status = 200, .persistent = true, .timeout_after = SIZE_MAX, .close_after = SIZE_MAX,
                          .peek = -1, .open_us = 20000};
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config && config->url && config->event_handler && config->disable_auto_redirect);
    assert(config->max_redirection_count == 0 && config->timeout_ms > 0);
    s_seen.bundle_attached = config->crt_bundle_attach == esp_crt_bundle_attach;
    assert(s_seen.bundle_attached == !strncmp(config->url, "https://", 8));
    struct esp_http_client *c = calloc(1, sizeof(*c));
    c->config = *config;
    ++s_seen.inits;
    return c;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    assert(!c->connected && !c->headers);
    ++s_seen.cleanups;
    free(c);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->connected = false;
    ++s_seen.closes;
    return ESP_OK;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url)
{
    assert(c && url);
    return ESP_OK;
}
esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t m)
{
    c->config.method = m;
    return ESP_OK;
}
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int ms)
{
    assert(ms > 0);
    c->config.timeout_ms = ms;
    s_seen.last_timeout_ms = ms;
    ++s_seen.set_timeouts;
    return ESP_OK;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *k, const char *v)
{
    assert(k && v);
    ++c->headers;
    ++s_seen.set_headers;
    return ESP_OK;
}
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t c, const char *k)
{
    assert(k && c->headers > 0);
    --c->headers;
    ++s_seen.deleted_headers;
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len)
{
    assert(write_len >= 0);
    c->offset = 0;
    c->complete = false;
    s_seen.sent_size = 0;
    if (c->connected) return ESP_OK;
    s_now_us += s_script.open_us;
    if (s_script.open_us > (int64_t)c->config.timeout_ms * 1000) return ESP_ERR_HTTP_CONNECT;
    if (s_script.open_result != ESP_OK) return s_script.open_result;
    c->connected = true;
    ++s_seen.connects;
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int len)
{
    assert(c->connected && len > 0);
    if (s_seen.writes < 4) s_seen.write_timeouts[s_seen.writes] = c->config.timeout_ms;
    ++s_seen.writes;
    s_now_us += s_script.write_us ? s_script.write_us : 1000;
    size_t want = (size_t)len;
    if (s_script.write_chunk && want > s_script.write_chunk) want = s_script.write_chunk;
    const size_t n = want <= sizeof(s_seen.sent) - s_seen.sent_size ? want : 0;
    memcpy(s_seen.sent + s_seen.sent_size, data, n);
    s_seen.sent_size += n;
    if (s_script.cancel_on_write) {
        xiaotai_http_cancel(s_script.cancel_on_write);
        s_script.cancel_on_write = NULL;
    }
    return n ? (int)n : -1;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    assert(c->connected);
    if (s_script.fetch_timeout) {
        s_now_us += (int64_t)c->config.timeout_ms * 1000;
        return -ESP_ERR_HTTP_EAGAIN;
    }
    s_now_us += 5000;
    for (size_t i = 0; i < HEADERS_MAX && s_script.names[i]; ++i) {
        esp_http_client_event_t e = {.event_id = HTTP_EVENT_ON_HEADER, .client = c, .user_data = c->config.user_data,
                                     .header_key = (char *)s_script.names[i],
                                     .header_value = (char *)s_script.values[i]};
        c->config.event_handler(&e);
    }
    return s_script.chunked ? 0 : (int64_t)s_script.body_size;
}

bool esp_http_client_is_chunked_response(esp_http_client_handle_t c)
{
    (void)c;
    return s_script.chunked;
}
int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    (void)c;
    return s_script.status;
}

int esp_http_client_read(esp_http_client_handle_t c, char *buffer, int len)
{
    assert(c->connected && len > 0);
    s_now_us += 1000;
    if (c->offset >= s_script.timeout_after) {
        s_now_us += (int64_t)c->config.timeout_ms * 1000;
        return -ESP_ERR_HTTP_EAGAIN;
    }
    if (c->offset >= s_script.close_after) return 0;
    size_t n = s_script.body_size - c->offset;
    if (n > (size_t)len) n = (size_t)len;
    if (n > 100) n = 100; /* pieces, as a network delivers them */
    if (s_script.timeout_after - c->offset < n) n = s_script.timeout_after - c->offset;
    if (s_script.close_after - c->offset < n) n = s_script.close_after - c->offset;
    memcpy(buffer, s_script.body + c->offset, n);
    c->offset += n;
    if (c->offset == s_script.body_size) c->complete = true;
    return (int)n;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) { return c->complete; }
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t c)
{
    (void)c;
    return s_script.persistent;
}
int esp_http_client_get_errno(esp_http_client_handle_t c)
{
    (void)c;
    return 104;
}
int esp_http_client_get_socket(esp_http_client_handle_t c) { return c->connected ? 54 : -1; }

int lwip_recv(int fd, void *data, size_t size, int flags)
{
    assert(fd == 54 && data && size == 1 && (flags & MSG_PEEK) && (flags & MSG_DONTWAIT));
    if (s_script.peek < 0) {
        errno = EAGAIN;
        return -1;
    }
    return s_script.peek;
}

/* ------------------------------------------------------------------- tests */

static const char BODY[] = "0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz"
                           "0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz";
#define BODY_SIZE (sizeof(BODY) - 1)

static void serve(const char *body, size_t size)
{
    reset_fake();
    s_script.body = body;
    s_script.body_size = size;
}

static xiaotai_http_request_t get(const char *url)
{
    return (xiaotai_http_request_t){.method = XIAOTAI_HTTP_GET, .url = url, .timeout_ms = 10000};
}

static void complete_response(void)
{
    serve(BODY, BODY_SIZE);
    s_script.names[0] = "Content-Type";
    s_script.values[0] = "application/octet-stream";
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    static const xiaotai_http_header_t extra[] = {{"X-Request", "1"}, {"Accept", "*/*"}};
    xiaotai_http_request_t request = get("http://example.test/image.bin");
    request.headers = extra;
    request.header_count = 2;
    uint8_t body[200];
    char type[8];
    xiaotai_http_capture_t capture = {.name = "content-type", .value = type, .capacity = sizeof(type)};
    xiaotai_http_response_t response = {.body = body, .capacity = sizeof(body), .captures = &capture,
                                        .capture_count = 1};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.status == 200 && response.stage == XIAOTAI_HTTP_STAGE_DONE);
    assert(response.size == BODY_SIZE && !memcmp(body, BODY, BODY_SIZE));
    assert(response.content_length == (int64_t)BODY_SIZE && !response.redirect && !response.reused);
    assert(capture.count == 1 && capture.truncated && !strcmp(type, "applica"));
    assert(response.timing.connect_ms == 20 && response.timing.wait_ms == 5 && response.timing.total_ms >= 25);
    /* Not asked to keep: closed and freed; the request's headers went with it. */
    assert(!response.kept && s_seen.inits == 1 && s_seen.cleanups == 1);
    assert(s_seen.set_headers == 2 && s_seen.deleted_headers == 2);
    xiaotai_http_destroy(client);
    puts("complete response: body, capture, timing, stage, closed");
}

static void reuse_and_close(void)
{
    serve(BODY, 10);
    xiaotai_http_t *client;
    assert(xiaotai_http_create(&(xiaotai_http_options_t){.rx_buffer_bytes = 1024}, &client) == XIAOTAI_OK);
    xiaotai_http_request_t request = get("http://example.test/a");
    request.keep_alive = true;
    xiaotai_http_response_t response = {0};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.kept && !response.reused && s_seen.connects == 1);
    assert(xiaotai_http_idle_connection(client));
    /* Same origin: the same connection. */
    request.url = "http://example.test/b";
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.kept && response.reused && s_seen.connects == 1 && s_seen.inits == 1);
    assert(response.timing.connect_ms == 0);
    /* Another origin (TLS): a new native client with the certificate bundle. */
    request.url = "https://example.test/c";
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(!response.reused && s_seen.inits == 2 && s_seen.cleanups == 1 && s_seen.bundle_attached);
    /* The peer asks to close: not kept. */
    s_script.names[0] = "Connection";
    s_script.values[0] = "keep-alive, close";
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(!response.kept && s_seen.cleanups == 2 && !xiaotai_http_idle_connection(client));
    /* A redirect is reported, never followed, and not kept. */
    s_script.names[0] = "Location";
    s_script.values[0] = "http://elsewhere.test/";
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.redirect && !response.kept);
    /* An idle connection with unread data, or closed by the peer, is dropped. */
    s_script.names[0] = NULL;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK && response.kept);
    s_script.peek = 1;
    assert(!xiaotai_http_idle_connection(client) && !xiaotai_http_idle_connection(client));
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK && response.kept && !response.reused);
    s_script.peek = 0;
    assert(!xiaotai_http_idle_connection(client));
    s_script.peek = -1;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK && response.kept);
    xiaotai_http_close(client);
    assert(!xiaotai_http_idle_connection(client));
    xiaotai_http_destroy(client);
    assert(s_seen.inits == s_seen.cleanups);
    puts("reuse: same origin kept, other origin and close/redirect/stale connections dropped");
}

typedef struct {
    size_t got;
    xiaotai_err_t fail_with;
    xiaotai_http_t *client;
    bool cancel;
    bool reenter;
} sink_t;

static xiaotai_err_t sink(void *ctx, const uint8_t *data, size_t size)
{
    sink_t *s = ctx;
    assert(!memcmp(data, BODY + s->got, size));
    s->got += size;
    if (s->cancel) xiaotai_http_cancel(s->client);
    if (s->reenter) {
        xiaotai_http_response_t inner = {0};
        xiaotai_http_request_t again = get("http://example.test/");
        assert(xiaotai_http_perform(s->client, &again, &inner) == XIAOTAI_ERR_INVALID_STATE);
        s->reenter = false;
    }
    return s->fail_with;
}

static void limits_and_sinks(void)
{
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    /* Announced longer than the buffer: refused before reading, connection closed. */
    serve(BODY, BODY_SIZE);
    uint8_t small[16];
    xiaotai_http_request_t request = get("http://example.test/");
    request.keep_alive = true;
    xiaotai_http_response_t response = {.body = small, .capacity = sizeof(small)};
    xiaotai_http_stats_t before, after;
    xiaotai_http_stats(&before);
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_SIZE);
    assert(response.status == 200 && !response.kept && s_seen.cleanups == 1);
    xiaotai_http_stats(&after);
    assert(after.oversize == before.oversize + 1 && after.failed == before.failed + 1);
    /* Chunked (no length): the sink limit is enforced while reading. */
    serve(BODY, BODY_SIZE);
    s_script.chunked = true;
    sink_t s = {.client = client};
    response = (xiaotai_http_response_t){.sink = sink, .sink_ctx = &s, .sink_limit = BODY_SIZE};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.content_length == -1 && response.size == BODY_SIZE && s.got == BODY_SIZE);
    s = (sink_t){.client = client};
    response = (xiaotai_http_response_t){.sink = sink, .sink_ctx = &s, .sink_limit = 100};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_SIZE && response.size <= 100);
    /* The sink's own error ends the request with that error. */
    s = (sink_t){.client = client, .fail_with = XIAOTAI_ERR_NOT_FOUND};
    response = (xiaotai_http_response_t){.sink = sink, .sink_ctx = &s, .sink_limit = BODY_SIZE};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_NOT_FOUND && !response.kept);
    /* No buffer, no sink: the body is read and discarded. */
    response = (xiaotai_http_response_t){0};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK && response.size == 0);
    /* The peer closes in the middle of the body. */
    serve(BODY, BODY_SIZE);
    s_script.close_after = 50;
    uint8_t body[200];
    response = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_FAIL);
    assert(response.receive_fault == XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED && response.size == 50);
    assert(response.stage == XIAOTAI_HTTP_STAGE_RECEIVE && response.platform_error == 104 && !response.kept);
    s_script.close_after = 0;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_FAIL);
    assert(response.receive_fault == XIAOTAI_HTTP_RECEIVE_FAULT_BODY);
    /* Connection refused. */
    serve(BODY, 10);
    s_script.open_result = ESP_ERR_HTTP_CONNECT;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_FAIL);
    assert(response.stage == XIAOTAI_HTTP_STAGE_CONNECT);
    /* Rejected before any I/O. */
    request.body = "x";
    request.body_size = 1;
    const unsigned inits = s_seen.inits;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_ARG);
    assert(response.stage == XIAOTAI_HTTP_STAGE_NONE && s_seen.inits == inits);
    xiaotai_http_destroy(client);
    assert(s_seen.inits == s_seen.cleanups);
    puts("limits: announced and streamed bodies bounded, sink errors, truncation, refusal, bad arguments");
}

static void deadlines(void)
{
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    /* io_timeout_ms bounds each operation, timeout_ms the whole request. */
    serve(BODY, BODY_SIZE);
    s_script.timeout_after = 60;
    xiaotai_http_request_t request = get("http://example.test/");
    request.io_timeout_ms = 300;
    uint8_t body[200];
    xiaotai_http_response_t response = {.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_TIMEOUT);
    assert(s_seen.last_timeout_ms <= 300 && response.size == 60 && response.stage == XIAOTAI_HTTP_STAGE_RECEIVE);
    serve(BODY, BODY_SIZE);
    s_script.fetch_timeout = true;
    request.io_timeout_ms = 0;
    request.timeout_ms = 2000;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_TIMEOUT);
    assert(response.timing.wait_ms == 2000 - 20 - response.timing.send_ms);
    /* A connect slower than the whole request. */
    serve(BODY, BODY_SIZE);
    s_script.open_us = 3000000;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_TIMEOUT);
    assert(response.stage == XIAOTAI_HTTP_STAGE_CONNECT);
    xiaotai_http_destroy(client);
    puts("deadlines: per-operation budget and whole-request limit");
}

static bool already(void *ctx) { return *(bool *)ctx; }

static void cancellation(void)
{
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    serve(BODY, BODY_SIZE);
    bool latched = true;
    xiaotai_http_request_t request = get("http://example.test/");
    request.cancelled = already;
    request.cancel_ctx = &latched;
    xiaotai_http_response_t response = {0};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_STATE);
    assert(response.stage == XIAOTAI_HTTP_STAGE_NONE && s_seen.inits == 0);
    latched = false;
    /* Cancelled while the body streams; a nested request on the busy client is refused. */
    sink_t s = {.client = client, .cancel = true, .reenter = true};
    response = (xiaotai_http_response_t){.sink = sink, .sink_ctx = &s, .sink_limit = BODY_SIZE};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_STATE);
    assert(s.got < BODY_SIZE && !response.kept);
    /* Without a running request, cancel does not affect the next one. */
    xiaotai_http_cancel(client);
    response = (xiaotai_http_response_t){0};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    xiaotai_http_destroy(client);
    puts("cancellation: latched before I/O, during the body, busy client refused");
}

static size_t s_source_left;
static xiaotai_err_t source(void *ctx, uint8_t *data, size_t capacity, size_t *size)
{
    (void)ctx;
    *size = s_source_left < capacity ? s_source_left : capacity;
    memset(data, 'S', *size);
    s_source_left -= *size;
    return XIAOTAI_OK;
}

static void bodies_sent(void)
{
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    serve(BODY, 4);
    xiaotai_http_request_t request = {.method = XIAOTAI_HTTP_POST, .url = "http://example.test/up",
                                      .body = "hello", .body_size = 5, .timeout_ms = 1000};
    xiaotai_http_response_t response = {0};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(s_seen.sent_size == 5 && !memcmp(s_seen.sent, "hello", 5));
    request = (xiaotai_http_request_t){.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                       .source = source, .source_size = 40, .timeout_ms = 1000};
    s_source_left = 40;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK && s_seen.sent_size == 40);
    /* A source that runs dry before source_size bytes. */
    s_source_left = 10;
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_FAIL);
    assert(response.stage == XIAOTAI_HTTP_STAGE_SEND);
    xiaotai_http_destroy(client);
    puts("bodies: fixed and streamed request bodies, short source");
}

typedef struct {
    size_t left;
    int64_t delay_us;
    xiaotai_http_t *cancel_client;
    unsigned calls;
} scripted_source_t;

static xiaotai_err_t scripted_source(void *ctx, uint8_t *data, size_t capacity, size_t *size)
{
    scripted_source_t *s = ctx;
    ++s->calls;
    if (s->delay_us) s_now_us += s->delay_us;
    *size = s->left < capacity ? s->left : capacity;
    memset(data, 'S', *size);
    s->left -= *size;
    if (s->cancel_client) {
        xiaotai_http_cancel(s->cancel_client);
        s->cancel_client = NULL;
    }
    return XIAOTAI_OK;
}

static void stream_send_guards(void)
{
    xiaotai_http_t *client;
    assert(xiaotai_http_create(NULL, &client) == XIAOTAI_OK);
    xiaotai_http_response_t response = {0};

    /* Scenario A1: source callback exhausts timeout_ms before first write. */
    serve(BODY, 4);
    s_script.open_us = 20000;
    scripted_source_t src = {.left = 40, .delay_us = 30000};
    xiaotai_http_request_t request = {.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                      .source = scripted_source, .source_ctx = &src, .source_size = 40,
                                      .timeout_ms = 50, .keep_alive = true};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_TIMEOUT);
    assert(response.stage == XIAOTAI_HTTP_STAGE_SEND && !response.kept);
    assert(src.calls == 1 && s_seen.set_timeouts == 0 && s_seen.writes == 0 && s_seen.sent_size == 0);

    /* Scenario A2: source callback cancels request before first write. */
    serve(BODY, 4);
    src = (scripted_source_t){.left = 40, .cancel_client = client};
    request = (xiaotai_http_request_t){.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                       .source = scripted_source, .source_ctx = &src, .source_size = 40,
                                       .timeout_ms = 1000, .keep_alive = true};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_STATE);
    assert(response.stage == XIAOTAI_HTTP_STAGE_SEND && !response.kept);
    assert(src.calls == 1 && s_seen.set_timeouts == 0 && s_seen.writes == 0 && s_seen.sent_size == 0);

    /* Scenario B1: partial write exhausts timeout_ms before second piece. */
    serve(BODY, 4);
    s_script.open_us = 20000;
    s_script.write_chunk = 16;
    s_script.write_us = 30000;
    src = (scripted_source_t){.left = 40};
    request = (xiaotai_http_request_t){.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                       .source = scripted_source, .source_ctx = &src, .source_size = 40,
                                       .timeout_ms = 50, .keep_alive = true};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_TIMEOUT);
    assert(response.stage == XIAOTAI_HTTP_STAGE_SEND && !response.kept);
    assert(src.calls == 1 && s_seen.set_timeouts == 1 && s_seen.last_timeout_ms == 30);
    assert(s_seen.writes == 1 && s_seen.write_timeouts[0] == 30 && s_seen.sent_size == 16);

    /* Scenario B2: partial write cancelled before second piece. */
    serve(BODY, 4);
    s_script.open_us = 20000;
    s_script.write_chunk = 16;
    s_script.write_us = 5000;
    s_script.cancel_on_write = client;
    src = (scripted_source_t){.left = 40};
    request = (xiaotai_http_request_t){.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                       .source = scripted_source, .source_ctx = &src, .source_size = 40,
                                       .timeout_ms = 1000, .keep_alive = true};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_ERR_INVALID_STATE);
    assert(response.stage == XIAOTAI_HTTP_STAGE_SEND && !response.kept);
    assert(src.calls == 1 && s_seen.set_timeouts == 1 && s_seen.last_timeout_ms == 980);
    assert(s_seen.writes == 1 && s_seen.write_timeouts[0] == 980 && s_seen.sent_size == 16);

    /* Scenario B3: partial writes refresh remaining budget before every piece. */
    serve(BODY, 4);
    s_script.open_us = 20000;
    s_script.write_chunk = 16;
    s_script.write_us = 10000;
    src = (scripted_source_t){.left = 40};
    request = (xiaotai_http_request_t){.method = XIAOTAI_HTTP_PUT, .url = "http://example.test/up",
                                       .source = scripted_source, .source_ctx = &src, .source_size = 40,
                                       .timeout_ms = 100};
    assert(xiaotai_http_perform(client, &request, &response) == XIAOTAI_OK);
    assert(response.stage == XIAOTAI_HTTP_STAGE_DONE);
    assert(src.calls == 1 && s_seen.writes == 3 && s_seen.sent_size == 40);
    assert(s_seen.write_timeouts[0] == 80 && s_seen.write_timeouts[1] == 70 && s_seen.write_timeouts[2] == 60);

    xiaotai_http_destroy(client);
    assert(s_seen.inits == s_seen.cleanups);
    puts("stream send guards: source expiry/cancel and partial-write budget/cancel");
}

int main(void)
{
    complete_response();
    reuse_and_close();
    limits_and_sinks();
    deadlines();
    cancellation();
    bodies_sent();
    stream_send_guards();
    xiaotai_http_stats_t stats;
    xiaotai_http_stats(&stats);
    assert(stats.requests && stats.completed && stats.timeouts == 5 && stats.cancelled == 4);
    puts("port_http_idf: ok");
    return 0;
}
