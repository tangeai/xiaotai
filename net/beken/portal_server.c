// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "portal.h"
#include "xiaotai/port/os.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#ifdef NET_SOCKET_TEST
#include <arpa/inet.h>
#include <sys/time.h>
#include <unistd.h>
#else
#include "lwip/sockets.h"
#endif

#ifndef NET_HTTP_PORT
#define NET_HTTP_PORT 80
#endif

struct net_exchange {
    int fd;
    size_t remaining;
};

static struct {
    int listener;
    atomic_bool stop, running;
    xiaotai_task_t task;
    net_request_fn_t handle;
    void *ctx;
    uint32_t ip;
    char headers[2048];
} server;

static xiaotai_err_t io_error(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
}

xiaotai_err_t net_platform_body_read(net_exchange_t *x, uint8_t *data, size_t capacity, size_t *size)
{
    if (!x || !data || !size || !capacity)
        return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    if (!x->remaining)
        return XIAOTAI_OK;
    if (capacity > x->remaining)
        capacity = x->remaining;
    ssize_t n = recv(x->fd, data, capacity, 0);
    if (n < 0)
        return io_error();
    if (!n)
        return XIAOTAI_FAIL;
    *size = (size_t)n;
    x->remaining -= *size;
    return XIAOTAI_OK;
}

static xiaotai_err_t write_all(net_exchange_t *x, const void *data, size_t size)
{
    const uint8_t *p = data;
    while (size) {
        if (atomic_load(&server.stop))
            return XIAOTAI_ERR_INVALID_STATE;
#ifdef MSG_NOSIGNAL
        ssize_t n = send(x->fd, p, size, MSG_NOSIGNAL);
#else
        ssize_t n = send(x->fd, p, size, 0);
#endif
        if (n < 0)
            return io_error();
        if (!n)
            return XIAOTAI_FAIL;
        size -= (size_t)n;
        p += n;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t write_line(net_exchange_t *x, const char *line)
{
    if (!line || strpbrk(line, "\r\n"))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = write_all(x, line, strlen(line));
    return err ? err : write_all(x, "\r\n", 2);
}

xiaotai_err_t net_platform_reply_begin(net_exchange_t *x, int status, const char *type, const char *const *headers,
                                       size_t count)
{
    if (!x || !type || (count && !headers) || status < 100 || status > 599)
        return XIAOTAI_ERR_INVALID_ARG;
    char line[64];
    snprintf(line, sizeof line, "HTTP/1.1 %d %s\r\nContent-Type: ", status,
             status == 200   ? "OK"
             : status == 303 ? "See Other"
                             : "Error");
    xiaotai_err_t err = write_all(x, line, strlen(line));
    if (!err)
        err = write_line(x, type);
    for (size_t i = 0; !err && i < count; ++i)
        err = write_line(x, headers[i]);
    static const char tail[] = "Connection: close\r\nTransfer-Encoding: chunked\r\n\r\n";
    return err ? err : write_all(x, tail, sizeof tail - 1);
}

xiaotai_err_t net_platform_reply_chunk(net_exchange_t *x, const void *data, size_t size)
{
    if (!x || (!data && size))
        return XIAOTAI_ERR_INVALID_ARG;
    if (!size)
        return XIAOTAI_OK;
    char prefix[2 * sizeof(size_t) + 3];
    snprintf(prefix, sizeof prefix, "%zx\r\n", size);
    xiaotai_err_t err = write_all(x, prefix, strlen(prefix));
    if (!err)
        err = write_all(x, data, size);
    return err ? err : write_all(x, "\r\n", 2);
}

xiaotai_err_t net_platform_reply_end(net_exchange_t *x)
{
    return x ? write_all(x, "0\r\n\r\n", 5) : XIAOTAI_ERR_INVALID_ARG;
}

static char *split(char *p, const char *delimiter)
{
    char *at = strstr(p, delimiter);
    if (!at)
        return NULL;
    *at = 0;
    return at + strlen(delimiter);
}

static bool parse_headers(char *p, net_request_t *r)
{
    char *next = split(p, "\r\n");
    if (!next)
        return false;
    r->method = p;
    char *path = split(p, " ");
    if (!path || *path != '/' || (strcmp(p, "POST") && strcmp(p, "GET")))
        return false;
    char *version = split(path, " ");
    if (!version || (strcmp(version, "HTTP/1.1") && strcmp(version, "HTTP/1.0")))
        return false;
    (void)split(path, "?");
    r->path = path;
    bool has_length = false;
    for (p = next; *p; p = next) {
        next = split(p, "\r\n");
        if (!next)
            return false;
        if (!*p)
            return true;
        char *value = split(p, ":");
        if (!value || !*p || strpbrk(p, " \t\r\n") || strpbrk(value, "\r\n"))
            return false;
        value += strspn(value, " \t");
        char *end = value + strlen(value);
        while (end > value && (end[-1] == ' ' || end[-1] == '\t'))
            *--end = 0;
        if (!strcasecmp(p, "Transfer-Encoding"))
            return false;
        if (!strcasecmp(p, "Host")) {
            if (r->host || !*value || (size_t)(end - value) >= NET_PORTAL_HOST_BYTES)
                return false;
            r->host = value;
        }
        if (!strcasecmp(p, "Origin")) {
            if (r->origin || !*value)
                return false;
            r->origin = value;
        }
        if (!strcasecmp(p, "Content-Length")) {
            if (has_length || !*value)
                return false;
            has_length = true;
            for (; *value; ++value) {
                if (*value < '0' || *value > '9')
                    return false;
                r->content_length = r->content_length * 10 + (size_t)(*value - '0');
                if (r->content_length > NET_PORTAL_BODY_MAX)
                    return false;
            }
        }
    }
    return false;
}

static void serve(int fd)
{
    const struct timeval timeout = {.tv_sec = 1};
    struct sockaddr_in local;
    socklen_t len = sizeof local;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) ||
        getsockname(fd, (struct sockaddr *)&local, &len))
        return;
    net_request_t r = {.local_is_ap = local.sin_addr.s_addr == server.ip};
    net_exchange_t x = {.fd = fd};
    const int64_t start = xiaotai_time_us();
    char *p = server.headers;
    /* Stop at the exact delimiter so the portable handler owns all body bytes. */
    for (size_t n = 1; n < sizeof server.headers && !atomic_load(&server.stop); ++n) {
        if (xiaotai_time_us() - start >= 5000000 || recv(fd, p + n - 1, 1, 0) != 1)
            return;
        if (!p[n - 1])
            break;
        if (n < 4 || memcmp(p + n - 4, "\r\n\r\n", 4))
            continue;
        p[n] = 0;
        if (!parse_headers(p, &r))
            break;
        x.remaining = r.content_length;
        server.handle(&r, &x, server.ctx);
        return;
    }
    static const char bad_request[] = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    (void)write_all(&x, bad_request, sizeof bad_request - 1);
}

