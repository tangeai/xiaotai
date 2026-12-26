// SPDX-License-Identifier: MIT
/* A threaded libmosquitto client with an external pump. Only the owner
 * reads packets. Native callbacks record facts and copy borrowed bytes.
 * Dispatch after leaving both libmosquitto and the port's I/O lock. */
#include "mqtt_config.h"
#include "trust.h"
#include "xiaotai/port/os.h"
#include "mqtt_stop.h"
#include <errno.h>
#include <mosquitto.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <time.h>

#define MAX_PUB 96
#define MAX_SUB 16
#define MIN_STACK (256u * 1024u)
typedef struct {
    int id;
    size_t bytes;
    uint8_t qos;
} Charge;
typedef struct {
    int id, parts[XIAOTAI_MQTT_SUBSCRIBE_MAX];
    uint8_t codes[XIAOTAI_MQTT_SUBSCRIBE_MAX];
    unsigned count, pending;
    bool same, abandoned;
} Batch;
/* One read can complete several packets, including buffered TLS records.
 * Bound both event metadata and the amount of copied, untrusted input. */
#define RX_EVENTS 128u
#define RX_COPY_BYTES (1024u * 1024u)
typedef struct Notice {
    struct Notice *next;
    xiaotai_mqtt_event_t event;
    uint8_t bytes[];
} Notice;
typedef struct {
    Notice *first, *last;
    size_t count, bytes;
    bool gap;
} Inbox;

struct xiaotai_mqtt {
    mqtt_stop_t stop; /* first, shared executor ABI */
    mqtt_port_config_t cfg;
    char host[256];
    int port;
    pthread_mutex_t gate;
    pthread_mutex_t life;
    pthread_cond_t changed;
    pthread_t thread;
    unsigned operations;
    bool ready, disabled, wake, refused;
    struct mosquitto *native;
    xiaotai_mqtt_stats_t stats;
    Inbox inbox;
    bool writing;
    Charge charges[MAX_PUB];
    size_t used;
    Batch subscriptions[MAX_SUB];
};
_Static_assert(offsetof(xiaotai_mqtt_t, stop) == 0, "stop executor ABI");
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int setup_error;
static void init_library(void)
{
    setup_error = mosquitto_lib_init();
}

/* life is never held across a native call, a handler or a join. gate
 * serializes native I/O. Stats are protected by life, never by gate alone.
 * Only gate -> life nesting is allowed. */
static __thread bool on_owner;
static void lock(xiaotai_mqtt_t *c)
{
    pthread_mutex_lock(&c->life);
}
static void unlock(xiaotai_mqtt_t *c)
{
    pthread_mutex_unlock(&c->life);
}
static bool owner_task(xiaotai_mqtt_t *c)
{
    (void)c;
    return on_owner;
}

static bool active(xiaotai_mqtt_t *c)
{
    lock(c);
    bool yes = c->stop.phase == MQTT_STARTED;
    unlock(c);
    return yes;
}

static void release_io(xiaotai_mqtt_t *c)
{
    pthread_mutex_unlock(&c->gate);
    lock(c);
    if (!--c->operations) pthread_cond_broadcast(&c->changed);
    unlock(c);
}

/* Never submit to the next connection if I/O was busy during admission. */
static bool acquire_io(xiaotai_mqtt_t *c)
{
    lock(c);
    if (c->stop.phase != MQTT_STARTED || !c->stats.connected) {
        unlock(c);
        return false;
    }
    ++c->operations;
    uint32_t generation = c->stats.connects;
    unlock(c);
    pthread_mutex_lock(&c->gate);
    if (active(c) && c->stats.connected && c->stats.connects == generation) return true;
    release_io(c);
    return false;
}

static void count_stat(xiaotai_mqtt_t *c, uint32_t *field)
{
    lock(c);
    ++*field;
    unlock(c);
}

/* Native callback pointers expire on return. Preserve order, including the
 * first lost event. Never synthesize a success after a gap in this batch. */
