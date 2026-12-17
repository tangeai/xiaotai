// SPDX-License-Identifier: MIT
/* Cloud business over the HTTP API (xiaotai/cloud.h): profile, contacts into
 * the book, the binding state machine and the loopback self-test. */
#include "xiaotai/cloud.h"

#include <string.h>

#include "xiaotai/protocol.h"

static void wipe(void *data, size_t size)
{
    volatile unsigned char *p = data;
    while (size--) *p++ = 0;
}

/* --------------------------------------------------------------- requests */

xiaotai_err_t xiaotai_cloud_profile(const xiaotai_cloud_t *cloud, const char *bearer, const char *version,
                                    const char *chip, const char *board, const char *hw_rev, const char *family,
                                    xiaotai_api_result_t *result)
{
    if (!cloud) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_protocol_frame_t frame;
    char json[XIAOTAI_PROTOCOL_FRAME_MAX];
    size_t length = 0;
    if (xiaotai_protocol_profile_fill(&frame, version, chip, board, hw_rev, family) != XIAOTAI_OK ||
        xiaotai_protocol_write(&frame, json, sizeof json, &length) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_api_profile(&cloud->api, cloud->device_base, bearer, json, length, result);
}

xiaotai_err_t xiaotai_cloud_contacts(const xiaotai_cloud_t *cloud, const char *bearer, xiaotai_contacts_t *book,
                                     xiaotai_json_token_t *tokens, size_t token_capacity,
                                     xiaotai_api_result_t *result)
{
    if (!cloud || !book || !tokens || !token_capacity) return XIAOTAI_ERR_INVALID_ARG;
    size_t size = 0;
    const xiaotai_err_t err = xiaotai_api_contacts(&cloud->api, cloud->call_base, bearer, &size, result);
    if (err != XIAOTAI_OK) return err;
    /* xiaotai_contacts_load leaves the book as it was on any error. */
    return xiaotai_contacts_load(book, cloud->api.body, size, tokens, token_capacity);
}

/* ---------------------------------------------------------------- binding */

void xiaotai_cloud_bind_start(xiaotai_cloud_bind_t *bind, uint32_t now_ms, uint8_t max_reports)
{
    if (!bind) return;
    xiaotai_cloud_bind_stop(bind);
    bind->phase = XIAOTAI_CLOUD_BIND_REPORTING;
    bind->next_ms = now_ms;
    bind->delay_ms = XIAOTAI_CLOUD_BIND_RETRY_MS;
    bind->max_reports = max_reports ? max_reports : 1U;
}

void xiaotai_cloud_bind_stop(xiaotai_cloud_bind_t *bind)
{
    if (!bind) return;
    wipe(bind, sizeof *bind);
    bind->phase = XIAOTAI_CLOUD_BIND_IDLE;
    bind->last = XIAOTAI_OK;
}

bool xiaotai_cloud_bind_due(const xiaotai_cloud_bind_t *bind, uint32_t now_ms)
{
    return bind && bind->phase == XIAOTAI_CLOUD_BIND_REPORTING && (int32_t)(now_ms - bind->next_ms) >= 0;
}

static bool retryable(xiaotai_err_t result)
{
    return result == XIAOTAI_ERR_TIMEOUT || result == XIAOTAI_FAIL || result == XIAOTAI_ERR_BUSY ||
           result == XIAOTAI_ERR_INVALID_RESPONSE;
}

void xiaotai_cloud_bind_reported(xiaotai_cloud_bind_t *bind, uint32_t now_ms, xiaotai_err_t result,
                                 const xiaotai_api_binding_t *binding)
{
    if (!bind || bind->phase != XIAOTAI_CLOUD_BIND_REPORTING) return;
    bind->last = result;
    if (bind->reports < 255U) ++bind->reports;
    if (result == XIAOTAI_OK && binding) {
        bind->binding = *binding;
        bind->phase = XIAOTAI_CLOUD_BIND_SHOWING;
        return;
    }
    if (!retryable(result) || bind->reports >= bind->max_reports) {
        wipe(&bind->binding, sizeof bind->binding);
        bind->phase = XIAOTAI_CLOUD_BIND_FAILED;
        return;
    }
    bind->next_ms = now_ms + bind->delay_ms;
    bind->delay_ms = bind->delay_ms >= XIAOTAI_CLOUD_BIND_RETRY_MAX_MS / 2U ? XIAOTAI_CLOUD_BIND_RETRY_MAX_MS
                                                                            : bind->delay_ms * 2U;
}

xiaotai_err_t xiaotai_cloud_bind_step(const xiaotai_cloud_t *cloud, xiaotai_cloud_bind_t *bind,
                                      const xiaotai_api_auth_t *auth, uint32_t now_ms, xiaotai_api_result_t *result)
{
    if (!cloud || !bind || !auth) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_cloud_bind_due(bind, now_ms)) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_api_binding_t got;
    const xiaotai_err_t err = xiaotai_api_report(&cloud->api, cloud->device_base, auth, &got, result);
    xiaotai_cloud_bind_reported(bind, now_ms, err, err == XIAOTAI_OK ? &got : NULL);
    wipe(&got, sizeof got);
    return err;
}

