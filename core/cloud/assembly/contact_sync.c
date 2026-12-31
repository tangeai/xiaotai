// SPDX-License-Identifier: MIT
#include "online_runtime.h"
#include "../../live/feature_defaults.h"

typedef struct {
    /* Protected by cloud_coord_lock. A sync acknowledges only requests seen before the fetch. */
    uint32_t requested;
    uint32_t completed;
    uint32_t retry_count;
    int64_t next_retry_us;
    uint32_t retry_base_ms;
} cloud_contacts_t;
static cloud_contacts_t cloud_contacts;

/* Owned by the online worker, including session transitions (or after
 * join). Never retain the legacy credentials from the provider stats. */
typedef struct {
    xiaotai_cloud_service_contact *items;
    xiaotai_cloud_service_wechat_entry *routes;
    size_t count, route_count, skipped, dropped;
    uint64_t online, refresh;
    int64_t commit_due_us;
    uint32_t requested;
    unsigned retries;
} contact_book_t;
static contact_book_t pending;
enum { COMMIT_RETRY_LIMIT = 3 };

static void release_book(void)
{
    if (pending.routes) {
        cloud_business.wipe(pending.routes, LIVE_START_CONTACTS_CAP * sizeof *pending.routes);
        xiaotai_mem_free(pending.routes);
    }
    if (pending.items) {
        cloud_business.wipe(pending.items, LIVE_START_CONTACTS_CAP * sizeof *pending.items);
        xiaotai_mem_free(pending.items);
    }
    pending = (contact_book_t){.items = NULL};
}

void cloud_contacts_session_locked(bool connected)
{
    /* Even a reconnect reusing the same generation invalidates the ticket. */
    release_book();
    if (connected) ++cloud_contacts.requested;
    else cloud_contacts.completed = cloud_contacts.requested;
    cloud_contacts.retry_count = 0U;
    cloud_contacts.next_retry_us = 0;
}

bool cloud_contacts_due_locked(int64_t *next_us)
{
    /* A newer hint marks another GET dirty without shortening commit backoff. */
    *next_us = pending.commit_due_us ? pending.commit_due_us : cloud_contacts.next_retry_us;
    return cloud_contacts.requested != cloud_contacts.completed;
}

static uint32_t contacts_retry_delay_ms(uint32_t attempt)
{
    cloud_coord_lock();
    const uint32_t base = cloud_contacts.retry_base_ms ? cloud_contacts.retry_base_ms : LIVE_START_CONTACTS_RETRY_BASE_MS;
    cloud_coord_unlock();
    const unsigned shift = attempt > 5U ? 5U : (unsigned)attempt;
    const uint64_t scaled = (uint64_t)base << shift;
    const uint64_t cap = base > LIVE_START_CONTACTS_RETRY_MAX_MS ? (uint64_t)base : (uint64_t)LIVE_START_CONTACTS_RETRY_MAX_MS;
    return (uint32_t)(scaled > cap ? cap : scaled);
}

static bool contacts_link_locked(void)
{
    return cloud_link.net_up && cloud_link.net_gen == cloud_link.session_net_gen && cloud_link.active &&
           !cloud_link.stop_pending && !cloud_worker.stop && !cloud_reset_pending_locked() &&
           !cloud_binding_snapshot_locked().rebinding && cloud_link.identity_gen == xiaotai_identity_generation();
}

static xiaotai_err_t fetch_book(xiaotai_cloud_service_session *session, uint64_t online, uint32_t requested)
{
    pending.online = online;
    pending.requested = requested;
    pending.refresh = cloud_business.begin_contacts(online);
    if (!pending.refresh) return XIAOTAI_ERR_INVALID_STATE;
    /* With no call route the service has no address book. Complete the
     * ticket with an empty snapshot instead of retrying NOT_SUPPORTED. */
    if (!CORE_ANY_CALL) return XIAOTAI_OK;
    pending.items = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof *pending.items);
    if (!pending.items) return XIAOTAI_ERR_NO_MEM;

    xiaotai_cloud_service_contact_stats stats = {.count = 0};
    const xiaotai_err_t err =
        xiaotai_cloud_service_contacts(session, pending.items, LIVE_START_CONTACTS_CAP, &stats);
    cloud_business.wipe(&stats.first_wechat, sizeof stats.first_wechat);
    pending.count = stats.count;
    pending.skipped = stats.skipped;
    pending.dropped = stats.dropped;
#if XIAOTAI_FEATURE_WECHAT
    if (err || !stats.wechat) return err;

    pending.routes = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof *pending.routes);
    if (!pending.routes) return XIAOTAI_ERR_NO_MEM;
    while (pending.route_count < LIVE_START_CONTACTS_CAP) {
        const size_t i = pending.route_count;
        const xiaotai_err_t read =
            xiaotai_cloud_service_wechat_contact_get(session, (uint16_t)i, &pending.routes[i]);
        if (read == XIAOTAI_ERR_NOT_FOUND) break;
        if (read) return read;
        ++pending.route_count;
    }
#endif
    return err;
}

