// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_ota.h"
#include <string.h>

#if defined(XIAOTAI_CLOUD_OTA) && XIAOTAI_CLOUD_OTA
#include "cloud_ota_internal.h"

/* The gate lock never spans a callback, HTTP operation or wait. OTA_REQUEST
 * pins the login, OTA_CONTROL serializes cancellation, and the regular
 * session gate still admits heartbeats during a transfer. */
typedef struct CloudOta {
    uint64_t generation;
    bool active, cancelled, in_chunk;
    unsigned pins;
    xiaotai_signal_t unpinned, chunk_done;
    xiaotai_http_t *http;
    OtaOffer *pending;
} Control;

static void lock(Session *s)
{
    (void)xiaotai_mutex_lock(&s->gate_mutex, XIAOTAI_WAIT_FOREVER);
}

static void unlock(Session *s) { xiaotai_mutex_unlock(&s->gate_mutex); }

static void free_control(Control *c)
{
    xiaotai_signal_deinit(&c->chunk_done);
    xiaotai_signal_deinit(&c->unpinned);
    xiaotai_mem_free(c);
}

static Control *create_control(void)
{
    Control *c = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *c);
    if (!c) return NULL;
    if (!xiaotai_signal_init(&c->unpinned)) {
        if (!xiaotai_signal_init(&c->chunk_done)) return c;
        xiaotai_signal_deinit(&c->unpinned);
    }
    xiaotai_mem_free(c);
    return NULL;
}

static void discard(OtaOffer *offer)
{
    if (offer) {
        erase(offer, sizeof *offer);
        xiaotai_mem_free(offer);
    }
}

/* Exclusive admission: neither request nor cancellation can be using s. */
void cloud_ota_reset(Session *s, bool destroying)
{
    Control *c = s->ota;
    if (!c) return;
    discard(c->pending);
    c->pending = NULL;
    c->cancelled = false;
    if (destroying) {
        free_control(c);
        s->ota = NULL;
    }
}

static OtaResult enter(Session *s, enum admission mode)
{
    xiaotai_err_t err = cloud_enter(s, mode);
    if (err == XIAOTAI_ERR_NO_MEM) return XIAOTAI_CLOUD_OTA_NO_MEM;
    if (err) return err == XIAOTAI_ERR_BUSY ? XIAOTAI_CLOUD_OTA_BUSY : XIAOTAI_CLOUD_OTA_INVALID_STATE;
    lock(s);
    if (s->ota) return XIAOTAI_CLOUD_OTA_OK;
    unlock(s);
    Control *new_control = create_control();
    if (!new_control) {
        cloud_leave(s, mode, XIAOTAI_ERR_NO_MEM);
        return XIAOTAI_CLOUD_OTA_NO_MEM;
    }
    lock(s);
    if (!s->ota) s->ota = new_control;
    else {
        unlock(s);
        free_control(new_control);
        lock(s);
    }
    return XIAOTAI_CLOUD_OTA_OK;
}

static bool closed(Session *s)
{
    return s->ota->cancelled || (atomic_load(&s->gate) & DRAINING);
}

bool cloud_ota_cancelled(void *ctx)
{
    Session *s = ctx;
    lock(s);
    const bool cancelled = closed(s);
    unlock(s);
    return cancelled;
}

bool cloud_ota_attach(Session *s, xiaotai_http_t *http)
{
    lock(s);
    const bool admitted = !closed(s);
    if (admitted) s->ota->http = http;
    unlock(s);
    return admitted;
}

void cloud_ota_detach(Session *s)
{
    lock(s);
    s->ota->http = NULL;
    while (s->ota->pins) {
        unlock(s);
        (void)xiaotai_signal_take(&s->ota->unpinned, XIAOTAI_WAIT_FOREVER);
        lock(s);
    }
    unlock(s);
}

/* Called with the state lock held, returns unlocked. A cancel may need
 * to enter the HTTP client while the transfer is returning from it. */
