// SPDX-License-Identifier: MIT
#pragma once
/* Service discovery and endpoint configuration for the platform core.
 *
 * A device finds its services in one JSON document fetched with HTTP GET from
 * a discovery URL: "<base>/services", where the base is the product's
 * built-in one or a base the user stored (an environment override). The
 * document is one object whose members "<name>-srv" give each service's
 * address: {"device-srv": "http://...", "mqtt-srv": "mqtt://host:port", ...}.
 *
 * Addresses are admitted as deployed firmware admitted them (the grammar of
 * its HTTP client's strict parser plus the project's policy): http:// and
 * https:// addresses are written back as http:// (terminal HTTP APIs all go
 * over plain HTTP; TLS stays with the transports that need it), trailing
 * slashes of bases are removed, user information, port 0, blanks, control
 * characters, '?', '#' and backslash are refused. Every function except
 * xiaotai_discovery_fetch is [any, rt]: no allocation, no lock, no log.
 *
 * Plain C11 on the port's error codes and HTTP client and the common JSON
 * reader; no platform type in this header. Migrated from the 2.x platform
 * engine (url.c, the discovery part of json_scan.c and discovery.c), whose
 * behaviour it keeps. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_ENDPOINT_URL_MAX 256U   /* addresses, with the terminator */
#define XIAOTAI_ENDPOINT_BASE_MAX 246U  /* a base, so that base + "/services" fits */
#define XIAOTAI_ENDPOINT_PATH_MAX 192U  /* request paths, with the terminator */
#define XIAOTAI_DISCOVERY_SUFFIX "/services"
#define XIAOTAI_DISCOVERY_NAME_MAX 24U  /* service names, with the terminator */

/* ----------------------------------------------------------------- addresses */

/* An http:// or https:// address, written to out as http://. trim removes
 * trailing slashes (bases). The input must be shorter than capacity. out may
 * be url (rewritten in place). XIAOTAI_ERR_INVALID_ARG for an inadmissible
 * address, XIAOTAI_ERR_INVALID_SIZE when it does not fit; out[0] is '\0'
 * after any failure (capacity > 0). */
xiaotai_err_t xiaotai_endpoint_http(const char *url, bool trim, char *out, size_t capacity);

/* An mqtt:// or mqtts:// address, admitted by the same rules. */
bool xiaotai_endpoint_mqtt_valid(const char *url);

/* A broker address copied unchanged: non-empty, shorter than capacity and
 * (unless unchecked) admitted by xiaotai_endpoint_mqtt_valid. Errors and out
 * as for xiaotai_endpoint_http. */
xiaotai_err_t xiaotai_endpoint_mqtt(const char *url, bool unchecked, char *out, size_t capacity);

/* A request path: starts with '/', shorter than XIAOTAI_ENDPOINT_PATH_MAX,
 * printable ASCII without blanks and without '#'; a query is part of it. */
bool xiaotai_endpoint_path_valid(const char *path);

/* base + path into out. XIAOTAI_ERR_INVALID_SIZE when it does not fit (out[0]
 * is then '\0'), XIAOTAI_ERR_INVALID_ARG for NULL. */
xiaotai_err_t xiaotai_endpoint_join(const char *base, const char *path, char *out, size_t capacity);

/* A base as it is stored and used: admitted, written as http://, trailing
 * slashes removed, at most XIAOTAI_ENDPOINT_BASE_MAX characters.
 * XIAOTAI_ERR_INVALID_ARG otherwise; out may be NULL to only check. */
xiaotai_err_t xiaotai_endpoint_base(const char *base, char *out, size_t capacity);

/* The discovery URL: override + "/services" when override is not NULL and not
 * "", else the built-in discovery URL (admitted and written as http://).
 * XIAOTAI_ERR_INVALID_ARG for an override that is not an admissible base (it
 * is never silently replaced by the built-in one); XIAOTAI_ERR_NOT_FOUND when
 * there is no override and no admissible built-in URL; XIAOTAI_ERR_INVALID_SIZE
 * when out is too small. *overridden (may be NULL) tells which applied. */
