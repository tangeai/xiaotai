// SPDX-License-Identifier: MIT
#pragma once
/* The device's HTTP business API: login, device profile, contacts, binding
 * report and the binding grant, as deployed firmware speaks them.
 *
 *   POST <device>/v1/device/token     signed, X-Mac; data.mqtt_token
 *   POST <device>/v1/device/profile   "Authorization: Bearer <token>"
 *   GET  <call>/v1/call/device/contacts  Bearer; the list core/contacts reads
 *   GET  <ai>/v1/ai/token              Bearer; data.peer_id, data.token,
 *                                      data.role_id: an AI conversation's
 *                                      agent, its connection token, its role
 *   POST <device>/v1/device/report    {"mac":"<fingerprint>"}, signed when an
 *                                     identity is stored; data.code,
 *                                     data.temp_token, data.temp_client_id
 *   "auth_grant" (guest session)      payload.device_id, payload.device_key
 *
 * Every reply is one JSON envelope {"code":<business code>,"data":...}. A
 * request succeeds with HTTP 200 and business code 200 only; anything else
 * (another status, a redirect, a body that is not an envelope, a body cut
 * short or longer than the caller's buffer, a timeout) is an error, and the
 * caller's outputs (token, binding values, identity) are written only after
 * the whole reply was read: an error never leaves part of a value behind.
 *
 * Signature: X-Device-Id, X-Timestamp (unix seconds), X-Nonce (16 hex digits),
 * X-Signature = base64(HMAC-SHA256(device_key, id + timestamp + nonce)). The
 * caller supplies the time and the nonce's random bits, so every function
 * here is deterministic.
 *
 * Requests go through a transport the caller chooses: the port's HTTP client
 * (xiaotai_api_http_transport) or the scripted loopback server below, which
 * answers locally without any network. Addresses are the bases service
 * discovery admitted (xiaotai/discovery.h: "http://...", no trailing slash);
 * nothing here logs hosts or values.
 *
 * Plain C11 on the port's error codes and digests and the common JSON
 * library; no platform type in this
 * header. Migrated from the 2.x platform engine (login.c, the signature) and
 * the binding module (binding_report.c, binding_grant.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_API_TIMEOUT_MS 15000U

#define XIAOTAI_API_CODE_OK 200
#define XIAOTAI_API_CODE_UNBOUND 6006       /* only with HTTP 410 on login or a session request */
#define XIAOTAI_API_CODE_CODE_ACTIVE 40901  /* report: the previous code is still valid */

#define XIAOTAI_API_PATH_TOKEN "/v1/device/token"
#define XIAOTAI_API_PATH_PROFILE "/v1/device/profile"
#define XIAOTAI_API_PATH_REPORT "/v1/device/report"
#define XIAOTAI_API_PATH_CONTACTS "/v1/call/device/contacts"
#define XIAOTAI_API_PATH_AI_TOKEN "/v1/ai/token"

/* Sizes with the terminator. */
#define XIAOTAI_API_DEVICE_ID_MAX 65U
#define XIAOTAI_API_DEVICE_KEY_MAX 257U
#define XIAOTAI_API_TOKEN_MAX 1024U         /* session and temporary tokens */
#define XIAOTAI_API_BIND_CODE_MAX 17U
#define XIAOTAI_API_CLIENT_ID_MAX 65U
#define XIAOTAI_API_FINGERPRINT_MAX 18U
/* JSON values read from a login or report reply (a token table on the stack). */
#define XIAOTAI_API_REPLY_TOKENS 48U

/* ---------------------------------------------------------------- transport */

typedef enum {
    XIAOTAI_API_GET = 0,
    XIAOTAI_API_POST,
} xiaotai_api_method_t;

typedef struct {
    const char *name;
    const char *value;
} xiaotai_api_header_t;

typedef struct {
    xiaotai_api_method_t method;
    const char *url;   /* base + path */
    const char *path;  /* the path alone, what diagnostics may show */
    const xiaotai_api_header_t *headers;
    size_t header_count;
    const char *body;  /* POST only; may be NULL with body_size 0 */
    size_t body_size;
    uint32_t timeout_ms;
} xiaotai_api_request_t;

typedef struct {
    char *body;        /* in: the caller's buffer; not terminated */
    size_t capacity;
    size_t size;       /* out: body bytes kept */
    int status;        /* out: HTTP status, 0 when no status line arrived */
    bool redirect;     /* out */
    uint32_t elapsed_ms;
} xiaotai_api_reply_t;

/* Sends one request and stores the reply. XIAOTAI_OK when a complete
 * response (any status) arrived; XIAOTAI_ERR_TIMEOUT; XIAOTAI_ERR_INVALID_SIZE
 * for a body longer than the buffer; any other error when the response was
 * incomplete or never came. */
typedef xiaotai_err_t (*xiaotai_api_transport_fn_t)(void *ctx, const xiaotai_api_request_t *request,
                                                    xiaotai_api_reply_t *reply);

/* [worker task, blocking] The port's HTTP client (xiaotai/port/http.h), one
 * client per request. ctx is unused. */