xiaotai_api_grant_t xiaotai_cloud_bind_grant(xiaotai_cloud_bind_t *bind, const char *type, const char *json,
                                             size_t size)
{
    if (!bind || bind->phase != XIAOTAI_CLOUD_BIND_SHOWING) return XIAOTAI_API_GRANT_OTHER;
    const xiaotai_api_grant_t kind = xiaotai_api_grant_parse(type, json, size, bind->device_id,
                                                             sizeof bind->device_id, bind->device_key,
                                                             sizeof bind->device_key);
    if (kind == XIAOTAI_API_GRANT_MALFORMED) {
        if (bind->malformed < 255U) ++bind->malformed;
    } else if (kind == XIAOTAI_API_GRANT_IDENTITY || kind == XIAOTAI_API_GRANT_KEEP) {
        bind->keep = kind == XIAOTAI_API_GRANT_KEEP;
        bind->phase = XIAOTAI_CLOUD_BIND_BOUND;
    }
    return kind;
}

/* -------------------------------------------------------------- self-test */

#define EXAMPLE_DEVICE "http://device.example.test"
#define EXAMPLE_CALL "http://call.example.test"
#define EXAMPLE_FINGERPRINT "02:00:00:00:00:01"
#define LOOP_ID "loop-device"
#define LOOP_KEY "loop-device-key"
#define LOOP_SESSION "loop-session-token"
#define KEEP_TOKEN "kept"

static const xiaotai_api_fault_t FAULTS[] = {
    XIAOTAI_API_FAULT_401, XIAOTAI_API_FAULT_404, XIAOTAI_API_FAULT_500, XIAOTAI_API_FAULT_TIMEOUT,
    XIAOTAI_API_FAULT_BAD_JSON, XIAOTAI_API_FAULT_TRUNCATED, XIAOTAI_API_FAULT_OVERSIZE, XIAOTAI_API_FAULT_CODE,
};
#define FAULT_COUNT (sizeof FAULTS / sizeof FAULTS[0])

/* The book and the token as they stand, to show a fault changed neither. */
typedef struct {
    uint32_t revision;
    uint16_t count;
} book_mark_t;

static book_mark_t mark(const xiaotai_contacts_t *book)
{
    return (book_mark_t){book->revision, book->count};
}

#define BOOK_SIZE (sizeof ((xiaotai_cloud_selftest_work_t *)0)->storage / sizeof(xiaotai_contact_t))
#define BOOK_TOKENS (sizeof ((xiaotai_cloud_selftest_work_t *)0)->tokens / sizeof(xiaotai_json_token_t))

