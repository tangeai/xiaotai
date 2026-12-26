// SPDX-License-Identifier: MIT
/* A loopback peer with intentionally absent PUBACK. Exercise the real
 * libmosquitto adapter and the shared stop executor, including a held owner. */
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <mosquitto.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <string.h>
#include "loopback.h"

/* Fail the synchronous drain after the real library has accepted a packet.
 * The normal owner pump remains active and must deliver that same ID once. */
static _Thread_local int fail_drain, collide, reject_alloc;
static xiaotai_mqtt_t *client;
typedef void (*published_fn)(struct mosquitto *, void *, int);
static published_fn published;
void __real_mosquitto_publish_callback_set(struct mosquitto *, published_fn);
void __wrap_mosquitto_publish_callback_set(struct mosquitto *m, published_fn cb)
{
    published = cb;
    __real_mosquitto_publish_callback_set(m, cb);
}

int __real_mosquitto_publish(struct mosquitto *, int *, const char *, int, const void *, int, bool);
int __wrap_mosquitto_publish(struct mosquitto *m, int *id, const char *topic, int len, const void *data, int qos,
                             bool retain)
{
    if (reject_alloc) return MOSQ_ERR_NOMEM;
    if (collide) {
        assert(qos == 0);
        *id = collide;
        return MOSQ_ERR_SUCCESS;
    }
    return __real_mosquitto_publish(m, id, topic, len, data, qos, retain);
}
int __real_mosquitto_loop_write(struct mosquitto *, int);
int __wrap_mosquitto_loop_write(struct mosquitto *m, int n)
{
    sigset_t mask;
    assert(!pthread_sigmask(SIG_SETMASK, NULL, &mask) && sigismember(&mask, SIGPIPE) == 1);
    if (collide) {
        /* Native write completion of a QoS 0 with the same numeric MID as
         * an earlier QoS 1 still waiting for a real peer acknowledgement. */
        published(m, client, collide);
        collide = 0;
        return MOSQ_ERR_SUCCESS;
    }
    if (!fail_drain) return __real_mosquitto_loop_write(m, n);
    fail_drain = 0;
    return MOSQ_ERR_ERRNO;
}

/* Hold the native dial across a stop, without relying on a public server
 * or on the DNS and TCP timeouts of this machine. */
static atomic_int stall_dial, dialing, released, refused_batch, grants, protocol_errors;
int __real_mosquitto_connect(struct mosquitto *, const char *, int, int);
int __wrap_mosquitto_connect(struct mosquitto *m, const char *host, int port, int keep)
{
    if (!stall_dial) return __real_mosquitto_connect(m, host, port, keep);
    dialing = 1;
    for (int i = 0; i < 2400 && stall_dial; ++i) xiaotai_delay_ms(1);
    released = 1;
    return MOSQ_ERR_CONN_LOST;
}

int __real_mosquitto_subscribe_multiple(struct mosquitto *, int *, int, char *const *const, int, int,
                                        const mosquitto_property *);
int __wrap_mosquitto_subscribe_multiple(struct mosquitto *m, int *mid, int n, char *const *const sub, int qos,
                                        int options, const mosquitto_property *props)
{
    if (refused_batch && qos == 1) return MOSQ_ERR_NOMEM;
    return __real_mosquitto_subscribe_multiple(m, mid, n, sub, qos, options, props);
}