xiaotai_err_t xiaotai_api_http_transport(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply);

typedef struct {
    xiaotai_api_transport_fn_t transport;
    void *transport_ctx;
    uint32_t timeout_ms;  /* 0: XIAOTAI_API_TIMEOUT_MS */
    char *body;           /* reply buffer the caller provides */
    size_t capacity;
} xiaotai_api_t;

/* What one request did, filled whatever happens (never a host or a value). */
typedef struct {
    const char *path;          /* the request's path; NULL before one was built */
    xiaotai_err_t transport;   /* what the transport returned */
    int status;                /* HTTP status, 0 when none */
    bool has_code;
    int64_t code;              /* the envelope's business code when has_code */
    size_t body_bytes;
    uint32_t elapsed_ms;
} xiaotai_api_result_t;

/* ---------------------------------------------------------------- signature */

typedef struct {
    const char *device_id;    /* NULL or "": unsigned (first binding report only) */
    const char *device_key;
    const char *fingerprint;  /* xiaotai_identity_mac_fingerprint() of the station MAC */
    uint64_t unix_s;          /* the request time */
    uint32_t nonce_high;      /* random bits of the nonce */
    uint32_t nonce_low;
} xiaotai_api_auth_t;

typedef struct {
    char device[XIAOTAI_API_DEVICE_ID_MAX];
    char stamp[21];
    char nonce[17];
    char signature[45];
} xiaotai_api_signature_t;

/* [worker task] Signs as described above. XIAOTAI_ERR_INVALID_ARG for a
 * missing or empty id or key, an id or key that is too long or not printable
 * ASCII; *out is wiped on any error. */
xiaotai_err_t xiaotai_api_sign(const xiaotai_api_auth_t *auth, xiaotai_api_signature_t *out);

/* [any] The envelope's integer "code". XIAOTAI_ERR_INVALID_RESPONSE when the
 * body is not one JSON object with an integer code (or has more values than
 * XIAOTAI_API_REPLY_TOKENS: a business code is read from short replies only). */
xiaotai_err_t xiaotai_api_code(const char *body, size_t size, int64_t *code);

/* ----------------------------------------------------------------- requests
 *
 * Common errors of every request:
 *   XIAOTAI_ERR_INVALID_ARG       a NULL argument, a base that is not an
 *                                 "http://" base, no transport or buffer
 *   XIAOTAI_ERR_TIMEOUT           the request timed out
 *   XIAOTAI_ERR_INVALID_SIZE      the reply is longer than the buffer
 *   XIAOTAI_ERR_NOT_FOUND         login, profile and other session-token requests only:
 *                                 complete, non-redirect HTTP 410 with integer code 6006
 *   XIAOTAI_FAIL                  no complete response, a redirect, or a
 *                                 different unsuccessful status or business code
 *   XIAOTAI_ERR_INVALID_RESPONSE  HTTP 200 with a body that is not the
 *                                 expected envelope
 *
 * HTTP 401 is never evidence of unbinding, even with code 6006. The cloud
 * service handles session renewal by signed login, outside this single
 * exchange. A failed login must not recursively renew. */

/* [worker task, blocking] Login. token receives data.mqtt_token (printable
 * ASCII, shorter than capacity). XIAOTAI_ERR_NOT_FOUND: the device is not
 * bound (HTTP 410, code 6006). auth must carry an identity. */
xiaotai_err_t xiaotai_api_login(const xiaotai_api_t *api, const char *device_base, const xiaotai_api_auth_t *auth,
                                char *token, size_t capacity, xiaotai_api_result_t *result);

/* [worker task, blocking] Sends the device profile (a JSON object, size bytes)
 * under the session token. */
xiaotai_err_t xiaotai_api_profile(const xiaotai_api_t *api, const char *device_base, const char *bearer,
                                  const char *json, size_t size, xiaotai_api_result_t *result);

/* [worker task, blocking] Fetches the contact list into api->body; *size gets
 * its length. Only the transport and HTTP 200 are checked here: the list's
 * envelope is checked by its reader (xiaotai_cloud_contacts_decode). */
xiaotai_err_t xiaotai_api_contacts(const xiaotai_api_t *api, const char *call_base, const char *bearer, size_t *size,
                                   xiaotai_api_result_t *result);

/* [worker task, blocking] Any other request of the device's session: a GET
 * (json NULL) or a POST of json (json_size bytes, a JSON object) to base +
 * path under the session token. On XIAOTAI_OK (HTTP 200, business code 200)
 * api->body holds the envelope and *size its length, for the caller to read
 * (the call and room services: /v1/call/request, /v1/call/device/info,
 * /v1/call/hangup, /v1/call/group/device/...). */
xiaotai_err_t xiaotai_api_session(const xiaotai_api_t *api, const char *base, const char *path, const char *bearer,
                                  const char *json, size_t json_size, size_t *size, xiaotai_api_result_t *result);

