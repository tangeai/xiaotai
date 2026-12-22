#include "xiaotai_start209.h"
#include <stdatomic.h>
#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_binding_countdown.h"
#include "xiaotai_platform_client.h"
#ifdef XIAOTAI_204D1
#include "xiaotai_handoff202.h"
#include "xiaotai_net_prompt.h"
#define NET204_RC(stage, rc) X202(stage, 0, rc)
#else
#define NET204_RC(stage, rc) ((void)0)
#endif
#include "xiaotai_build_identity.h"
#include "xiaotai_page_diag_config.h"

#include <common/bk_err.h>
#include "xiaotai_log.h"
#include <components/system.h>
#include <components/webclient.h>
#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "pbkdf2_sha256.h"

#include "cJSON.h"
#include "xiaotai_audio.h"
#include "xiaotai_network.h"
#include "xiaotai_pcm_stream.h"
#include "xiaotai_storage.h"
#include "xiaotai_time.h"
#include "xiaotai_ui.h"
#include "xiaotai_net_port.h"

#define TAG "xiaotai_platform"
#define HTTP_BODY_MAX 4096U
#define MQTT_PACKET_MAX 2048U
#define MQTT_TOKEN_MAX 1024U
#define MQTT_TOPIC_MAX 128U
#define BIND_RECV_TIMEOUT_MS 1000
#define MQTT_SEND_TIMEOUT_MS 1000U
/* Body read budget for the spoken verification clip (a few seconds of 8 kHz PCM).
 * Shorter than the connect/header budget so a stalled chunked body is recovered
 * with the bytes already delivered. */
#define VERIFICATION_TTS_BODY_TIMEOUT_MS 5000U
/* The code is spoken three times because one pass is not memorable. Each pass is
 * a fresh download; the clip is never cached (see stream_verification_tts). */
#define VERIFICATION_TTS_PASSES 3U
#define VERIFICATION_TTS_GAP_MS 1200U
/* Upper bound for the whole announcement, so a slow endpoint cannot keep the
 * device talking for a minute. */
#define VERIFICATION_TTS_BUDGET_MS 45000U
/* A pass measures ~10 s. Repeat only when the code can still be entered after
 * it finishes: the server-issued TTL has been as low as 21 s. */
#define VERIFICATION_TTS_MIN_SECONDS_LEFT 12U
/* Returned by a pass that stopped because the binding already ended. */
#define VERIFICATION_TTS_CANCELLED 1
#define XIAOTAI_ETIMEDOUT 110
#define NTP_UNIX_EPOCH_DELTA 2208988800UL

typedef enum {
    HTTP_JSON_GET = 0,
    HTTP_JSON_POST,
    HTTP_JSON_POST_EMPTY,
} http_json_method_t;

typedef struct {
    char device[256];
    char mqtt[256];
    char ai[256];
    char call[256];
    char voip[256];
    char tirtc[256];
} platform_services_t;

typedef struct {
    char code[17];
    char temp_token[MQTT_TOKEN_MAX];
    char temp_client_id[65];
} provision_report_t;

typedef struct {
    platform_services_t services;
    char token[MQTT_TOKEN_MAX];
    char url[512];
} service_request_work_t;

static void release_sensitive_buffer(void *buffer, size_t size)
{
    volatile uint8_t *bytes = buffer;
    while (size-- > 0U) *bytes++ = 0U;
    os_free(buffer);
}

static int format_device_mac(char output[18])
{
    uint8_t mac[6] = {0};
    if (bk_get_mac(mac, MAC_TYPE_BASE) != BK_OK) return BK_FAIL;
    int count = snprintf(output, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
                         mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return count == 17 ? BK_OK : BK_FAIL;
}

int xiaotai_platform_client_id(char *output, size_t capacity)
{
    if (output == NULL || capacity < 18U) return BK_ERR_PARAM;
    return format_device_mac(output);
}

static atomic_bool s_binding, s_binding_replay;
static bool s_clock_synchronized;
static char s_verification_code[17];
static _Atomic uint32_t s_verification_expiry;
static beken_mutex_t s_service_mutex;
static beken_mutex_t s_http_mutex;
static bool s_service_cache_ready;
static platform_services_t s_service_cache;
static char s_service_token[MQTT_TOKEN_MAX];
/* ACE86S is audio-only. Explicitly clear any video codecs saved by older firmware. */
static const char s_device_profile[] =
    "{\"hardware\":{\"chip_model\":\"" XIAOTAI_CHIP_MODEL "\","
    "\"board_model\":\"" XIAOTAI_BOARD_ID "\"},"
    "\"firmware_family\":\"" XIAOTAI_FIRMWARE_FAMILY "\","
    "\"firmware_version\":\"" XIAOTAI_BUILD_VERSION "\","
    "\"build_number\":" XIAOTAI_BUILD_NUMBER_TEXT ","
    "\"profiles\":{\"stream\":{\"up_audio_streamid\":10,\"down_audio_streamid\":14,"
    "\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
    "\"up_video_mt\":[],\"down_video_mt\":[],"
    "\"audio_rate\":8000,\"audio_channels\":1,\"no_video\":true},"
#if XIAOTAI_DISABLE_DEVICE_CALL
    "\"call\":{},"
#else
    "\"call\":{\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
    "\"up_video_mt\":[],\"down_video_mt\":[],"
    "\"audio_rate\":8000,\"audio_channels\":1,\"no_video\":true},"
#endif
    "\"voip\":{\"up_audio_mt\":\"alaw\",\"down_audio_mt\":\"alaw\","
    "\"up_video_mt\":\"none\",\"down_video_mt\":\"none\","
    "\"audio_rate\":8000,\"audio_channels\":1,\"no_video\":true,"
    "\"calling_timeout_sec\":30}}}";

static bool copy_json_string(const cJSON *object, const char *name,
                             char *destination, size_t capacity)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsString(item) || item->valuestring == NULL ||
        item->valuestring[0] == '\0' || strlen(item->valuestring) >= capacity) {
        return false;
    }
    snprintf(destination, capacity, "%s", item->valuestring);
    return true;
}

static bool has_prefix(const char *value, const char *prefix)
{
    return value != NULL && prefix != NULL &&
           strncmp(value, prefix, strlen(prefix)) == 0;
}

static bool services_use_open_transport(const platform_services_t *services)
{
    return services != NULL &&
           has_prefix(services->device, "http://") &&
           has_prefix(services->ai, "http://") &&
           has_prefix(services->call, "http://") &&
           has_prefix(services->voip, "http://") &&
           has_prefix(services->tirtc, "http://") &&
           has_prefix(services->mqtt, "mqtt://");
}

static int ensure_http_mutex(void)
{
    if (s_http_mutex != NULL) return BK_OK;
    return rtos_init_mutex(&s_http_mutex);
}

static int http_json_request_unlocked(
    const char *url, http_json_method_t method, const char *body,
    const char *bearer, const char *const header_names[],
    const char *const header_values[], size_t header_count,
    char **response_out, size_t *response_size_out, int *http_status_out,
    unsigned *retry_after_seconds)
{
    if (url == NULL || response_out == NULL || response_size_out == NULL) {
        return BK_ERR_PARAM;
    }
    *response_out = NULL;
    *response_size_out = 0;
    if (http_status_out != NULL) *http_status_out = 0;
    const char *method_name = method == HTTP_JSON_GET ? "GET" : "POST";
    BK_LOGD(TAG,
            "HTTP request method=%s url=%s authenticated=%d body-bytes=%u\n",
            method_name, url,
            bearer != NULL && bearer[0] != '\0' ? 1 : 0,
            (unsigned)(body == NULL ? 0U : strlen(body)));
    for (size_t i = 0; i < header_count; ++i) {
        BK_LOGD(TAG, "HTTP request header present name=%s value-bytes=%u\n",
                header_names[i], (unsigned)strlen(header_values[i]));
    }
    struct webclient_session *session = webclient_session_create(2048);
    if (session == NULL) return BK_ERR_NO_MEM;
    webclient_set_timeout(session, 10000);
    char *authorization = NULL;
    if (bearer != NULL && bearer[0] != '\0') {
        authorization = psram_malloc(MQTT_TOKEN_MAX + 16U);
        if (authorization == NULL) {
            webclient_close(session);
            return BK_ERR_NO_MEM;
        }
        int count = snprintf(authorization, MQTT_TOKEN_MAX + 16U,
                             "Bearer %s", bearer);
        if (count <= 0 || (size_t)count >= MQTT_TOKEN_MAX + 16U) {
            memset(authorization, 0, MQTT_TOKEN_MAX + 16U);
            psram_free(authorization);
            webclient_close(session);
            return BK_ERR_PARAM;
        }
        webclient_header_fields_add(session, "Authorization: %s\r\n",
                                    authorization);
    }
    for (size_t i = 0; i < header_count; ++i) {
        webclient_header_fields_add(session, "%s: %s\r\n",
                                    header_names[i], header_values[i]);
    }
    int status = 0;
    if (method == HTTP_JSON_GET) {
        status = webclient_get(session, url);
    } else if (method == HTTP_JSON_POST && body != NULL) {
        webclient_header_fields_add(session, "Content-Type: application/json\r\n");
        webclient_header_fields_add(session, "Content-Length: %u\r\n",
                                    (unsigned)strlen(body));
        status = webclient_post(session, url, body, strlen(body));
    } else if (method == HTTP_JSON_POST_EMPTY && body == NULL) {
        webclient_header_fields_add(session, "Content-Type: application/json\r\n");
        webclient_header_fields_add(session, "Content-Length: 0\r\n");
        status = webclient_post(session, url, NULL, 0);
        if (status == WEBCLIENT_OK) {
            status = webclient_handle_response(session);
        }
    } else {
        status = -WEBCLIENT_ERROR;
    }
    if (http_status_out != NULL) *http_status_out = status;
    if (retry_after_seconds != NULL && status == 429) {
        const char *hint = webclient_header_fields_get(session, "Retry-After:");
        *retry_after_seconds = xiaotai_time_retry_after_seconds(hint, xiaotai_time_now());
    }
    int rc = BK_FAIL;
    int content_length = webclient_content_length_get(session);
    if (status > 0 && content_length <= (int)HTTP_BODY_MAX) {
        size_t limit = content_length < 0 ? HTTP_BODY_MAX : (size_t)content_length;
        char *response = os_malloc(limit + 1U);
        if (response == NULL) {
            BK_LOGE(TAG, "HTTP JSON allocation failed status=%d capacity=%u\n",
                    status, (unsigned)(limit + 1U));
            rc = BK_ERR_NO_MEM;
        } else {
            size_t used = 0;
            int received;
            do {
                received = webclient_read(session, response + used, limit + 1U - used);
                if (received > 0) used += (size_t)received;
            } while (received > 0 && used <= limit);
            if (received == 0 && used != 0U) {
                response[used] = '\0';
                *response_out = response;
                *response_size_out = used;
                if (status == 200) rc = BK_OK;
            } else {
                BK_LOGW(TAG, "HTTP JSON body failed status=%d read_rc=%d bytes=%u limit=%u\n",
                        status, received, (unsigned)used, (unsigned)limit);
                os_free(response);
            }
        }
    }
    if (status != 200) {
        BK_LOGE(TAG, "HTTP request failed status=%d\n", status);
    } else if (content_length > (int)HTTP_BODY_MAX) {
        BK_LOGE(TAG, "HTTP JSON length exceeds limit bytes=%d limit=%u\n",
                content_length, HTTP_BODY_MAX);
    }
    if (*response_out == NULL) {
        BK_LOGD(TAG, "HTTP response status=%d bytes=0\n", status);
    } else {
        BK_LOGD(TAG, "HTTP response status=%d bytes=%u\n",
                status, (unsigned)*response_size_out);
    }
    BK_LOGD(TAG, "HTTP cleanup begin status=%d\n", status);
    x209_http(X9_BODY);
    webclient_close(session);
    x209_http(X9_CLOSE);
    BK_LOGD(TAG, "HTTP cleanup complete status=%d\n", status);
    if (authorization != NULL) {
        memset(authorization, 0, MQTT_TOKEN_MAX + 16U);
        psram_free(authorization);
    }
    return rc;
}

