// SPDX-License-Identifier: MIT
#pragma once
/* The device's cloud business over the HTTP API (xiaotai/api.h), joined to
 * what the core keeps: the device profile from the firmware's own facts
 * (core/protocol), the contact list straight into a contact book
 * (core/contacts), and the binding: asking for a code until one is shown,
 * then taking the first usable grant.
 *
 * Bases are the service discovery's "device" and "call" addresses. The
 * fingerprint is the text core/identity gives for the station MAC
 * (xiaotai_identity_fingerprint), the same in the report's "mac" and every
 * login's X-Mac. Nothing is stored here: the caller keeps the identity, the
 * token and the book, and nothing it holds changes unless a request fully
 * succeeded.
 *
 * Plain C11: no framework state, no vendor or RTOS types, nothing allocated,
 * nothing logged. Functions that send are [worker task, blocking]; the
 * binding state machine is [owner]. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/api.h"
#include "xiaotai/contacts.h"
#include "xiaotai/json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    xiaotai_api_t api;
    const char *device_base;  /* discovery "device" */
    const char *call_base;    /* discovery "call" */
} xiaotai_cloud_t;

/* Profile: fills a device.profile frame (xiaotai_protocol_profile_fill) and
 * sends it under the session token. XIAOTAI_ERR_INVALID_ARG for facts the
 * frame refuses (no placeholder is ever sent); otherwise as
 * xiaotai_api_profile. */
xiaotai_err_t xiaotai_cloud_profile(const xiaotai_cloud_t *cloud, const char *bearer, const char *version,
                                    const char *chip, const char *board, const char *hw_rev, const char *family,
                                    xiaotai_api_result_t *result);

/* Contacts: fetches the list and loads it into book (xiaotai_contacts_load,
 * with the caller's token table). The book changes only when both the request
 * and the list are good; otherwise the request's error, or the list's
 * (XIAOTAI_ERR_INVALID_ARG not a list, XIAOTAI_ERR_INVALID_SIZE too many
 * values), and the book stays as it was. */
xiaotai_err_t xiaotai_cloud_contacts(const xiaotai_cloud_t *cloud, const char *bearer, xiaotai_contacts_t *book,
                                     xiaotai_json_token_t *tokens, size_t token_capacity,
                                     xiaotai_api_result_t *result);

/* ------------------------------------------------------------------ binding */

typedef enum {
    XIAOTAI_CLOUD_BIND_IDLE = 0,
    XIAOTAI_CLOUD_BIND_REPORTING,  /* a report is due at next_ms */
    XIAOTAI_CLOUD_BIND_SHOWING,    /* a code is shown; waiting for the grant */
    XIAOTAI_CLOUD_BIND_BOUND,      /* a grant arrived */
    XIAOTAI_CLOUD_BIND_FAILED,     /* reports ran out, or a report was refused */
} xiaotai_cloud_bind_phase_t;

#define XIAOTAI_CLOUD_BIND_RETRY_MS 1000U   /* first retry; doubles up to the cap */
#define XIAOTAI_CLOUD_BIND_RETRY_MAX_MS 30000U

typedef struct {
    xiaotai_cloud_bind_phase_t phase;
    uint32_t next_ms;        /* when the next report is due (REPORTING) */
    uint32_t delay_ms;       /* the current retry delay */
    uint8_t reports;         /* reports sent in this attempt */
    uint8_t max_reports;
    uint8_t malformed;       /* unusable grants ignored */
    bool keep;               /* BOUND: the grant kept the stored identity */
    xiaotai_err_t last;      /* the last report's result */
    xiaotai_api_binding_t binding;  /* SHOWING and BOUND: the code and the guest credentials */
    char device_id[XIAOTAI_API_DEVICE_ID_MAX];   /* BOUND by a new identity */
    char device_key[XIAOTAI_API_DEVICE_KEY_MAX];
} xiaotai_cloud_bind_t;

/* [owner] Starts an attempt: the first report is due at now_ms; at most
 * max_reports (1 .. 255) are sent. */
