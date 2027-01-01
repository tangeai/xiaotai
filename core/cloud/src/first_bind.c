// SPDX-License-Identifier: MIT
#include "first_bind.h"
#include "xiaotai/port/os.h"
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
    b->signing_generation = b->rebind_generation ? b->rebind_generation() : 0;
    first_credentials_t stored = {.device_id = ""};
    xiaotai_err_t state = b->load(stored.device_id, sizeof stored.device_id,
                                  stored.device_key, sizeof stored.device_key);
    if (state != XIAOTAI_OK && state != XIAOTAI_ERR_NOT_FOUND) {
        b->service->clear(&stored);
        b->storage_failed = true;
        return state;
    }
    xiaotai_cloud_service_report_fields report = {.fingerprint = ""};
    xiaotai_err_t err = fingerprint_copy(report.fingerprint, sizeof report.fingerprint, fingerprint);
    if (err || (state == XIAOTAI_OK) != (b->signing_generation != 0) ||
        (b->signing_generation && (!b->replace || !b->identity_generation || !b->service->rebind ||
                                   !b->service->read_rebind || b->rebind_generation() != b->signing_generation))) {
        b->service->clear(&stored);
        return err ? err : XIAOTAI_ERR_INVALID_STATE;
    }
    if (state == XIAOTAI_OK) report.identity = &stored;
    xiaotai_cloud_service_expiry expiry = {.known = false};
    b->expiry = expiry;
    err = b->signing_generation ? b->service->rebind(session, &report, b->signing_generation, ms)
                                : b->service->report(session, &report, ms);
    b->service->clear(&stored);
    /* BUSY can mean a reusable report or a different owner's live session.
     * Only a successful report or opening the cached grant transfers ownership. */
    bool cached = err == XIAOTAI_ERR_BUSY;
    if (!err) b->session = session;
    const int64_t read_us = xiaotai_time_us();
    if (!err || cached) err = b->service->code(session, code, capacity, &expiry);
    if (!err) {
        err = b->service->open(session, ms, &b->reason);
        if (!err) {
            b->session = session;
            b->expiry = expiry;
            if (expiry.known) b->code_deadline_us = read_us + (int64_t)expiry.remaining_ms * 1000;
        } else if (cached && err == XIAOTAI_ERR_INVALID_STATE) {
            err = XIAOTAI_ERR_BUSY;
        }
    }
    if (err) {
        memset(code, 0, capacity);
        b->expiry = (xiaotai_cloud_service_expiry){.known = false};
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

static xiaotai_err_t read_grant(first_bind_t *b, first_credentials_t *identity, bool *replace)
{
    if (!b->signing_generation) return b->service->read(b->session, b->ref, identity);
    const uint32_t current = b->rebind_generation();
    if (current != b->signing_generation) return XIAOTAI_ERR_INVALID_STATE;
    return b->service->read_rebind(b->session, b->ref, current, identity, replace);
}

static xiaotai_err_t save_grant(first_bind_t *b, const first_credentials_t *id, bool replace)
{
    if (!b->signing_generation) return b->install(id->device_id, id->device_key);
    uint32_t expected = b->signing_generation;
    xiaotai_err_t err;
    if (replace) {
        err = b->replace(expected, id->device_id, id->device_key);
        /* Exactly the authorised replacement may advance the identity. */
        if (++expected == 0) ++expected;
    } else {
        err = b->hold(id->device_id, id->device_key);
        if (!err) b->release();
    }
    if (err) return err;
    if (b->identity_generation() != expected) return XIAOTAI_ERR_INVALID_STATE;
    b->saved_generation = expected;
    return XIAOTAI_OK;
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
    first_ref_t unused = {.opaque = {0}};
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
    first_credentials_t identity = {.device_id = ""};
    bool replace = false;
    xiaotai_err_t err = read_grant(b, &identity, &replace);
    if (err == XIAOTAI_ERR_INVALID_RESPONSE && b->signing_generation) {
        /* A conflict may have latched after the first status check. */
        (void)b->service->receive(b->session, 1, &unused, &b->reason);
    }
    if (!err) {
        err = save_grant(b, &identity, replace);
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
    first_credentials_t expected = {.device_id = ""};
    bool replace = false;
    /* SAVED rebinds may have advanced the identity. Pin the durable pair
     * for delivery instead of re-reading a grant under the old generation. */
    xiaotai_err_t err = b->signing_generation && !pending
        ? b->load(expected.device_id, sizeof expected.device_id, expected.device_key, sizeof expected.device_key)
        : read_grant(b, &expected, &replace);
    if (!err && !pending) {
        err = b->hold(expected.device_id, expected.device_key);
        if (!err && b->signing_generation && b->identity_generation() != b->saved_generation) {
            b->release();
            err = XIAOTAI_ERR_INVALID_STATE;
        }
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
    b->ref = (first_ref_t){.opaque = {0}};
    xiaotai_err_t err = b->service->close(b->session);
    if (!err) b->session = NULL;
    return err;
}

xiaotai_err_t first_bind_login(first_bind_t *b, first_session_t *session, const char *fingerprint, uint32_t ms)
{
    if (!b || !session || !b->service || !b->load || b->session || b->phase != FIRST_IDLE)
        return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_cloud_service_login_fields login = {.fingerprint = ""};
    xiaotai_err_t err = fingerprint_copy(login.fingerprint, sizeof login.fingerprint, fingerprint);
    if (!err) err = b->load(login.identity.device_id, sizeof login.identity.device_id,
                            login.identity.device_key, sizeof login.identity.device_key);
    if (!err) err = b->service->login(session, &login, ms);
    b->service->clear(&login.identity);
    return err;
}