xiaotai_err_t xiaotai_discovery_url(const char *override_base, const char *builtin_url, char *out, size_t capacity,
                                    bool *overridden);

/* ---------------------------------------------------------------- documents */

#define XIAOTAI_DISCOVERY_SERVICES_MAX 32U
#define XIAOTAI_DISCOVERY_TEXT_MAX 2048U /* names and addresses of one document */
#define XIAOTAI_DISCOVERY_DOCUMENT_MAX 8192U /* body bytes accepted from the server */

typedef struct {
    const char *name;  /* "device" for "device-srv" */
    const char *url;   /* admitted address; NULL when an optional one was refused */
} xiaotai_service_t;

typedef struct {
    xiaotai_service_t services[XIAOTAI_DISCOVERY_SERVICES_MAX];
    size_t count;
    unsigned rejected;           /* optional services whose address was refused */
    char text[XIAOTAI_DISCOVERY_TEXT_MAX]; /* where names and addresses are kept */
    size_t used;
} xiaotai_discovery_t;

/* Reads a discovery document of size bytes (not terminated). Members whose
 * key ends in "-srv" with a name of lower-case letters, digits, '-' and '_'
 * are services; the first of two equal names counts; other members are
 * ignored. "mqtt" is a broker address (xiaotai_endpoint_mqtt, checked), every
 * other service an HTTP base (trimmed); a value that is not a string, or an
 * address that is refused, leaves an optional service without an address
 * (counted in rejected). required lists the names that must be present with
 * an admissible address.
 *   XIAOTAI_ERR_INVALID_ARG   not one strict JSON object (a NUL byte, bad
 *                             syntax, another top-level value)
 *   XIAOTAI_ERR_NOT_FOUND     a required service is missing
 *   XIAOTAI_FAIL              a required service's value was refused
 *   XIAOTAI_ERR_INVALID_SIZE  more services or text than *out holds
 * out is complete only after XIAOTAI_OK. */
xiaotai_err_t xiaotai_discovery_parse(const char *json, size_t size, const char *const *required, size_t required_count,
                                      xiaotai_discovery_t *out);

/* The address of a service, NULL when absent or refused. */
const char *xiaotai_discovery_find(const xiaotai_discovery_t *discovery, const char *name);

/* ------------------------------------------------------------------ fetching */

typedef struct {
    int status;              /* HTTP status; 0 when no response arrived */
    size_t body_bytes;       /* body bytes received */
    uint32_t elapsed_ms;     /* the whole request, as the HTTP client timed it */
    xiaotai_err_t transport; /* result of the HTTP request itself */
    bool reused;             /* went out on a kept connection */
} xiaotai_discovery_result_t;

/* [worker task, blocking] GET url (any admissible http address) within
 * timeout_ms, then xiaotai_discovery_parse with required. body is a buffer of
 * capacity bytes (at most XIAOTAI_DISCOVERY_DOCUMENT_MAX are used) the caller
 * provides, so the fetch allocates nothing itself; the HTTP client is created
 * and destroyed inside. result (may be NULL) is filled whatever happens.
 *   XIAOTAI_ERR_TIMEOUT        the request timed out
 *   XIAOTAI_FAIL               no response (resolve, connect, transfer), or a
 *                              status other than 200, or a redirect
 *   XIAOTAI_ERR_INVALID_SIZE   the body is longer than the buffer
 *   otherwise the parse result. */
xiaotai_err_t xiaotai_discovery_fetch(const char *url, uint32_t timeout_ms, const char *const *required,
                                      size_t required_count, char *body, size_t capacity, xiaotai_discovery_t *out,
                                      xiaotai_discovery_result_t *result);

#ifdef __cplusplus
}
#endif