static void interrupt(Session *s, bool wait_chunk)
{
    Control *c = s->ota;
    c->cancelled = true;
    xiaotai_http_t *http = c->http;
    if (http) ++c->pins;
    OtaOffer *pending = c->pending;
    c->pending = NULL;
    unlock(s);
    discard(pending);
    if (http) xiaotai_http_cancel(http);
    lock(s);
    if (http && !--c->pins && !c->http) xiaotai_signal_give(&c->unpinned);
    while (wait_chunk && c->in_chunk) {
        unlock(s);
        (void)xiaotai_signal_take(&c->chunk_done, XIAOTAI_WAIT_FOREVER);
        lock(s);
    }
    unlock(s);
}

void cloud_ota_drain(Session *s)
{
    lock(s);
    if (s->ota && s->ota->active) interrupt(s, false);
    else unlock(s);
}

OtaResult xiaotai_cloud_ota_cancel(Session *s, uint64_t generation)
{
    if (!s || !generation) return XIAOTAI_CLOUD_OTA_INVALID_ARG;
    OtaResult result = enter(s, OTA_CONTROL);
    if (result) return result;
    Control *c = s->ota;
    if ((!c->active && generation > c->generation) ||
        (generation == c->generation && (c->active || c->pending || c->cancelled))) {
        c->generation = generation;
        interrupt(s, true);
    } else {
        result = XIAOTAI_CLOUD_OTA_INVALID_STATE;
        unlock(s);
    }
    cloud_leave(s, OTA_CONTROL, XIAOTAI_OK);
    return result;
}

OtaResult cloud_ota_deliver(OtaTransfer *t, uint32_t offset, const uint8_t *data, uint32_t bytes)
{
    Session *s = t->session;
    lock(s);
    if (closed(s) || !left_ms(t->deadline)) {
        OtaResult result = closed(s) ? XIAOTAI_CLOUD_OTA_CANCELLED : XIAOTAI_CLOUD_OTA_TIMEOUT;
        unlock(s);
        return result;
    }
    s->ota->in_chunk = true;
    unlock(s);
    xiaotai_err_t err = t->chunk(t->ctx, offset, data, bytes);
    lock(s);
    s->ota->in_chunk = false;
    if (s->ota->cancelled) xiaotai_signal_give(&s->ota->chunk_done);
    unlock(s);
    return err ? XIAOTAI_CLOUD_OTA_SINK_FAILED : XIAOTAI_CLOUD_OTA_OK;
}

static OtaResult run(OtaTransfer *t, OtaCandidate *out)
{
    Session *s = t->session;
    OtaResult result = t->offer ? cloud_ota_request(t) : XIAOTAI_CLOUD_OTA_NO_MEM;
    lock(s);
    Control *c = s->ota;
    if (closed(s)) result = XIAOTAI_CLOUD_OTA_CANCELLED;
    else if (!left_ms(t->deadline)) result = XIAOTAI_CLOUD_OTA_TIMEOUT;
    if (out && result == XIAOTAI_CLOUD_OTA_AVAILABLE) {
        OtaCandidate *candidate = &t->offer->snapshot;
        candidate->generation = c->generation;
        candidate->ref.opaque[0] = s->serial;
        /* Generations never repeat even across re-login. */
        candidate->ref.opaque[1] = c->generation;
        *out = *candidate;
        c->pending = t->offer;
        t->offer = NULL;
    }
    c->active = false;
    unlock(s);
    discard(t->offer);
    cloud_leave(s, OTA_REQUEST, XIAOTAI_OK);
    return result;
}