xiaotai_err_t xiaotai_cloud_selftest(const xiaotai_cloud_selftest_t *in, xiaotai_cloud_selftest_work_t *work,
                                     xiaotai_cloud_report_t *out)
{
    if (!in || !work || !out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    memset(work, 0, sizeof *work);
    xiaotai_cloud_selftest_work_t *const t = work;
    const char *fingerprint = in->fingerprint && in->fingerprint[0] ? in->fingerprint : EXAMPLE_FINGERPRINT;
    xiaotai_api_loopback_t lb = {.device_id = LOOP_ID, .device_key = LOOP_KEY, .fingerprint = fingerprint,
                                 .session = LOOP_SESSION};
    const xiaotai_cloud_t cloud = {
        .api = {.transport = xiaotai_api_loopback_transport, .transport_ctx = &lb, .body = t->body,
                .capacity = sizeof t->body},
        .device_base = in->device_base ? in->device_base : EXAMPLE_DEVICE,
        .call_base = in->call_base ? in->call_base : EXAMPLE_CALL,
    };
    if (xiaotai_contacts_init(&t->book, t->storage, BOOK_SIZE) != XIAOTAI_OK) return XIAOTAI_FAIL;
    bool ok = true;

    /* Binding: an unsigned first report, lost once, then a code; the grant. */
    const xiaotai_api_auth_t first = {.fingerprint = fingerprint, .unix_s = in->unix_s};
    uint32_t now = 0;
    xiaotai_cloud_bind_start(&t->bind, now, 4);
    lb.fault = XIAOTAI_API_FAULT_TIMEOUT;
    for (unsigned guard = 0; guard < 8U && t->bind.phase == XIAOTAI_CLOUD_BIND_REPORTING; ++guard) {
        if (xiaotai_cloud_bind_due(&t->bind, now)) (void)xiaotai_cloud_bind_step(&cloud, &t->bind, &first, now, NULL);
        now += 500U;
    }
    out->bind_reports = t->bind.reports;
    ok = ok && t->bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && t->bind.reports == 2U && lb.unsigned_reports == 1U;
    if (t->bind.phase == XIAOTAI_CLOUD_BIND_SHOWING)
        memcpy(out->code, t->bind.binding.code, sizeof out->code);
    size_t length = 0;
    if (xiaotai_api_loopback_grant(&lb, t->grant, sizeof t->grant, &length) == XIAOTAI_OK) {
        static const char MALFORMED[] = "{\"payload\":{\"device_id\":1}}";
        (void)xiaotai_cloud_bind_grant(&t->bind, "auth_grant", MALFORMED, sizeof MALFORMED - 1U);
        out->granted = xiaotai_cloud_bind_grant(&t->bind, "auth_grant", t->grant, length) ==
                           XIAOTAI_API_GRANT_IDENTITY &&
                       t->bind.phase == XIAOTAI_CLOUD_BIND_BOUND && t->bind.malformed == 1U &&
                       !strcmp(t->bind.device_id, LOOP_ID);
    }
    ok = ok && out->granted;

    /* Login with the granted identity, the profile, the contacts. */
    const xiaotai_api_auth_t auth = {.device_id = t->bind.device_id, .device_key = t->bind.device_key,
                                     .fingerprint = fingerprint, .unix_s = in->unix_s,
                                     .nonce_high = 0x5eed0001U, .nonce_low = 0x5eed0002U};
    out->logged_in = xiaotai_api_login(&cloud.api, cloud.device_base, &auth, t->token, sizeof t->token,
                                       NULL) == XIAOTAI_OK && !strcmp(t->token, LOOP_SESSION);
    out->profiled = out->logged_in && xiaotai_cloud_profile(&cloud, t->token, in->version, in->chip, in->board,
                                                            NULL, NULL, NULL) == XIAOTAI_OK;
    if (out->logged_in && xiaotai_cloud_contacts(&cloud, t->token, &t->book, t->tokens, BOOK_TOKENS,
                                                 NULL) == XIAOTAI_OK) {
        out->contacts = t->book.count;
        out->devices = (uint16_t)xiaotai_contacts_count(&t->book, XIAOTAI_CONTACT_DEVICE);
        out->wechat = (uint16_t)xiaotai_contacts_count(&t->book, XIAOTAI_CONTACT_WECHAT);
    }
    ok = ok && out->logged_in && out->profiled && out->contacts == 4U && out->devices == 2U && out->wechat == 2U;

    /* Every fault on the contacts and on the login: an error, nothing changed. */
    for (size_t i = 0; i < FAULT_COUNT; ++i) {
        const book_mark_t before = mark(&t->book);
        lb.fault = FAULTS[i];
        const xiaotai_err_t err = xiaotai_cloud_contacts(&cloud, LOOP_SESSION, &t->book, t->tokens,
                                                         BOOK_TOKENS, NULL);
        const book_mark_t after = mark(&t->book);
        out->faults_total++;
        if (err != XIAOTAI_OK && before.revision == after.revision && before.count == after.count &&
            lb.fault == XIAOTAI_API_FAULT_NONE)
            out->faults_safe++;

        strcpy(t->token, KEEP_TOKEN);
        lb.fault = FAULTS[i];
        const xiaotai_err_t login = xiaotai_api_login(&cloud.api, cloud.device_base, &auth, t->token,
                                                      sizeof t->token, NULL);
        out->faults_total++;
        if (login != XIAOTAI_OK && !strcmp(t->token, KEEP_TOKEN)) out->faults_safe++;
    }
    ok = ok && out->faults_safe == out->faults_total && t->book.count == 4U;

    out->requests = lb.requests;
    out->refused = lb.refused;
    ok = ok && lb.refused == 0U;
    wipe(work, sizeof *work);
    return ok ? XIAOTAI_OK : XIAOTAI_FAIL;
}
