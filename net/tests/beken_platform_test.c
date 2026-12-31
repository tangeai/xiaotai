// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "trace_internal.h"
#include "xiaotai/port/os.h"
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

static size_t traced;
static unsigned portal_task_creates;
static xiaotai_mem_kind_t portal_task_stack;
static uint32_t portal_task_stack_bytes;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (config && config->name && !strcmp(config->name, "net_portal")) {
        ++portal_task_creates;
        portal_task_stack = config->stack;
        portal_task_stack_bytes = config->stack_bytes;
    }
    return __real_xiaotai_task_create(config, task);
}

void net_trace_socket(const uint8_t from[4], size_t received)
{
    assert(from[0] == 127);
    traced += received;
}

static void handle(const net_request_t *r, net_exchange_t *x, void *ctx)
{
    if (!strcmp(r->path, "/timeout")) {
        assert(!r->host);
        uint8_t byte;
        size_t size = 1;
        assert(net_platform_body_read(x, &byte, 1, &size) == XIAOTAI_ERR_TIMEOUT && size == 0);
        assert(net_platform_reply_begin(x, 408, "text/plain", NULL, 0) == XIAOTAI_OK);
        assert(net_platform_reply_end(x) == XIAOTAI_OK);
        return;
    }
    assert(ctx && r->local_is_ap && !strcmp(r->method, "POST") && !strcmp(r->path, "/join"));
    assert(r->host && !strcmp(r->host, "192.168.6.1:80"));
    assert(r->origin && !strcmp(r->origin, "http://localhost") && r->content_length == 3);
    uint8_t buf[8];
    size_t n = 0, total = 0;
    while (total < 3) {
        assert(net_platform_body_read(x, buf + total, 1, &n) == XIAOTAI_OK && n == 1);
        total += n;
    }
    assert(!memcmp(buf, "abc", 3));
    assert(net_platform_body_read(x, buf, sizeof buf, &n) == XIAOTAI_OK && !n);
    const char *headers[] = {"Cache-Control: no-store"};
    assert(net_platform_reply_begin(x, 200, "text/plain", headers, 1) == XIAOTAI_OK);
    assert(net_platform_reply_chunk(x, "yes", 3) == XIAOTAI_OK);
    assert(net_platform_reply_end(x) == XIAOTAI_OK);
}

static void request(const char *wire, bool valid)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    const struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(18736), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(connect(fd, (const struct sockaddr *)&addr, sizeof addr) == 0);
    assert(send(fd, wire, strlen(wire), 0) == (ssize_t)strlen(wire));
    if (!strstr(wire, "/timeout"))
        shutdown(fd, SHUT_WR);
    char response[512] = {0};
    ssize_t n;
    size_t used = 0;
    while ((n = recv(fd, response + used, sizeof response - used - 1, 0)) > 0)
        used += (size_t)n;
    close(fd);
    if (valid) {
        assert(strstr(response, "HTTP/1.1 200 ") && strstr(response, "Cache-Control: no-store\r\n"));
        assert(strstr(response, "\r\n\r\n3\r\nyes\r\n0\r\n\r\n"));
    } else if (strstr(wire, "/timeout"))
        assert(strstr(response, "HTTP/1.1 408 "));
    else
        assert(strstr(response, "HTTP/1.1 400 ") && strstr(response, "Connection: close\r\n") &&
               !strstr(response, "example.com"));
}

int main(void)
{
    uint32_t ip = htonl(INADDR_LOOPBACK);
    size_t size;
    assert(net_platform_page(&size) && size > 1024);
    assert(net_platform_trace_install() == XIAOTAI_OK);
    assert(net_probe_platform_start(0, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(net_probe_v2_platform_start(ip, ip, 0, NULL, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    int fd;
    assert(net_platform_udp_open(ip, 0, 0, &fd) == XIAOTAI_ERR_INVALID_ARG);
    assert(net_platform_udp_open(ip, 0, 50, &fd) == XIAOTAI_OK);
    struct sockaddr_in addr;
    socklen_t len = sizeof addr;
    assert(!getsockname(fd, (struct sockaddr *)&addr, &len));
    net_peer_t peer = {.ipv4 = ip, .port = ntohs(addr.sin_port)};
    uint8_t bytes[8] = {42};
    assert(net_platform_udp_receive(fd, bytes, sizeof bytes, &peer) == 0);
    assert(net_platform_udp_send(fd, &peer, bytes, 1) == XIAOTAI_OK);
    bytes[0] = 0;
    assert(net_platform_udp_receive(fd, bytes, sizeof bytes, &peer) == 1 && bytes[0] == 42 && peer.ipv4 == ip);
    assert(traced == 1);
    net_platform_udp_close(fd);
    assert(net_platform_udp_receive(-1, bytes, sizeof bytes, &peer) < 0);
    assert(net_platform_server_start(ip, 65536, handle, &ip) == XIAOTAI_OK);
    assert(portal_task_creates == 1 && portal_task_stack == XIAOTAI_MEM_BULK && portal_task_stack_bytes == 65536);
    request("POST /join?a HTTP/1.1\r\nhOsT:\t 192.168.6.1:80 \t\r\noRiGin: http://localhost\r\n"
            "Content-Length: 3\r\n\r\nabc", true);
    request("GET / HTTP/1.1\r\nHost: example.com\r\nhost: 192.168.6.1\r\n\r\n", false);
    request("GET / HTTP/1.1\r\nHost:\r\n\r\n", false);
    request("GET / HTTP/1.1\r\nHost: \t \r\n\r\n", false);
    char oversized[320];
    snprintf(oversized, sizeof oversized, "GET / HTTP/1.1\r\nHost: %0256d\r\n\r\n", 1);
    request(oversized, false);
    request("POST / HTTP/1.1\r\nContent-Length: 9999999999999999999999999\r\n\r\n", false);
    request("GET / HTTP/1.1\r\nOrigin: a\r\nOrigin: b\r\n\r\n", false);
    request("GET / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", false);
    request("POST /timeout HTTP/1.1\r\nContent-Length: 1\r\n\r\n", false);
    assert(net_platform_server_stop() == XIAOTAI_OK);
    return 0;
}