/* The GET already rotated the route cache. Retry this exact pair on the
 * worker's existing deadline, without sleeping or issuing another GET.
 * The worker drains revocations and reconnects before servicing deadlines. */
static bool defer_commit(xiaotai_err_t err)
{
    if (pending.retries >= COMMIT_RETRY_LIMIT ||
        (err != XIAOTAI_ERR_BUSY && err != XIAOTAI_ERR_TIMEOUT && err != XIAOTAI_ERR_NO_MEM)) return false;
    const uint32_t delay_ms = LIVE_START_BUSY_RETRY_MS << pending.retries;
    ++pending.retries;
    pending.commit_due_us = xiaotai_time_us() + (int64_t)delay_ms * 1000LL;
    return true;
}

xiaotai_err_t cloud_sync_contacts(xiaotai_cloud_service_session *session)
{
    cloud_coord_lock();
    const uint64_t online = contacts_link_locked() ? cloud_link.gen : 0U;
    const uint32_t requested = cloud_contacts.requested;
    const bool awaiting_snapshot = online && cloud_link.net_refresh_due_us;
    cloud_coord_unlock();
    if (awaiting_snapshot) return XIAOTAI_ERR_BUSY;

    xiaotai_err_t cerr = pending.refresh ? XIAOTAI_OK : fetch_book(session, online, requested);
    const bool provider_busy = cerr == XIAOTAI_ERR_BUSY;
    if (!cerr) {
        cloud_coord_lock();
        const bool current = pending.online && contacts_link_locked() && cloud_link.gen == pending.online &&
                             !cloud_link.revoked_login && !cloud_link.notice_count && !cloud_link.profile_dirty;
        cloud_coord_unlock();
        /* The business lock validates the original ticket, including
         * disconnect/rearm and independent book replacement during backoff. */
        cerr = current ? cloud_business.commit_contacts(pending.refresh, pending.items, pending.count,
                                                       pending.routes, pending.route_count)
                       : XIAOTAI_ERR_INVALID_STATE;
        if (cerr && defer_commit(cerr)) return cerr;
    }

    if (cerr == XIAOTAI_OK) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
        (void)xiaotai_ui_snapshot(&snap);
        cloud_coord_lock();
        cloud_contacts.completed = pending.requested;
        cloud_contacts.retry_count = 0U;
        cloud_contacts.next_retry_us = 0;
        cloud_coord_unlock();
        XIAOTAI_LOGI(TAG,
                     "cloud online stage=contacts ok gen=%llu devices=%u wechat=%u count=%u skipped=%u dropped=%u",
                     (unsigned long long)snap.contacts_generation, (unsigned)snap.device_count,
                     (unsigned)snap.wechat_count, (unsigned)pending.count,
                     (unsigned)pending.skipped, (unsigned)pending.dropped);
    }
    release_book();
    if (cerr == XIAOTAI_OK) return cerr;
    if (cerr == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) {
        cloud_revoke_login(online);
        return cerr;
    }

    cloud_coord_lock();
    const uint32_t attempt = cloud_contacts.retry_count;
    const uint32_t next_attempt = attempt < UINT32_MAX ? attempt + 1U : attempt;
    cloud_coord_unlock();
    /* Exhausted commits fall back to dirty GET backoff. Only contention
     * while reading the provider keeps the original short retry. */
    const uint32_t delay_ms = provider_busy ? LIVE_START_BUSY_RETRY_MS : contacts_retry_delay_ms(attempt);
    const int64_t next_us = xiaotai_time_us() + (int64_t)delay_ms * 1000LL;
    cloud_coord_lock();
    cloud_contacts.retry_count = next_attempt;
    cloud_contacts.next_retry_us = next_us;
    cloud_coord_unlock();
    XIAOTAI_LOGW(TAG, "cloud online stage=contacts failed: err=%d attempt=%lu retry_ms=%lu",
                 (int)cerr, (unsigned long)next_attempt, (unsigned long)delay_ms);
    return cerr;
}

static xiaotai_err_t request_contacts_refresh(uint64_t generation)
{
    cloud_coord_lock();
    const bool active = contacts_link_locked() && (!generation || generation == cloud_link.gen);
    if (active) {
        ++cloud_contacts.requested;
        cloud_contacts.next_retry_us = 0;
    }
    cloud_coord_unlock();
    if (active) cloud_wake_worker();
    return active ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t cloud_live_contacts_refresh_bridge(void *ctx)
{
    (void)ctx;
    return request_contacts_refresh(0U);
}

void cloud_on_contacts_updated(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    xiaotai_cloud_service_contacts_updated update;
    if (!event || !event->data || event->size != sizeof update) return;
    memcpy(&update, event->data, sizeof update);
#if !XIAOTAI_FEATURE_WECHAT
    if (update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_WECHAT) return;
#endif
    if (update.online_generation && cloud_business.online())
        (void)request_contacts_refresh(update.online_generation);
}

void xiaotai_live_start_set_contacts_retry_base_ms(uint32_t base_ms)
{
    cloud_coord_lock();
    cloud_contacts.retry_base_ms = base_ms;
    cloud_coord_unlock();
}