static void record(xiaotai_mqtt_t *c, xiaotai_mqtt_event_t e)
{
    Inbox *q = &c->inbox;
    if (q->gap || !active(c)) return;
    size_t bytes = e.granted_count + e.topic_size + e.total;
    Notice *n = NULL;
    if (q->count < RX_EVENTS && bytes <= RX_COPY_BYTES - q->bytes) n = malloc(sizeof(*n) + bytes);
    if (!n) {
        q->gap = true;
        return;
    }
    n->next = NULL;
    if (e.granted_count) {
        memcpy(n->bytes, e.granted, e.granted_count);
        e.granted = n->bytes;
    } else if (e.topic_size) {
        memcpy(n->bytes, e.topic, e.topic_size);
        e.topic = (const char *)n->bytes;
        if (e.total) memcpy(n->bytes + e.topic_size, e.data, e.total);
        e.data = e.total ? n->bytes + e.topic_size : NULL;
    }
    n->event = e;
    if (q->last)
        q->last->next = n;
    else
        q->first = n;
    q->last = n;
    ++q->count;
    q->bytes += bytes;
}

static void deliver(xiaotai_mqtt_t *c, xiaotai_mqtt_event_t e)
{
    if (e.kind != XIAOTAI_MQTT_DATA) {
        if (active(c)) c->cfg.value.handler(c->cfg.value.ctx, &e);
        return;
    }
    const uint8_t *data = e.data;
    do {
        if (!active(c)) return;
        e.size = e.total - e.offset;
        if (e.size > c->cfg.value.rx_buffer_bytes) e.size = c->cfg.value.rx_buffer_bytes;
        e.data = data ? data + e.offset : NULL;
        count_stat(c, &c->stats.fragments);
        c->cfg.value.handler(c->cfg.value.ctx, &e);
        e.offset += e.size;
    } while (e.offset < e.total);
    count_stat(c, &c->stats.messages);
}

/* Only owner-side reads can append notices. Writes, including SEND_NOW on
 * other threads, complete only QoS 0 and never touch this list. */
static void dispatch(xiaotai_mqtt_t *c)
{
    Inbox q = c->inbox;
    c->inbox = (Inbox){0};
    while (q.first) {
        Notice *n = q.first;
        q.first = n->next;
        deliver(c, n->event);
        free(n);
    }
    if (q.gap) {
        count_stat(c, &c->stats.errors);
        deliver(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_ERROR, .error = XIAOTAI_MQTT_ERROR_PROTOCOL});
    }
}

static void error(xiaotai_mqtt_t *c, xiaotai_mqtt_error_t kind, int code, int id)
{
    count_stat(c, &c->stats.errors);
    record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_ERROR, .error = kind, .detail = code, .message_id = id});
}
static void online(struct mosquitto *m, void *arg, int rc)
{
    (void)m;
    xiaotai_mqtt_t *c = arg;
    if (rc) {
        c->refused = true;
        error(c, XIAOTAI_MQTT_ERROR_REFUSED, rc, 0);
        return;
    }
    lock(c);
    c->stats.connected = true;
    ++c->stats.connects;
    unlock(c);
    record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_CONNECTED});
}
static void clear_transient(xiaotai_mqtt_t *c)
{
    memset(c->subscriptions, 0, sizeof(c->subscriptions));
    for (int i = 0; i < MAX_PUB; ++i) {
        Charge *item = &c->charges[i];
        if (!item->qos) {
            c->used -= item->bytes;
            *item = (Charge){0};
        }
    }
    if (c->stats.connected) {
        lock(c);
        c->stats.connected = false;
        ++c->stats.disconnects;
        unlock(c);
        record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_DISCONNECTED});
    }
}
static void subscribed(struct mosquitto *m, void *arg, int mid, int count, const int *codes)
{
    (void)m;
    xiaotai_mqtt_t *c = arg;
    for (int i = 0; i < MAX_SUB; ++i) {
        Batch *b = &c->subscriptions[i];
        if (!b->id) continue;
        for (unsigned j = 0; j < b->count; ++j) {
            if (b->parts[j] != mid) continue;
            unsigned n = b->same ? b->count : 1;
            if (count != (int)n || !codes || j + n > b->count) goto bad;
            for (unsigned k = 0; k < n; ++k) {
                if ((unsigned)codes[k] > 2 && codes[k] != XIAOTAI_MQTT_REFUSED) goto bad;
                b->codes[j + k] = (uint8_t)codes[k];
            }
            b->parts[j] = 0;
            if (!--b->pending) {
                Batch ready = *b;
                *b = (Batch){0};
                if (ready.abandoned) return;
                record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_SUBSCRIBED,
                                                 .message_id = ready.id,
                                                 .granted = ready.codes,
                                                 .granted_count = ready.count});
            }
            return;
        bad:
            mid = b->id;
            *b = (Batch){0};
            error(c, XIAOTAI_MQTT_ERROR_PROTOCOL, 0, mid);
            return;
        }
    }
    error(c, XIAOTAI_MQTT_ERROR_PROTOCOL, 0, mid);
}
static void acknowledged(struct mosquitto *m, void *arg, int mid)
{
    (void)m;
    xiaotai_mqtt_t *c = arg;
    for (int i = 0; i < MAX_PUB; ++i) {
        /* QoS 0 finishes on packet write. QoS 1 finishes on reading PUBACK.
         * The 16-bit MID can wrap while an older QoS 1 item is outstanding. */
        if (mid != c->charges[i].id || c->charges[i].qos != (c->writing ? 0 : 1)) continue;
        bool ack = c->charges[i].qos;
        c->used -= c->charges[i].bytes;
        c->charges[i] = (Charge){0};
        count_stat(c, &c->stats.published);
        if (ack) record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_PUBLISHED, .message_id = mid});
        break;
    }
}
static void message(struct mosquitto *m, void *arg, const struct mosquitto_message *msg)
{
    (void)m;
    xiaotai_mqtt_t *c = arg;
    size_t len = msg && msg->topic ? strlen(msg->topic) : 0;
    if (!len || len > XIAOTAI_MQTT_TOPIC_MAX || msg->payloadlen < 0 || (msg->payloadlen && !msg->payload) ||
        (unsigned)msg->qos > 2) {
        error(c, XIAOTAI_MQTT_ERROR_PROTOCOL, 0, 0);
        return;
    }
    record(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_DATA,
                                     .topic = msg->topic,
                                     .topic_size = len,
                                     .message_id = msg->qos ? msg->mid : 0,
                                     .qos = msg->qos,
                                     .retained = msg->retain,
                                     .total = (size_t)msg->payloadlen,
                                     .data = msg->payload});
}
static bool tick(xiaotai_mqtt_t *c)
{
    lock(c);
    bool wake = c->wake && c->stop.phase == MQTT_STARTED;
    c->wake = false;
    unlock(c);
    if (wake) deliver(c, (xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_WAKE});
    return active(c);
}