static int http_json_request_ex(const char *url, http_json_method_t method,
                                const char *body,
                                const char *bearer,
                                const char *const header_names[],
                                const char *const header_values[],
                                size_t header_count,
                                char **response_out, size_t *response_size_out,
                                int *http_status_out, unsigned *retry_after_seconds)
{
    int rc = ensure_http_mutex();
    if (rc != BK_OK) return rc;
    /* WebClient owns shared request state. Serialize discovery, reporting and
     * ordinary service requests; callbacks run after this gate is released. */
    x209_http(X9_REQ);
    rtos_lock_mutex(&s_http_mutex);
    x209_http(X9_LOCK);
    rc = http_json_request_unlocked(url, method, body, bearer, header_names,
                                    header_values, header_count, response_out,
                                    response_size_out, http_status_out, retry_after_seconds);
    rtos_unlock_mutex(&s_http_mutex);
    return rc;
}

static int http_json_request(const char *url, const char *body,
                             char **response_out, size_t *response_size_out)
{
    http_json_method_t method = body == NULL ? HTTP_JSON_GET : HTTP_JSON_POST;
    return http_json_request_ex(url, method, body, NULL, NULL, NULL, 0,
                                response_out, response_size_out, NULL, NULL);
}

static int discover_services(platform_services_t *services)
{
    char discovery_base[XIAOTAI_ENDPOINT_MAX] = {0};
    char discovery_url[XIAOTAI_ENDPOINT_MAX] = {0};
    if (xiaotai_storage_load_endpoint(discovery_base, sizeof(discovery_base)) == BK_OK) {
        if (!xiaotai_storage_format_discovery_url(discovery_base, discovery_url,
                                                  sizeof(discovery_url))) return BK_FAIL;
        BK_LOGI(TAG, "platform discovery URL=%s\n", discovery_url);
    } else {
        snprintf(discovery_url, sizeof(discovery_url), "%s",
                 XIAOTAI_PLATFORM_DISCOVERY_URL);
    }
    char *response = NULL;
    size_t response_size = 0;
    int rc = http_json_request(discovery_url, NULL,
                               &response, &response_size);
    if (rc != BK_OK) return rc;
    (void)response_size;
    cJSON *root = cJSON_Parse(response);
    os_free(response);
    bool valid = root != NULL &&
                 copy_json_string(root, "device-srv", services->device,
                                  sizeof(services->device)) &&
                 copy_json_string(root, "mqtt-srv", services->mqtt,
                                  sizeof(services->mqtt)) &&
                 copy_json_string(root, "ai-srv", services->ai,
                                  sizeof(services->ai)) &&
                 copy_json_string(root, "voip-srv", services->voip,
                                  sizeof(services->voip)) &&
                 copy_json_string(root, "tirtc-srv", services->tirtc,
                                  sizeof(services->tirtc));
    if (valid && !copy_json_string(root, "call-srv", services->call,
                                   sizeof(services->call))) {
        snprintf(services->call, sizeof(services->call), "%s",
                 services->device);
    }
    cJSON_Delete(root);
    if (!valid || !services_use_open_transport(services)) {
        BK_LOGE(TAG, "service discovery rejected unsupported endpoint\n");
        return BK_FAIL;
    }
    BK_LOGI(TAG, "open service discovery complete (HTTP/MQTT)\n");
    return BK_OK;
}

static int cache_services(const platform_services_t *services,
                          const char *token)
{
    if (services == NULL || token == NULL || token[0] == '\0') {
        return BK_ERR_PARAM;
    }
    if (s_service_mutex == NULL) {
        int rc = rtos_init_mutex(&s_service_mutex);
        if (rc != BK_OK) return rc;
    }
    rtos_lock_mutex(&s_service_mutex);
    s_service_cache = *services;
    snprintf(s_service_token, sizeof(s_service_token), "%s", token);
    s_service_cache_ready = true;
    rtos_unlock_mutex(&s_service_mutex);
    return BK_OK;
}

static bool copy_cached_session(platform_services_t *services,
                                char *token, size_t token_capacity)
{
    if (services == NULL || token == NULL || token_capacity == 0U ||
        s_service_mutex == NULL) {
        return false;
    }
    rtos_lock_mutex(&s_service_mutex);
    bool ready = s_service_cache_ready && s_service_token[0] != '\0' &&
                 strlen(s_service_token) < token_capacity;
    if (ready) {
        *services = s_service_cache;
        snprintf(token, token_capacity, "%s", s_service_token);
    }
    rtos_unlock_mutex(&s_service_mutex);
    return ready;
}

int xiaotai_platform_tirtc_endpoint(char *output, size_t capacity)
{
    if (output == NULL || capacity == 0U || s_service_mutex == NULL) {
        return BK_ERR_PARAM;
    }
    output[0] = '\0';
    rtos_lock_mutex(&s_service_mutex);
    bool plain = s_service_cache_ready &&
                 has_prefix(s_service_cache.tirtc, "http://");
    const char *host = plain ? s_service_cache.tirtc + strlen("http://") : NULL;
    bool ready = host != NULL && strlen(s_service_cache.tirtc) < capacity;
    if (ready) {
        snprintf(output, capacity, "%s", s_service_cache.tirtc);
    }
    rtos_unlock_mutex(&s_service_mutex);
    return ready ? BK_OK : BK_FAIL;
}

static const char *service_base_for_path(const platform_services_t *services,
                                         const char *path)
{
    if (strncmp(path, "/v1/ai/", 7U) == 0) return services->ai;
    if (strncmp(path, "/v1/call/", 9U) == 0) return services->call;
    if (strncmp(path, "/v1/wxvoip/", 11U) == 0 ||
        strncmp(path, "/v1/voip/", 9U) == 0) return services->voip;
    if (strncmp(path, "/v1/device/", 11U) == 0) return services->device;
    return NULL;
}

int xiaotai_platform_service_request(const char *path, const char *json,
                                     xiaotai_platform_response_fn response,
                                     void *context)
{
    if (path == NULL || path[0] != '/' || response == NULL ||
        s_service_mutex == NULL) {
        return BK_ERR_PARAM;
    }
    service_request_work_t *work = psram_malloc(sizeof(*work));
    if (work == NULL) return BK_ERR_NO_MEM;
    memset(work, 0, sizeof(*work));
    rtos_lock_mutex(&s_service_mutex);
    bool ready = s_service_cache_ready;
    if (ready) {
        work->services = s_service_cache;
        snprintf(work->token, sizeof(work->token), "%s", s_service_token);
    }
    rtos_unlock_mutex(&s_service_mutex);
    if (!ready) {
        memset(work, 0, sizeof(*work));
        psram_free(work);
        return BK_FAIL;
    }

    const char *base = service_base_for_path(&work->services, path);
    if (base == NULL || base[0] == '\0') {
        memset(work, 0, sizeof(*work));
        psram_free(work);
        return BK_ERR_PARAM;
    }
    size_t base_length = strlen(base);
    const char *separator = base_length > 0U && base[base_length - 1U] == '/'
                                ? "" : "/";
    int url_size = snprintf(work->url, sizeof(work->url), "%s%s%s",
                            base, separator, path + 1);
    if (url_size <= 0 || (size_t)url_size >= sizeof(work->url)) {
        memset(work, 0, sizeof(*work));
        psram_free(work);
        return BK_ERR_PARAM;
    }

    char *body = NULL;
    size_t body_size = 0;
    int http_status = 0;
    int rc = http_json_request_ex(work->url,
                                  json == NULL ? HTTP_JSON_GET : HTTP_JSON_POST,
                                  json, work->token, NULL, NULL, 0,
                                  &body, &body_size, &http_status, NULL);
    memset(work, 0, sizeof(*work));
    psram_free(work);
    if (rc == BK_OK && body != NULL) response(body, context);
    if (body != NULL) os_free(body);
    /* Assignment is a low-rate reconciliation request. Its unchanged 200
     * responses are intentionally silent; xiaotai_app logs state changes and
     * failures remain visible here. */
    if (rc != BK_OK ||
        strcmp(path, "/v1/call/group/device/assignment") != 0) {
        BK_LOGI(TAG, "service request path=%s status=%d bytes=%u\n",
                path, http_status, (unsigned)body_size);
    }
    if (rc == BK_OK) return 0;
    return http_status >= 300 && http_status <= 599 ? http_status : BK_FAIL;
}

static int hmac_signature(const char *key, const char *text,
                           char *output, size_t capacity);

