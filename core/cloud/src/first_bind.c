// SPDX-License-Identifier: MIT
#include "first_bind.h"
#include "../../identity/src/first_identity.h"
#include <string.h>

static xiaotai_err_t fingerprint_copy(char *out, const char *in)
{
    if (!in || !*in) return XIAOTAI_ERR_INVALID_ARG;
    size_t n = strnlen(in, XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1);
    if (n > XIAOTAI_IDENTITY_FINGERPRINT_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(out, in, n + 1);
    return XIAOTAI_OK;
}

static xiaotai_err_t mismatch(first_bind_t *b)
{
    b->reason = XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH;
    b->phase = FIRST_STOPPED;
    return XIAOTAI_ERR_INVALID_RESPONSE;
}

xiaotai_err_t first_bind_start(first_bind_t *b, xiaotai_cloud_service_session *session,
                               const char *fingerprint, char *code, size_t capacity, uint32_t ms)
{
    if (!b || !session || !code || !capacity || !ms) return XIAOTAI_ERR_INVALID_ARG;
    code[0] = 0;
    if (b->phase != FIRST_IDLE || b->session || xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID)
        return XIAOTAI_ERR_INVALID_STATE;
    if (xiaotai_identity_state() == XIAOTAI_IDENTITY_UNREADABLE) {
        b->storage_failed = true;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_cloud_service_report_fields report = {0};
    xiaotai_err_t err = fingerprint_copy(report.fingerprint, fingerprint);
    if (err) return err;
    b->session = session;
    xiaotai_cloud_service_expiry expiry;
    err = xiaotai_cloud_service_bind_report(session, &report, ms);
    if (!err) err = xiaotai_cloud_service_bind_code(session, code, capacity, &expiry);
    if (!err) err = xiaotai_cloud_service_bind_open(session, ms, &b->reason);
    if (err) xiaotai_identity_wipe(code, capacity);
    b->phase = err ? FIRST_STOPPED : FIRST_WAITING;
    return err;
}

xiaotai_err_t first_bind_receive(first_bind_t *b, uint32_t ms)
{
    if (!b || b->phase != FIRST_WAITING) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = xiaotai_cloud_service_bind_receive(b->session, ms, &b->ref, &b->reason);
    b->phase = err ? FIRST_STOPPED : FIRST_PENDING;
    return err;
}

/* Keep the pending baseline in the service, not a second long-lived secret. */
static xiaotai_err_t candidate(first_bind_t *b, xiaotai_identity_t *out)
{
    xiaotai_cloud_service_identity grant = {0};
    xiaotai_err_t err = xiaotai_cloud_service_bind_read_identity(b->session, b->ref, &grant);
    if (!err) {
        memcpy(out->device_id, grant.device_id, sizeof out->device_id);
        memcpy(out->device_key, grant.device_key, sizeof out->device_key);
        if (!xiaotai_identity_valid(out)) err = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    xiaotai_cloud_service_identity_clear(&grant);
    return err;
}

xiaotai_err_t first_bind_save(first_bind_t *b, bool approved)
{
    if (!b || b->phase != FIRST_PENDING) return XIAOTAI_ERR_INVALID_STATE;
    b->phase = FIRST_STOPPED;
    if (!approved) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_identity_t identity = {0};
    xiaotai_err_t err = candidate(b, &identity);
    if (!err) {
        err = first_identity_install(&identity);
        if (err == XIAOTAI_ERR_INVALID_RESPONSE) err = mismatch(b);
        else if (err) b->storage_failed = true;
        else b->phase = FIRST_SAVED;
    }
    xiaotai_identity_wipe(&identity, sizeof identity);
    return err;
}

static xiaotai_err_t deliver(first_bind_t *b, uint32_t ms, bool retry)
{
    if (!b || !ms || b->delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED)
        return XIAOTAI_ERR_INVALID_STATE;
    bool pending = b->phase == FIRST_PENDING;
    if (b->phase != FIRST_SAVED && !(retry && (pending || b->phase == FIRST_SENT)))
        return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_identity_t expected = {0}, loaded = {0};
    xiaotai_err_t err = candidate(b, &expected);
    if (!err && !pending) {
        err = xiaotai_identity_get(&loaded);
        if (!err && !first_identity_equal(&loaded, &expected)) err = mismatch(b);
    }
    xiaotai_cloud_service_delivery result = XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (!err && retry) {
        xiaotai_cloud_service_identity baseline;
        memcpy(baseline.device_id, expected.device_id, sizeof baseline.device_id);
        memcpy(baseline.device_key, expected.device_key, sizeof baseline.device_key);
        err = xiaotai_cloud_service_bind_retry(b->session, b->ref, &baseline,
            pending ? XIAOTAI_CLOUD_SERVICE_SAVE_PENDING : XIAOTAI_CLOUD_SERVICE_SAVED,
            ms, &result, &b->reason);
        xiaotai_cloud_service_identity_clear(&baseline);
    } else if (!err) {
        err = xiaotai_cloud_service_bind_confirm(b->session, b->ref, ms, &result, &b->reason);
    }
    xiaotai_identity_wipe(&expected, sizeof expected);
    xiaotai_identity_wipe(&loaded, sizeof loaded);
    if (result != XIAOTAI_CLOUD_SERVICE_NOT_SENT) b->delivery = result;
    if (b->reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH) return mismatch(b);
    if (!pending && err != XIAOTAI_ERR_BUSY) b->phase = FIRST_SENT;
    return err;
}

xiaotai_err_t first_bind_confirm(first_bind_t *b, uint32_t ms) { return deliver(b, ms, false); }
xiaotai_err_t first_bind_retry(first_bind_t *b, uint32_t ms) { return deliver(b, ms, true); }

xiaotai_err_t first_bind_close(first_bind_t *b)
{
    if (!b || !b->session) return XIAOTAI_ERR_INVALID_STATE;
    b->phase = FIRST_STOPPED;
    xiaotai_identity_wipe(&b->ref, sizeof b->ref);
    xiaotai_err_t err = xiaotai_cloud_service_bind_close(b->session);
    if (!err) b->session = NULL;
    return err;
}

xiaotai_err_t first_bind_login(xiaotai_cloud_service_session *session, const char *fingerprint, uint32_t ms)
{
    xiaotai_cloud_service_login_fields login = {0};
    xiaotai_identity_t stored = {0};
    xiaotai_err_t err = fingerprint_copy(login.fingerprint, fingerprint);
    if (!err) err = xiaotai_identity_get(&stored);
    if (!err) {
        memcpy(login.identity.device_id, stored.device_id, sizeof login.identity.device_id);
        memcpy(login.identity.device_key, stored.device_key, sizeof login.identity.device_key);
        err = xiaotai_cloud_service_session_login(session, &login, ms);
    }
    xiaotai_cloud_service_identity_clear(&login.identity);
    xiaotai_identity_wipe(&stored, sizeof stored);
    return err;
}