static int write_packets(xiaotai_mqtt_t *c)
{
    c->writing = true;
    int rc = mosquitto_loop_write(c->native, 1);
    c->writing = false;
    return rc;
}

/* The caller of SEND_NOW may not belong to the port. Contain SIGPIPE on
 * that thread only. Preserve its mask and any signal pending at entry. */
static void try_write(xiaotai_mqtt_t *c)
{
    sigset_t pipes, saved, pending;
    sigemptyset(&pipes);
    sigaddset(&pipes, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &pipes, &saved)) return;
    if (!sigpending(&pending)) {
        (void)write_packets(c);
        if (!sigismember(&pending, SIGPIPE)) {
            struct timespec now = {0};
            while (sigtimedwait(&pipes, NULL, &now) < 0 && errno == EINTR) {
            }
        }
    }
    (void)pthread_sigmask(SIG_SETMASK, &saved, NULL);
}

static void *owner(void *arg)
{
    xiaotai_mqtt_t *c = arg;
    sigset_t pipes;
    sigemptyset(&pipes);
    sigaddset(&pipes, SIGPIPE);
    (void)pthread_sigmask(SIG_BLOCK, &pipes, NULL);
    on_owner = true;
    lock(c);
    c->ready = true;
    pthread_cond_broadcast(&c->changed);
    while (c->stop.phase == MQTT_STARTING) pthread_cond_wait(&c->changed, &c->life);
    unlock(c);
    struct mosquitto *m = c->native;
    while (tick(c)) {
        /* Send admission is closed while resolving or dialing. */
        int rc = mosquitto_connect(m, c->host, c->port, c->cfg.value.keepalive_s);
        int detail = errno;
        while (!rc && tick(c)) {
            pthread_mutex_lock(&c->gate);
            struct pollfd p = {.fd = mosquitto_socket(m), .events = POLLIN};
            if (mosquitto_want_write(m)) p.events |= POLLOUT;
            pthread_mutex_unlock(&c->gate);
            int polled = poll(&p, 1, 20);
            if (polled < 0 && errno == EINTR) continue;
            pthread_mutex_lock(&c->gate);
            if (active(c)) {
                if (polled < 0)
                    rc = MOSQ_ERR_ERRNO;
                else if (p.fd < 0 || (p.revents & POLLNVAL))
                    rc = MOSQ_ERR_CONN_LOST;
                else if (p.revents & (POLLIN | POLLERR | POLLHUP))
                    rc = mosquitto_loop_read(m, 1);
                if (!rc && (p.revents & POLLOUT)) rc = write_packets(c);
                if (!rc) rc = mosquitto_loop_misc(m);
                detail = errno;
            }
            pthread_mutex_unlock(&c->gate);
            dispatch(c);
        }
        pthread_mutex_lock(&c->gate);
        if (active(c) && !c->refused) {
            xiaotai_mqtt_error_t kind = rc == MOSQ_ERR_TLS        ? XIAOTAI_MQTT_ERROR_TLS
                                        : rc == MOSQ_ERR_PROTOCOL ? XIAOTAI_MQTT_ERROR_PROTOCOL
                                                                  : XIAOTAI_MQTT_ERROR_TRANSPORT;
            error(c, kind, rc == MOSQ_ERR_ERRNO ? detail : rc, 0);
        }
        c->refused = false;
        clear_transient(c);
        pthread_mutex_unlock(&c->gate);
        dispatch(c);
        /* A disabled client stays live for wakes and stop, but never pumps a
         * pending outbox or reconnects during the rest of this generation. */
        if (c->disabled) {
            while (tick(c)) xiaotai_delay_ms(20);
            break;
        }
        int64_t retry = xiaotai_time_us() + (int64_t)c->cfg.value.reconnect_ms * 1000;
        while (tick(c)) {
            int64_t left = retry - xiaotai_time_us();
            if (left <= 0) break;
            xiaotai_delay_ms(left > 20000 ? 20 : (uint32_t)((left + 999) / 1000));
        }
    }
    lock(c);
    c->ready = false;
    pthread_cond_broadcast(&c->changed);
    unlock(c);
    on_owner = false;
    return NULL;
}