static int report_device(const platform_services_t *services,
                         provision_report_t *report,
                         const xiaotai_device_credentials_t *existing,
                         unsigned *retry_after_seconds)
{
    char mac_text[18];
    if (format_device_mac(mac_text) != BK_OK) {
        BK_LOGW(TAG, "binding report missing valid Wi-Fi MAC\n");
        return BK_FAIL;
    }
    char url[320];
    char body[48];
    int url_size = snprintf(url, sizeof(url), "%s/v1/device/report",
                            services->device);
    int body_size = snprintf(body, sizeof(body), "{\"mac\":\"%s\"}",
                             mac_text);
    if (url_size <= 0 || (size_t)url_size >= sizeof(url) ||
        body_size <= 0 || (size_t)body_size >= sizeof(body)) {
        return BK_FAIL;
    }

    char *response = NULL;
    size_t response_size = 0;
    const char *names[] = {"X-Device-Id", "X-Timestamp", "X-Nonce", "X-Signature"};
    const char *values[4] = {0};
    char timestamp[24] = {0}, nonce[17] = {0}, signature[64] = {0};
    size_t header_count = 0;
    if (existing != NULL) {
        uint8_t random[8];
        if (bk_fill_rand(random, sizeof(random)) != BK_OK) return BK_FAIL;
        snprintf(timestamp, sizeof(timestamp), "%lld", (long long)xiaotai_time_now());
        snprintf(nonce, sizeof(nonce), "%02x%02x%02x%02x%02x%02x%02x%02x",
                 random[0], random[1], random[2], random[3],
                 random[4], random[5], random[6], random[7]);
        char signed_text[384];
        int n = snprintf(signed_text, sizeof(signed_text), "%s%s%s",
                         existing->device_id, timestamp, nonce);
        if (n <= 0 || (size_t)n >= sizeof(signed_text) ||
            hmac_signature(existing->device_secret, signed_text,
                           signature, sizeof(signature)) != BK_OK) return BK_FAIL;
        values[0] = existing->device_id;
        values[1] = timestamp;
        values[2] = nonce;
        values[3] = signature;
        header_count = 4;
    }
    int status = 0;
    int rc = http_json_request_ex(url, HTTP_JSON_POST, body, NULL,
                                  names, values, header_count,
                                  &response, &response_size, &status, retry_after_seconds);
    memset(signature, 0, sizeof(signature));
    if (rc != BK_OK) {
        if (status == 429) {
            BK_LOGW(TAG, "binding report rate limited retry_after_s=%u\n", *retry_after_seconds);
            if (*retry_after_seconds == 0U) *retry_after_seconds = 60U;
        }
        BK_LOGW(TAG, "binding report HTTP failed status=%d rc=%d bytes=%u\n",
                status, rc, (unsigned)response_size);
        if (response != NULL) os_free(response);
        return rc;
    }
    cJSON *root = cJSON_Parse(response);
    os_free(response);
    const cJSON *code = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *data = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "data");
    int service_code = cJSON_IsNumber(code) ? code->valueint : -1;
    bool valid = service_code == 200 &&
                 cJSON_IsObject(data) &&
                 copy_json_string(data, "code", report->code,
                                  sizeof(report->code)) &&
                 copy_json_string(data, "temp_token", report->temp_token,
                                  sizeof(report->temp_token)) &&
                 copy_json_string(data, "temp_client_id", report->temp_client_id,
                                  sizeof(report->temp_client_id));
    cJSON_Delete(root);
    if (!valid || strlen(report->code) != 6U) {
        BK_LOGW(TAG, "binding report invalid service_code=%d bytes=%u code_len=%u token_len=%u client_len=%u\n",
                service_code, (unsigned)response_size, (unsigned)strlen(report->code),
                (unsigned)strlen(report->temp_token), (unsigned)strlen(report->temp_client_id));
        return BK_FAIL;
    }
    for (size_t i = 0; i < 6U; ++i) {
        if (report->code[i] < '0' || report->code[i] > '9') {
            BK_LOGW(TAG, "binding report verification code is not numeric\n");
            return BK_FAIL;
        }
    }
    BK_LOGI(TAG, "binding report accepted status=%d bytes=%u\n", status, (unsigned)response_size);
    return BK_OK;
}

enum { BIND_TTS_RUNNING, BIND_TTS_READY, BIND_TTS_ABANDONED };

/* One pass: fetch the spoken verification code and play it while it downloads.
 * Buffering the whole clip needs more physical pages than this board can spare
 * next to the Wi-Fi pbufs, so the body goes straight to the streaming ring and
 * the peak cost stays in the kilobyte range. Every repeat is a fresh request:
 * caching the clip is what broke the announcement in the first place. */
static int stream_verification_tts_pass(const char *device_base,
                                        const provision_report_t *report,
                                        const atomic_uint *state, uint32_t generation,
                                        uint32_t *bytes_out)
{
    if (device_base == NULL || report == NULL) return BK_ERR_PARAM;
    char url[384];
    int url_size = snprintf(url, sizeof(url), "%s/v1/device/tts?code=%s",
                            device_base, report->code);
    if (url_size <= 0 || (size_t)url_size >= sizeof(url)) return BK_ERR_PARAM;

    struct webclient_session *session = webclient_session_create(2048);
    if (session == NULL) return BK_ERR_NO_MEM;
    webclient_set_timeout(session, 15000);
    char *authorization = os_malloc(MQTT_TOKEN_MAX + 16U);
    if (authorization == NULL) {
        webclient_close(session);
        return BK_ERR_NO_MEM;
    }
    int auth_size = snprintf(authorization, MQTT_TOKEN_MAX + 16U,
                             "Bearer %s", report->temp_token);
    int rc = BK_FAIL;
    int status = 0;
    int content_length = -1;
    if (auth_size <= 0 || (size_t)auth_size >= MQTT_TOKEN_MAX + 16U) {
        rc = BK_ERR_PARAM;
        goto done;
    }
    if (webclient_header_fields_add(session, "Authorization: %s\r\n", authorization) != 0 ||
        webclient_header_fields_add(session, "Accept: audio/pcm\r\n") != 0) {
        BK_LOGW(TAG, "verification TTS request headers could not be built\n");
        goto done;
    }
    BK_LOGI(TAG, "verification TTS request started\n");
    status = webclient_get(session, url);
    content_length = webclient_content_length_get(session);
    const char *content_type =
        webclient_header_fields_get(session, "Content-Type:");
    const char *transfer_encoding =
        webclient_header_fields_get(session, "Transfer-Encoding:");
    bool chunked = transfer_encoding != NULL;
    if (status != 200 ||
        (content_length < 0 && !chunked) ||
        (content_length >= 0 &&
         (content_length < 4000 || (content_length & 1) != 0 ||
          (size_t)content_length > XIAOTAI_PCM_CLIP_MAX_BYTES)) ||
        content_type == NULL || strstr(content_type, "audio/pcm") == NULL) {
        BK_LOGE(TAG,
                "verification TTS rejected status=%d bytes=%d chunked=%d content-type=%s\n",
                status, content_length,
                chunked ? 1 : 0,
                content_type == NULL ? "<missing>" : content_type);
        goto done;
    }

    BK_LOGI(TAG, "verification TTS headers status=%d expected_bytes=%d chunked=%d limit=%u\n",
            status, content_length, chunked, XIAOTAI_PCM_CLIP_MAX_BYTES);
    /* The clip is a few seconds of PCM. The endpoint often stops right after the
     * last chunk instead of terminating the chunked body, so a short body
     * timeout turns that stall into "keep what arrived" quickly instead of
     * waiting the 15 s header/connect budget. */
    webclient_set_timeout(session, VERIFICATION_TTS_BODY_TIMEOUT_MS);
    /* Only the spoken code is best-effort audio: keep whatever arrived when the
     * endpoint cuts the chunked body, instead of losing the whole clip. */
    webclient_set_truncated_body_tolerance(session, 1);
    byle_log_runtime_memory("verification_tts_stream_before");
    if (state != NULL && atomic_load(state) != BIND_TTS_RUNNING) {
        rc = VERIFICATION_TTS_CANCELLED;
        goto done;
    }
    rc = xiaotai_audio_stream_prompt_begin(generation);
    if (rc != BK_OK) {
        BK_LOGE(TAG, "verification TTS stream start failed rc=%d\n", rc);
        goto done;
    }
    size_t received = 0U;
    bool read_failed = false;
    bool cancelled = false;
    /* Small on-stack frame: this worker also drives the streaming ring, and the
     * SDK call depth is what a 4 KiB stack could not hold. */
    uint8_t bytes[256];
    int16_t samples[sizeof(bytes) / sizeof(int16_t)];
    size_t carried = 0U;
    for (;;) {
        if (state != NULL && atomic_load(state) != BIND_TTS_RUNNING) {
            cancelled = true;
            break;
        }
        int count = webclient_read(session, bytes + carried,
                                   sizeof(bytes) - carried);
        if (count < 0) {
            read_failed = true;
            break;
        }
        if (count == 0) break;
        size_t available = carried + (size_t)count;
        size_t pairs = available / 2U;
        if (pairs > 0U) {
            /* Keep the write buffer aligned; the wire format is S16LE. */
            memcpy(samples, bytes, pairs * sizeof(int16_t));
            if (xiaotai_audio_stream_prompt_write(generation, samples, pairs) != BK_OK) {
                read_failed = true;
                break;
            }
            received += pairs * sizeof(int16_t);
        }
        carried = available & 1U;
        if (carried != 0U) bytes[0] = bytes[available - 1U];
    }
    xiaotai_audio_stream_prompt_end(generation);
    byle_log_runtime_memory("verification_tts_stream_after");
    if (bytes_out != NULL) *bytes_out = (uint32_t)received;
    if (cancelled) {
        rc = VERIFICATION_TTS_CANCELLED;
        goto done;
    }
    if (received == 0U || read_failed) {
        BK_LOGE(TAG, "verification TTS stream failed bytes=%u read_error=%d\n",
                (unsigned)received, read_failed ? 1 : 0);
        rc = read_failed ? BK_FAIL : BK_ERR_NOT_FOUND;
        goto done;
    }
    rc = BK_OK;
    BK_LOGI(TAG, "verification TTS streamed bytes=%u duration_ms=%u\n",
            (unsigned)received, (unsigned)(received / 2U * 1000U / 8000U));
    byle_log_task_stack("verification_tts_stream_exit");
done:
    webclient_close(session);
    memset(authorization, 0, MQTT_TOKEN_MAX + 16U);
    os_free(authorization);
    return rc;
}

/* One announcement is hard to memorise, so the code is spoken
 * VERIFICATION_TTS_PASSES times, each from a fresh download. Three rules keep
 * that from turning into the failure it used to be:
 *  - never cache the clip (150 KB would break the physical page budget again);
 *  - stop as soon as the binding ends, so a successful pairing is not followed
 *    by more codes being read out;
 *  - stop when the code can no longer be entered after the next pass. The token
 *    TTL is server-issued and has been as low as 21 s, which a 28 s sequence
 *    would overrun. */
