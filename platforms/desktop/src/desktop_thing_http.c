#include "xiaotai_log.h"
#include "desktop_thing_http.h"
#include "xiaotai_call_protocol.h"
#include "xiaotai_media_contract.h"

#include <cJSON.h>
#include <curl/curl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    char bytes[16384];
    size_t size;
} response_t;

static bool copy_field(char *output, size_t capacity, const char *value)
{
    if (!value || !*value || strlen(value) >= capacity) return false;
    memcpy(output, value, strlen(value) + 1);
    return true;
}

static bool plain_json_string(const char *value)
{
    if (!value || !*value) return false;
    for (const unsigned char *byte = (const unsigned char *)value; *byte; ++byte)
        if (*byte < 0x20 || *byte == '"' || *byte == '\\') return false;
    return true;
}

static const char *json_string(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static size_t receive_http(char *data, size_t size, size_t count, void *context)
{
    response_t *response = context;
    const size_t remaining = sizeof(response->bytes) - response->size - 1;
    if (!size || count > remaining / size) return 0;
    const size_t length = size * count;
    memcpy(response->bytes + response->size, data, length);
    response->size += length;
    response->bytes[response->size] = '\0';
    return length;
}

static bool append_header(struct curl_slist **headers, const char *field, const char *value)
{
    char line[2304];
    if (!value || strpbrk(value, "\r\n")) return false;
    const int length = snprintf(line, sizeof(line), "%s: %s", field, value);
    if (length <= 0 || (size_t)length >= sizeof(line)) return false;
    struct curl_slist *entry = curl_slist_append(*headers, line);
    if (entry) *headers = entry;
    OPENSSL_cleanse(line, sizeof(line));
    return entry != NULL;
}

static _Thread_local bool (*cancel_request)(void *);
static _Thread_local void *cancel_context;

void desktop_thing_http_cancel_with(bool (*cancelled)(void *), void *context)
{
    cancel_request = cancelled;
    cancel_context = context;
}

static int progress(void *context, curl_off_t download_total, curl_off_t downloaded,
                    curl_off_t upload_total, curl_off_t uploaded)
{
    (void)context;
    (void)download_total;
    (void)downloaded;
    (void)upload_total;
    (void)uploaded;
    return cancel_request(cancel_context);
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

static int response_code(const cJSON *json);

/* The generic service port can receive arbitrary paths. Only emit known routes. */
static const char *route_name(const char *path)
{
    static const char *const routes[] = {
        "/services", "/v1/device/report", "/v1/device/token", "/v1/device/profile",
        "/v1/call/device/contacts", "/v1/ai/token", "/v1/voip/device/call",
        "/v1/call/request", "/v1/call/device/info", "/v1/call/cancel", "/v1/call/hangup",
        "/v1/call/reject", "/v1/call/group/device/assignment", "/v1/call/group/device/presence",
        "/v1/call/group/device/connect-token", "/v1/call/group/device/join",
        "/v1/call/group/device/create", "/v1/call/group/device/leave"
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(*routes); ++i)
        if (!strcmp(path, routes[i])) return routes[i];
    return "service";
}

static bool request(const char *base, const char *path, const char *body,
                    struct curl_slist *headers, response_t *response)
{
    if ((cancel_request && cancel_request(cancel_context)) || !base || strncmp(base, "https://", 8) != 0 || !base[8]) return false;
    char url[768];
    const int length = snprintf(url, sizeof(url), "%.*s%s",
        (int)(strlen(base) - (base[strlen(base) - 1] == '/')), base, path);
    if (length <= 0 || (size_t)length >= sizeof(url)) return false;
    CURL *client = curl_easy_init();
    if (!client) return false;
    *response = (response_t){0};
    curl_easy_setopt(client, CURLOPT_URL, url);
    curl_easy_setopt(client, CURLOPT_PROTOCOLS_STR, "https");
    const char *ca_file = test_ca_file();
    if (ca_file) curl_easy_setopt(client, CURLOPT_CAINFO, ca_file);
#ifdef _WIN32
    else {
        curl_easy_setopt(client, CURLOPT_CAINFO, NULL);
        curl_easy_setopt(client, CURLOPT_CAPATH, NULL);
        curl_easy_setopt(client, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);
    }
#endif
    curl_easy_setopt(client, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
    curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, 10000L);
    curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, receive_http);
    curl_easy_setopt(client, CURLOPT_WRITEDATA, response);
    if (cancel_request) {
        curl_easy_setopt(client, CURLOPT_XFERINFOFUNCTION, progress);
        curl_easy_setopt(client, CURLOPT_NOPROGRESS, 0L);
    }
    if (headers) curl_easy_setopt(client, CURLOPT_HTTPHEADER, headers);
    if (body) curl_easy_setopt(client, CURLOPT_POSTFIELDS, body);
    const CURLcode status = curl_easy_perform(client);
    long http_status = 0;
    curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_cleanup(client);
    cJSON *json = cJSON_ParseWithLengthOpts(response->bytes, response->size + 1, NULL, true);
    const int code = response_code(json);
    const bool discovery = !strcmp(path, "/services");
    const bool failed = status != CURLE_OK || http_status != 200 || !json ||
        (!discovery && code != 0 && code != 200);
    if (failed || strcmp(path, "/v1/call/group/device/presence"))
        xiaotai_log(failed ? LOG_FAILURE : LOG_BUSINESS, XT_PLATFORM,
                    "%s HTTP=%ld code=%d curl=%d (%s)", route_name(path), http_status,
                    code, (int)status, curl_easy_strerror(status));
    cJSON_Delete(json);
    return status == CURLE_OK &&
        (http_status == 200 || (http_status == 410 && strcmp(path, "/v1/device/token") == 0));
}

static bool secure_http_field(char *output, size_t capacity, const cJSON *json, const char *field)
{
    const char *value = json_string(json, field);
    return value && strncmp(value, "https://", 8) == 0 && value[8] &&
           copy_field(output, capacity, value);
}

static bool mqtt_endpoint(desktop_thing_services_t *services, const char *endpoint)
{
    if (!endpoint || strncmp(endpoint, "mqtts://", 8) != 0) return false;
    const char *host = endpoint + 8;
    const char *separator = strrchr(host, ':');
    if (!separator || separator == host || strchr(host, ':') != separator) return false;
    const size_t host_length = (size_t)(separator - host);
    if (host_length >= sizeof(services->mqtt_host) ||
        strspn(separator + 1, "0123456789") != strlen(separator + 1)) return false;
    const unsigned long port = strtoul(separator + 1, NULL, 10);
    if (!port || port > 65535) return false;
    memcpy(services->mqtt_host, host, host_length);
    services->mqtt_host[host_length] = '\0';
    services->mqtt_port = (unsigned)port;
    return true;
}

bool desktop_thing_discover(const char *endpoint, desktop_thing_services_t *services)
{
    response_t response;
    if (!services || !request(endpoint, "/services", NULL, NULL, &response)) return false;
    desktop_thing_services_t parsed = {0};
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    (void)secure_http_field(parsed.voip, sizeof(parsed.voip), json, "voip-srv");
    const bool success = secure_http_field(parsed.device, sizeof(parsed.device), json, "device-srv") &&
                         secure_http_field(parsed.call, sizeof(parsed.call), json, "call-srv") &&
                         secure_http_field(parsed.ai, sizeof(parsed.ai), json, "ai-srv") &&
                         secure_http_field(parsed.rtc, sizeof(parsed.rtc), json, "tirtc-srv") &&
                         mqtt_endpoint(&parsed, json_string(json, "mqtt-srv"));
    cJSON_Delete(json);
    if (success) *services = parsed;
    else xiaotai_log(LOG_FAILURE, XT_PLATFORM, "service discovery response incomplete");
    return success;
}

bool desktop_thing_generate_mac(char mac[18])
{
    unsigned char bytes[6];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) return false;
    bytes[0] = (bytes[0] & 0xfcU) | 0x02U;
    return snprintf(mac, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
                    bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]) == 17;
}

