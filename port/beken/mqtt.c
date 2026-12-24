// SPDX-License-Identifier: MIT
/* xiaotai/port/mqtt.h on Beken BK7258 (MQTT 3.1.1 over lwIP TCP + mbedTLS),
 * reusing port/common/mqtt_config.c and port/common/mqtt_stop.c. */
#include "xiaotai/port/mqtt.h"
#include "bk_internal.h"
#include "mqtt_config.h"
#include "mqtt_stop.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BK_MQTT_DEFAULT_STACK 6144U
#define BK_MQTT_DEFAULT_RX 2048U
#define BK_MQTT_DEFAULT_TX 2048U

struct xiaotai_mqtt {
    mqtt_stop_t stop; /* MUST be first member for port/common/mqtt_stop.c */
    mqtt_port_config_t cfg;
    bool reconnect_disabled;
    xiaotai_mutex_t lock;
    xiaotai_task_t owner_task;
    bool owner_running;
    bool stop_requested;
    bool wake_pending;
    int fd;
    bool tls_active;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config ssl_conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    uint16_t next_msg_id;
    xiaotai_mqtt_stats_t stats;
};

static void bk_mqtt_lock(xiaotai_mqtt_t *c)
{
    (void)xiaotai_mutex_lock(&c->lock, XIAOTAI_WAIT_FOREVER);
}

static void bk_mqtt_unlock(xiaotai_mqtt_t *c)
{
    xiaotai_mutex_unlock(&c->lock);
}

static bool bk_mqtt_is_owner(xiaotai_mqtt_t *c)
{
    return c->owner_running && xiaotai_task_is_current(&c->owner_task);
}

static void close_socket(xiaotai_mqtt_t *c)
{
    if (c->tls_active) {
        (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->ssl_conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        c->tls_active = false;
    }
    if (c->fd >= 0) {
        lwip_close(c->fd);
        c->fd = -1;
    }
    c->stats.connected = false;
}

static int mqtt_write_raw(xiaotai_mqtt_t *c, const uint8_t *buf, size_t len)
{
    if (c->fd < 0) return -1;
    size_t sent = 0U;
    while (sent < len) {
        const int n = c->tls_active
                          ? mbedtls_ssl_write(&c->ssl, buf + sent, len - sent)
                          : (int)lwip_send(c->fd, buf + sent, len - sent, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int mqtt_read_raw(xiaotai_mqtt_t *c, uint8_t *buf, size_t len)
{
    if (c->fd < 0) return -1;
    return c->tls_active ? mbedtls_ssl_read(&c->ssl, buf, len)
                         : (int)lwip_recv(c->fd, buf, len, 0);
}

static size_t encode_varint(uint8_t out[4], size_t len)
{
    size_t n = 0U;
    do {
        uint8_t b = (uint8_t)(len % 128U);
        len /= 128U;
        if (len > 0U) b |= 0x80U;
        out[n++] = b;
    } while (len > 0U && n < 4U);
    return n;
}

static bool parse_uri_host_port(const char *uri, char *host, size_t host_cap, uint16_t *port, bool *tls)
{
    const char *p = NULL;
    if (strncmp(uri, "mqtts://", 8) == 0) {
        *tls = true;
        *port = 8883U;
        p = uri + 8;
    } else if (strncmp(uri, "mqtt://", 7) == 0) {
        *tls = false;
        *port = 1883U;
        p = uri + 7;
    } else {
        return false;
    }
    const char *end = p;
    while (*end && *end != ':' && *end != '/') ++end;
    const size_t hlen = (size_t)(end - p);
    if (hlen == 0U || hlen >= host_cap) return false;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    if (*end == ':') {
        const long parsed = strtol(end + 1, NULL, 10);
        if (parsed <= 0 || parsed > 65535) return false;
        *port = (uint16_t)parsed;
    }
    return true;
}

static int mqtt_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)ctx;
    const ssize_t n = lwip_send(c->fd, buf, len, 0);
    return n >= 0 ? (int)n : -1;
}

static int mqtt_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)ctx;
    const ssize_t n = lwip_recv(c->fd, buf, len, 0);
    if (n >= 0) return (int)n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : -1;
}