static int stream_verification_tts(const char *device_base,
                                   const provision_report_t *report,
                                   const atomic_uint *state, uint32_t generation,
                                   unsigned passes)
{
    const uint32_t started_ms = rtos_get_time();
    unsigned completed = 0U;
    for (unsigned pass = 0; pass < passes; ++pass) {
        if (state != NULL && atomic_load(state) != BIND_TTS_RUNNING) {
            BK_LOGI(TAG, "verification TTS repeats stopped by binding end after=%u\n",
                    completed);
            return BK_OK;
        }
        if (pass > 0) {
            uint32_t elapsed = (uint32_t)(rtos_get_time() - started_ms);
            if (elapsed >= VERIFICATION_TTS_BUDGET_MS) {
                BK_LOGW(TAG,
                        "verification TTS repeats stopped budget_ms=%u elapsed_ms=%u completed=%u\n",
                        VERIFICATION_TTS_BUDGET_MS, (unsigned)elapsed, completed);
                break;
            }
            if (s_verification_expiry != 0U) {
                unsigned seconds_left = xiaotai_platform_verification_seconds_left();
                if (seconds_left < VERIFICATION_TTS_MIN_SECONDS_LEFT) {
                    BK_LOGW(TAG,
                            "verification TTS repeats stopped code seconds_left=%u completed=%u\n",
                            seconds_left, completed);
                    break;
                }
            }
            for (unsigned waited = 0; waited < VERIFICATION_TTS_GAP_MS;
                 waited += 50U) {
                if (state != NULL && atomic_load(state) != BIND_TTS_RUNNING) break;
                rtos_delay_milliseconds(50);
            }
            if (state != NULL && atomic_load(state) != BIND_TTS_RUNNING) break;
        }
        uint32_t bytes = 0U;
        int rc = stream_verification_tts_pass(device_base, report, state, generation, &bytes);
        if (rc == VERIFICATION_TTS_CANCELLED) {
            BK_LOGI(TAG, "verification TTS pass=%u cancelled bytes=%u\n",
                    pass + 1U, (unsigned)bytes);
            break;
        }
        if (rc == BK_OK) {
            ++completed;
            BK_LOGI(TAG, "verification TTS pass=%u/%u complete bytes=%u\n",
                    pass + 1U, passes, (unsigned)bytes);
        } else {
            BK_LOGW(TAG, "verification TTS pass=%u/%u failed rc=%d bytes=%u\n",
                    pass + 1U, passes, rc, (unsigned)bytes);
        }
    }
    if (completed == 0U) {
        BK_LOGE(TAG, "verification TTS announced 0/%u passes\n",
                passes);
        return BK_FAIL;
    }
    BK_LOGI(TAG, "verification TTS announced passes=%u/%u elapsed_ms=%u\n",
            completed, passes,
            (unsigned)(rtos_get_time() - started_ms));
    return BK_OK;
}

typedef struct {
    atomic_uint state;
    uint32_t generation;
    bool manual;
    char device_base[256];
    provision_report_t report;
    int rc;
} binding_tts_job_t;

/* One worker for the whole boot. The BR28 kernel can refuse a task's self-delete
 * while it still holds a resource, and a parked task keeps both its name and its
 * stack; creating a fresh worker per binding attempt therefore failed after the
 * first attempt ("verification TTS worker start failed rc=25") and the code was
 * never announced again. A single long-lived worker removes that failure mode. */
static atomic_bool s_binding_tts_busy;
static atomic_bool s_binding_tts_started;
static beken_semaphore_t s_binding_tts_wake;
static binding_tts_job_t *s_binding_tts_job;

static void free_binding_tts(binding_tts_job_t *job)
{
    os_free(job);
}

static binding_tts_job_t *take_binding_tts_job(void)
{
    uint32_t token = rtos_enter_critical();
    binding_tts_job_t *job = s_binding_tts_job;
    s_binding_tts_job = NULL;
    rtos_exit_critical(token);
    return job;
}

static bool post_binding_tts_job(binding_tts_job_t *job)
{
    uint32_t token = rtos_enter_critical();
    bool free_slot = s_binding_tts_job == NULL;
    if (free_slot) s_binding_tts_job = job;
    rtos_exit_critical(token);
    if (!free_slot) return false;
    if (rtos_set_semaphore(&s_binding_tts_wake) != BK_OK) {
        /* Never leave a job the caller will free reachable by the worker. */
        token = rtos_enter_critical();
        if (s_binding_tts_job == job) s_binding_tts_job = NULL;
        rtos_exit_critical(token);
        return false;
    }
    return true;
}

#ifdef XIAOTAI_204D1
/* Wait only in the TTS worker, before opening HTTP. MQTT continues to
 * process grants, cancellations and the original verification expiry. */
static int wait_binding_tone(binding_tts_job_t *job)
{
    uint32_t start = rtos_get_time();
    while (atomic_load(&job->state) == BIND_TTS_RUNNING && xiaotai_board_tone_active()) {
        if (rtos_get_time() - start >= 4500U) {
            X202("bind_stuck", job->generation, -1);
            return 0;
        }
        rtos_delay_milliseconds(20);
    }
    X202("bind_wait", job->generation, (int)(rtos_get_time() - start));
    return atomic_load(&job->state) == BIND_TTS_RUNNING;
}
#endif

static void binding_tts_worker(beken_thread_arg_t argument)
{
    (void)argument;
    for (;;) {
        if (rtos_get_semaphore(&s_binding_tts_wake, BEKEN_WAIT_FOREVER) != BK_OK) {
            continue;
        }
        binding_tts_job_t *job = take_binding_tts_job();
        if (job == NULL) continue;
#ifdef XIAOTAI_204D1
        job->rc = BK_FAIL;
        if (wait_binding_tone(job)) {
#else
        if (atomic_load(&job->state) == BIND_TTS_RUNNING) {
#endif
            job->rc = stream_verification_tts(job->device_base, &job->report,
                                          &job->state, job->generation,
                                          job->manual ? 1U : VERIFICATION_TTS_PASSES);
#ifdef XIAOTAI_204D1
            X202("bind_voice", job->generation, job->rc);
#endif
        }
        /* HTTP is closed and no more ring calls occur before this ack.
         * A bounded lock acquisition failure must not lose the lease. */
        while (!xiaotai_audio_binding_producer_release(job->generation))
            rtos_delay_milliseconds(10);
        memset(&job->report, 0, sizeof(job->report));
        unsigned state = BIND_TTS_RUNNING;
        if (!atomic_compare_exchange_strong(&job->state, &state, BIND_TTS_READY)) {
            BK_LOGI(TAG, "verification TTS result discarded after binding ended\n");
            free_binding_tts(job);
        }
        atomic_store(&s_binding_tts_busy, false);
    }
}

static bool start_binding_tts_worker(void)
{
    if (atomic_load(&s_binding_tts_started)) return true;
    if (rtos_init_semaphore(&s_binding_tts_wake, 0) != BK_OK) {
        BK_LOGE(TAG, "verification TTS semaphore allocation failed\n");
        return false;
    }
    int rc = rtos_create_thread(NULL, 4, "xiaotai_bind_tts", binding_tts_worker,
                                8192U, NULL);
    if (rc != BK_OK) {
        BK_LOGE(TAG, "verification TTS worker start failed rc=%d\n", rc);
        rtos_deinit_semaphore(&s_binding_tts_wake);
        return false;
    }
    atomic_store(&s_binding_tts_started, true);
    BK_LOGI(TAG, "verification TTS worker ready\n");
    return true;
}

static binding_tts_job_t *start_binding_tts(const platform_services_t *services,
                                            const provision_report_t *report, bool manual)
{
    if (!start_binding_tts_worker()) return NULL;
    if (atomic_exchange(&s_binding_tts_busy, true)) {
        BK_LOGW(TAG, "verification TTS worker still active\n");
        return NULL;
    }
    uint32_t generation = xiaotai_audio_binding_producer_acquire(manual);
    if (!generation) {
        atomic_store(&s_binding_tts_busy, false);
        return NULL;
    }
    binding_tts_job_t *job = os_malloc(sizeof(*job));
    if (job != NULL) {
        memset(job, 0, sizeof(*job));
        atomic_init(&job->state, BIND_TTS_RUNNING);
        job->generation = generation;
        job->manual = manual;
        memcpy(job->device_base, services->device, sizeof(job->device_base));
        job->report = *report;
        if (post_binding_tts_job(job)) return job;
        BK_LOGE(TAG, "verification TTS job could not be queued\n");
        memset(&job->report, 0, sizeof(job->report));
        free_binding_tts(job);
    } else {
        BK_LOGE(TAG, "verification TTS worker allocation failed\n");
    }
    while (!xiaotai_audio_binding_producer_release(generation))
        rtos_delay_milliseconds(10);
    atomic_store(&s_binding_tts_busy, false);
    return NULL;
}

/* Exchange transfers job ownership; never poll the pointer after abandoning. */
static void abandon_binding_tts(binding_tts_job_t **pending)
{
    binding_tts_job_t *job = *pending;
    *pending = NULL;
    if (job && atomic_exchange(&job->state, BIND_TTS_ABANDONED) == BIND_TTS_READY)
        free_binding_tts(job);
}

static void revoke_binding_audio(bool bound)
{
    int rc;
    do {
        rc = bound ? xiaotai_audio_binding_close() : xiaotai_audio_binding_cancel();
        if (rc != BK_OK) rtos_delay_milliseconds(10);
    } while (rc != BK_OK);
}

static void play_binding_tts(binding_tts_job_t **pending)
{
    binding_tts_job_t *job = *pending;
    if (job == NULL || atomic_load(&job->state) != BIND_TTS_READY) return;
    /* The worker already streamed the clip to the DAC while downloading; here we
     * only report the outcome. */
    if (job->rc != BK_OK) {
        BK_LOGW(TAG, "verification audio failed final_rc=%d\n", job->rc);
        xiaotai_ui_show_verification_audio_error(s_verification_code);
    }
    free_binding_tts(job);
    *pending = NULL;
}

/* Only the MQTT worker consumes key requests. A completed grant or an
 * expiring token must not start another verification download. */
static void service_binding_tts(const platform_services_t *services,
                                const provision_report_t *report, binding_tts_job_t **tts,
                                bool subscribed, bool grant_saved, bool suback)
{
    if (grant_saved || !subscribed) return;
    play_binding_tts(tts);
    if (*tts || atomic_load(&s_binding_tts_busy)) return;
    bool manual = atomic_load(&s_binding_replay);
    if (manual) {
        if (s_verification_expiry && xiaotai_platform_verification_seconds_left() <
                                    VERIFICATION_TTS_MIN_SECONDS_LEFT) return;
        atomic_store(&s_binding_replay, false);
    } else if (!suback || !xiaotai_audio_prompts_audible()) {
        return;
    }
    *tts = start_binding_tts(services, report, manual);
    NET204_RC("bind_tts", *tts == NULL ? -1 : 0);
    if (*tts == NULL) xiaotai_ui_show_verification_audio_error(s_verification_code);
}

static size_t mqtt_remaining_length(uint8_t *out, size_t value)
{
    size_t used = 0;
    do {
        uint8_t byte = (uint8_t)(value % 128U);
        value /= 128U;
        if (value != 0U) byte |= 0x80U;
        out[used++] = byte;
    } while (value != 0U && used < 4U);
    return used;
}

static bool append_utf8(uint8_t *packet, size_t capacity, size_t *offset,
                        const char *text)
{
    size_t length = strlen(text);
    if (length > UINT16_MAX || *offset + length + 2U > capacity) return false;
    packet[(*offset)++] = (uint8_t)(length >> 8);
    packet[(*offset)++] = (uint8_t)length;
    memcpy(packet + *offset, text, length);
    *offset += length;
    return true;
}

static int transport_write(int socket_fd, const void *data, size_t size)
{
    return send(socket_fd, data, size, 0);
}

static int transport_read(int socket_fd, void *data, size_t size)
{
    return recv(socket_fd, data, size, 0);
}

static int send_all(int socket_fd, const void *data, size_t size, size_t *written)
{
    const uint8_t *cursor = data;
    uint32_t start = rtos_get_time();
    while (size > 0U) {
        int sent = transport_write(socket_fd, cursor, size);
        if (sent <= 0) {
            int error = sent < 0 ? errno : 0;
            if ((error == EINPROGRESS || error == EALREADY || error == EAGAIN ||
                 error == EWOULDBLOCK || error == EINTR) &&
                (uint32_t)(rtos_get_time() - start) < MQTT_SEND_TIMEOUT_MS) {
                rtos_delay_milliseconds(10);
                continue;
            }
            BK_LOGW(TAG, "MQTT write failed rc=%d errno=%d written=%u pending=%u elapsed_ms=%u\n",
                    sent, error, (unsigned)*written, (unsigned)size,
                    (unsigned)(rtos_get_time() - start));
            return BK_FAIL;
        }
        cursor += sent;
        size -= (size_t)sent;
        *written += (size_t)sent;
    }
    return BK_OK;
}

static int mqtt_send_frame_progress(int socket_fd, uint8_t header,
                                    const uint8_t *body, size_t body_size,
                                    size_t *written)
{
    BK_LOGD(TAG, "MQTT TX header=0x%02x bytes=%u\n",
            header, (unsigned)body_size);
    uint8_t prefix[5];
    prefix[0] = header;
    size_t encoded = mqtt_remaining_length(prefix + 1, body_size);
    if (send_all(socket_fd, prefix, encoded + 1U, written) != BK_OK) return BK_FAIL;
    return send_all(socket_fd, body, body_size, written);
}

static int mqtt_send_frame(int socket_fd, uint8_t header,
                           const uint8_t *body, size_t body_size)
{
    size_t written = 0;
    return mqtt_send_frame_progress(socket_fd, header, body, body_size, &written);
}

static int recv_exact(int socket_fd, void *data, size_t size)
{
    uint8_t *cursor = data;
    while (size > 0U) {
        int received = transport_read(socket_fd, cursor, size);
        if (received < 0) return received;
        /* recv() returning zero is peer EOF. Retrying a closed socket spins
         * without blocking, including when closure truncates an MQTT frame. */
        if (received == 0) return BK_FAIL;
        cursor += received;
        size -= (size_t)received;
    }
    return 1;
}

static int mqtt_read_frame(int socket_fd, uint8_t *header,
                           uint8_t *body, size_t capacity, size_t *body_size)
{
    int rc = transport_read(socket_fd, header, 1U);
    if (rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
                   errno == XIAOTAI_ETIMEDOUT)) {
        return 0;
    }
    if (rc == 0) return BK_FAIL;
    if (rc != 1) return BK_FAIL;
    size_t remaining = 0;
    size_t multiplier = 1;
    for (unsigned i = 0; i < 4U; ++i) {
        uint8_t byte = 0;
        rc = recv_exact(socket_fd, &byte, 1U);
        if (rc <= 0) return rc;
        remaining += (size_t)(byte & 0x7FU) * multiplier;
        if ((byte & 0x80U) == 0U) {
            if (remaining > capacity) return BK_FAIL;
            rc = recv_exact(socket_fd, body, remaining);
            if (rc <= 0 && remaining != 0U) return rc;
            *body_size = remaining;
            BK_LOGD(TAG, "MQTT RX header=0x%02x bytes=%u\n",
                    *header, (unsigned)remaining);
            return 1;
        }
        multiplier *= 128U;
    }
    return BK_FAIL;
}