static bool identity_headers(struct curl_slist **headers, const desktop_thing_identity_t *identity, bool mac)
{
    if (!identity->id[0] || !identity->key[0]) return false;
    unsigned char entropy[8], digest[EVP_MAX_MD_SIZE];
    if (RAND_bytes(entropy, sizeof(entropy)) != 1) return false;
    char timestamp[24], nonce[17], signature[65], message[sizeof(identity->id) + sizeof(timestamp) + sizeof(nonce)];
    snprintf(timestamp, sizeof(timestamp), "%lld", (long long)time(NULL));
    snprintf(nonce, sizeof(nonce), "%02x%02x%02x%02x%02x%02x%02x%02x",
             entropy[0], entropy[1], entropy[2], entropy[3], entropy[4], entropy[5], entropy[6], entropy[7]);
    snprintf(message, sizeof(message), "%s%s%s", identity->id, timestamp, nonce);
    unsigned digest_length = 0;
    const bool signed_request = HMAC(EVP_sha256(), identity->key, (int)strlen(identity->key),
                                     (const unsigned char *)message, strlen(message), digest, &digest_length) &&
                                digest_length == 32 &&
                                EVP_EncodeBlock((unsigned char *)signature, digest, (int)digest_length) == 44;
    OPENSSL_cleanse(digest, sizeof(digest));
    const bool valid = signed_request && append_header(headers, "X-Device-Id", identity->id) &&
                       append_header(headers, "X-Timestamp", timestamp) &&
                       append_header(headers, "X-Nonce", nonce) &&
                       append_header(headers, "X-Signature", signature) &&
                       (!mac || append_header(headers, "X-Mac", identity->mac));
    OPENSSL_cleanse(signature, sizeof(signature));
    return valid;
}

