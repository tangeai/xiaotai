/** \file device_flow.h
 * \brief Device provisioning protocol layer — HTTP + MQTT + HMAC signing.
 *
 * Linux reference: shows how a device talks to the server over
 * libcurl (HTTP) + libmosquitto (MQTT) + OpenSSL libcrypto (HMAC-SHA256 / Base64).
 */

#ifndef DEVICE_FLOW_H
#define DEVICE_FLOW_H

#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <cjson/cJSON.h>
#include "device_protocol.h"
/* Linux uses OpenSSL libcrypto. Other targets must use the cryptographic API
 * provided by their own platform port. */

#ifdef __cplusplus
extern "C" {
#endif

/* ── Service descriptor and result types ──────────────────────────────── */

typedef struct {
    char device_server[256];
    char voip_server[256];
    char ai_server[256];
    char call_server[256];   /* call-server (device-to-device P2P) */
    char mqtt_host[128];
    int  mqtt_port;
    int  mqtt_tls;          /* 1 if scheme is mqtts://, 0 if mqtt:// */
    char tirtc_endpoint[256]; /* TiRTC SDK WHIP/WHEP endpoint */
    char recognition_server[256]; /* Optional HTTPS audio recognition service. */
} DeviceServices;

typedef struct {
    char code[16];
    char temp_token[512];
    char temp_client_id[64];
    int retry_after_seconds;
} ReportResult;

/* Optional H5 stream presentation values supplied by the composition root.
 * Strings are validated while the public device profile is serialized. */
typedef struct {
    const char *aspect_ratio;
    const char *object_fit;
    const char *camera_rotation;
    const char *hor_mirror;
    const char *vert_mirror;
} StreamPresentation;

/* ── MQTT message handler (implemented by voip / ai / stream modules) ──── */

typedef struct {
    void (*on_call_incoming)(void *ctx, const cJSON *payload);
    void (*on_callers_update)(void *ctx);
    void (*on_call_cancel)(void *ctx, const cJSON *payload);
    void (*on_unbind)(void *ctx);

    /* channel=device (device-to-device P2P call) */
    void (*on_device_call_incoming)(void *ctx, const cJSON *payload);
    void (*on_device_room_cancel)(void *ctx, const cJSON *payload);
    void (*on_device_call_reject)(void *ctx, const cJSON *payload);
    /* Payload-free notification callback; _ex receives the message payload. */
    void (*on_device_callers_update)(void *ctx);
    void (*on_device_callers_update_ex)(void *ctx, const cJSON *payload);
    void (*on_device_callee_answered)(void *ctx, const cJSON *payload);
    void (*on_room_assignment_changed)(void *ctx,int64_t version);
    void (*on_room_closed)(void *ctx,const char *room_id,int64_t version);
    void (*on_recognition_notify)(void *ctx,const char *type,const cJSON *payload);
    void (*on_notification_overflow)(void *ctx);
} MqttMsgHandler;

/* ── CA certificate path ─────────────────────────────────────────────── */

/** Set the CA certificate file path for MQTT TLS connections.
 *  Must be called before connect_temp_mqtt() or connect_mqtt_blocking(). */
void set_mqtt_ca_cert(const char *path);
void set_mqtt_insecure(int insecure);
/* HTTP 401 / MQTT auth expiry requests an orderly process restart. The
 * supervisor backs off, then HMAC exchanges fresh credentials on startup. */
void device_auth_request_restart(void);
int device_auth_restart_requested(void);
/* Only after every worker from the previous reference round has joined. */
void device_auth_reset_restart(void);
/* Interruptible cooldown before supervisor retry. Returns 0 on shutdown,
 * otherwise DEVICE_RESTART_TEMPORARY. */
int device_binding_retry(int retry_after_seconds);

/* Builds the device metadata and stream, call, and VoIP capability snapshots.
 * Returns 0 or -1. */
int device_media_profile_json(char *out, size_t capacity,
                              const char *up_audio, const char *down_audio,
                              const char *up_video, const char *down_video,
                              int has_video, const char *voip_profile,
                              const StreamPresentation *presentation);
/* Startup/control thread only: three attempts with bounded backoff, never
 * call from MQTT/SDK callbacks. Does not retain pointers or spawn a thread. */
int report_device_media(const char *server, const char *mqtt_token,
                         const char *json);

/* ── Service discovery ──────────────────────────────────────────────────── */

/** Fetch service endpoints from the registry.
 *  base_url: service discovery entry point (e.g. "http://ep-open.tangeopen.com").
 *  If empty, uses the built-in default.
 *  Returns 0 on success, -1 on failure. */
int fetch_services(DeviceServices *svc, const char *base_url);

/** Parse a service-discovery JSON object.
 *  All six current service fields are required and mqtt-srv must be a valid
 *  mqtt:// or mqtts:// address with an explicit port. */
int device_services_parse_json(DeviceServices *svc, const char *json);

/* ── Device report (phase 1 – unbound flow) ────────────────────────────── */

/** POST /v1/device/report — register fingerprint, get temp credentials.
 *  When device_key is provided, sends HMAC signature headers (scenario 1).
 *  Otherwise sends plain body (scenario 2).
 *  Returns 0 on success, -1 on failure. */
int report_device(const char *server,
                  const char *mac, const char *device_id,
                  const char *device_key,
                  ReportResult *result);

/* ── Token exchange (phase 2 – bound device) ────────────────────────────── */

/** POST /v1/device/token with HMAC-SHA256 signature.
 *  Writes mqtt_token into token_out (caller-supplied buffer).
 *  Returns 0 on success, -2 when business code 6006 requires rebinding,
 *  and -1 on another error. */
int get_mqtt_token(const char *server,
                   const char *device_id, const char *device_key,
                   const char *mac,
                   char *token_out, size_t token_size);

/* ── Temporary MQTT (wait for auth_grant) ──────────────────────────────── */

/** Connect with temp credentials, wait for auth_grant.
 *  If device_id_out is filled, credentials came from auth_grant payload.
 *  If device_id_out stays empty after success, it's a pre-burned device.
 *  Returns 0 on auth_grant received, -1 on timeout/error. */
int connect_temp_mqtt(const char *host, int port,
                      const char *temp_client_id, const char *temp_token,
                      int timeout_sec, int use_tls,
                      char *device_id_out, size_t id_size,
                      char *device_key_out, size_t key_size,
                      const char *creds_file);

/* ── Permanent MQTT (long-lived connection) ────────────────────────────── */

/** Establish permanent MQTT connection (ClientID=sn_{device_id}).
 *  Blocks until stop_flag becomes non-zero.
 *  Routes incoming messages to handler callbacks.
 *  Runs heartbeat in a background thread. */
int connect_mqtt_blocking(const char *host, int port,
                          const char *device_id, const char *mqtt_token,
                          const MqttMsgHandler *handler, void *ctx,
                          volatile sig_atomic_t *stop_flag, int use_tls);

/* ── Crypto helpers ─────────────────────────────────────────────────────── */

/** HMAC-SHA256(key, data) → Base64.
 *  out must hold at least 45 bytes (32 bytes HMAC → 44 chars Base64 + NUL). */
int hmac_sha256_b64(const char *key, const char *data,
                    char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* DEVICE_FLOW_H */