/* An AI conversation's credentials (secret: wipe after use). */
typedef struct {
    char peer[XIAOTAI_API_TOKEN_MAX];   /* the agent's service descriptor */
    char token[XIAOTAI_API_TOKEN_MAX];  /* the connection's bearer token */
    char role[XIAOTAI_API_CLIENT_ID_MAX]; /* may be "" */
} xiaotai_api_ai_t;

/* [worker task, blocking] The AI token under the session token: peer and
 * token non-empty printable ASCII, role printable or absent. *out is written
 * only on XIAOTAI_OK. */
xiaotai_err_t xiaotai_api_ai_token(const xiaotai_api_t *api, const char *ai_base, const char *bearer,
                                   xiaotai_api_ai_t *out, xiaotai_api_result_t *result);

typedef struct {
    char code[XIAOTAI_API_BIND_CODE_MAX];
    char temp_token[XIAOTAI_API_TOKEN_MAX];
    char temp_client_id[XIAOTAI_API_CLIENT_ID_MAX];
} xiaotai_api_binding_t;

/* [worker task, blocking] The binding report: asks for a binding code. Signed
 * when auth carries an identity, unsigned otherwise; the fingerprint is the
 * body's "mac". XIAOTAI_ERR_BUSY for business code 40901 (the previous code is
 * still valid). *out is written only on XIAOTAI_OK, with three non-empty
 * values. */
xiaotai_err_t xiaotai_api_report(const xiaotai_api_t *api, const char *device_base, const xiaotai_api_auth_t *auth,
                                 xiaotai_api_binding_t *out, xiaotai_api_result_t *result);

/* ---------------------------------------------------------------- the grant */

typedef enum {
    XIAOTAI_API_GRANT_OTHER = 0,  /* another message type */
    XIAOTAI_API_GRANT_MALFORMED,  /* "auth_grant" that cannot be used */
    XIAOTAI_API_GRANT_KEEP,       /* no credentials: keep the stored identity (re-binding) */
    XIAOTAI_API_GRANT_IDENTITY,   /* both credentials, in device_id and device_key */
} xiaotai_api_grant_t;

/* [any] Reads a guest-session message of type `type` (size bytes of JSON).
 * "payload" absent, null, "" or an object without either member keeps the
 * identity; an object with both non-empty strings grants one; anything else
 * is malformed. device_id and device_key are written only for
 * XIAOTAI_API_GRANT_IDENTITY and wiped otherwise. */
xiaotai_api_grant_t xiaotai_api_grant_parse(const char *type, const char *json, size_t size, char *device_id,
                                            size_t id_capacity, char *device_key, size_t key_capacity);

/* ------------------------------------------------------------ the loopback */

/* What the loopback server does to the next request. */
typedef enum {
    XIAOTAI_API_FAULT_NONE = 0,
    XIAOTAI_API_FAULT_401,        /* HTTP 401, envelope code 401 */
    XIAOTAI_API_FAULT_404,        /* HTTP 404, an HTML page */
    XIAOTAI_API_FAULT_500,        /* HTTP 500, envelope code 500 */
    XIAOTAI_API_FAULT_TIMEOUT,    /* no response */
    XIAOTAI_API_FAULT_BAD_JSON,   /* HTTP 200, a body that is not JSON */
    XIAOTAI_API_FAULT_TRUNCATED,  /* HTTP 200, the connection closes halfway */
    XIAOTAI_API_FAULT_OVERSIZE,   /* HTTP 200, a body longer than the buffer */
    XIAOTAI_API_FAULT_CODE,       /* HTTP 200, envelope code 500 */
} xiaotai_api_fault_t;
#define XIAOTAI_API_FAULTS 9U

/* A local server that answers the four requests above as the service does,
 * and checks them as the service would: the signature against device_key,
 * X-Mac and the report's "mac" against fingerprint, the bearer token, the
 * profile being a JSON object. A request that fails a check gets HTTP 401.
 * The AI token names the agent "agent-loopback" with the token "ai-loopback"
 * and the role "role-loopback".
 * Its contact list has two devices and two WeChat users. */
typedef struct {
    const char *device_id;    /* the identity the grant hands out and login checks */
    const char *device_key;
    const char *fingerprint;
    const char *session;      /* the token login hands out and the session checks */
    xiaotai_api_fault_t fault;  /* applied to the next request, then cleared */
    unsigned requests;        /* counted */
    unsigned refused;         /* requests that failed a check */
    unsigned unsigned_reports;  /* unsigned reports answered with a code */
} xiaotai_api_loopback_t;

/* [any] The loopback as a transport; ctx is a xiaotai_api_loopback_t. */
xiaotai_err_t xiaotai_api_loopback_transport(void *ctx, const xiaotai_api_request_t *request,
                                             xiaotai_api_reply_t *reply);

/* [any] The grant message the loopback's guest session would deliver:
 * {"type":"auth_grant","payload":{"device_id":..,"device_key":..}} into out.
 * XIAOTAI_ERR_INVALID_SIZE when it does not fit. */
xiaotai_err_t xiaotai_api_loopback_grant(const xiaotai_api_loopback_t *loopback, char *out, size_t capacity,
                                         size_t *length);

#ifdef __cplusplus
}
#endif