static atomic_int published_id, wait_for_handler, handler_entered, handler_returned, empty_data;
static pthread_mutex_t business = PTHREAD_MUTEX_INITIALIZER;
static pthread_t handler_thread;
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
        handler_thread = pthread_self();
        ++connected;
        if (wait_for_handler) {
            struct timespec end;
            assert(!clock_gettime(CLOCK_REALTIME, &end));
            end.tv_sec += 4;
            handler_entered = 1;
            /* Finite timeout turns the original lock inversion into a failure
             * rather than a hung test. The main thread owns business. */
            assert(!pthread_mutex_timedlock(&business, &end));
            assert(!pthread_mutex_unlock(&business));
            handler_returned = 1;
        }
    } else if (event->kind == XIAOTAI_MQTT_PUBLISHED) {
        assert(pthread_equal(handler_thread, pthread_self()) && !published_id);
        published_id = event->message_id;
    } else if (event->kind == XIAOTAI_MQTT_DATA) {
        assert(pthread_equal(handler_thread, pthread_self()));
        assert(event->topic_size == 1 && event->topic[0] == 'r' && !event->total && !event->data && !event->size);
        ++empty_data;
    } else if (event->kind == XIAOTAI_MQTT_SUBSCRIBED) {
        assert(event->granted_count == 1 && event->granted[0] == 1);
        ++grants;
    } else if (event->kind == XIAOTAI_MQTT_ERROR && event->error == XIAOTAI_MQTT_ERROR_PROTOCOL) {
        ++protocol_errors;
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
static int suback(int peer, unsigned qos)
{
    unsigned char data[96];
    assert(pending(peer, 1500));
    assert(recv(peer, data, 2, MSG_WAITALL) == 2 && data[0] == 0x82);
    unsigned n = data[1];
    assert(n >= 6 && n < sizeof(data));
    assert(recv(peer, data, n, MSG_WAITALL) == (int)n && data[n - 1] == qos);
    unsigned char reply[] = {0x90, 3, data[0], data[1], (unsigned char)qos};
    assert(write(peer, reply, sizeof(reply)) == (ssize_t)sizeof(reply));
    return data[0] * 256 + data[1];
}
static void partial_batch(int peer)
{
    xiaotai_mqtt_topic_t topics[] = {{"first", 0}, {"second", 1}};
    int32_t id = 0;
    refused_batch = 1;
    assert(xiaotai_mqtt_subscribe(client, topics, 2, &id) == XIAOTAI_FAIL);
    refused_batch = 0;
    /* A late SUBACK for the accepted part may neither complete the rejected
     * batch nor turn into a spurious protocol error on this connection. */
    assert(!xiaotai_mqtt_subscribe(client, &topics[1], 1, &id));
    assert(suback(peer, 0) != id);
    assert(suback(peer, 1) == id);
    await(&grants, 1);
    assert(!protocol_errors);
}
static void *waiter(void *arg)
{
    xiaotai_mqtt_stop_ticket_t ticket = *(xiaotai_mqtt_stop_ticket_t *)arg;
    assert(!xiaotai_mqtt_wait_stopped(client, ticket, 3000));
    return NULL;
}

static void check_callback_lock(int server, xiaotai_mqtt_config_t *cfg)
{
    xiaotai_mqtt_stats_t s = {.connected = true};
    xiaotai_mqtt_stats(NULL, &s);
    assert(!s.connected && !s.publish_failures);
    assert(!xiaotai_mqtt_create(cfg, &client));
    int32_t id = -1;
    assert(xiaotai_mqtt_publish(client, "p", NULL, 0, 0, XIAOTAI_MQTT_SEND_NOW, &id) == XIAOTAI_ERR_INVALID_STATE &&
           !id);
    int before = connected;
    assert(!pthread_mutex_lock(&business));
    wait_for_handler = 1;
    assert(!xiaotai_mqtt_start(client));
    int peer = accept_client(server);
    await(&handler_entered, 1);
    xiaotai_mqtt_stats(client, &s);
    assert(s.connected && s.publish_failures == 1);
    reject_alloc = 1;
    assert(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id) == XIAOTAI_ERR_NO_MEM && !id);
    reject_alloc = 0;
    sigset_t old, now;
    assert(!pthread_sigmask(SIG_SETMASK, NULL, &old));
    assert(!xiaotai_mqtt_publish(client, "p", "a", 1, 1, XIAOTAI_MQTT_SEND_NOW, &id) && id > 0);
    unsigned char packet[8];
    assert(recv(peer, packet, sizeof(packet), MSG_WAITALL) == (ssize_t)sizeof(packet));
    assert(packet[0] == 0x32 && packet[5] * 256 + packet[6] == id);
    collide = id;
    int32_t zero = 1;
    assert(!xiaotai_mqtt_publish(client, "q", NULL, 0, 0, XIAOTAI_MQTT_SEND_NOW, &zero));
    assert(!pthread_sigmask(SIG_SETMASK, NULL, &now));
    assert(sigismember(&old, SIGPIPE) == sigismember(&now, SIGPIPE));
    assert(!collide && !zero && !published_id && !handler_returned);
    xiaotai_mqtt_stats(client, &s);
    assert(s.published == 1 && s.publish_failures == 2);
    wait_for_handler = 0;
    assert(!pthread_mutex_unlock(&business));
    await(&handler_returned, 1);
    const uint8_t replies[] = {0x40, 2, (uint8_t)(id >> 8), (uint8_t)id, 0x30, 3, 0, 1, 'r'};
    assert(write(peer, replies, sizeof(replies)) == (ssize_t)sizeof(replies));
    await(&published_id, id);
    await(&empty_data, 1);
    assert(!xiaotai_mqtt_stop(client));
    xiaotai_mqtt_stats(client, &s);
    assert(connected == before + 1 && s.published == 2 && s.messages == 1 && s.fragments == 1);
    assert(!xiaotai_mqtt_destroy(client));
    close(peer);
}

static void *release_connect(void *arg)
{
    (void)arg;
    xiaotai_delay_ms(1200);
    stall_dial = 0;
    return NULL;
}