OtaResult xiaotai_cloud_ota_query(Session *s, uint64_t generation, const OtaQuery *in, uint32_t ms, OtaCandidate *out)
{
    if (out) memset(out, 0, sizeof *out);
    if (!s || !generation || !out || !ms || ms > 600000U || cloud_ota_validate(in))
        return XIAOTAI_CLOUD_OTA_INVALID_ARG;
    OtaTransfer t = {.session = s, .deadline = after_ms(ms)};
    OtaResult result = enter(s, OTA_REQUEST);
    if (result) return result;
    Control *c = s->ota;
    if (generation <= c->generation) {
        result = generation == c->generation && c->cancelled
                 ? XIAOTAI_CLOUD_OTA_CANCELLED : XIAOTAI_CLOUD_OTA_INVALID_STATE;
        unlock(s);
        cloud_leave(s, OTA_REQUEST, XIAOTAI_OK);
        return result;
    }
    c->generation = generation;
    c->active = true;
    c->cancelled = false;
    OtaOffer *old = c->pending;
    c->pending = NULL;
    unlock(s);
    discard(old);
    t.offer = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *t.offer);
    if (t.offer) t.offer->input = *in;
    return run(&t, out);
}

static OtaResult check_offer(const Session *s, const OtaCandidate *in)
{
    const Control *c = s->ota;
    if (in->generation != c->generation || in->ref.opaque[0] != s->serial ||
        in->ref.opaque[1] != c->generation) return XIAOTAI_CLOUD_OTA_INVALID_STATE;
    if (c->cancelled) return XIAOTAI_CLOUD_OTA_CANCELLED;
    if (!c->pending) return XIAOTAI_CLOUD_OTA_INVALID_STATE;
    const OtaCandidate *p = &c->pending->snapshot;
    if (p->build_number != in->build_number || p->image_bytes != in->image_bytes ||
        memcmp(p->firmware_version, in->firmware_version, sizeof p->firmware_version) ||
        memcmp(p->sha256, in->sha256, sizeof p->sha256)) return XIAOTAI_CLOUD_OTA_MISMATCH;
    return XIAOTAI_CLOUD_OTA_OK;
}

OtaResult xiaotai_cloud_ota_download(Session *s, const OtaCandidate *candidate,
                                     xiaotai_cloud_ota_chunk_fn chunk, void *ctx, uint32_t ms)
{
    if (!s || !candidate || !candidate->generation || !chunk || !ms || ms > 600000U)
        return XIAOTAI_CLOUD_OTA_INVALID_ARG;
    OtaTransfer t = {.session = s, .deadline = after_ms(ms), .chunk = chunk, .ctx = ctx};
    OtaResult result = enter(s, OTA_REQUEST);
    if (result) return result;
    Control *c = s->ota;
    result = check_offer(s, candidate);
    if (result) {
        unlock(s);
        cloud_leave(s, OTA_REQUEST, XIAOTAI_OK);
        return result;
    }
    c->active = true;
    t.offer = c->pending;
    c->pending = NULL;
    unlock(s);
    return run(&t, NULL);
}
#else
/* Unselected builds have no dependency on active HTTP cancellation or an
 * incremental digest backend. */
xiaotai_cloud_ota_result xiaotai_cloud_ota_query(xiaotai_cloud_service_session *s, uint64_t generation,
    const xiaotai_cloud_ota_query_fields *in, uint32_t ms, xiaotai_cloud_ota_candidate *out)
{
    if (out) memset(out, 0, sizeof *out);
    return s && generation && in && ms && ms <= 600000U && out ?
        XIAOTAI_CLOUD_OTA_NOT_SUPPORTED : XIAOTAI_CLOUD_OTA_INVALID_ARG;
}
xiaotai_cloud_ota_result xiaotai_cloud_ota_download(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_ota_candidate *in, xiaotai_cloud_ota_chunk_fn chunk, void *ctx, uint32_t ms)
{
    (void)ctx;
    return s && in && in->generation && chunk && ms && ms <= 600000U ?
        XIAOTAI_CLOUD_OTA_NOT_SUPPORTED : XIAOTAI_CLOUD_OTA_INVALID_ARG;
}
xiaotai_cloud_ota_result xiaotai_cloud_ota_cancel(xiaotai_cloud_service_session *s, uint64_t generation)
{
    return s && generation ? XIAOTAI_CLOUD_OTA_NOT_SUPPORTED : XIAOTAI_CLOUD_OTA_INVALID_ARG;
}
#endif
