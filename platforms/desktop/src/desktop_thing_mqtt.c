#include "desktop_thing_mqtt.h"

#include <mosquitto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/socket.h>
#endif

static void disable_sigpipe(struct mosquitto *client)
{
#if defined(SO_NOSIGPIPE)
    if (!client) return;
    const int fd = mosquitto_socket(client);
    if (fd >= 0) {
        const int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#else
    (void)client;
#endif
}

static const char *test_ca_file(void)
{
#ifdef XIAOTAI_TEST_CA
    const char *profile = getenv("XIAOTAI_DESKTOP_TEST_PROFILE");
    const char *ca = getenv("XIAOTAI_DESKTOP_TEST_CA_FILE");
    return (profile && *profile && ca && *ca) ? ca : NULL;
#else
    return NULL;
#endif
}

static bool valid_identity(const char *identity)
{
    return identity && *identity && strlen(identity) <= 64 &&
        strspn(identity, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:") == strlen(identity);
}

static void connected(struct mosquitto *client, void *context, int result)
{
    desktop_thing_mqtt_t *mqtt = context;
    mqtt->ready = false;
    if (result) {
        mqtt->error = result;
        return;
    }
    disable_sigpipe(client);
    mqtt->pending_subscriptions = mqtt->temporary ? 1 : 2;
    mqtt->error = mosquitto_subscribe(client, &mqtt->subscription_ids[0], mqtt->command, 1);
    if (!mqtt->temporary && !mqtt->error)
        mqtt->error = mosquitto_subscribe(client, &mqtt->subscription_ids[1], mqtt->notify, 1);
}

static void disconnected(struct mosquitto *client, void *context, int result)
{
    (void)client;
    desktop_thing_mqtt_t *mqtt = context;
    mqtt->ready = false;
    mqtt->error = result ? result : MOSQ_ERR_CONN_LOST;
}

static void subscribed(struct mosquitto *client, void *context, int message_id, int count, const int *granted)
{
    (void)client;
    desktop_thing_mqtt_t *mqtt = context;
    for (unsigned i = 0; i < 2; ++i) {
        if (mqtt->subscription_ids[i] != message_id) continue;
        mqtt->subscription_ids[i] = -1;
        if (count != 1 || granted[0] != 1) mqtt->error = MOSQ_ERR_ACL_DENIED;
        if (--mqtt->pending_subscriptions == 0 && !mqtt->error) mqtt->ready = true;
        return;
    }
}

static void published(struct mosquitto *client, void *context, int message_id)
{
    (void)client;
    desktop_thing_mqtt_t *mqtt = context;
    if (mqtt->acknowledgement_id == message_id) {
        mqtt->acknowledgement_id = -1;
        mqtt->acknowledged = true;
    }
}

static void received(struct mosquitto *client, void *context, const struct mosquitto_message *message)
{
    desktop_thing_mqtt_t *mqtt = context;
    const bool command = strcmp(message->topic, mqtt->command) == 0;
    if ((!command && (mqtt->temporary || strcmp(message->topic, mqtt->notify) != 0)) ||
        !message->payload || message->payloadlen <= 0 || message->payloadlen > 8192) return;
    if (command && !mqtt->temporary) {
        static const char ack[] = "{\"ack\":true}";
        if (mosquitto_publish(client, NULL, mqtt->ack, sizeof(ack) - 1, ack, 1, false) != MOSQ_ERR_SUCCESS) {
            mqtt->error = MOSQ_ERR_CONN_LOST;
            return;
        }
    }
    mqtt->receive(mqtt->context, mqtt->generation, message->payload, (size_t)message->payloadlen);
}

bool desktop_thing_mqtt_open(desktop_thing_mqtt_t *mqtt, const desktop_thing_services_t *services,
    uint32_t generation, bool temporary, const char *identity, const char *token,
    void (*receive)(void *, uint32_t, const char *, size_t), void *context)
{
    if (mqtt->client || !valid_identity(identity) || !token || !*token || !receive) return false;
    *mqtt = (desktop_thing_mqtt_t){
        .generation = generation, .temporary = temporary, .receive = receive, .context = context,
        .subscription_ids = {-1, -1}, .acknowledgement_id = -1,
    };
    char client_id[68];
    snprintf(client_id, sizeof(client_id), "%s%s", temporary ? "" : "sn_", identity);
    snprintf(mqtt->command, sizeof(mqtt->command), "device/%s/cmd", client_id);
    snprintf(mqtt->notify, sizeof(mqtt->notify), "device/%s/notify", client_id);
    snprintf(mqtt->ack, sizeof(mqtt->ack), "device/%s/ack", client_id);
    snprintf(mqtt->uplink, sizeof(mqtt->uplink), "device/%s/up", client_id);
    mqtt->client = mosquitto_new(client_id, true, mqtt);
    if (!mqtt->client) return false;
    mosquitto_connect_callback_set(mqtt->client, connected);
    mosquitto_disconnect_callback_set(mqtt->client, disconnected);
    mosquitto_subscribe_callback_set(mqtt->client, subscribed);
    mosquitto_publish_callback_set(mqtt->client, published);
    mosquitto_message_callback_set(mqtt->client, received);
    const char *ca_file = test_ca_file();
    const int tls_rc = ca_file
        ? mosquitto_tls_set(mqtt->client, ca_file, NULL, NULL, NULL, NULL)
        : mosquitto_int_option(mqtt->client, MOSQ_OPT_TLS_USE_OS_CERTS, 1);
    if (mosquitto_username_pw_set(mqtt->client, identity, token) != MOSQ_ERR_SUCCESS ||
        tls_rc != MOSQ_ERR_SUCCESS ||
        mosquitto_connect(mqtt->client, services->mqtt_host, (int)services->mqtt_port, 30) != MOSQ_ERR_SUCCESS) {
        desktop_thing_mqtt_close(mqtt);
        return false;
    }
    disable_sigpipe(mqtt->client);
    return true;
}

bool desktop_thing_mqtt_ack(desktop_thing_mqtt_t *mqtt)
{
    static const char ack[] = "{\"ack\":true}";
    return mqtt->client && mqtt->temporary && mqtt->ready && mqtt->acknowledgement_id < 0 &&
        mosquitto_publish(mqtt->client, &mqtt->acknowledgement_id, mqtt->ack,
                          sizeof(ack) - 1, ack, 1, false) == MOSQ_ERR_SUCCESS;
}

bool desktop_thing_mqtt_heartbeat(desktop_thing_mqtt_t *mqtt, uint32_t sequence, uint32_t wall_seconds)
{
    char payload[128];
    const int length = snprintf(payload, sizeof(payload), "{\"type\":\"heartbeat\",\"seq\":%u,\"ts\":%u}",
                                sequence, wall_seconds);
    return mqtt->ready && !mqtt->temporary && length > 0 && (size_t)length < sizeof(payload) &&
        mosquitto_publish(mqtt->client, NULL, mqtt->uplink, length, payload, 0, false) == MOSQ_ERR_SUCCESS;
}

bool desktop_thing_mqtt_poll(desktop_thing_mqtt_t *mqtt, int timeout_ms)
{
    if (!mqtt->client || mqtt->error) return false;
    const int result = mosquitto_loop(mqtt->client, timeout_ms, 1);
    if (result != MOSQ_ERR_SUCCESS) mqtt->error = result;
    return !mqtt->error;
}

void desktop_thing_mqtt_close(desktop_thing_mqtt_t *mqtt)
{
    if (mqtt->client) {
        mosquitto_disconnect(mqtt->client);
        mosquitto_destroy(mqtt->client);
    }
    *mqtt = (desktop_thing_mqtt_t){0};
}