static int mqtt_send_connect_auth(int socket_fd, const char *client_id,
                                  const char *username, const char *password,
                                  size_t *written)
{
    BK_LOGD(TAG,
            "MQTT CONNECT client_id=%s username=%s authenticated=%d\n",
            client_id, username, password[0] != '\0' ? 1 : 0);
    uint8_t body[MQTT_PACKET_MAX];
    size_t used = 0;
    if (!append_utf8(body, sizeof(body), &used, "MQTT") || used + 4U > sizeof(body)) {
        return BK_FAIL;
    }
    body[used++] = 4U;
    body[used++] = 0xC2U;
    body[used++] = 0U;
    body[used++] = 60U;
    if (!append_utf8(body, sizeof(body), &used, client_id) ||
        !append_utf8(body, sizeof(body), &used, username) ||
        !append_utf8(body, sizeof(body), &used, password)) {
        return BK_FAIL;
    }
    return mqtt_send_frame_progress(socket_fd, 0x10U, body, used, written);
}

static int mqtt_send_subscribe_id(int socket_fd, const char *topic,
                                  uint16_t packet_id)
{
    BK_LOGD(TAG, "MQTT SUBSCRIBE topic=%s packet_id=%u qos=1\n",
            topic, (unsigned)packet_id);
    uint8_t body[MQTT_TOPIC_MAX + 8U];
    size_t used = 0;
    body[used++] = (uint8_t)(packet_id >> 8);
    body[used++] = (uint8_t)packet_id;
    if (!append_utf8(body, sizeof(body), &used, topic) || used >= sizeof(body)) {
        return BK_FAIL;
    }
    body[used++] = 1U;
    return mqtt_send_frame(socket_fd, 0x82U, body, used);
}

static int mqtt_send_subscribe(int socket_fd, const char *topic)
{
    return mqtt_send_subscribe_id(socket_fd, topic, 1U);
}

static int mqtt_send_publish(int socket_fd, const char *topic,
                             const char *payload, uint16_t packet_id,
                             bool qos1)
{
    size_t payload_size = strlen(payload);
    BK_LOGD(TAG,
            "MQTT PUBLISH topic=%s packet_id=%u qos=%u payload-bytes=%u\n",
            topic, (unsigned)packet_id, qos1 ? 1U : 0U,
            (unsigned)payload_size);
    uint8_t body[MQTT_PACKET_MAX];
    size_t used = 0;
    if (!append_utf8(body, sizeof(body), &used, topic)) return BK_FAIL;
    if (qos1) {
        if (used + 2U > sizeof(body)) return BK_FAIL;
        body[used++] = (uint8_t)(packet_id >> 8);
        body[used++] = (uint8_t)packet_id;
    }
    if (used + payload_size > sizeof(body)) return BK_FAIL;
    memcpy(body + used, payload, payload_size);
    used += payload_size;
    return mqtt_send_frame(socket_fd, qos1 ? 0x32U : 0x30U, body, used);
}

static int mqtt_send_publish_ack(int socket_fd, const char *topic)
{
    static const char payload[] = "{\"ack\":true}";
    return mqtt_send_publish(socket_fd, topic, payload, 2U, true);
}

static bool parse_auth_grant(const uint8_t *payload, size_t size,
                             xiaotai_device_credentials_t *out)
{
    cJSON *root = cJSON_ParseWithLength((const char *)payload, size);
    const cJSON *type = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "type");
    const cJSON *data = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "payload");
    xiaotai_device_credentials_t candidate = *out;
    bool valid = cJSON_IsString(type) && type->valuestring != NULL &&
                 strcmp(type->valuestring, "auth_grant") == 0;
    if (valid && cJSON_IsObject(data)) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "device_id");
        const cJSON *key = cJSON_GetObjectItemCaseSensitive(data, "device_key");
        bool has_id = cJSON_IsString(id) && id->valuestring != NULL && id->valuestring[0];
        bool has_key = cJSON_IsString(key) && key->valuestring != NULL && key->valuestring[0];
        if (has_id != has_key) valid = false;
        else if (has_id) {
            valid = copy_json_string(data, "device_id", candidate.device_id,
                                      sizeof(candidate.device_id)) &&
                    copy_json_string(data, "device_key", candidate.device_secret,
                                      sizeof(candidate.device_secret));
        }
    }
    /* Signed rebind may acknowledge the existing identity without rotating it.
     * First binding still requires both credentials; never accept half a pair. */
    valid = valid && candidate.device_id[0] && candidate.device_secret[0];
    if (valid) *out = candidate;
    memset(&candidate, 0, sizeof(candidate));
    cJSON_Delete(root);
    return valid;
}

static int parse_mqtt_uri(const char *uri, char *host, size_t host_capacity,
                          uint16_t *port)
{
    static const char plain_prefix[] = "mqtt://";
    if (!has_prefix(uri, plain_prefix)) return BK_FAIL;
    const char *start = uri + sizeof(plain_prefix) - 1U;
    const char *colon = strrchr(start, ':');
    const char *end = strchr(start, '/');
    if (end == NULL) end = start + strlen(start);
    size_t host_size = (colon != NULL && colon < end) ?
        (size_t)(colon - start) : (size_t)(end - start);
    if (host_size == 0U || host_size >= host_capacity) return BK_FAIL;
    memcpy(host, start, host_size);
    host[host_size] = '\0';
    unsigned parsed_port = 1883U;
    if (colon != NULL && colon < end &&
        (sscanf(colon + 1, "%u", &parsed_port) != 1 || parsed_port > UINT16_MAX)) {
        return BK_FAIL;
    }
    *port = (uint16_t)parsed_port;
    return BK_OK;
}

static void close_mqtt_socket(int socket_fd)
{
    if (socket_fd >= 0) close(socket_fd);
}

