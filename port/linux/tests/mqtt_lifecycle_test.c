// SPDX-License-Identifier: MIT
/* A loopback peer with intentionally absent PUBACK. Exercise the real
 * libmosquitto adapter and the shared stop executor, including a held owner. */
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#include <arpa/inet.h>
#include <assert.h>
#include <mosquitto.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Fail the synchronous drain after the real library has accepted a packet.
 * The normal owner pump remains active and must deliver that same ID once. */
static _Thread_local int fail_drain;
int __real_mosquitto_loop_write(struct mosquitto *, int);
int __wrap_mosquitto_loop_write(struct mosquitto *m, int n)
{
    if (!fail_drain) return __real_mosquitto_loop_write(m, n);
    fail_drain = 0;
    return MOSQ_ERR_ERRNO;
}

static xiaotai_mqtt_t *client;
static atomic_int connected, disconnected, wakes, entered, hold;
static void on_event(void *ctx, const xiaotai_mqtt_event_t *event)
{
    (void)ctx;
    if (event->kind == XIAOTAI_MQTT_CONNECTED) {
        xiaotai_mqtt_stop_ticket_t ticket = 22;
        assert(xiaotai_mqtt_start(client) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_mqtt_stop(client) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_mqtt_request_stop(client, &ticket) == XIAOTAI_ERR_INVALID_STATE && !ticket);
        assert(xiaotai_mqtt_destroy(client) == XIAOTAI_ERR_INVALID_STATE);
        ++connected;
    } else if (event->kind == XIAOTAI_MQTT_DISCONNECTED) {
        ++disconnected;
    } else if (event->kind == XIAOTAI_MQTT_WAKE) {
        ++wakes;
        if (hold) {
            entered = 1;
            for (unsigned i = 0; hold && i < 5000; ++i) xiaotai_delay_ms(1);
            assert(!hold);
        }
    }
}
static void await(atomic_int *v, int expected)
{
    for (int i = 0; *v < expected && i < 400; ++i) xiaotai_delay_ms(5);
    assert(*v == expected);
}
static int pending(int fd, int ms)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    return poll(&p, 1, ms);
}
static int accept_client(int server)
{
    assert(pending(server, 3000) == 1);
    int peer = accept(server, NULL, NULL);
    assert(peer >= 0 && pending(peer, 3000) == 1);
    unsigned char packet[128];
    assert(recv(peer, packet, 2, MSG_WAITALL) == 2 && packet[0] == 0x10);
    unsigned length = packet[1];
    assert(length > 10 && length < sizeof(packet));
    assert(recv(peer, packet, length, MSG_WAITALL) == (int)length);
    assert(!memcmp(packet, "\x00\x04MQTT\x04", 7));
    assert(write(peer, "\x20\x02\x00\x00", 4) == 4);
    return peer;
}
static void *waiter(void *arg)
{
    xiaotai_mqtt_stop_ticket_t ticket = *(xiaotai_mqtt_stop_ticket_t *)arg;
    assert(!xiaotai_mqtt_wait_stopped(client, ticket, 3000));
    return NULL;
}

