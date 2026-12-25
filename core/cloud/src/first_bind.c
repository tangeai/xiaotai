// SPDX-License-Identifier: MIT
#include "first_bind.h"
#include <string.h>

static xiaotai_err_t fingerprint_copy(char *out, size_t capacity, const char *in)
{
    if (!in || !*in) return XIAOTAI_ERR_INVALID_ARG;
    size_t n = strnlen(in, capacity);
    if (n == capacity) return XIAOTAI_ERR_INVALID_SIZE;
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
    if (!b->service || !b->load || !b->install || !b->hold || !b->release || b->phase != FIRST_IDLE || b->session)
        return XIAOTAI_ERR_INVALID_STATE;
    b->storage_failed = false;
    first_credentials_t stored = {0};
    xiaotai_err_t state = b->load(stored.device_id, sizeof stored.device_id,
                                  stored.device_key, sizeof stored.device_key);
    b->service->clear(&stored);
    if (state == XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    if (state != XIAOTAI_ERR_NOT_FOUND) {
        b->storage_failed = true;
        return state;
    }
    xiaotai_cloud_service_report_fields report = {0};
    xiaotai_err_t err = fingerprint_copy(report.fingerprint, sizeof report.fingerprint, fingerprint);
    if (err) return err;
    xiaotai_cloud_service_expiry expiry = {0};
    b->expiry = expiry;
    err = b->service->report(session, &report, ms);
    /* BUSY can mean a reusable report or a different owner's live session.
     * Only a successful report or opening the cached grant transfers ownership. */
    bool cached = err == XIAOTAI_ERR_BUSY;
    if (!err) b->session = session;
    if (!err || cached) err = b->service->code(session, code, capacity, &expiry);
    if (!err) {
        err = b->service->open(session, ms, &b->reason);
        if (!err) {
            b->session = session;
            b->expiry = expiry;
        } else if (cached && err == XIAOTAI_ERR_INVALID_STATE) {
            err = XIAOTAI_ERR_BUSY;
        }
    }
    if (err) {
        memset(code, 0, capacity);
        b->expiry = (xiaotai_cloud_service_expiry){0};
    }
    b->phase = err ? FIRST_STOPPED : FIRST_WAITING;
    return err;
}

xiaotai_err_t first_bind_receive(first_bind_t *b, uint32_t ms)
{
    if (!b || b->phase != FIRST_WAITING) return XIAOTAI_ERR_INVALID_STATE;
    if (!ms) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = b->service->receive(b->session, ms, &b->ref, &b->reason);
    if (err != XIAOTAI_ERR_BUSY) b->phase = err ? FIRST_STOPPED : FIRST_PENDING;
    return err;
}

xiaotai_err_t first_bind_save(first_bind_t *b, bool approved)
{
    if (!b || b->phase != FIRST_PENDING) return XIAOTAI_ERR_INVALID_STATE;
    b->phase = FIRST_STOPPED;
    if (!approved) return XIAOTAI_ERR_INVALID_STATE;
    /* A logical grant is delivered once. A second receive cannot consume a
     * frame or reconnect. The service returns any latched reason first,
     * otherwise INVALID_STATE for the already delivered grant. Validate
     * the original reference separately before trusting that result. */
    first_ref_t unused = {0};
    first_reason_t reason = XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    xiaotai_err_t status = b->service->receive(b->session, 1, &unused, &reason);
    if (reason != XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE) {
        b->reason = reason;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (status != XIAOTAI_ERR_INVALID_STATE) {
        if (status == XIAOTAI_ERR_BUSY) b->phase = FIRST_PENDING;
        return status ? status : XIAOTAI_ERR_INVALID_RESPONSE;
    }
    first_credentials_t identity = {0};
    xiaotai_err_t err = b->service->read(b->session, b->ref, &identity);
    if (!err) {
        err = b->install(identity.device_id, identity.device_key);
        if (err == XIAOTAI_ERR_INVALID_RESPONSE) err = mismatch(b);
        else if (err == XIAOTAI_ERR_BUSY) b->phase = FIRST_PENDING;
        else if (err) b->storage_failed = true;
        else b->phase = FIRST_SAVED;
    }
    b->service->clear(&identity);
    return err;
}

static xiaotai_err_t deliver(first_bind_t *b, uint32_t ms, bool retry)
{
    if (!ms) return XIAOTAI_ERR_INVALID_ARG;
    if (!b || b->delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED)
        return XIAOTAI_ERR_INVALID_STATE;
    bool pending = b->phase == FIRST_PENDING;
    if (b->phase != FIRST_SAVED && !(retry && (pending || b->phase == FIRST_SENT)))
        return XIAOTAI_ERR_INVALID_STATE;

    b->reason = XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    first_credentials_t expected = {0};
    xiaotai_err_t err = b->service->read(b->session, b->ref, &expected);
    if (!err && !pending) {
        err = b->hold(expected.device_id, expected.device_key);
        if (err == XIAOTAI_ERR_INVALID_RESPONSE) err = mismatch(b);
    }
    if (err) {
        b->service->clear(&expected);
        b->phase = FIRST_STOPPED;
        return err;
    }
    first_delivery_t result = XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (retry) {
        err = b->service->retry(b->session, b->ref, &expected,
            pending ? XIAOTAI_CLOUD_SERVICE_SAVE_PENDING : XIAOTAI_CLOUD_SERVICE_SAVED,
            ms, &result, &b->reason);
    } else {
        err = b->service->confirm(b->session, b->ref, ms, &result, &b->reason);
    }
    b->service->clear(&expected);
    if (!pending) b->release();
    if (result != XIAOTAI_CLOUD_SERVICE_NOT_SENT) b->delivery = result;
    if (b->reason != XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE || err == XIAOTAI_ERR_INVALID_RESPONSE ||
        err == XIAOTAI_ERR_INVALID_STATE || err == XIAOTAI_ERR_INVALID_ARG) {
        b->phase = FIRST_STOPPED;
    } else if (!pending && result != XIAOTAI_CLOUD_SERVICE_NOT_SENT) {
        b->phase = FIRST_SENT;
    }
    return err;
}

xiaotai_err_t first_bind_confirm(first_bind_t *b, uint32_t ms) { return deliver(b, ms, false); }
xiaotai_err_t first_bind_retry(first_bind_t *b, uint32_t ms) { return deliver(b, ms, true); }

xiaotai_err_t first_bind_close(first_bind_t *b)
{
    if (!b || !b->service || !b->session) return XIAOTAI_ERR_INVALID_STATE;
    b->phase = FIRST_STOPPED;
    b->ref = (first_ref_t){0};
    xiaotai_err_t err = b->service->close(b->session);
    if (!err) b->session = NULL;
    return err;
}

xiaotai_err_t first_bind_login(first_bind_t *b, first_session_t *session, const char *fingerprint, uint32_t ms)
{
    if (!b || !session || !b->service || !b->load || b->session || b->phase != FIRST_IDLE)
        return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_cloud_service_login_fields login = {0};
    xiaotai_err_t err = fingerprint_copy(login.fingerprint, sizeof login.fingerprint, fingerprint);
    if (!err) err = b->load(login.identity.device_id, sizeof login.identity.device_id,
                            login.identity.device_key, sizeof login.identity.device_key);
    if (!err) err = b->service->login(session, &login, ms);
    b->service->clear(&login.identity);
    return err;
}