static int connect_mqtt_socket(const char *uri)
{
    char host[192];
    uint16_t port = 0;
    if (parse_mqtt_uri(uri, host, sizeof(host), &port) != BK_OK) {
        BK_LOGE(TAG, "unsupported MQTT service URI\n");
        return -1;
    }
#ifdef XIAOTAI_204D2
    int socket_fd = xiaotai_net_open_tcp(host, port, 4);
    if (socket_fd < 0) return -1;
#else
    char service[8];
    snprintf(service, sizeof(service), "%u", port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *addresses = NULL;
    int dns_rc = getaddrinfo(host, service, &hints, &addresses);
    if (dns_rc != 0 || addresses == NULL) {
        BK_LOGW(TAG, "MQTT DNS failed host=%s rc=%d\n", host, dns_rc);
        return -1;
    }
    int socket_fd = socket(addresses->ai_family, addresses->ai_socktype,
                           addresses->ai_protocol);
    if (socket_fd < 0) {
        BK_LOGW(TAG, "MQTT socket creation failed errno=%d\n", errno);
    } else if (
        xiaotai_net_connect_timeout(socket_fd, addresses->ai_addr,
                                    (socklen_t)addresses->ai_addrlen,
                                    5000U) != 0) {
        BK_LOGW(TAG, "MQTT TCP connect failed host=%s port=%u errno=%d\n", host, port, errno);
        close(socket_fd);
        socket_fd = -1;
    }
    freeaddrinfo(addresses);
#endif
    if (socket_fd >= 0) {
        if (xiaotai_net_set_recv_timeout(socket_fd, BIND_RECV_TIMEOUT_MS) != 0 ||
            xiaotai_net_set_send_timeout(socket_fd, MQTT_SEND_TIMEOUT_MS) != 0) {
            BK_LOGW(TAG, "MQTT socket timeout setup failed errno=%d\n", errno);
            close(socket_fd);
            return -1;
        }
    }
    return socket_fd;
}

static int save_binding_grant(const xiaotai_device_credentials_t *credentials)
{
    int rc = xiaotai_storage_save_device(credentials);
    NET204_RC("bind_save", rc);
    if (rc != BK_OK) {
        BK_LOGE(TAG, "binding grant save failed rc=%d\n", rc);
        return rc;
    }
    xiaotai_device_credentials_t saved = {0};
    rc = xiaotai_storage_load_device(&saved);
    bool matches = rc == BK_OK && memcmp(&saved, credentials, sizeof(saved)) == 0;
    memset(&saved, 0, sizeof(saved));
    if (!matches) {
        BK_LOGE(TAG, "binding grant readback failed rc=%d match=0\n", rc);
        return BK_FAIL;
    }
    BK_LOGI(TAG, "binding grant saved and verified\n");
    return BK_OK;
}

static int wait_for_auth_grant(const platform_services_t *services,
                               const provision_report_t *report,
                               xiaotai_device_credentials_t *out,
                               bool *connect_unsent)
{
    *connect_unsent = true;
    byle_log_task_stack("binding_grant_wait");
    const uint32_t reply_timeout_ms = 5000U;
    uint32_t start = rtos_get_time();
    int socket_fd = connect_mqtt_socket(services->mqtt);
    if (socket_fd < 0) {
        BK_LOGW(TAG, "binding MQTT socket failed elapsed_ms=%u\n",
                (unsigned)(rtos_get_time() - start));
        return BK_FAIL;
    }
    uint8_t *packet = os_malloc(MQTT_PACKET_MAX);
    if (packet == NULL) {
        *connect_unsent = false;
        BK_LOGW(TAG, "binding MQTT receive allocation failed bytes=%u\n", MQTT_PACKET_MAX);
        close_mqtt_socket(socket_fd);
        return BK_ERR_NO_MEM;
    }
    BK_LOGI(TAG, "binding MQTT socket connected elapsed_ms=%u\n",
            (unsigned)(rtos_get_time() - start));

    binding_tts_job_t *tts = NULL;
    const char *stage = "connect";
    uint8_t header = 0;
    size_t size = 0;
    int rc = BK_FAIL;
    bool subscribed = false;
    bool grant_saved = false;
    bool ack_confirmed = false;
    size_t connect_written = 0;
    bool connack_accepted = false;
    int send_rc = mqtt_send_connect_auth(socket_fd, report->temp_client_id,
                                         report->temp_client_id, report->temp_token,
                                         &connect_written);
    *connect_unsent = connect_written == 0U;
    if (send_rc != BK_OK) {
        BK_LOGW(TAG, "binding MQTT CONNECT send failed rc=%d written=%u\n",
                send_rc, (unsigned)connect_written);
        goto done;
    }
    BK_LOGI(TAG, "binding MQTT CONNECT sent bytes=%u\n", (unsigned)connect_written);

    stage = "connack";
    uint32_t deadline_start = rtos_get_time();
    int read_rc;
    do {
        read_rc = mqtt_read_frame(socket_fd, &header, packet, MQTT_PACKET_MAX, &size);
    } while (read_rc == 0 && (uint32_t)(rtos_get_time() - deadline_start) < reply_timeout_ms);
    if (read_rc <= 0 || (header >> 4) != 2U || size != 2U || packet[1] != 0U) {
        BK_LOGW(TAG, "binding MQTT CONNACK failed read_rc=%d header=0x%02x bytes=%u broker_rc=%d\n",
                read_rc, header, (unsigned)size,
                read_rc > 0 && size == 2U ? packet[1] : -1);
        goto done;
    }
    connack_accepted = true;
    BK_LOGI(TAG, "binding MQTT CONNACK accepted\n");

    stage = "subscribe";
    char command_topic[MQTT_TOPIC_MAX];
    char ack_topic[MQTT_TOPIC_MAX];
    int command_len = snprintf(command_topic, sizeof(command_topic),
                               "device/%s/cmd", report->temp_client_id);
    int ack_len = snprintf(ack_topic, sizeof(ack_topic),
                           "device/%s/ack", report->temp_client_id);
    if (command_len <= 0 || (size_t)command_len >= sizeof(command_topic) ||
        ack_len <= 0 || (size_t)ack_len >= sizeof(ack_topic)) goto done;
    send_rc = mqtt_send_subscribe(socket_fd, command_topic);
    if (send_rc != BK_OK) {
        BK_LOGW(TAG, "binding MQTT SUBSCRIBE send failed rc=%d\n", send_rc);
        goto done;
    }

    stage = "suback";
    uint32_t wait_start = rtos_get_time();
    uint32_t last_activity = wait_start;
    while (s_verification_expiry ? xiaotai_platform_verification_seconds_left() > 0U :
           (uint32_t)(rtos_get_time() - wait_start) < XIAOTAI_BIND_TIMEOUT_SECONDS * 1000U) {
        uint32_t now = rtos_get_time();
        if ((!subscribed || grant_saved) &&
            (uint32_t)(now - wait_start) >= reply_timeout_ms) break;
        service_binding_tts(services, report, &tts, subscribed, grant_saved, false);
        read_rc = mqtt_read_frame(socket_fd, &header, packet, MQTT_PACKET_MAX, &size);
        if (read_rc == 0) {
            if ((uint32_t)(now - last_activity) > 30000U) {
                send_rc = mqtt_send_frame(socket_fd, 0xC0U, NULL, 0U);
                if (send_rc != BK_OK) {
                    BK_LOGW(TAG, "binding MQTT PINGREQ failed rc=%d\n", send_rc);
                    break;
                }
                last_activity = now;
            }
            continue;
        }
        if (read_rc < 0) {
            BK_LOGW(TAG, "binding MQTT read failed stage=%s rc=%d errno=%d\n",
                    stage, read_rc, errno);
            break;
        }
        if (!grant_saved && s_verification_expiry &&
            xiaotai_platform_verification_seconds_left() == 0U) break;
        last_activity = rtos_get_time();
        uint8_t type = header >> 4;
        if (!subscribed && type == 9U && size == 3U && packet[0] == 0U && packet[1] == 1U) {
            if (packet[2] > 1U) {
                BK_LOGW(TAG, "binding MQTT SUBACK refused broker_rc=%u\n", packet[2]);
                break;
            }
            subscribed = true;
            stage = "grant";
            snprintf(s_verification_code, sizeof(s_verification_code), "%s", report->code);
            BK_LOGI(TAG, "binding MQTT SUBACK accepted qos=%u seconds_left=%u\n",
                    packet[2], xiaotai_platform_verification_seconds_left());
            xiaotai_ui_show_verification_code(s_verification_code);
            service_binding_tts(services, report, &tts, subscribed, grant_saved, true);
        } else if (type == 3U && subscribed) {
            if (size < 2U) continue;
            size_t topic_size = ((size_t)packet[0] << 8) | packet[1];
            size_t offset = 2U + topic_size;
            unsigned qos = (header >> 1) & 3U;
            if (topic_size == 0U || offset > size || qos > 1U) continue;
            if (qos == 1U) {
                if (offset + 2U > size) continue;
                send_rc = mqtt_send_frame(socket_fd, 0x40U, packet + offset, 2U);
                if (send_rc != BK_OK) {
                    BK_LOGW(TAG, "binding MQTT grant transport PUBACK failed rc=%d\n", send_rc);
                    break;
                }
                offset += 2U;
            }
            if (grant_saved || topic_size != (size_t)command_len ||
                memcmp(packet + 2U, command_topic, topic_size) != 0) continue;
            xiaotai_device_credentials_t granted = *out;
            bool valid = parse_auth_grant(packet + offset, size - offset, &granted);
            BK_LOGI(TAG, "binding MQTT command received bytes=%u grant_valid=%d\n",
                    (unsigned)(size - offset), valid);
            if (!valid) continue;
            stage = "save_grant";
            if (xiaotai_platform_client_id(granted.client_id, sizeof(granted.client_id)) != BK_OK ||
                save_binding_grant(&granted) != BK_OK) {
                memset(&granted, 0, sizeof(granted));
                break;
            }
            *out = granted;
            memset(&granted, 0, sizeof(granted));
            grant_saved = true;
            /* Revoke before protocol ACK, but keep its original semantics. */
            revoke_binding_audio(true);
            abandon_binding_tts(&tts);
            rc = BK_OK;
            stage = "publish_ack";
            send_rc = mqtt_send_publish_ack(socket_fd, ack_topic);
            if (send_rc != BK_OK) {
                BK_LOGW(TAG, "binding application ACK send failed rc=%d; grant retained\n", send_rc);
                break;
            }
            stage = "ack_puback";
            wait_start = rtos_get_time();
        } else if (type == 4U && grant_saved && size == 2U &&
                   packet[0] == 0U && packet[1] == 2U) {
            ack_confirmed = true;
            stage = "complete";
            break;
        }
    }
done:
    revoke_binding_audio(grant_saved);
    abandon_binding_tts(&tts);
    BK_LOGI(TAG, "binding MQTT exit stage=%s rc=%d subscribed=%d grant_saved=%d ack_puback=%d elapsed_ms=%u\n",
            stage, rc, subscribed, grant_saved, ack_confirmed,
            (unsigned)(rtos_get_time() - start));
    if (connack_accepted) (void)mqtt_send_frame(socket_fd, 0xE0U, NULL, 0U);
    close_mqtt_socket(socket_fd);
    release_sensitive_buffer(packet, MQTT_PACKET_MAX);
    return rc;
}

#include "xiaotai_clock_sync.inc"

static int discover_services_with_network_time(platform_services_t *services)
{
    int rc = synchronize_clock();
    NET204_RC("net_clock", rc);
    if (rc != BK_OK) return rc;
    rc = discover_services(services);
    NET204_RC("net_discover", rc);
    return rc;
}

static int hmac_signature(const char *key, const char *text,
                          char *output, size_t output_capacity)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t digest[32];
    size_t key_size = strlen(key);
    size_t text_size = strlen(text);
    if (key_size > UINT32_MAX || text_size > UINT32_MAX ||
        output_capacity < 45U) {
        return BK_FAIL;
    }
    HMAC_SHA256_CTX context;
    hmac_sha256_init(&context, (const uint8_t *)key, (uint32_t)key_size);
    hmac_sha256_update(&context, (const uint8_t *)text, (uint32_t)text_size);
    hmac_sha256_final(&context, digest);

    size_t input = 0U;
    size_t encoded = 0U;
    while (input + 3U <= sizeof(digest)) {
        uint32_t value = ((uint32_t)digest[input] << 16) |
                         ((uint32_t)digest[input + 1U] << 8) |
                         digest[input + 2U];
        output[encoded++] = alphabet[(value >> 18) & 0x3fU];
        output[encoded++] = alphabet[(value >> 12) & 0x3fU];
        output[encoded++] = alphabet[(value >> 6) & 0x3fU];
        output[encoded++] = alphabet[value & 0x3fU];
        input += 3U;
    }
    if (input < sizeof(digest)) {
        uint32_t value = (uint32_t)digest[input] << 16;
        output[encoded++] = alphabet[(value >> 18) & 0x3fU];
        if (input + 1U < sizeof(digest)) {
            value |= (uint32_t)digest[input + 1U] << 8;
            output[encoded++] = alphabet[(value >> 12) & 0x3fU];
            output[encoded++] = alphabet[(value >> 6) & 0x3fU];
        } else {
            output[encoded++] = alphabet[(value >> 12) & 0x3fU];
            output[encoded++] = '=';
        }
        output[encoded++] = '=';
    }
    output[encoded] = '\0';
    memset(&context, 0, sizeof(context));
    memset(digest, 0, sizeof(digest));
    return BK_OK;
}

