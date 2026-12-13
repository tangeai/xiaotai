#include "xiaotai_log.h"
#include "desktop_thing_mqtt.h"

#include <mosquitto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <windows.h>
#include <wincrypt.h>
#else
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

#ifdef _WIN32
/* The MinGW OpenSSL default CA files belong to MSYS2. Load the Windows
 * trusted roots explicitly when running a standalone desktop package. */
static int windows_mqtt_tls(struct mosquitto *client, const char *host)
{
    SSL_CTX *tls = SSL_CTX_new(TLS_client_method());
    if (!tls) return MOSQ_ERR_TLS;
    SSL_CTX_set_verify(tls, SSL_VERIFY_PEER, NULL);
    X509_VERIFY_PARAM *verify = SSL_CTX_get0_param(tls);
    IN_ADDR address;
    const bool ip = InetPtonA(AF_INET, host, &address) == 1;
    X509_VERIFY_PARAM_set_hostflags(verify, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    int result = MOSQ_ERR_TLS;
    if (SSL_CTX_set_min_proto_version(tls, TLS1_2_VERSION) == 1 &&
        (ip ? X509_VERIFY_PARAM_set1_ip_asc(verify, host) : X509_VERIFY_PARAM_set1_host(verify, host, 0)) == 1) {
        HCERTSTORE roots = CertOpenSystemStoreW(0, L"ROOT");
        if (roots) {
            PCCERT_CONTEXT root = NULL;
            unsigned loaded = 0;
            while ((root = CertEnumCertificatesInStore(roots, root))) {
                const unsigned char *encoded = root->pbCertEncoded;
                X509 *cert = d2i_X509(NULL, &encoded, root->cbCertEncoded);
                if (cert && X509_STORE_add_cert(SSL_CTX_get_cert_store(tls), cert) == 1) ++loaded;
                X509_free(cert);
                ERR_clear_error();
            }
            CertCloseStore(roots, 0);
            if (loaded && mosquitto_int_option(client, MOSQ_OPT_SSL_CTX_WITH_DEFAULTS, 0) == MOSQ_ERR_SUCCESS)
                result = mosquitto_void_option(client, MOSQ_OPT_SSL_CTX, tls);
        }
    }
    SSL_CTX_free(tls);
    return result;
}
#endif

static bool valid_identity(const char *identity)
{
    return identity && *identity && strlen(identity) <= 64 &&
        strspn(identity, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:") == strlen(identity);
}

static void connected(struct mosquitto *client, void *context, int result)
{
    desktop_thing_mqtt_t *mqtt = context;
    mqtt->ready = false;
    xiaotai_log(result ? LOG_FAILURE : LOG_BUSINESS, XT_PLATFORM, "MQTT %s CONNACK rc=%d",
                mqtt->temporary ? "temporary" : "device", result);
    if (result) {
        mqtt->error = result;
        return;
    }
    disable_sigpipe(client);
    mqtt->pending_subscriptions = mqtt->temporary ? 1 : 2;
    mqtt->error = mosquitto_subscribe(client, &mqtt->subscription_ids[0], mqtt->command, 1);
    if (!mqtt->temporary && !mqtt->error)
        mqtt->error = mosquitto_subscribe(client, &mqtt->subscription_ids[1], mqtt->notify, 1);
    if (mqtt->error) xiaotai_log(LOG_WARNING_EVENT, XT_PLATFORM, "MQTT subscribe rc=%d", mqtt->error);
}

static void disconnected(struct mosquitto *client, void *context, int result)
{
    (void)client;
    desktop_thing_mqtt_t *mqtt = context;
    mqtt->ready = false;
    xiaotai_log(result ? LOG_WARNING_EVENT : LOG_BUSINESS, XT_PLATFORM,
                "MQTT %s disconnected rc=%d (%s)", mqtt->temporary ? "temporary" : "device",
                result, mosquitto_strerror(result));
    mqtt->error = result ? result : MOSQ_ERR_CONN_LOST;
}

static void subscribed(struct mosquitto *client, void *context, int message_id, int count, const int *granted)
{
    (void)client;
    desktop_thing_mqtt_t *mqtt = context;
    for (unsigned i = 0; i < 2; ++i) {
        if (mqtt->subscription_ids[i] != message_id) continue;
        mqtt->subscription_ids[i] = -1;
        int qos = count == 1 && granted ? granted[0] : -1;
        xiaotai_log(qos == 1 ? LOG_BUSINESS : LOG_WARNING_EVENT, XT_PLATFORM,
                    "MQTT %s SUBACK %s qos=%d", mqtt->temporary ? "temporary" : "device",
                    i ? "notify" : "cmd", qos);
        if (qos != 1) mqtt->error = MOSQ_ERR_ACL_DENIED;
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
#ifdef _WIN32
        : windows_mqtt_tls(mqtt->client, services->mqtt_host);
#else
        : mosquitto_int_option(mqtt->client, MOSQ_OPT_TLS_USE_OS_CERTS, 1);
#endif
    int result = tls_rc;
    if (result == MOSQ_ERR_SUCCESS) result = mosquitto_username_pw_set(mqtt->client, identity, token);
    if (result == MOSQ_ERR_SUCCESS)
        result = mosquitto_connect(mqtt->client, services->mqtt_host, (int)services->mqtt_port, 30);
    if (result != MOSQ_ERR_SUCCESS) {
        xiaotai_log(LOG_FAILURE, XT_PLATFORM, "MQTT setup rc=%d (%s)", result, mosquitto_strerror(result));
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
    if (result != MOSQ_ERR_SUCCESS && !mqtt->error) {
        xiaotai_log(LOG_WARNING_EVENT, XT_PLATFORM, "MQTT loop rc=%d (%s)", result, mosquitto_strerror(result));
        mqtt->error = result;
    }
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
