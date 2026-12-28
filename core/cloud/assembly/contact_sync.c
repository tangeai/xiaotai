// SPDX-License-Identifier: MIT
#include "online_runtime.h"

typedef struct {
    /* Protected by cloud_coord_lock. A sync acknowledges only requests seen before the fetch. */
    uint32_t requested;
    uint32_t completed;
    uint32_t retry_count;
    int64_t next_retry_us;
    uint32_t retry_base_ms;
} cloud_contacts_t;
static cloud_contacts_t cloud_contacts;

void cloud_contacts_session_locked(bool connected)
{
    if (connected) ++cloud_contacts.requested;
    else cloud_contacts.completed = cloud_contacts.requested;
    cloud_contacts.retry_count = 0U;
    cloud_contacts.next_retry_us = 0;
}

bool cloud_contacts_due_locked(int64_t *next_us)
{
    *next_us = cloud_contacts.next_retry_us;
    return cloud_contacts.requested != cloud_contacts.completed;
}

static uint32_t contacts_retry_delay_ms(xiaotai_err_t err, uint32_t attempt)
{
    if (err == XIAOTAI_ERR_BUSY) return LIVE_START_BUSY_RETRY_MS;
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
           !cloud_link.stop_pending && !cloud_worker.stop && !cloud_reset_pending_locked();
}

xiaotai_err_t cloud_sync_contacts(xiaotai_cloud_service_session *session)
{
    cloud_coord_lock();
    const uint64_t online = contacts_link_locked() ? cloud_link.gen : 0U;
    const uint32_t requested = cloud_contacts.requested;
    const bool awaiting_snapshot = online && cloud_link.net_refresh_due_us;
    cloud_coord_unlock();
    /* Keep the book dirty. The owner wakes us after applying the real link state. */
    if (awaiting_snapshot) return XIAOTAI_ERR_BUSY;
    const uint64_t refresh = cloud_business.begin_contacts(online);
    xiaotai_cloud_service_contact *items = NULL;
    if (refresh) items = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof(*items));
    xiaotai_cloud_service_contact_stats stats = {0};
    xiaotai_err_t cerr = items ? xiaotai_cloud_service_contacts(session, items, LIVE_START_CONTACTS_CAP, &stats)
                               : (refresh ? XIAOTAI_ERR_NO_MEM : XIAOTAI_ERR_INVALID_STATE);
    /* Wipe legacy wx_* credentials immediately before crossing into L2 and on every return/OOM path. */
    cloud_business.wipe(&stats.first_wechat, sizeof stats.first_wechat);
    stats.has_first_wechat = false;

    xiaotai_cloud_service_wechat_entry *wx = NULL;
    size_t wx_count = 0U;
    if (cerr == XIAOTAI_OK && stats.wechat > 0U) {
        wx = (xiaotai_cloud_service_wechat_entry *)xiaotai_mem_calloc(
            XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof(*wx));
        if (!wx) {
            cerr = XIAOTAI_ERR_NO_MEM;
        } else {
            while (wx_count < LIVE_START_CONTACTS_CAP) {
                const xiaotai_err_t werr =
                    xiaotai_cloud_service_wechat_contact_get(session, (uint16_t)wx_count, &wx[wx_count]);
                if (werr == XIAOTAI_ERR_NOT_FOUND) break;
                if (werr != XIAOTAI_OK) {
                    /* The next refresh replaces the cache. Do not publish
                     * or keep references from this partial read. */
                    cerr = werr;
                    break;
                }
                ++wx_count;
            }
        }
    }
    if (cerr == XIAOTAI_OK) {
        /* Prefilter here; commit validates the ticket under the business lock. */
        cloud_coord_lock();
        const bool current = contacts_link_locked() && cloud_link.gen == online;
        cloud_coord_unlock();
        cerr = current ? cloud_business.commit_contacts(refresh, items, stats.count, wx, wx_count)
                       : XIAOTAI_ERR_INVALID_STATE;
    }
    if (wx) {
        cloud_business.wipe(wx, LIVE_START_CONTACTS_CAP * sizeof *wx);
        xiaotai_mem_free(wx);
    }
    if (items) {
        cloud_business.wipe(items, LIVE_START_CONTACTS_CAP * sizeof *items);
        xiaotai_mem_free(items);
    }
    if (cerr == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) {
        cloud_revoke_login(online);
        return cerr;
    }
    cloud_business.wipe(&stats.first_wechat, sizeof stats.first_wechat);

    if (cerr == XIAOTAI_OK) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
        (void)xiaotai_ui_snapshot(&snap);
        cloud_coord_lock();
        cloud_contacts.completed = requested;
        cloud_contacts.retry_count = 0U;
        cloud_contacts.next_retry_us = 0;
        cloud_coord_unlock();
        XIAOTAI_LOGI(TAG,
                     "cloud online stage=contacts ok gen=%llu devices=%u wechat=%u count=%u skipped=%u dropped=%u",
                     (unsigned long long)snap.contacts_generation, (unsigned)snap.device_count,
                     (unsigned)snap.wechat_count, (unsigned)stats.count, (unsigned)stats.skipped,
                     (unsigned)stats.dropped);
        return XIAOTAI_OK;
    }

    cloud_coord_lock();
    const uint32_t attempt = cloud_contacts.retry_count;
    const uint32_t next_attempt = attempt < UINT32_MAX ? attempt + 1U : attempt;
    cloud_coord_unlock();
    const uint32_t delay_ms = contacts_retry_delay_ms(cerr, attempt);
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
    if (update.online_generation && cloud_business.online())
        (void)request_contacts_refresh(update.online_generation);
}

void xiaotai_live_start_set_contacts_retry_base_ms(uint32_t base_ms)
{
    cloud_coord_lock();
    cloud_contacts.retry_base_ms = base_ms;
    cloud_coord_unlock();
}