static void synchronous_stop(xiaotai_mqtt_config_t *cfg)
{
    dialing = released = 0;
    stall_dial = 1;
    assert(!xiaotai_mqtt_create(cfg, &client));
    assert(!xiaotai_mqtt_start(client));
    await(&dialing, 1);
    pthread_t release;
    assert(!pthread_create(&release, NULL, release_connect, NULL));
    assert(!xiaotai_mqtt_stop(client) && released);
    assert(!pthread_join(release, NULL));
    assert(!xiaotai_mqtt_destroy(client));
}

int main(void)
{
    uint16_t port;
    int server = loopback_open(&port);
    char url[96];
    snprintf(url, sizeof(url), "mqtt://127.0.0.1:%u", (unsigned)port);
    xiaotai_mqtt_config_t cfg = {
        .uri = url, .client_id = "cycles", .reconnect_ms = 30, .handler = on_event, .outbox_limit_bytes = 30};
    xiaotai_mqtt_config_t malformed = cfg;
    malformed.uri = "mqtt://[::1";
    assert(xiaotai_mqtt_create(&malformed, &client) == XIAOTAI_ERR_INVALID_ARG && !client);
    malformed.uri = "mqtt://[::1]:1883";
    assert(!xiaotai_mqtt_create(&malformed, &client));
    assert(!xiaotai_mqtt_destroy(client));
    xiaotai_mqtt_create_options_t opt = {.struct_size = 1, .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED};
    client = (void *)1;
    assert(xiaotai_mqtt_create_with_options(&cfg, &opt, &client) == XIAOTAI_ERR_INVALID_ARG && !client);
    opt.struct_size = sizeof(opt);
    assert(!xiaotai_mqtt_create_with_options(&cfg, &opt, &client));
    opt.reconnect = XIAOTAI_MQTT_RECONNECT_AUTO;
    assert(!xiaotai_mqtt_stop(client));
    xiaotai_mqtt_stop_ticket_t old = 0;
    int32_t mid = 12;
    assert(xiaotai_mqtt_publish(NULL, "p", NULL, 0, 0, XIAOTAI_MQTT_SEND_QUEUED, &mid) == XIAOTAI_ERR_INVALID_ARG &&
           !mid);
    for (int n = 1; n <= 20; ++n) {
        assert(!xiaotai_mqtt_start(client));
        if (old) assert(xiaotai_mqtt_wait_stopped(client, old, 0) == XIAOTAI_ERR_INVALID_STATE);
        int peer = accept_client(server);
        await(&connected, n);
        /* A clean start must never replay the preceding cycle's pending item. */
        assert(!pending(peer, 25));
        fail_drain = n == 1;
        assert(!xiaotai_mqtt_publish(client, "p", "value", 5, 1,
                                     n % 2 ? XIAOTAI_MQTT_SEND_NOW : XIAOTAI_MQTT_SEND_QUEUED, &mid));
        assert(!fail_drain && mid > 0 && pending(peer, 1000) == 1);
        unsigned char packet[12];
        assert(recv(peer, packet, sizeof(packet), MSG_WAITALL) == (ssize_t)sizeof(packet));
        assert(packet[0] == 0x32 && packet[5] * 256 + packet[6] == mid);
        mid = 99;
        assert(xiaotai_mqtt_publish(client, "p", "too long for one more", 21, 1, XIAOTAI_MQTT_SEND_NOW, &mid) ==
                   XIAOTAI_ERR_NO_MEM &&
               !mid);
        if (n == 1) assert(!pending(peer, 50));
        close(peer);
        await(&disconnected, n);
        hold = !(n % 2);
        entered = 0;
        assert(!xiaotai_mqtt_wake(client));
        await(&wakes, n);
        assert(!pending(server, 85));
        if (n % 2) {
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
            pthread_t a, b;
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
    partial_batch(peer);
    assert(!xiaotai_mqtt_stop(client));
    assert(!xiaotai_mqtt_destroy(client));
    close(peer);
    stall_dial = 1;
    assert(!xiaotai_mqtt_create(&cfg, &client));
    assert(!xiaotai_mqtt_start(client));
    await(&dialing, 1);
    xiaotai_mqtt_stop_ticket_t slow = 0;
    assert(!xiaotai_mqtt_request_stop(client, &slow));
    assert(xiaotai_mqtt_wait_stopped(client, slow, 1800) == XIAOTAI_FAIL);
    assert(!released && xiaotai_mqtt_destroy(client) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_mqtt_start(client) == XIAOTAI_ERR_INVALID_STATE);
    stall_dial = 0;
    await(&released, 1);
    assert(!xiaotai_mqtt_stop(client) && !xiaotai_mqtt_destroy(client));
    puts("MQTT: IPv6, partial mixed subscriptions and stop during blocked connect passed");
    check_callback_lock(server, &cfg);
    synchronous_stop(&cfg);
    puts("MQTT: unlocked handler, owner PUBACK, MID wrap, empty data, SIGPIPE and late dial passed");
    close(server);
    puts("MQTT: 10 sync and 10 async stops, callback drain, no replay, ticket waits and auto reconnect passed");
}