/* mqtt_stop.c owns the exclusive transition and the shared executor. A
 * failed join leaves the complete client isolated. Never free a live owner. */
static xiaotai_err_t cleanup(xiaotai_mqtt_t *c)
{
    /* The caller of synchronous stop waits for the full drain. A shared
     * executor must not be stranded in a stalled DNS lookup. On failure
     * retain everything for a later synchronous retry, without cancellation. */
    bool shared = c->stop.ticket != 0;
    struct timespec until = {0};
    if (shared && clock_gettime(CLOCK_MONOTONIC, &until)) {
        c->stop.retry_safe = true;
        return XIAOTAI_FAIL;
    }
    ++until.tv_sec;
    while (c->ready || c->operations) {
        int wait = shared ? pthread_cond_timedwait(&c->changed, &c->life, &until)
                          : pthread_cond_wait(&c->changed, &c->life);
        if (wait && (c->ready || c->operations)) {
            c->stop.retry_safe = true;
            return XIAOTAI_FAIL;
        }
    }
    unlock(c);
    int rc = pthread_join(c->thread, NULL);
    if (!rc) {
        pthread_mutex_lock(&c->gate);
        mosquitto_destroy(c->native);
        c->native = NULL;
        clear_transient(c);
        memset(c->charges, 0, sizeof(c->charges));
        c->used = 0;
        pthread_mutex_unlock(&c->gate);
    }
    lock(c);
    if (rc) return XIAOTAI_FAIL;
    c->ready = c->wake = c->refused = false;
    return XIAOTAI_OK;
}
static const mqtt_stop_ops_t stop_ops = {.lock = lock, .unlock = unlock, .owner = owner_task, .cleanup = cleanup};

xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *cfg, xiaotai_mqtt_t **out)
{
    const xiaotai_mqtt_create_options_t opts = {.struct_size = sizeof(opts),
                                                .reconnect = XIAOTAI_MQTT_RECONNECT_AUTO};
    return xiaotai_mqtt_create_with_options(cfg, &opts, out);
}

xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *cfg,
                                               const xiaotai_mqtt_create_options_t *options, xiaotai_mqtt_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    bool disabled;
    mqtt_port_config_t copy;
    int rc = mqtt_port_config_with_options(cfg, options, true, true, &copy, &disabled);
    if (rc) return rc;
    pthread_once(&once, init_library);
    if (setup_error) {
        mqtt_port_config_clear(&copy);
        return XIAOTAI_FAIL;
    }
    xiaotai_mqtt_t *c = calloc(1, sizeof(*c));
    if (!c) {
        mqtt_port_config_clear(&copy);
        return XIAOTAI_ERR_NO_MEM;
    }
    c->cfg = copy;
    c->disabled = disabled;
    const char *start = c->cfg.value.uri + (c->cfg.tls ? 8 : 7);
    bool v6 = *start == '[';
    if (v6) ++start;
    const char *end = strchr(start, v6 ? ']' : ':');
    /* mqtt_port_config_with_options already validates the entire authority.
     * Keep the bracket check local too, before stepping past the delimiter. */
    if (v6 && !end) {
        rc = XIAOTAI_ERR_INVALID_ARG;
        goto failed;
    }
    if (!end) end = start + strlen(start);
    size_t len = (size_t)(end - start);
    if (len >= sizeof(c->host) || c->cfg.value.keepalive_s < 5) {
        rc = XIAOTAI_ERR_INVALID_ARG;
        goto failed;
    }
    memcpy(c->host, start, len);
    if (v6) ++end;
    c->port = *end ? atoi(end + 1) : c->cfg.tls ? 8883 : 1883;
    rc = XIAOTAI_FAIL;
    if (pthread_mutex_init(&c->gate, NULL)) goto failed;
    if (pthread_mutex_init(&c->life, NULL)) goto free_gate;
    pthread_condattr_t clock;
    if (pthread_condattr_init(&clock)) goto free_life;
    int e = pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
    if (!e) e = pthread_cond_init(&c->changed, &clock);
    pthread_condattr_destroy(&clock);
    if (e) goto free_life;
    rc = mqtt_stop_init(&c->stop, &stop_ops);
    if (rc) goto free_condition;
    *out = c;
    return XIAOTAI_OK;
free_condition:
    pthread_cond_destroy(&c->changed);
free_life:
    pthread_mutex_destroy(&c->life);
free_gate:
    pthread_mutex_destroy(&c->gate);