static void run(void *arg)
{
    (void)arg;
    while (!atomic_load(&server.stop)) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(server.listener, &fds);
        struct timeval wait = {.tv_usec = 100000};
        int rc = select(server.listener + 1, &fds, NULL, NULL, &wait);
        if (rc < 0 && errno != EINTR)
            break;
        if (rc <= 0)
            continue;
        int fd = accept(server.listener, NULL, NULL);
        if (fd < 0)
            continue;
        serve(fd);
        close(fd);
    }
    close(server.listener);
    atomic_store(&server.running, false);
    xiaotai_task_exit();
}

xiaotai_err_t net_platform_server_start(uint32_t ip, uint32_t stack, net_request_fn_t handler, void *ctx)
{
    if (!handler || !ip || !stack)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&server.running, true))
        return XIAOTAI_ERR_INVALID_STATE;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    xiaotai_err_t err = XIAOTAI_FAIL;
    const int reuse = 1;
    const struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(NET_HTTP_PORT), .sin_addr.s_addr = ip};
    if (fd < 0 || fd >= FD_SETSIZE)
        goto fail;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) || listen(fd, 2))
        goto fail;
    server.listener = fd;
    server.ip = ip;
    server.handle = handler;
    server.ctx = ctx;
    atomic_store(&server.stop, false);
    const xiaotai_task_config_t task = {.entry = run,
                                        .name = "net_portal",
                                        .stack_bytes = stack,
                                        .priority = 8,
                                        .core = XIAOTAI_CORE_ANY,
                                        .stack = XIAOTAI_MEM_BULK};
    err = xiaotai_task_create(&task, &server.task);
    if (!err)
        return err;
fail:
    if (fd >= 0)
        close(fd);
    atomic_store(&server.running, false);
    return err;
}

xiaotai_err_t net_platform_server_stop(void)
{
    atomic_store(&server.stop, true);
    while (atomic_load(&server.running))
        xiaotai_delay_ms(1);
    return XIAOTAI_OK;
}