static bool dial_broker(xiaotai_mqtt_t *c)
{
    char host[128];
    uint16_t port = 0U;
    bool tls = false;
    if (!parse_uri_host_port(c->cfg.value.uri, host, sizeof(host), &port, &tls)) return false;

    char port_str[8];
    (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (lwip_getaddrinfo(host, port_str, &hints, &res) != 0 || !res) return false;

    c->fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        lwip_freeaddrinfo(res);
        return false;
    }
    struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
    (void)lwip_setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (lwip_connect(c->fd, res->ai_addr, res->ai_addrlen) != 0) {
        lwip_freeaddrinfo(res);
        close_socket(c);
        return false;
    }
    lwip_freeaddrinfo(res);

    if (tls) {
        mbedtls_ssl_init(&c->ssl);
        mbedtls_ssl_config_init(&c->ssl_conf);
        mbedtls_ctr_drbg_init(&c->drbg);
        mbedtls_entropy_init(&c->entropy);
        c->tls_active = true;
        int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                       (const unsigned char *)"xt_mqtt", 7U);
        if (rc == 0) {
            rc = mbedtls_ssl_config_defaults(&c->ssl_conf, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        }
        if (rc == 0) {
            mbedtls_ssl_conf_rng(&c->ssl_conf, mbedtls_ctr_drbg_random, &c->drbg);
            rc = mbedtls_ssl_setup(&c->ssl, &c->ssl_conf);
        }
        if (rc == 0) rc = mbedtls_ssl_set_hostname(&c->ssl, host);
        if (rc == 0) {
            mbedtls_ssl_set_bio(&c->ssl, c, mqtt_bio_send, mqtt_bio_recv, NULL);
            do {
                rc = mbedtls_ssl_handshake(&c->ssl);
            } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        }
        if (rc != 0) {
            close_socket(c);
            return false;
        }
    }

    /* Send minimal MQTT 3.1.1 CONNECT packet. */
    const char *cid = c->cfg.value.client_id;
    const size_t cid_len = strlen(cid);
    const char *user = c->cfg.value.username;
    const char *pass = c->cfg.value.password;
    const size_t ulen = user ? strlen(user) : 0U;
    const size_t plen = pass ? strlen(pass) : 0U;
    uint8_t flags = 0x02U; /* CleanSession */
    if (user) flags |= 0x80U;
    if (pass) flags |= 0x40U;

    const size_t rem = 10U + 2U + cid_len + (user ? 2U + ulen : 0U) + (pass ? 2U + plen : 0U);
    uint8_t hdr[5];
    hdr[0] = 0x10U;
    const size_t hdr_len = 1U + encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, hdr_len + rem);
    if (!pkt) {
        close_socket(c);
        return false;
    }
    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hdr_len);
    pos += hdr_len;
    static const uint8_t proto[6] = {0x00, 0x04, 'M', 'Q', 'T', 'T'};
    memcpy(pkt + pos, proto, sizeof(proto));
    pos += sizeof(proto);
    pkt[pos++] = MQTT_PORT_VERSION;
    pkt[pos++] = flags;
    const uint16_t ka = c->cfg.value.keepalive_s ? c->cfg.value.keepalive_s : 60U;
    pkt[pos++] = (uint8_t)(ka >> 8);
    pkt[pos++] = (uint8_t)(ka & 0xFFU);
    pkt[pos++] = (uint8_t)(cid_len >> 8);
    pkt[pos++] = (uint8_t)(cid_len & 0xFFU);
    memcpy(pkt + pos, cid, cid_len);
    pos += cid_len;
    if (user) {
        pkt[pos++] = (uint8_t)(ulen >> 8);
        pkt[pos++] = (uint8_t)(ulen & 0xFFU);
        memcpy(pkt + pos, user, ulen);
        pos += ulen;
    }
    if (pass) {
        pkt[pos++] = (uint8_t)(plen >> 8);
        pkt[pos++] = (uint8_t)(plen & 0xFFU);
        memcpy(pkt + pos, pass, plen);
        pos += plen;
    }

    const int wrc = mqtt_write_raw(c, pkt, pos);
    xiaotai_mem_free(pkt);
    if (wrc != 0) {
        close_socket(c);
        return false;
    }

    uint8_t connack[4] = {0};
    const int rrc = mqtt_read_raw(c, connack, sizeof(connack));
    if (rrc != 4 || connack[0] != 0x20U || connack[1] != 0x02U || connack[3] != 0x00U) {
        close_socket(c);
        return false;
    }
    c->stats.connected = true;
    ++c->stats.connects;
    return true;
}