failed:
    mqtt_port_config_clear(&c->cfg);
    free(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    if (mqtt_stop_forbidden() || on_owner) return XIAOTAI_ERR_INVALID_STATE;
    lock(c);
    if (!mqtt_stop_quiescent(&c->stop)) {
        unlock(c);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    c->stop.phase = MQTT_STARTING;
    c->stop.ticket = 0;
    unlock(c);
    int rc;
    const xiaotai_mqtt_config_t *cfg = &c->cfg.value;
    rc = XIAOTAI_ERR_NO_MEM;
    struct mosquitto *m = mosquitto_new(cfg->client_id, true, c);
    if (!m) goto exit;
    rc = XIAOTAI_FAIL;
    if (mosquitto_threaded_set(m, true) || mosquitto_int_option(m, MOSQ_OPT_PROTOCOL_VERSION, MQTT_PROTOCOL_V311) ||
        (cfg->username && mosquitto_username_pw_set(m, cfg->username, cfg->password)) ||
        (c->cfg.tls && (mosquitto_tls_opts_set(m, 1, "tlsv1.2", NULL) ||
                        mosquitto_tls_set(m, xt_ca_path(), NULL, NULL, NULL, NULL))))
        goto failed;
    mosquitto_connect_callback_set(m, online);
    mosquitto_message_callback_set(m, message);
    mosquitto_publish_callback_set(m, acknowledged);
    mosquitto_subscribe_callback_set(m, subscribed);
    c->native = m;
    size_t stack = cfg->task_stack_bytes;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) goto failed;
    int e = pthread_attr_setstacksize(&attr, stack > MIN_STACK ? stack : MIN_STACK);
    if (!e) e = pthread_create(&c->thread, &attr, owner, c);
    pthread_attr_destroy(&attr);
    if (e) {
        rc = XIAOTAI_ERR_NO_MEM;
        goto failed;
    }
    lock(c);
    while (!c->ready) pthread_cond_wait(&c->changed, &c->life);
    c->stop.phase = MQTT_STARTED;
    pthread_cond_broadcast(&c->changed);
    unlock(c);
    return XIAOTAI_OK;
failed:
    mosquitto_destroy(m);
    c->native = NULL;
exit:
    lock(c);
    c->stop.phase = MQTT_STOPPED;
    unlock(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_OK;
    if (mqtt_stop_forbidden() || on_owner) return XIAOTAI_ERR_INVALID_STATE;
    lock(c);
    bool stopped = mqtt_stop_quiescent(&c->stop);
    unlock(c);
    if (!stopped) return XIAOTAI_ERR_INVALID_STATE;
    mqtt_stop_deinit(&c->stop);
    pthread_cond_destroy(&c->changed);
    pthread_mutex_destroy(&c->life);
    pthread_mutex_destroy(&c->gate);
    mqtt_port_config_clear(&c->cfg);
    memset(c->host, 0, sizeof(c->host));
    free(c);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    lock(c);
    bool ok = c->stop.phase == MQTT_STARTED;
    if (ok) c->wake = true;
    unlock(c);
    return ok ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *mid)
{
    if (mid) *mid = 0;
    if (!c || !mid || !mqtt_port_topics_valid(t, n)) return XIAOTAI_ERR_INVALID_ARG;
    if (!acquire_io(c)) return XIAOTAI_ERR_INVALID_STATE;
    int rc = XIAOTAI_ERR_NO_MEM;
    Batch *b = NULL;
    for (int i = 0; i < MAX_SUB; ++i)
        if (!c->subscriptions[i].id) {
            b = &c->subscriptions[i];
            break;
        }
    if (!b) goto done;
    char *topics[XIAOTAI_MQTT_SUBSCRIBE_MAX];
    bool same = true;
    for (size_t i = 0; i < n; ++i) {
        topics[i] = (char *)t[i].topic;
        if (t[i].qos != t[0].qos) same = false;
    }
    /* libmosquitto exposes one QoS per batch. Coalesce mixed requests back
       into one ordered SUBACK before they cross the port boundary. */
    b->count = n;
    b->same = same;
    b->pending = same ? 1 : n;
    for (unsigned i = 0; i < b->pending; ++i) {
        if (mosquitto_subscribe_multiple(c->native, &b->parts[i], same ? (int)n : 1, topics + i, t[i].qos, 0,
                                         NULL)) {
            /* Earlier requests have already left our control. Drain their
             * SUBACKs without a success callback for this rejected batch.
             * A disconnect retires any outstanding identifiers. */
            if (i) {
                b->id = b->parts[0];
                b->count = b->pending = i;
                b->abandoned = true;
            } else {
                *b = (Batch){0};
            }
            rc = XIAOTAI_FAIL;
            goto done;
        }
    }
    *mid = b->id = b->parts[0];
    rc = XIAOTAI_OK;
done:
    release_io(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *c, const char *topic, const void *data, size_t len, uint8_t qos,
                                   xiaotai_mqtt_send_t mode, int32_t *mid)
{
    if (mid) *mid = 0;
    size_t charge;
    if (!c || !mqtt_port_publish_size(topic, data, len, qos, mode, &charge)) return XIAOTAI_ERR_INVALID_ARG;
    if (!acquire_io(c)) {
        count_stat(c, &c->stats.publish_failures);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    int rc = XIAOTAI_ERR_INVALID_STATE;
    size_t limit = c->cfg.value.outbox_limit_bytes;
    Charge *item = NULL;
    for (int i = 0; i < MAX_PUB; ++i)
        if (!c->charges[i].id) {
            item = &c->charges[i];
            break;
        }
    if (!item || (limit && charge > limit - c->used)) {
        count_stat(c, &c->stats.outbox_full);
        rc = XIAOTAI_ERR_NO_MEM;
        goto done;
    }
    int id = 0;
    rc = XIAOTAI_FAIL;
    int submitted = mosquitto_publish(c->native, &id, topic, (int)len, data, qos, false);
    if (submitted) {
        /* Some failures can occur after assignment of a retransmittable
         * packet. Do not claim definite rejection in that case. */
        if (submitted == MOSQ_ERR_NOMEM && (!qos || !id)) rc = XIAOTAI_ERR_NO_MEM;
        goto done;
    }
    *item = (Charge){.id = id, .bytes = charge, .qos = qos};
    c->used += charge;
    /* Publish accepted ownership. NOW asks for an immediate write, but a
     * failed drain cannot revoke that ID. The owner pump handles disconnect
     * and retries. Charge QoS 1 exactly once until PUBACK or teardown. */
    if (mode == XIAOTAI_MQTT_SEND_NOW) try_write(c);
    if (mid) *mid = qos ? id : 0;
    rc = XIAOTAI_OK;
done:
    if (rc) count_stat(c, &c->stats.publish_failures);
    release_io(c);
    return rc;
}
void xiaotai_mqtt_stats(xiaotai_mqtt_t *c, xiaotai_mqtt_stats_t *out)
{
    if (!out) return;
    *out = (xiaotai_mqtt_stats_t){0};
    if (!c) return;
    lock(c);
    *out = c->stats;
    unlock(c);
}
