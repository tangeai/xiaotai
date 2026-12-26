// SPDX-License-Identifier: MIT
#pragma once
/* Only the test process and a private, ephemeral loopback listener participate. */
#include <arpa/inet.h>
#include <assert.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

static int loopback_open(uint16_t *port)
{
    int server = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(server >= 0 && !bind(server, (struct sockaddr *)&addr, sizeof(addr)));
    socklen_t len = sizeof(addr);
    assert(!getsockname(server, (struct sockaddr *)&addr, &len));
    assert(!listen(server, 4));
    *port = ntohs(addr.sin_port);
    return server;
}

static int pending(int fd, int ms)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    return poll(&p, 1, ms);
}

static int next_peer(int server)
{
    assert(pending(server, 5000) == 1);
    int peer = accept(server, NULL, NULL);
    const struct timeval timeout = {.tv_sec=5};
    assert(peer >= 0);
    assert(!setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
    return peer;
}

static inline int accept_client(int server)
{
    int peer = next_peer(server);
    unsigned char packet[128];
    assert(recv(peer, packet, 2, MSG_WAITALL) == 2 && packet[0] == 0x10);
    unsigned length = packet[1];
    assert(length > 10 && length < sizeof(packet));
    assert(recv(peer, packet, length, MSG_WAITALL) == (int)length);
    assert(!memcmp(packet, "\x00\x04MQTT\x04", 7));
    assert(write(peer, "\x20\x02\x00\x00", 4) == 4);
    return peer;
}