void xiaotai_cloud_bind_start(xiaotai_cloud_bind_t *bind, uint32_t now_ms, uint8_t max_reports);

/* [owner] Wipes the attempt (codes and credentials) and returns to IDLE. */
void xiaotai_cloud_bind_stop(xiaotai_cloud_bind_t *bind);

/* [owner] True when a report is due at now_ms. */
bool xiaotai_cloud_bind_due(const xiaotai_cloud_bind_t *bind, uint32_t now_ms);

/* [owner] Feeds the result of a report sent at now_ms. XIAOTAI_OK shows the
 * code; a timeout, no response, a server error, a body that is not the
 * envelope, and 40901 (the previous code is still valid) retry after the
 * current delay (1 s, 2 s, 4 s ... 30 s) while reports remain; any other
 * error (bad arguments, a body too long) fails the attempt. */
void xiaotai_cloud_bind_reported(xiaotai_cloud_bind_t *bind, uint32_t now_ms, xiaotai_err_t result,
                                 const xiaotai_api_binding_t *binding);

/* [worker task, blocking] Sends the report when due (signed when auth carries
 * an identity) and feeds its result. XIAOTAI_ERR_INVALID_STATE when none is
 * due; otherwise the report's result. */
xiaotai_err_t xiaotai_cloud_bind_step(const xiaotai_cloud_t *cloud, xiaotai_cloud_bind_t *bind,
                                      const xiaotai_api_auth_t *auth, uint32_t now_ms, xiaotai_api_result_t *result);

/* [owner] A guest-session message while SHOWING. The first usable grant ends
 * the attempt (BOUND; device_id and device_key hold a new identity unless
 * keep); malformed grants are counted and ignored, other messages ignored,
 * and nothing changes in any other phase. Returns what the message was. */
xiaotai_api_grant_t xiaotai_cloud_bind_grant(xiaotai_cloud_bind_t *bind, const char *type, const char *json,
                                             size_t size);

/* ---------------------------------------------------------------- self-test */

typedef struct {
    const char *device_base;  /* NULL: an example base */
    const char *call_base;    /* NULL: an example base */
    const char *fingerprint;  /* NULL: an example fingerprint */
    const char *version;      /* the firmware's version text */
    const char *chip;
    const char *board;
    uint64_t unix_s;
} xiaotai_cloud_selftest_t;

typedef struct {
    char code[XIAOTAI_API_BIND_CODE_MAX];  /* the code the report showed */
    uint8_t bind_reports;     /* reports until the code (one lost on purpose) */
    bool granted, logged_in, profiled;
    uint16_t contacts, devices, wechat;
    uint8_t faults_safe;      /* faults refused with the book, token and code unchanged */
    uint8_t faults_total;
    unsigned requests;        /* requests the loopback answered */
    unsigned refused;         /* requests that failed its checks (must be 0) */
} xiaotai_cloud_report_t;

/* Storage of one self-test run, the caller's (about 7 KiB: no product keeps
 * it resident; a console borrows it for the run). */
typedef struct {
    char body[1536];
    xiaotai_contact_t storage[8];
    xiaotai_contacts_t book;
    xiaotai_json_token_t tokens[96];
    xiaotai_cloud_bind_t bind;
    char grant[256];
    char token[XIAOTAI_API_TOKEN_MAX];
} xiaotai_cloud_selftest_work_t;

/* [worker task] The whole business flow against the API's loopback server,
 * with the request URLs built from the given bases and nothing sent anywhere:
 * an unsigned report that times out once and then shows a code, the grant,
 * a signed login, the profile, the contacts into a book, and then every
 * fault (401, 404, 500, timeout, bad JSON, cut short, too long, a business
 * code) on the contacts and the login, each of which must leave the book and
 * the token as they were. Runs in work (wiped afterwards), allocates
 * nothing. XIAOTAI_OK when every step passed. */
xiaotai_err_t xiaotai_cloud_selftest(const xiaotai_cloud_selftest_t *in, xiaotai_cloud_selftest_work_t *work,
                                     xiaotai_cloud_report_t *out);

#ifdef __cplusplus
}
#endif