static int response_code(const cJSON *json)
{
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(json, "code");
    return cJSON_IsNumber(code) ? code->valueint : -1;
}

bool desktop_thing_report(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                          desktop_thing_report_t *report)
{
    cJSON *object = cJSON_CreateObject();
    char *body = cJSON_AddStringToObject(object, "mac", identity->mac) ? cJSON_PrintUnformatted(object) : NULL;
    cJSON_Delete(object);
    struct curl_slist *headers = NULL;
    response_t response;
    const bool fetched = body && append_header(&headers, "Content-Type", "application/json") &&
                         ((!identity->id[0] && !identity->key[0]) || identity_headers(&headers, identity, false)) &&
                         request(services->device, "/v1/device/report", body, headers, &response);
    curl_slist_free_all(headers);
    cJSON_free(body);
    if (!fetched) return false;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(json, "data");
    desktop_thing_report_t parsed = {0};
    const bool valid = response_code(json) == 200 &&
        copy_field(parsed.code, sizeof(parsed.code), json_string(data, "code")) &&
        copy_field(parsed.client, sizeof(parsed.client), json_string(data, "temp_client_id")) &&
        copy_field(parsed.token, sizeof(parsed.token), json_string(data, "temp_token"));
    if (valid) *report = parsed;
    OPENSSL_cleanse(&parsed, sizeof(parsed));
    OPENSSL_cleanse(&response, sizeof(response));
    cJSON_Delete(json);
    return valid;
}

int desktop_thing_token(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                        char *token, unsigned capacity)
{
    struct curl_slist *headers = NULL;
    response_t response;
    const bool fetched = identity_headers(&headers, identity, true) &&
                         request(services->device, "/v1/device/token", "", headers, &response);
    curl_slist_free_all(headers);
    if (!fetched) return -1;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(json, "data");
    int code = response_code(json);
    if (code == 200 && !copy_field(token, capacity, json_string(data, "mqtt_token"))) code = -1;
    OPENSSL_cleanse(&response, sizeof(response));
    cJSON_Delete(json);
    return code;
}

