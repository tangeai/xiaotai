// SPDX-License-Identifier: MIT
/* Drive the actual HTTP multi handle against one local HTTP/1.1 peer. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "xiaotai/port/http.h"
#include "loopback.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <strings.h>

static void exchange(int fd, const char *verb, const char *reply)
{
    char header[2048] = {0};
    size_t n = 0;
    while (!strstr(header, "\r\n\r\n")) {
        assert(n < sizeof(header) - 1 && recv(fd, header + n, 1, 0) == 1);
        ++n;
    }
    assert(!strncmp(header, verb, strlen(verb)));
    const char *p = header;
    while ((p = strstr(p, "\r\n")) != NULL) {
        p += 2;
        assert(strncasecmp(p, "Content-Type:", 13));
        assert(strncasecmp(p, "Expect:", 7));
        if (!strcmp(verb, "DELETE ")) assert(strncasecmp(p, "Content-Length:", 15));
    }
    assert(send(fd, reply, strlen(reply), MSG_NOSIGNAL) == (ssize_t)strlen(reply));
}

static void must_close(int fd)
{
    assert(pending(fd, 4000) == 1);
    char ch;
    assert(recv(fd, &ch, 1, 0) <= 0);
    close(fd);
}

#define OK "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nX-Label: final\r\n\r\nbody"
static void *peer(void *ctx)
{
    int server = *(int *)ctx;
    int fd = next_peer(server);
    exchange(fd, "GET ", "HTTP/1.1 103 Early Hints\r\nX-Label: early\r\n\r\n" OK);
    exchange(fd, "DELETE ", "HTTP/1.1 200 OK\r\nLocation: /other\r\nContent-Length: 0\r\n\r\n");
    must_close(fd);
    fd = next_peer(server);
    exchange(fd, "GET ", OK);
    must_close(fd);
    fd = next_peer(server);
    exchange(fd, "GET ", "HTTP/1.1 304 Not Modified\r\nContent-Length: 99\r\n\r\n");
    exchange(fd, "GET ", OK);
    must_close(fd);
    fd = next_peer(server);
    exchange(fd, "GET ", "HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n");
    must_close(fd);
    fd = next_peer(server);
    exchange(fd, "GET ", OK);
    close(fd);
    return NULL;
}

static int calls;
static xiaotai_err_t sink(void *ctx, const uint8_t *data, size_t bytes)
{
    xiaotai_http_response_t *res = ctx;
    assert(res->status == 200 && res->content_length == 4);
    assert(res->captures[0].count == 1 && !strcmp(res->captures[0].value, "final"));
    assert(res->size + bytes <= 4 && !memcmp(data, "body" + res->size, bytes));
    ++calls;
    return XIAOTAI_OK;
}

static xiaotai_http_t *client;
static xiaotai_http_request_t request;

static xiaotai_err_t refused(void *ctx, const uint8_t *data, size_t bytes)
{
    (void)ctx;
    (void)data;
    (void)bytes;
    xiaotai_http_response_t nested = {.status = 503, .size = 47, .kept = true};
    assert(xiaotai_http_perform(client, &request, &nested) == XIAOTAI_ERR_INVALID_STATE);
    assert(!nested.status && !nested.size && !nested.kept && nested.content_length == -1);
    return XIAOTAI_ERR_INVALID_SIZE; /* caller error, not the port's receive limit */
}

static bool cancelled(void *ctx)
{
    (void)ctx;
    return true;
}

int main(void)
{
    uint16_t port;
    int server = loopback_open(&port);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, peer, &server));
    char url[80], text[16];
    snprintf(url, sizeof url, "http://127.0.0.1:%u/test", (unsigned)port);
    assert(!xiaotai_http_create(NULL, &client));
    request = (xiaotai_http_request_t){.url = url, .timeout_ms = 5000, .keep_alive = true};
    xiaotai_http_capture_t cap = {.name = "X-Label", .value = text, .capacity = sizeof text};
    xiaotai_http_response_t res = {.captures = &cap, .capture_count = 1, .sink = sink, .sink_limit = 4};
    res.sink_ctx = &res;
    xiaotai_http_stats_t stats;
    request.cancelled = cancelled;
    assert(xiaotai_http_perform(client, &request, &res) == XIAOTAI_ERR_INVALID_STATE);
    assert(res.stage == XIAOTAI_HTTP_STAGE_NONE && !res.reused);
    xiaotai_http_stats(&stats);
    assert(!stats.requests && !stats.failed && !stats.reused);
    request.cancelled = NULL;
    assert(!xiaotai_http_perform(client, &request, &res));
    assert(res.kept && !res.reused && calls && res.size == 4 && xiaotai_http_idle_connection(client));
    request.body = "invalid";
    assert(xiaotai_http_perform(client, &request, &res) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_http_idle_connection(client) && !res.size && !res.status && !res.reused && !cap.count);
    xiaotai_http_stats(&stats);
    assert(stats.requests == 1 && stats.completed == 1 && !stats.failed);
    request.body = NULL;
    request.method = XIAOTAI_HTTP_DELETE;
    assert(!xiaotai_http_perform(client, &request, &res));
    assert(res.reused && res.redirect && !res.kept && !xiaotai_http_idle_connection(client));
    request.method = XIAOTAI_HTTP_GET;
    calls = 0;
    res.sink_limit = 3;
    assert(xiaotai_http_perform(client, &request, &res) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!calls && !res.size && res.status == 200 && res.content_length == 4 && !res.kept);
    assert(!xiaotai_http_perform(client, &request, &res));
    assert(!calls && res.status == 304 && res.kept);
    res.sink = refused;
    res.sink_limit = 4;
    assert(xiaotai_http_perform(client, &request, &res) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!xiaotai_http_idle_connection(client));
    assert(!xiaotai_http_perform(client, &request, &res));
    assert(!res.kept);
    res.sink = sink;
    assert(!xiaotai_http_perform(client, &request, &res) && res.size == 4);
    assert(!pthread_join(thread, NULL));
    assert(!xiaotai_http_idle_connection(client));
    xiaotai_http_stats(&stats);
    assert(stats.requests == 7 && stats.completed == 5 && stats.failed == 2);
    assert(stats.oversize == 1 && stats.reused == 2);
    xiaotai_http_destroy(client);
    close(server);
    puts("HTTP capture before body, rejection, cancellation, reuse and idle peer passed");
    return 0;
}