static int obtain_device_token(const platform_services_t *services,
                               const xiaotai_device_credentials_t *credentials,
                               char *token, size_t token_capacity)
{
    char mac_text[18];
    if (format_device_mac(mac_text) != BK_OK) return BK_FAIL;
    char timestamp[24];
    snprintf(timestamp, sizeof(timestamp), "%lld",
             (long long)xiaotai_time_now());
    BK_LOGI(TAG, "device token request timestamp=%s mac=%s\n",
            timestamp, mac_text);
    uint8_t random[8] = {0};
    if (bk_fill_rand(random, sizeof(random)) != BK_OK) {
        uint32_t fallback = rtos_get_time();
        memcpy(random, &fallback, sizeof(fallback));
    }
    char nonce[17];
    snprintf(nonce, sizeof(nonce),
             "%02x%02x%02x%02x%02x%02x%02x%02x",
             random[0], random[1], random[2], random[3],
             random[4], random[5], random[6], random[7]);
    char signed_text[384];
    int signed_size = snprintf(signed_text, sizeof(signed_text), "%s%s%s",
                               credentials->device_id, timestamp, nonce);
    char signature[64];
    if (signed_size <= 0 || (size_t)signed_size >= sizeof(signed_text) ||
        hmac_signature(credentials->device_secret, signed_text, signature,
                       sizeof(signature)) != BK_OK) {
        return BK_FAIL;
    }

    char url[320];
    if (snprintf(url, sizeof(url), "%s/v1/device/token", services->device) >=
        (int)sizeof(url)) {
        return BK_FAIL;
    }
    const char *names[] = {
        "X-Device-Id", "X-Timestamp", "X-Nonce", "X-Mac", "X-Signature",
    };
    const char *values[] = {
        credentials->device_id, timestamp, nonce, mac_text, signature,
    };
    char *response = NULL;
    size_t response_size = 0;
    /* The token endpoint expects an empty POST with signed headers. */
    int http_status = 0;
    int rc = http_json_request_ex(url, HTTP_JSON_POST_EMPTY, NULL, NULL,
                                  names, values,
                                  sizeof(names) / sizeof(names[0]),
                                  &response, &response_size, &http_status, NULL);
    (void)response_size;
    memset(signature, 0, sizeof(signature));
    BK_LOGD(TAG, "device token JSON parse begin bytes=%u\n",
            (unsigned)response_size);
    cJSON *root = response == NULL ? NULL : cJSON_Parse(response);
    BK_LOGD(TAG, "device token JSON parse complete root=%d\n",
            root != NULL ? 1 : 0);
    if (response != NULL) {
        BK_LOGD(TAG, "device token response release begin\n");
        os_free(response);
        BK_LOGD(TAG, "device token response release complete\n");
    }
    const cJSON *code = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *message = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "msg");
    const cJSON *data = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "data");
    int platform_code = cJSON_IsNumber(code) ? code->valueint : -1;
    bool valid = rc == BK_OK &&
                 (platform_code == 0 || platform_code == 200) &&
                 cJSON_IsObject(data) &&
                 copy_json_string(data, "mqtt_token", token, token_capacity);
    if (!valid) {
        size_t message_length =
            cJSON_IsString(message) && message->valuestring != NULL
                ? strlen(message->valuestring) : 0U;
        BK_LOGE(TAG,
                "device token rejected http=%d code=%d message-bytes=%u\n",
                http_status, platform_code, (unsigned)message_length);
    }
    BK_LOGD(TAG, "device token JSON release begin\n");
    cJSON_Delete(root);
    BK_LOGD(TAG, "device token JSON release complete\n");
    if (!valid) {
        return platform_code == 6006 ? XIAOTAI_PLATFORM_ERR_UNBOUND : BK_FAIL;
    }
    BK_LOGI(TAG, "device token obtained (value hidden)\n");
    return BK_OK;
}

static int report_capabilities_with_token(const platform_services_t *services,
                                          const char *token)
{
    char url[320];
    if (snprintf(url, sizeof(url), "%s/v1/device/profile", services->device) >=
        (int)sizeof(url)) {
        return BK_FAIL;
    }
    char *response = NULL;
    size_t response_size = 0;
    int http_status = 0;
    int rc = http_json_request_ex(url, HTTP_JSON_POST, s_device_profile,
                                  token, NULL, NULL, 0,
                                  &response, &response_size, &http_status, NULL);
    (void)response_size;
    BK_LOGD(TAG, "device profile JSON parse begin bytes=%u\n",
            (unsigned)response_size);
    cJSON *root = response == NULL ? NULL : cJSON_Parse(response);
    BK_LOGD(TAG, "device profile JSON parse complete root=%d\n",
            root != NULL ? 1 : 0);
    if (response != NULL) {
        BK_LOGD(TAG, "device profile response release begin\n");
        os_free(response);
        BK_LOGD(TAG, "device profile response release complete\n");
    }
    const cJSON *code = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *message = root == NULL ? NULL :
        cJSON_GetObjectItemCaseSensitive(root, "msg");
    int platform_code = cJSON_IsNumber(code) ? code->valueint : -1;
    bool accepted = rc == BK_OK && cJSON_IsNumber(code) &&
                    (platform_code == 0 || platform_code == 200);
    if (!accepted) {
        size_t message_length =
            cJSON_IsString(message) && message->valuestring != NULL
                ? strlen(message->valuestring) : 0U;
        BK_LOGE(TAG,
                "device profile rejected http=%d code=%d message-bytes=%u\n",
                http_status, platform_code, (unsigned)message_length);
        if (message_length > 0U) {
            BK_LOGD(TAG, "device profile rejected message=%s\n",
                    message->valuestring);
        }
    }
    BK_LOGD(TAG, "device profile JSON release begin\n");
    cJSON_Delete(root);
    BK_LOGD(TAG, "device profile JSON release complete\n");
    if (!accepted) return BK_FAIL;
#if XIAOTAI_DISABLE_DEVICE_CALL
    BK_LOGI(TAG, "device capabilities reported (stream/voip=audio-only, call disabled)\n");
#else
    BK_LOGI(TAG,
            "device capabilities reported (stream/call/voip=audio-only)\n");
#endif
    return BK_OK;
}

int xiaotai_platform_report_capabilities(
    const xiaotai_device_credentials_t *credentials)
{
    if (credentials == NULL || credentials->device_id[0] == '\0' ||
        credentials->device_secret[0] == '\0') {
        return BK_ERR_PARAM;
    }
    platform_services_t services = {0};
    char token[MQTT_TOKEN_MAX] = {0};
    int rc = discover_services_with_network_time(&services);
    if (rc == BK_OK) {
        rc = obtain_device_token(&services, credentials, token, sizeof(token));
        NET204_RC("net_token", rc);
    }
    if (rc == BK_OK) {
        rc = report_capabilities_with_token(&services, token);
        NET204_RC("net_caps", rc);
    }
    if (rc == BK_OK) rc = cache_services(&services, token);
    memset(token, 0, sizeof(token));
    return rc;
}

static int mqtt_wait_connack(int socket_fd, uint8_t *packet, size_t capacity)
{
    uint32_t deadline = rtos_get_time() + 10000U;
    while ((int32_t)(deadline - rtos_get_time()) > 0) {
        uint8_t header = 0;
        size_t size = 0;
        int rc = mqtt_read_frame(socket_fd, &header, packet, capacity, &size);
        if (rc == 0) continue;
        if (rc < 0) return BK_FAIL;
        if ((header >> 4) == 2U && size == 2U) {
            BK_LOGD(TAG, "MQTT CONNACK flags=%u return_code=%u\n",
                    packet[0], packet[1]);
            if (packet[1] == 0U) return BK_OK;
        }
        return BK_FAIL;
    }
    return BK_FAIL;
}

static int mqtt_handle_online_publish(
    int socket_fd, uint8_t header, uint8_t *packet, size_t size,
    const char *command_topic, const char *notify_topic, const char *ack_topic,
    uint16_t *outgoing_id, xiaotai_platform_signal_fn signal, void *context)
{
    if (size < 2U) return BK_FAIL;
    size_t topic_size = ((size_t)packet[0] << 8) | packet[1];
    size_t offset = 2U + topic_size;
    unsigned qos = (header >> 1) & 3U;
    if (topic_size == 0U || offset > size || qos > 1U) return BK_FAIL;
    uint16_t incoming_id = 0;
    if (qos == 1U) {
        if (offset + 2U > size) return BK_FAIL;
        incoming_id = (uint16_t)(((uint16_t)packet[offset] << 8) |
                                 packet[offset + 1U]);
        offset += 2U;
        uint8_t puback[2] = {(uint8_t)(incoming_id >> 8),
                             (uint8_t)incoming_id};
        if (mqtt_send_frame(socket_fd, 0x40U, puback, sizeof(puback)) != BK_OK) {
            return BK_FAIL;
        }
    }
    bool is_command = strlen(command_topic) == topic_size &&
                      memcmp(packet + 2U, command_topic, topic_size) == 0;
    bool is_notify = strlen(notify_topic) == topic_size &&
                     memcmp(packet + 2U, notify_topic, topic_size) == 0;
    if (!is_command && !is_notify) return BK_OK;
    BK_LOGD(TAG, "MQTT RECEIVE topic=%.*s packet_id=%u qos=%u payload-bytes=%u\n",
            (int)topic_size, (const char *)packet + 2U,
            (unsigned)incoming_id, qos,
            (unsigned)(size - offset));
    if (is_command) {
        (*outgoing_id)++;
        if (*outgoing_id == 0U) *outgoing_id = 1U;
        if (mqtt_send_publish(socket_fd, ack_topic, "{\"ack\":true}",
                              *outgoing_id, true) != BK_OK) {
            return BK_FAIL;
        }
    }
    if (signal != NULL && offset < size) {
        signal((const char *)packet + offset, size - offset, context);
    }
    return BK_OK;
}