int main(void)
{
    int server = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(server >= 0 && !bind(server, (struct sockaddr *)&addr, sizeof(addr)));
    socklen_t len = sizeof(addr);
    assert(!getsockname(server, (struct sockaddr *)&addr, &len));
    assert(!listen(server, 4));
    char url[96];
    snprintf(url, sizeof(url), "mqtt://127.0.0.1:%u", ntohs(addr.sin_port));
    xiaotai_mqtt_config_t cfg = {.uri=url, .client_id="cycles", .reconnect_ms=30,
                                  .handler=on_event, .outbox_limit_bytes=30};
    xiaotai_mqtt_create_options_t opt = {.struct_size=1, .reconnect=XIAOTAI_MQTT_RECONNECT_DISABLED};
    client = (void *)1;
    assert(xiaotai_mqtt_create_with_options(&cfg, &opt, &client) == XIAOTAI_ERR_INVALID_ARG && !client);
    opt.struct_size = sizeof(opt);
    assert(!xiaotai_mqtt_create_with_options(&cfg, &opt, &client));
    opt.reconnect = XIAOTAI_MQTT_RECONNECT_AUTO;
    assert(!xiaotai_mqtt_stop(client));
    xiaotai_mqtt_stop_ticket_t old = 0;
    int32_t mid = 12;
    assert(xiaotai_mqtt_publish(NULL, "p", NULL, 0, 0, XIAOTAI_MQTT_SEND_QUEUED, &mid)
           == XIAOTAI_ERR_INVALID_ARG && !mid);
    for (int n = 1; n <= 20; ++n) {
        assert(!xiaotai_mqtt_start(client));
        if (old) assert(xiaotai_mqtt_wait_stopped(client, old, 0) == XIAOTAI_ERR_INVALID_STATE);
        int peer = accept_client(server);
        await(&connected, n);
        /* A clean start must never replay the preceding cycle's pending item. */
        assert(!pending(peer, 25));
        fail_drain = n == 1;
        assert(!xiaotai_mqtt_publish(client, "p", "value", 5, 1,
                                      n%2 ? XIAOTAI_MQTT_SEND_NOW : XIAOTAI_MQTT_SEND_QUEUED, &mid));
        assert(!fail_drain && mid > 0 && pending(peer, 1000) == 1);
        unsigned char packet[12];
        assert(recv(peer, packet, sizeof(packet), MSG_WAITALL) == (ssize_t)sizeof(packet));
        assert(packet[0] == 0x32 && packet[5]*256+packet[6] == mid);
        mid = 99;
        assert(xiaotai_mqtt_publish(client, "p", "too long for one more", 21, 1,
                                    XIAOTAI_MQTT_SEND_NOW, &mid) == XIAOTAI_ERR_NO_MEM && !mid);
        if (n == 1) assert(!pending(peer, 50));
        close(peer);
        await(&disconnected, n);
        hold = !(n%2);
        entered = 0;
        assert(!xiaotai_mqtt_wake(client));
        await(&wakes, n);
        assert(!pending(server, 85));
        if (n%2) {
            assert(!xiaotai_mqtt_stop(client));
        } else {
            await(&entered, 1);
            xiaotai_mqtt_stop_ticket_t ticket = 0, other = 1;
            assert(!xiaotai_mqtt_request_stop(client, &ticket) && ticket && ticket != old);
            assert(xiaotai_mqtt_wait_stopped(client, ticket, 0) == XIAOTAI_ERR_TIMEOUT);
            assert(xiaotai_mqtt_wait_stopped(client, ticket, 3) == XIAOTAI_ERR_TIMEOUT);
            assert(xiaotai_mqtt_wake(client) == XIAOTAI_ERR_INVALID_STATE);
            assert(xiaotai_mqtt_request_stop(client, &other) == XIAOTAI_ERR_INVALID_STATE && !other);
            assert(xiaotai_mqtt_destroy(client) == XIAOTAI_ERR_INVALID_STATE);
            assert(xiaotai_mqtt_stop(client) == XIAOTAI_ERR_INVALID_STATE);
            pthread_t a,b;
            assert(!pthread_create(&a, NULL, waiter, &ticket));
            assert(!pthread_create(&b, NULL, waiter, &ticket));
            hold = 0;
            assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
            assert(!xiaotai_mqtt_wait_stopped(client, ticket, 0));
            old = ticket;
        }
    }
    assert(!xiaotai_mqtt_destroy(client));
    assert(!xiaotai_mqtt_create(&cfg, &client));
    assert(!xiaotai_mqtt_start(client));
    int peer = accept_client(server);
    await(&connected, 21);
    close(peer);
    peer = accept_client(server);
    await(&connected, 22);
    assert(!xiaotai_mqtt_stop(client));
    assert(!xiaotai_mqtt_destroy(client));
    close(peer);
    close(server);
    puts("MQTT: 10 sync and 10 async stops, callback drain, no replay, ticket waits and auto reconnect passed");
}