static bool request_authorized(const char *service, const char *token, const char *path,
                               const char *body, response_t *response)
{
    char bearer[2200];
    const int length = snprintf(bearer, sizeof(bearer), "Bearer %s", token);
    struct curl_slist *headers = NULL;
    const bool success = length > 7 && (size_t)length < sizeof(bearer) &&
        append_header(&headers, "Authorization", bearer) &&
        (!body || append_header(&headers, "Content-Type", "application/json")) &&
        request(service, path, body, headers, response);
    OPENSSL_cleanse(bearer, sizeof(bearer));
    curl_slist_free_all(headers);
    return success;
}

bool desktop_thing_voice_profile(const desktop_thing_services_t *services, const char *token,
                                 bool capture, bool playback)
{
    xiaotai_media_contract_t media;
    if (!xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_DEVICE_CALL, &media)) return false;
    /* VoIP uses scalar codecs. Advertise it only with both audio devices. */
    static const char voip[] =
#if XIAOTAI_DESKTOP_VIDEO
        ",\"voip\":{\"up_video_mt\":\"h264\",\"down_video_mt\":\"h264\","
        "\"screen_width\":640,\"screen_height\":480,\"camera_rotation\":270,\"down_video_rotation\":0,"
        "\"aspect_ratio\":0.75,\"hor_mirror\":false,\"vert_mirror\":false,"
        "\"object_fit\":\"contain\",\"video_res_mode\":\"auto\","
#else
        ",\"voip\":{\"up_video_mt\":\"none\",\"down_video_mt\":\"none\","
#endif
        "\"up_audio_mt\":\"alaw\",\"down_audio_mt\":\"alaw\","
        "\"audio_rate\":8000,\"audio_channels\":1,\"calling_timeout_sec\":30}";
#if XIAOTAI_DESKTOP_VIDEO
    xiaotai_media_contract_t live;
    const char *device_video = capture && playback ? "\"mjpeg\"" : "";
    char stream[320] = {0};
    if (capture && playback) {
        if (!xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_STREAM, &live)) return false;
        int n = snprintf(stream, sizeof(stream),
            ",\"stream\":{\"up_audio_streamid\":%u,\"up_video_streamid\":%u,\"down_audio_streamid\":%u,"
            "\"up_video_mt\":[\"h264\"],\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
            "\"audio_rate\":%u,\"audio_channels\":1,\"camera_rotation\":0}",
            live.up_audio_stream_id, live.up_video_stream_id, live.down_audio_stream_id, live.sample_rate_hz);
        if (n <= 0 || (size_t)n >= sizeof(stream)) return false;
    }
#else
    const char *device_video = "", *stream = "";
#endif
    char body[1024];
    const int length = snprintf(body, sizeof(body),
        "{\"hardware\":{\"board_model\":\"xiaotai-desktop\",\"chip_model\":\"desktop\"},"
        "\"firmware_family\":\"tangeai/xiaotai-desktop\",\"profiles\":{\"call\":{"
        "\"up_video_mt\":[%s],\"down_video_mt\":[%s],\"up_audio_mt\":[%s],\"down_audio_mt\":[%s],"
        "\"audio_rate\":%u,\"audio_channels\":1}%s%s}}",
        device_video, device_video, capture ? "\"alaw\"" : "", playback ? "\"alaw\"" : "",
        media.sample_rate_hz, capture && playback ? voip : "", stream);
    response_t response;
    if (length <= 0 || (size_t)length >= sizeof(body) ||
        !request_authorized(services->device, token, "/v1/device/profile", body, &response)) return false;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const int code = response_code(json);
    const bool success = (code == 0 || code == 200);
    cJSON_Delete(json);
    return success;
}

bool desktop_thing_service(const desktop_thing_services_t *services, const char *token,
                           const char *path, const char *body, char *out, size_t size)
{
    const char *base = !strcmp(path, "/v1/voip/device/call") ? services->voip : services->call;
    response_t response;
    const bool ok = request_authorized(base, token, path, body, &response) &&
                    copy_field(out, size, response.bytes);
    OPENSSL_cleanse(&response, sizeof(response));
    return ok;
}