static void mqtt_owner_task(void *arg)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)arg;
    bool dialed_once = false;

    for (;;) {
        bk_mqtt_lock(c);
        const bool stopping = c->stop_requested;
        const bool wake = c->wake_pending;
        c->wake_pending = false;
        const bool connected = c->stats.connected;
        bk_mqtt_unlock(c);

        if (stopping) break;

        if (wake) {
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_WAKE};
            c->cfg.value.handler(c->cfg.value.ctx, &ev);
        }

        if (!connected) {
            if (c->reconnect_disabled && dialed_once) {
                (void)xiaotai_task_wait_notify(50U);
                continue;
            }
            dialed_once = true;
            if (dial_broker(c)) {
                const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_CONNECTED};
                c->cfg.value.handler(c->cfg.value.ctx, &ev);
            } else {
                ++c->stats.errors;
                const xiaotai_mqtt_event_t ev = {
                    .kind = XIAOTAI_MQTT_ERROR,
                    .error = XIAOTAI_MQTT_ERROR_TRANSPORT,
                };
                c->cfg.value.handler(c->cfg.value.ctx, &ev);
                if (!c->reconnect_disabled) {
                    (void)xiaotai_task_wait_notify(c->cfg.value.reconnect_ms ? c->cfg.value.reconnect_ms : 3000U);
                }
            }
            continue;
        }

        uint8_t byte = 0U;
        const int r = mqtt_read_raw(c, &byte, 1U);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && r != MBEDTLS_ERR_SSL_WANT_READ)) {
            close_socket(c);
            ++c->stats.disconnects;
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            c->cfg.value.handler(c->cfg.value.ctx, &ev);
        } else if (r < 0) {
            (void)xiaotai_task_wait_notify(20U);
        }
    }

    close_socket(c);
    bk_mqtt_lock(c);
    c->owner_running = false;
    bk_mqtt_unlock(c);
    xiaotai_task_exit();
}

/* Entered and returned locked by port/common/mqtt_stop.c. */
static xiaotai_err_t bk_mqtt_cleanup(xiaotai_mqtt_t *c)
{
    c->stop_requested = true;
    c->wake_pending = false;
    if (c->owner_running) xiaotai_task_notify(&c->owner_task);
    while (c->owner_running) {
        bk_mqtt_unlock(c);
        xiaotai_delay_ms(5U);
        bk_mqtt_lock(c);
    }
    close_socket(c);
    c->stop_requested = false;
    return XIAOTAI_OK;
}

static const mqtt_stop_ops_t s_stop_ops = {
    .lock = bk_mqtt_lock,
    .unlock = bk_mqtt_unlock,
    .owner = bk_mqtt_is_owner,
    .cleanup = bk_mqtt_cleanup,
};

xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *config,
                                               const xiaotai_mqtt_create_options_t *options,
                                               xiaotai_mqtt_t **client)
{
    if (client) *client = NULL;
    if (!client) return XIAOTAI_ERR_INVALID_ARG;

    mqtt_port_config_t copy = {0};
    bool disabled = false;
    xiaotai_err_t err = mqtt_port_config_with_options(config, options, true, true, &copy, &disabled);
    if (err != XIAOTAI_OK) return err;

    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*c));
    if (!c) {
        mqtt_port_config_clear(&copy);
        return XIAOTAI_ERR_NO_MEM;
    }
    err = xiaotai_mutex_init(&c->lock);
    if (err != XIAOTAI_OK) {
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return err;
    }
    err = mqtt_stop_init(&c->stop, &s_stop_ops);
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_deinit(&c->lock);
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return err;
    }
    c->cfg = copy;
    c->reconnect_disabled = disabled;
    c->fd = -1;
    *client = c;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **client)
{
    const xiaotai_mqtt_create_options_t opts = {
        .struct_size = sizeof(opts),
        .reconnect = XIAOTAI_MQTT_RECONNECT_AUTO,
    };
    return xiaotai_mqtt_create_with_options(config, &opts, client);
}

xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;

    bk_mqtt_lock(client);
    if (!mqtt_stop_quiescent(&client->stop)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    client->stop.phase = MQTT_STARTING;
    client->stop.ticket = 0U;
    client->stop_requested = false;
    client->wake_pending = false;
    client->owner_running = true;
    bk_mqtt_unlock(client);

    const uint32_t stack = client->cfg.value.task_stack_bytes ? client->cfg.value.task_stack_bytes
                                                              : BK_MQTT_DEFAULT_STACK;
    const xiaotai_task_config_t tcfg = {
        .name = "bk_mqtt",
        .entry = mqtt_owner_task,
        .arg = client,
        .stack_bytes = stack,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&tcfg, &client->owner_task);
    bk_mqtt_lock(client);
    if (err != XIAOTAI_OK) {
        client->owner_running = false;
        client->stop.phase = MQTT_STOPPED;
        bk_mqtt_unlock(client);
        return err;
    }
    client->stop.phase = MQTT_STARTED;
    bk_mqtt_unlock(client);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_OK;
    if (xiaotai_in_isr() || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;

    bk_mqtt_lock(client);
    if (!mqtt_stop_quiescent(&client->stop)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    bk_mqtt_unlock(client);

    mqtt_stop_deinit(&client->stop);
    xiaotai_mutex_deinit(&client->lock);
    mqtt_port_config_clear(&client->cfg);
    xiaotai_mem_free(client);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *client, const xiaotai_mqtt_topic_t *topics,
                                     size_t count, int32_t *message_id)
{
    if (message_id) *message_id = 0;
    if (!client || !mqtt_port_topics_valid(topics, count)) return XIAOTAI_ERR_INVALID_ARG;

    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || !client->stats.connected) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    uint16_t mid = ++client->next_msg_id;
    if (mid == 0U) mid = ++client->next_msg_id;

    size_t rem = 2U;
    for (size_t i = 0U; i < count; ++i) rem += 2U + strlen(topics[i].topic) + 1U;
    uint8_t hdr[5];
    hdr[0] = 0x82U;
    const size_t hlen = 1U + encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, hlen + rem);
    if (!pkt) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }
    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hlen);
    pos += hlen;
    pkt[pos++] = (uint8_t)(mid >> 8);
    pkt[pos++] = (uint8_t)(mid & 0xFFU);
    for (size_t i = 0U; i < count; ++i) {
        const size_t tlen = strlen(topics[i].topic);
        pkt[pos++] = (uint8_t)(tlen >> 8);
        pkt[pos++] = (uint8_t)(tlen & 0xFFU);
        memcpy(pkt + pos, topics[i].topic, tlen);
        pos += tlen;
        pkt[pos++] = topics[i].qos;
    }
    const int rc = mqtt_write_raw(client, pkt, pos);
    xiaotai_mem_free(pkt);
    bk_mqtt_unlock(client);

    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id) *message_id = (int32_t)mid;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *client, const char *topic, const void *data,
                                   size_t size, uint8_t qos, xiaotai_mqtt_send_t send,
                                   int32_t *message_id)
{
    if (message_id) *message_id = 0;
    size_t packet_bytes = 0U;
    if (!client || !mqtt_port_publish_size(topic, data, size, qos, send, &packet_bytes)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || !client->stats.connected) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    uint16_t mid = 0U;
    if (qos > 0U) {
        mid = ++client->next_msg_id;
        if (mid == 0U) mid = ++client->next_msg_id;
    }

    const size_t tlen = strlen(topic);
    const size_t rem = 2U + tlen + (qos > 0U ? 2U : 0U) + size;
    uint8_t hdr[5];
    hdr[0] = (uint8_t)(0x30U | ((qos & 3U) << 1));
    const size_t hlen = 1U + encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, hlen + rem);
    if (!pkt) {
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }
    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hlen);
    pos += hlen;
    pkt[pos++] = (uint8_t)(tlen >> 8);
    pkt[pos++] = (uint8_t)(tlen & 0xFFU);
    memcpy(pkt + pos, topic, tlen);
    pos += tlen;
    if (qos > 0U) {
        pkt[pos++] = (uint8_t)(mid >> 8);
        pkt[pos++] = (uint8_t)(mid & 0xFFU);
    }
    if (size > 0U) {
        memcpy(pkt + pos, data, size);
        pos += size;
    }
    const int rc = mqtt_write_raw(client, pkt, pos);
    xiaotai_mem_free(pkt);
    if (rc != 0) ++client->stats.publish_failures;
    else ++client->stats.published;
    bk_mqtt_unlock(client);

    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id && qos > 0U) *message_id = (int32_t)mid;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    client->wake_pending = true;
    xiaotai_task_notify(&client->owner_task);
    bk_mqtt_unlock(client);
    return XIAOTAI_OK;
}

void xiaotai_mqtt_stats(xiaotai_mqtt_t *client, xiaotai_mqtt_stats_t *stats)
{
    if (!client || !stats) return;
    bk_mqtt_lock(client);
    *stats = client->stats;
    bk_mqtt_unlock(client);
}
