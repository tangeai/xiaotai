// SPDX-License-Identifier: MIT
#include "online_runtime.h"

cloud_worker_t cloud_worker;

void cloud_online_worker(void *arg)
{
    xiaotai_cloud_service_session *session = (xiaotai_cloud_service_session *)arg;
    int64_t bind_clock_gen = -1;
    for (;;) {
        cloud_coord_lock();
        const bool stopping = cloud_worker.stop;
        const bool net_up = cloud_link.net_up;
        const uint32_t net_gen = cloud_link.net_gen;
        const bool refresh_net = cloud_link.net_refresh_due_us != 0;
        const uint32_t idle_wait = refresh_net ? LIVE_START_BUSY_RETRY_MS : XIAOTAI_WAIT_FOREVER;
        const bool mac_valid = cloud_link.mac_valid;
        uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES];
        memcpy(mac, cloud_link.mac, sizeof(mac));
        const bool online_active = cloud_link.active;
        const bool online_stop_pending = cloud_link.stop_pending;
        const uint32_t online_net_gen = cloud_link.session_net_gen;
        const int64_t online_next_retry_us = cloud_link.next_retry_us;
        const uint32_t online_retry_net_gen = cloud_link.retry_net_gen;
        const bool profile_dirty = cloud_link.profile_dirty;
        int64_t contacts_next_us;
        const bool contacts_dirty = cloud_contacts_due_locked(&contacts_next_us);
        const bool stats_log_dirty = cloud_link.stats_log_dirty;
        const cloud_bind_snapshot_t binding = cloud_binding_snapshot_locked();
        bool factory_reset_finish_pending;
        const uint32_t factory_reset_gen = cloud_reset_snapshot_locked(&factory_reset_finish_pending);
        cloud_coord_unlock();

        if (stopping) {
            if (online_active || online_stop_pending) {
                (void)cloud_stop_session(session);
            }
            break;
        }

        if (factory_reset_gen != 0U) {
            cloud_reset_step(session, factory_reset_gen, factory_reset_finish_pending,
                             online_active || online_stop_pending);
            continue;
        }

        if (binding.draining) {
            if (online_active || online_stop_pending) {
                if (!cloud_stop_session(session)) continue;
            } else if (cloud_replace_session(&session)) {
                cloud_finish_rebind();
                continue;
            }
            (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
            continue;
        }

        if (binding.rebinding) {
            cloud_post_rebind();
            (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
            continue;
        }

        if (refresh_net) cloud_retry_net_refresh();
        if (online_stop_pending) {
            if (cloud_stop_session(session) != XIAOTAI_OK) {
                (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
            }
            continue;
        }

        if (!net_up) {
            bind_clock_gen = -1;
            if (online_active) {
                if (cloud_stop_session(session) != XIAOTAI_OK) {
                    (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
                }
                continue;
            }
            (void)xiaotai_signal_take(&cloud_worker.sig, idle_wait);
            continue;
        }

        if (!mac_valid || !session) {
            (void)xiaotai_signal_take(&cloud_worker.sig, idle_wait);
            continue;
        }

        /* Network generation changed while online: stop old online session first. */
        if (online_active && net_gen != 0U && net_gen != online_net_gen) {
            if (cloud_stop_session(session) != XIAOTAI_OK) {
                (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
            }
            continue;
        }

        const xiaotai_identity_state_t id_state = xiaotai_identity_state();
        if (id_state == XIAOTAI_IDENTITY_ABSENT || id_state == XIAOTAI_IDENTITY_INCOMPLETE ||
            (id_state == XIAOTAI_IDENTITY_VALID && cloud_rebind_pending())) {
            if (online_active) {
                if (cloud_stop_session(session) != XIAOTAI_OK) {
                    (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
                }
                continue;
            }
            /* Unsigned reports can proceed without time. Spend the short wait
             * once per link, then recheck stop, reset and binding state. */
            if (id_state != XIAOTAI_IDENTITY_VALID && !binding.started && !binding.cancelled &&
                bind_clock_gen != net_gen) {
                bind_clock_gen = net_gen;
                if (!cloud_ensure_clock_synced(LIVE_START_BIND_CLOCK_TIMEOUT_MS, net_gen))
                    XIAOTAI_LOGW(TAG, "first bind: clock not synchronized");
                continue;
            }
            cloud_request_binding(mac, &binding, idle_wait);
            continue;
        }

        if (id_state != XIAOTAI_IDENTITY_VALID) {
            (void)xiaotai_signal_take(&cloud_worker.sig, idle_wait);
            continue;
        }

        if (!online_active) {
            cloud_login_step(session, mac, net_gen, online_retry_net_gen, online_next_retry_us, idle_wait);
            continue;
        }

        if (cloud_check_revocation(session)) continue;

        if (profile_dirty) {
            cloud_reconnect_profile(session);
            continue;
        }

        if (stats_log_dirty) {
            cloud_coord_lock();
            cloud_link.stats_log_dirty = false;
            cloud_coord_unlock();
            cloud_log_mqtt_stats(session, "presence");
            continue;
        }

        if (contacts_dirty && !refresh_net) {
            const int64_t now = xiaotai_time_us();
            if (now >= contacts_next_us) {
                (void)cloud_sync_contacts(session);
                continue;
            }
            const int64_t rem_ms = (contacts_next_us - now + 999LL) / 1000LL;
            const uint32_t wait_ms = rem_ms > 0LL ? (uint32_t)rem_ms : 1U;
            (void)xiaotai_signal_take(&cloud_worker.sig, wait_ms);
            continue;
        }

        (void)xiaotai_signal_take(&cloud_worker.sig, idle_wait);
    }

    cloud_coord_lock();
    cloud_worker.running = false;
    cloud_coord_unlock();
    xiaotai_signal_give(&cloud_worker.done);
    xiaotai_task_exit();
}

void cloud_stop_online_worker(void)
{
    if (!atomic_load(&cloud_sync_ready)) return;
    cloud_coord_lock();
    cloud_worker.stop = true;
    cloud_net_refresh_locked(false);
    bool running = cloud_worker.running;
    cloud_coord_unlock();
    if (running) cloud_business.cancel_contacts();
    /* Wait until the worker genuinely exits before any session teardown (zero UAF). */
    while (running) {
        xiaotai_signal_give(&cloud_worker.sig);
        (void)xiaotai_signal_take(&cloud_worker.done, 200U);
        cloud_coord_lock();
        running = cloud_worker.running;
        cloud_coord_unlock();
    }
    cloud_coord_lock();
    cloud_worker.stop = false;
    cloud_link.net_up = false;
    cloud_link.net_gen = 0U;
    cloud_net_refresh_locked(false);
    cloud_link.mac_valid = false;
    memset(cloud_link.mac, 0, sizeof(cloud_link.mac));
    cloud_link.active = false;
    cloud_link.starting = false;
    cloud_link.pending_drain_ready = false;
    cloud_link.session_net_gen = 0U;
    cloud_link.gen = 0U;
    cloud_link.pending_drain_gen = 0U;
    cloud_link.next_retry_us = 0;
    cloud_link.retry_net_gen = 0U;
    cloud_link.profile_dirty = false;
    cloud_contacts_session_locked(false);
    cloud_link.stats_log_dirty = false;
    cloud_link.pending_sig_head = 0U;
    cloud_link.pending_sig_count = 0U;
    cloud_link.notice_count = 0;
    cloud_link.revoked_login = 0;
    cloud_binding_stop_locked();
    bool release_reset_hold;
    const uint32_t cancel_tid = cloud_reset_stop_locked(&release_reset_hold);
    cloud_coord_unlock();
    if (cancel_tid != 0U && xiaotai_on_owner()) xiaotai_timer_cancel(cancel_tid);
    if (release_reset_hold) xiaotai_restart_release();
}

/* Keep distinct notifications across startup and BUSY. A duplicate cannot
 * evict the valid notification, even when a stale event follows it. */
void cloud_on_unbind(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    xiaotai_cloud_service_connection id;
    if (!event || !event->data || event->size != sizeof id) return;
    memcpy(&id, event->data, sizeof id);
    cloud_coord_lock();
    size_t i = 0;
    while (i < cloud_link.notice_count && memcmp(&cloud_link.notices[i], &id, sizeof id)) ++i;
    if (i == cloud_link.notice_count) {
        if (i == LIVE_START_PENDING_SIG_CAP) {
            memmove(cloud_link.notices, cloud_link.notices + 1, (i - 1) * sizeof id);
            --cloud_link.notice_count;
        }
        cloud_link.notices[cloud_link.notice_count++] = id;
    }
    cloud_coord_unlock();
    cloud_wake_worker();
}

void cloud_on_revoked_login(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t login;
    if (!event || !event->data || event->size != sizeof login) return;
    memcpy(&login, event->data, sizeof login);
    cloud_coord_lock();
    if (login && cloud_link.active && login == cloud_link.gen) cloud_link.revoked_login = login;
    cloud_coord_unlock();
    cloud_wake_worker();
}

/* Only the online worker writes the login basis. Network callbacks can
 * replace the current MAC but cannot change the one used to sign in. */
void cloud_revoke_login(uint64_t online)
{
    if (online)
        cloud_confirm_revocation(cloud_link.identity_gen, cloud_link.session_net_gen, cloud_link.login_mac, online);
}

bool cloud_check_revocation(xiaotai_cloud_service_session *session)
{
    cloud_coord_lock();
    const uint64_t revoked = cloud_link.revoked_login;
    cloud_link.revoked_login = 0;
    const size_t count = cloud_link.notice_count;
    xiaotai_cloud_service_connection notices[LIVE_START_PENDING_SIG_CAP];
    memcpy(notices, cloud_link.notices, count * sizeof *notices);
    cloud_coord_unlock();
    if (revoked) {
        cloud_revoke_login(revoked);
        return true;
    }
    if (!count) return false;
    xiaotai_cloud_service_connection current;
    const xiaotai_err_t err = xiaotai_cloud_service_connection_snapshot(session, &current);
    if (err == XIAOTAI_ERR_BUSY) {
        (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
        return true;
    }
    cloud_coord_lock();
    if (!memcmp(notices, cloud_link.notices, count * sizeof *notices)) {
        cloud_link.notice_count -= count;
        memmove(cloud_link.notices, cloud_link.notices + count, cloud_link.notice_count * sizeof *notices);
    }
    cloud_coord_unlock();
    for (size_t i = 0; !err && i < count; ++i) {
        if (current.online_generation && current.connection_generation &&
            notices[i].online_generation == current.online_generation &&
            notices[i].connection_generation == current.connection_generation) {
            cloud_revoke_login(current.online_generation);
            break;
        }
    }
    return true;
}