bool desktop_thing_call_info(const desktop_thing_services_t *services, const char *token, const char *caller,
                             const char *room, char *rtc_peer, unsigned peer_capacity,
                             char *rtc_token, unsigned token_capacity)
{
    char body[512];
    response_t response;
    if (!plain_json_string(caller) || !plain_json_string(room) ||
        xiaotai_call_encode_device_info(body, sizeof(body), caller, room) <= 0 ||
        !request_authorized(services->call, token, "/v1/call/device/info", body, &response)) return false;
    const bool success = xiaotai_call_decode_info(response.bytes, rtc_peer, peer_capacity,
                                                   rtc_token, token_capacity);
    OPENSSL_cleanse(&response, sizeof(response));
    return success;
}

bool desktop_thing_call_end(const desktop_thing_services_t *services, const char *token,
                            const char *room, const char *reason, bool accepted)
{
    char body[512];
    response_t response;
    if (!plain_json_string(room) || !plain_json_string(reason) ||
        xiaotai_call_encode_device_end(body, sizeof(body), room, reason, false) <= 0 ||
        !request_authorized(services->call, token, accepted ? "/v1/call/hangup" : "/v1/call/reject",
                            body, &response)) return false;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const int code = response_code(json);
    const bool success = (code == 0 || code == 200);
    cJSON_Delete(json);
    return success;
}

static void extract_query_param(const char *url, const char *name, char *out, unsigned cap)
{
    if (!url || !name || !out || !cap) return;
    out[0] = '\0';
    const char *q = strchr(url, '?');
    if (!q) return;
    const size_t nlen = strlen(name);
    const char *p = q + 1;
    while (*p) {
        if (strncmp(p, name, nlen) == 0 && p[nlen] == '=') {
            const char *val = p + nlen + 1;
            const char *end = strchr(val, '&');
            const size_t vlen = end ? (size_t)(end - val) : strlen(val);
            if (vlen > 0 && vlen < cap) {
                memcpy(out, val, vlen);
                out[vlen] = '\0';
            }
            return;
        }
        const char *next = strchr(p, '&');
        if (!next) break;
        p = next + 1;
    }
}

bool desktop_thing_ai_token(const desktop_thing_services_t *services, const char *token,
                            char *rtc_peer, unsigned peer_capacity,
                            char *rtc_token, unsigned token_capacity,
                            char *role_id, unsigned role_capacity)
{
    if (!services || !token || !rtc_peer || !rtc_token || !role_id || !role_capacity) return false;
    response_t response;
    const char *base = services->ai[0] ? services->ai : services->device;
    if (!request_authorized(base, token, "/v1/ai/token", NULL, &response)) return false;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const int code = response_code(json);
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(json, "data");
    const bool ok = (code == 0 || code == 200) && cJSON_IsObject(data) &&
                    copy_field(rtc_peer, peer_capacity, json_string(data, "peer_id")) &&
                    copy_field(rtc_token, token_capacity, json_string(data, "token"));
    if (ok) {
        role_id[0] = '\0';
        extract_query_param(rtc_peer, "role_id", role_id, role_capacity);
        if (!role_id[0]) {
            const char *field = json_string(data, "role_id");
            if (field && *field) copy_field(role_id, role_capacity, field);
        }
        if (!role_id[0]) copy_field(role_id, role_capacity, "default");
    }
    OPENSSL_cleanse(&response, sizeof(response));
    cJSON_Delete(json);
    return ok;
}

bool desktop_thing_contacts(const desktop_thing_services_t *services, const char *token,
                            char *json_out, size_t json_capacity)
{
    if (!services || !token || !json_out || json_capacity == 0) return false;
    response_t response;
    if (!request_authorized(services->call, token, "/v1/call/device/contacts", NULL, &response))
        return false;
    cJSON *json = cJSON_ParseWithLengthOpts(response.bytes, response.size + 1, NULL, true);
    const int code = response_code(json);
    cJSON_Delete(json);
    const bool ok = (code == 0 || code == 200) && response.size + 1 <= json_capacity;
    if (ok) memcpy(json_out, response.bytes, response.size + 1);
    OPENSSL_cleanse(&response, sizeof(response));
    return ok;
}