static int mqtt_online_session(const platform_services_t *services,
                               const xiaotai_device_credentials_t *credentials,
                               const char *token,
                               xiaotai_platform_signal_fn signal,
                               void *context)
{
    char client_id[80];
    char command_topic[MQTT_TOPIC_MAX];
    char notify_topic[MQTT_TOPIC_MAX];
    char ack_topic[MQTT_TOPIC_MAX];
    char up_topic[MQTT_TOPIC_MAX];
    if (snprintf(client_id, sizeof(client_id), "sn_%s", credentials->device_id) >=
            (int)sizeof(client_id) ||
        snprintf(command_topic, sizeof(command_topic), "device/sn_%s/cmd",
                 credentials->device_id) >= (int)sizeof(command_topic) ||
        snprintf(notify_topic, sizeof(notify_topic), "device/sn_%s/notify",
                 credentials->device_id) >= (int)sizeof(notify_topic) ||
        snprintf(ack_topic, sizeof(ack_topic), "device/sn_%s/ack",
                 credentials->device_id) >= (int)sizeof(ack_topic) ||
        snprintf(up_topic, sizeof(up_topic), "device/sn_%s/up",
                 credentials->device_id) >= (int)sizeof(up_topic)) {
        return BK_ERR_PARAM;
    }

    int socket_fd = connect_mqtt_socket(services->mqtt);
    if (socket_fd < 0) return BK_FAIL;
    uint8_t *packet = os_malloc(MQTT_PACKET_MAX);
    if (packet == NULL) {
        BK_LOGW(TAG, "online MQTT receive allocation failed bytes=%u\n", MQTT_PACKET_MAX);
        close_mqtt_socket(socket_fd);
        return BK_ERR_NO_MEM;
    }
    size_t connect_written = 0U;
    int rc = mqtt_send_connect_auth(socket_fd, client_id,
                                    credentials->device_id, token, &connect_written);
    if (rc != BK_OK || mqtt_wait_connack(socket_fd, packet,
                                         MQTT_PACKET_MAX) != BK_OK ||
        mqtt_send_subscribe_id(socket_fd, command_topic, 1U) != BK_OK ||
        mqtt_send_subscribe_id(socket_fd, notify_topic, 2U) != BK_OK) {
        rc = BK_FAIL;
        goto done;
    }

    bool command_ready = false;
    bool notify_ready = false;
    uint16_t outgoing_id = 10U;
    rc = BK_FAIL;
    uint32_t subscribe_deadline = rtos_get_time() + 10000U;
    while ((!command_ready || !notify_ready) &&
           (int32_t)(subscribe_deadline - rtos_get_time()) > 0) {
        uint8_t header = 0;
        size_t size = 0;
        int read_rc = mqtt_read_frame(socket_fd, &header, packet,
                                      MQTT_PACKET_MAX, &size);
        if (read_rc == 0) continue;
        if (read_rc < 0) goto done;
        if ((header >> 4) == 9U && size >= 3U && packet[2] != 0x80U) {
            uint16_t id = (uint16_t)(((uint16_t)packet[0] << 8) | packet[1]);
            BK_LOGD(TAG, "MQTT SUBACK packet_id=%u return_code=%u\n",
                    (unsigned)id, packet[2]);
            if (id == 1U) command_ready = true;
            if (id == 2U) notify_ready = true;
        } else if ((header >> 4) == 3U &&
                   mqtt_handle_online_publish(socket_fd, header, packet, size,
                                              command_topic, notify_topic,
                                              ack_topic, &outgoing_id, signal,
                                              context) != BK_OK) {
            goto done;
        }
    }
    if (!command_ready || !notify_ready) goto done;
    BK_LOGI(TAG, "MQTT connected and device topics subscribed\n");

    if (report_capabilities_with_token(services, token) != BK_OK) {
        BK_LOGW(TAG, "online capability report failed; retry on reconnect\n");
    }
    uint32_t last_tx = rtos_get_time();
    unsigned heartbeat_sequence = 0U;
    for (;;) {
        uint8_t header = 0;
        size_t size = 0;
        int read_rc = mqtt_read_frame(socket_fd, &header, packet,
                                      MQTT_PACKET_MAX, &size);
        if (read_rc < 0) break;
        if (read_rc > 0 && (header >> 4) == 3U &&
            mqtt_handle_online_publish(socket_fd, header, packet, size,
                                       command_topic, notify_topic, ack_topic,
                                       &outgoing_id, signal, context) != BK_OK) {
            break;
        }
        if ((uint32_t)(rtos_get_time() - last_tx) >= 30000U) {
            char heartbeat[128];
            int count = snprintf(heartbeat, sizeof(heartbeat),
                                 "{\"type\":\"heartbeat\",\"seq\":%u,\"ts\":%lld}",
                                 ++heartbeat_sequence,
                                 (long long)xiaotai_time_now());
            if (count <= 0 || (size_t)count >= sizeof(heartbeat) ||
                mqtt_send_publish(socket_fd, up_topic, heartbeat, 0U, false) != BK_OK) {
                break;
            }
            last_tx = rtos_get_time();
        }
    }
    rc = BK_FAIL;
done:
    (void)mqtt_send_frame(socket_fd, 0xE0U, NULL, 0U);
    close_mqtt_socket(socket_fd);
    release_sensitive_buffer(packet, MQTT_PACKET_MAX);
    return rc;
}

int xiaotai_platform_run(const xiaotai_device_credentials_t *credentials,
                         xiaotai_platform_signal_fn signal,
                         void *context)
{
    if (credentials == NULL || credentials->device_id[0] == '\0' ||
        credentials->device_secret[0] == '\0') {
        return BK_ERR_PARAM;
    }
    byle_log_task_stack("platform_mqtt_run");
    bool first_session = true;
    for (;;) {
        while (!xiaotai_network_ready()) rtos_delay_milliseconds(500);
        struct {
            platform_services_t services;
            char token[MQTT_TOKEN_MAX];
        } *work = os_malloc(sizeof(*work));
        if (work == NULL) {
            BK_LOGW(TAG, "online MQTT work allocation failed bytes=%u\n",
                    (unsigned)sizeof(*work));
            rtos_delay_milliseconds(3000);
            continue;
        }
        memset(work, 0, sizeof(*work));
        int rc = BK_FAIL;
        if (first_session &&
            copy_cached_session(&work->services, work->token, sizeof(work->token))) {
            /* Platform preparation immediately precedes the first online
             * session. Reuse its verified discovery result and fresh token
             * instead of paying for two more TLS handshakes at boot. */
            rc = BK_OK;
            BK_LOGI(TAG, "reusing prepared platform session for MQTT\n");
        } else {
            rc = discover_services_with_network_time(&work->services);
            if (rc == BK_OK) {
                rc = obtain_device_token(&work->services, credentials, work->token,
                                         sizeof(work->token));
            }
            if (rc == BK_OK) rc = cache_services(&work->services, work->token);
        }
        first_session = false;
        if (rc == BK_OK) {
            rc = mqtt_online_session(&work->services, credentials, work->token,
                                     signal, context);
        }
        release_sensitive_buffer(work, sizeof(*work));
        BK_LOGW(TAG, "platform channel offline rc=%d; reconnecting\n", rc);
        rtos_delay_milliseconds(3000);
    }
}

static int bind_device(const xiaotai_device_credentials_t *existing,
                        xiaotai_device_credentials_t *out,
                        unsigned *retry_after_seconds)
{
    *retry_after_seconds = 0U;
    if (out == NULL || s_binding) return BK_ERR_PARAM;
    if (existing != NULL) *out = *existing;
    else memset(out, 0, sizeof(*out));
    struct {
        platform_services_t services;
        provision_report_t report;
    } *work = os_malloc(sizeof(*work));
    if (work == NULL) {
        BK_LOGW(TAG, "binding work allocation failed bytes=%u\n", (unsigned)sizeof(*work));
        return BK_ERR_NO_MEM;
    }
    memset(work, 0, sizeof(*work));
    int audio_rc = xiaotai_audio_binding_enter();
    if (audio_rc == BK_ERR_BUSY) {
        release_sensitive_buffer(work, sizeof(*work));
        return audio_rc;
    }
    /* Allocation failure disables optional spoken audio, not binding itself. */
    atomic_store(&s_binding_replay, false);
    s_binding = true;
    uint32_t start = rtos_get_time();
    const char *stage = "discovery";
    BK_LOGI(TAG, "binding started signed_rebind=%d\n", existing != NULL);
    byle_log_runtime_memory("binding_begin");
    int rc = discover_services_with_network_time(&work->services);
    if (rc == BK_OK) {
        stage = "report";
        rc = report_device(&work->services, &work->report, existing, retry_after_seconds);
        NET204_RC("bind_report", rc);
    }
    if (rc == BK_OK) {
        stage = "mqtt_grant";
        s_verification_expiry = xiaotai_binding_token_expiry(work->report.temp_token);
        unsigned seconds = xiaotai_platform_verification_seconds_left();
        BK_LOGI(TAG, "binding token expiry_present=%d seconds_left=%u\n",
                s_verification_expiry != 0U, seconds);
        if (s_verification_expiry != 0U && seconds == 0U) {
            stage = "expired_token";
            rc = BK_FAIL;
        } else {
            bool connect_unsent;
            rc = wait_for_auth_grant(&work->services, &work->report, out, &connect_unsent);
            if (rc != BK_OK && connect_unsent && xiaotai_network_ready()) {
                rtos_delay_milliseconds(1000);
                if (s_verification_expiry == 0U ||
                    xiaotai_platform_verification_seconds_left() > 0U) {
                    BK_LOGI(TAG, "binding retrying MQTT with same report; no CONNECT bytes sent\n");
                    rc = wait_for_auth_grant(&work->services, &work->report, out, &connect_unsent);
                }
            }
        }
    }
    xiaotai_audio_cancel_prompt();
    release_sensitive_buffer(work, sizeof(*work));
    s_verification_expiry = 0;
    memset(s_verification_code, 0, sizeof(s_verification_code));
    s_binding = false;
    atomic_store(&s_binding_replay, false);
    BK_LOGI(TAG, "verification binding exit stage=%s rc=%d elapsed_ms=%u\n",
            stage, rc, (unsigned)(rtos_get_time() - start));
    byle_log_runtime_memory("binding_end");
    return rc;
}

int xiaotai_platform_bind(xiaotai_device_credentials_t *out, unsigned *retry_after_seconds)
{
    if (retry_after_seconds == NULL) return BK_ERR_PARAM;
    return bind_device(NULL, out, retry_after_seconds);
}

int xiaotai_platform_rebind(const xiaotai_device_credentials_t *existing,
                            xiaotai_device_credentials_t *out,
                            unsigned *retry_after_seconds)
{
    if (retry_after_seconds == NULL) return BK_ERR_PARAM;
    *retry_after_seconds = 0U;
    if (existing == NULL || out == existing || existing->device_id[0] == '\0' ||
        existing->device_secret[0] == '\0') return BK_ERR_PARAM;
    return bind_device(existing, out, retry_after_seconds);
}

bool xiaotai_platform_replay_verification(void)
{
    if (!atomic_load(&s_binding)) return false;
    atomic_store(&s_binding_replay, true);
    return true;
}

bool xiaotai_platform_binding_active(void)
{
    return s_binding;
}

const char *xiaotai_platform_verification_code(void)
{
    return s_verification_code;
}

unsigned xiaotai_platform_verification_seconds_left(void)
{
    return xiaotai_binding_seconds_left(s_verification_expiry, (uint32_t)time(NULL));
}
