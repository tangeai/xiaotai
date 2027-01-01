// SPDX-License-Identifier: MIT
#include "clock_defaults.h"
#include "online_runtime.h"

cloud_link_t cloud_link;

/* A new link event supersedes any queued read, even if down/up reused a generation. */
void cloud_net_refresh_locked(bool busy)
{
    cloud_link.net_refresh_job = 0U;
    cloud_link.net_refresh_gen = cloud_link.net_gen;
    cloud_link.net_refresh_due_us = busy ? xiaotai_time_us() + LIVE_START_BUSY_RETRY_MS * 1000LL : 0;
}

static void owner_refresh_net(void *ctx)
{
    const uint32_t job = (uint32_t)(uintptr_t)ctx;
    cloud_coord_lock();
    const bool current = !cloud_worker.stop && job == cloud_link.net_refresh_job && cloud_link.net_refresh_gen == cloud_link.net_gen;
    cloud_coord_unlock();
    if (!current) return;

    const xiaotai_err_t err = cloud_business.refresh_network();
    cloud_coord_lock();
    if (job == cloud_link.net_refresh_job) cloud_net_refresh_locked(err != XIAOTAI_OK);
    cloud_coord_unlock();
    cloud_wake_worker();
}

/* Only the worker posts retries. Do not wait on the snapshot lock or the owner queue. */
void cloud_retry_net_refresh(void)
{
    cloud_coord_lock();
    uint32_t job = 0U;
    if (!cloud_worker.stop && cloud_link.net_refresh_due_us && !cloud_link.net_refresh_job &&
        xiaotai_time_us() >= cloud_link.net_refresh_due_us) {
        if (!++cloud_link.net_refresh_serial) ++cloud_link.net_refresh_serial;
        job = cloud_link.net_refresh_job = cloud_link.net_refresh_serial;
    }
    cloud_coord_unlock();
    if (job && xiaotai_run(owner_refresh_net, (void *)(uintptr_t)job) != XIAOTAI_OK) {
        cloud_coord_lock();
        if (job == cloud_link.net_refresh_job) cloud_net_refresh_locked(true);
        cloud_coord_unlock();
    }
}

/* sizeof includes the terminator stored in each clock port buffer. */
_Static_assert(sizeof(XIAOTAI_LIVE_NTP_PRIMARY) > 1 &&
               sizeof(XIAOTAI_LIVE_NTP_PRIMARY) <= XIAOTAI_CLOCK_NAME_MAX,
               "XIAOTAI_LIVE_NTP_PRIMARY must be nonempty and fit the clock buffer");
_Static_assert(sizeof(XIAOTAI_LIVE_NTP_SECONDARY) > 1 &&
               sizeof(XIAOTAI_LIVE_NTP_SECONDARY) <= XIAOTAI_CLOCK_NAME_MAX,
               "XIAOTAI_LIVE_NTP_SECONDARY must be nonempty and fit the clock buffer");
_Static_assert(sizeof(XIAOTAI_LIVE_TIMEZONE) <= XIAOTAI_CLOCK_NAME_MAX,
               "XIAOTAI_LIVE_TIMEZONE must fit the clock buffer");

bool cloud_ensure_clock_synced(uint32_t timeout_ms, uint32_t net_gen)
{
    if (xiaotai_clock_synced()) {
        (void)cloud_business.clock_ready(true, xiaotai_clock_unix_ms());
        return true;
    }
    char zone[XIAOTAI_CLOCK_NAME_MAX];
    const xiaotai_clock_config_t cfg = clock_defaults(zone);
    if (!cfg.server_count) return false;
    /* A platform or an earlier login attempt may already own the clock. */
    const xiaotai_err_t init = xiaotai_clock_init(&cfg);
    if (init != XIAOTAI_OK && init != XIAOTAI_ERR_INVALID_STATE) {
        XIAOTAI_LOGW(TAG, "cloud online stage=clock_init failed: err=%d", (int)init);
        return false;
    }
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    for (;;) {
        cloud_coord_lock();
        const bool abort_wait = cloud_worker.stop || cloud_reset_pending_locked() ||
                                !cloud_link.net_up || cloud_link.net_gen != net_gen;
        cloud_coord_unlock();
        if (abort_wait) return false;

        const xiaotai_err_t cerr = xiaotai_clock_sync(0U);
        if (cerr == XIAOTAI_OK || xiaotai_clock_synced()) {
            (void)cloud_business.clock_ready(true, xiaotai_clock_unix_ms());
            return true;
        }
        if (cerr != XIAOTAI_ERR_TIMEOUT) return false;

        const int64_t now = xiaotai_time_us();
        if (now >= deadline) return false;
        const int64_t rem_ms = (deadline - now + 999LL) / 1000LL;
        const uint32_t step =
            (rem_ms < (int64_t)LIVE_START_CLOCK_STEP_MS) ? (uint32_t)rem_ms : LIVE_START_CLOCK_STEP_MS;
        (void)xiaotai_signal_take(&cloud_worker.sig, step);
    }
}

void cloud_log_mqtt_stats(xiaotai_cloud_service_session *session, const char *reason)
{
    if (!session) return;
    xiaotai_cloud_service_online_stats st = {.connected = false};
    const xiaotai_err_t serr = xiaotai_cloud_service_online_snapshot(session, &st);
    if (serr == XIAOTAI_OK) {
        XIAOTAI_LOGI(TAG,
                     "cloud mqtt stats (%s): connected=%u online=%lu offline=%lu heartbeats=%lu skipped=%lu publish_failures=%lu",
                     reason ? reason : "poll", st.connected ? 1U : 0U, (unsigned long)st.online,
                     (unsigned long)st.offline, (unsigned long)st.heartbeats,
                     (unsigned long)st.heartbeats_skipped, (unsigned long)st.publish_failures);
    } else if (serr != XIAOTAI_ERR_BUSY) {
        XIAOTAI_LOGW(TAG, "cloud mqtt stats (%s) unavailable: err=%d", reason ? reason : "poll", (int)serr);
    }
}

/* Serialized with profile acceptance under the coordinator lock. */
static void retire_profile_locked(void)
{
    atomic_fetch_and(&cloud_boot_health, ~(unsigned)BOOT_PROFILE_ACCEPTED);
}

/* Check queued revocations at startup and between blocking requests. A
 * stale notice must not suppress the initial profile or contact sync. */
static bool login_current(xiaotai_cloud_service_session *session)
{
    bool pending;
    do {
        cloud_coord_lock();
        const bool stop = cloud_worker.stop || !cloud_link.net_up || cloud_reset_pending_locked() ||
                          cloud_link.net_gen != cloud_link.session_net_gen || cloud_binding_snapshot_locked().rebinding;
        cloud_coord_unlock();
        if (stop) return false;
        pending = cloud_check_revocation(session);
    } while (pending);
    return true;
}

static bool publish_profile(xiaotai_cloud_service_session *session)
{
    cloud_coord_lock();
    const uint32_t login_identity = cloud_link.identity_gen;
    const uint64_t online = cloud_link.gen;
    const uint32_t network = cloud_link.session_net_gen;
    cloud_coord_unlock();
    xiaotai_cloud_service_profile_fields profile = {.version = ""};
    cloud_business.profile(&profile);
    xiaotai_err_t perr = XIAOTAI_FAIL;
    for (unsigned n = 0; n < 3; ++n) {
        if (n) (void)xiaotai_signal_take(&cloud_worker.sig, 150U * n);
        if (!login_current(session)) return false;
        perr = xiaotai_cloud_service_profile(session, &profile);
        if (perr == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) {
            cloud_revoke_login(online);
            return false;
        }
        if (!perr || perr == XIAOTAI_ERR_INVALID_ARG) break;
    }
    if (!login_current(session)) return false;
    if (perr == XIAOTAI_OK) {
        XIAOTAI_LOGI(TAG, "cloud online stage=profile ok");
    } else {
        XIAOTAI_LOGW(TAG, "cloud online stage=profile failed: err=%d", (int)perr);
    }
    /* Profile failure does not stop contact sync, but cannot confirm a trial.
     * A delayed reply must still belong to the current login and network. */
    uint64_t actual = 0U;
    const bool accepted = perr == XIAOTAI_OK && (atomic_load(&cloud_boot_health) & BOOT_BOUND) &&
                          login_identity != 0U && online != 0U &&
                          xiaotai_cloud_service_online_generation(session, &actual) == XIAOTAI_OK &&
                          actual == online && xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID &&
                          xiaotai_identity_generation() == login_identity;
    cloud_coord_lock();
    const bool current = !cloud_worker.stop && cloud_link.net_up && cloud_link.net_gen == cloud_link.session_net_gen;
    if (accepted && current && cloud_link.active && !cloud_link.stop_pending &&
        cloud_link.net_gen == network && cloud_link.gen == online && cloud_link.identity_gen == login_identity) {
        cloud_accept_profile_locked(login_identity);
    }
    cloud_coord_unlock();
    return current;
}

xiaotai_err_t cloud_stop_session(xiaotai_cloud_service_session *session)
{
    cloud_coord_lock();
    const bool was_active = cloud_link.active;
    retire_profile_locked();
    cloud_link.gen = 0U;
    cloud_link.notice_count = 0;
    cloud_link.revoked_login = 0;
    cloud_link.profile_dirty = false;
    cloud_contacts_session_locked(false);
    cloud_link.stats_log_dirty = false;
    cloud_link.starting = false;
    cloud_link.pending_drain_ready = false;
    cloud_link.pending_drain_gen = 0U;
    cloud_link.pending_sig_head = 0U;
    cloud_link.pending_sig_count = 0U;
    cloud_coord_unlock();

    if (was_active && session) {
        cloud_log_mqtt_stats(session, "stop");
    }

    cloud_publish_online(false, 0U);
    (void)cloud_business.resident(false);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    /* Online worker only, outside the owner and coordinator locks. The
     * request can still be between admission and recognition_open. */
    cloud_business.pause();
    /* The worker already schedules stop retries on BUSY. Keep ownership
     * until recognition has released the session, including shutdown. */
    if (!cloud_business.idle()) {
        cloud_coord_lock();
        cloud_link.stop_pending = true;
        cloud_coord_unlock();
        return XIAOTAI_ERR_BUSY;
    }
#endif

    xiaotai_err_t err = XIAOTAI_OK;
    if (session) {
        err = xiaotai_cloud_service_online_stop(session);
    }

    cloud_coord_lock();
    cloud_link.active = false;
    cloud_link.session_net_gen = 0U;
    cloud_link.stop_pending = (err != XIAOTAI_OK);
    cloud_coord_unlock();
    return err;
}

/* Always runs strictly on the framework owner task, serialized with
 * cloud_on_call_signal_event(). Never clears cloud_link.starting until every buffered
 * signal has been synchronously delivered in strict arrival FIFO order. */
static void drain_pending_signals_on_owner(void)
{
    for (;;) {
        cloud_coord_lock();
        if (!cloud_link.starting || !cloud_link.pending_drain_ready) {
            cloud_coord_unlock();
            return;
        }
        if (cloud_link.pending_sig_count == 0U) {
            cloud_link.starting = false;
            cloud_link.pending_drain_ready = false;
            cloud_link.pending_drain_gen = 0U;
            cloud_coord_unlock();
            return;
        }
        const pending_signal_t sig = cloud_link.pending_signals[cloud_link.pending_sig_head];
        cloud_link.pending_sig_head = (cloud_link.pending_sig_head + 1U) % LIVE_START_PENDING_SIG_CAP;
        --cloud_link.pending_sig_count;
        const uint64_t expected_gen = cloud_link.pending_drain_gen;
        cloud_coord_unlock();
        if (sig.kind != DEVICE_SIGNAL || expected_gen == 0U || sig.device.online_generation == expected_gen) {
            cloud_business.deliver(&sig);
        }
    }
}

static void owner_drain_pending_signals(void *ctx)
{
    (void)ctx;
    drain_pending_signals_on_owner();
}

static xiaotai_err_t start_online_session(xiaotai_cloud_service_session *session,
                                          uint32_t net_gen, uint32_t id_gen, const uint8_t *mac)
{
    /* Buffer any call signals emitted while online_start is connecting so the
     * opening window never drops the first incoming packet. */
    cloud_coord_lock();
    cloud_link.starting = true;
    cloud_link.pending_drain_ready = false;
    cloud_link.pending_drain_gen = 0U;
    cloud_link.pending_sig_head = 0U;
    cloud_link.pending_sig_count = 0U;
    cloud_coord_unlock();

    xiaotai_err_t err = xiaotai_cloud_service_online_start(session, LIVE_START_ONLINE_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        cloud_coord_lock();
        cloud_link.starting = false;
        cloud_link.pending_drain_ready = false;
        cloud_link.pending_drain_gen = 0U;
        cloud_link.pending_sig_head = 0U;
        cloud_link.pending_sig_count = 0U;
        cloud_coord_unlock();
        cloud_publish_online(false, 0U);
        if (xiaotai_cloud_service_online_stop(session) != XIAOTAI_OK) {
            cloud_coord_lock();
            cloud_link.stop_pending = true;
            cloud_coord_unlock();
        }
        XIAOTAI_LOGW(TAG, "cloud online stage=online_start failed: err=%d", (int)err);
        return err;
    }

    uint64_t online_gen = 0U;
    xiaotai_err_t gen_err = XIAOTAI_ERR_BUSY;
    for (;;) {
        cloud_coord_lock();
        const bool abort_wait = cloud_worker.stop || !cloud_link.net_up;
        cloud_coord_unlock();
        if (abort_wait) {
            gen_err = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        online_gen = 0U;
        gen_err = xiaotai_cloud_service_online_generation(session, &online_gen);
        if (gen_err == XIAOTAI_OK && online_gen != 0U) break;
        if (gen_err != XIAOTAI_ERR_BUSY) {
            if (gen_err == XIAOTAI_OK) gen_err = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
    }
    if (gen_err != XIAOTAI_OK || online_gen == 0U) {
        XIAOTAI_LOGW(TAG, "cloud online stage=online_generation failed: err=%d", (int)gen_err);
        (void)cloud_stop_session(session);
        return gen_err;
    }

    /* Arm online generation in L2 IMMEDIATELY (before HTTP /profile & /contacts),
     * keep cloud_link.starting active until the owner task synchronously drains all
     * buffered handshake signals in strict FIFO order. */
    cloud_publish_online(true, online_gen);
    XIAOTAI_LOGI(TAG, "cloud online stage=online_start ok gen=%llu", (unsigned long long)online_gen);
    cloud_log_mqtt_stats(session, "online_start");

    cloud_coord_lock();
    cloud_link.active = true;
    cloud_link.stop_pending = false;
    cloud_link.session_net_gen = net_gen;
    cloud_link.gen = online_gen;
    cloud_link.identity_gen = id_gen;
    memcpy(cloud_link.login_mac, mac, sizeof cloud_link.login_mac);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (!cloud_reset_pending_locked() && !cloud_worker.stop) cloud_business.resume();
#endif
    cloud_link.pending_drain_gen = online_gen;
    cloud_link.pending_drain_ready = true;
    cloud_link.profile_dirty = false;
    cloud_contacts_session_locked(true);
    cloud_link.stats_log_dirty = false;
    cloud_coord_unlock();

    if (!login_current(session)) return XIAOTAI_ERR_INVALID_STATE;
    if (xiaotai_run(owner_drain_pending_signals, NULL) != XIAOTAI_OK) {
        cloud_coord_lock();
        cloud_link.starting = false;
        cloud_link.pending_drain_ready = false;
        cloud_link.pending_drain_gen = 0U;
        cloud_link.pending_sig_head = 0U;
        cloud_link.pending_sig_count = 0U;
        cloud_coord_unlock();
    }

    if (!publish_profile(session)) return XIAOTAI_ERR_INVALID_STATE;
    if (cloud_sync_contacts(session) != XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND)
        (void)cloud_business.resident(true);
    return XIAOTAI_OK;
}

static xiaotai_err_t login_with_identity(xiaotai_cloud_service_session *session,
                                        const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES], uint32_t net_gen,
                                        bool *login_unbound, uint32_t *login_id_gen)
{
    if (login_unbound) *login_unbound = false;
    if (login_id_gen) *login_id_gen = 0U;
    (void)xiaotai_live_start_bind_fingerprint(mac);
    if (!cloud_ensure_clock_synced(LIVE_START_CLOCK_TIMEOUT_MS, net_gen)) {
        cloud_coord_lock();
        const bool stopping = cloud_worker.stop || !cloud_link.net_up;
        cloud_coord_unlock();
        const xiaotai_err_t cerr = stopping ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT;
        XIAOTAI_LOGW(TAG, "cloud online stage=clock_sync failed: err=%d", (int)cerr);
        return cerr;
    }
    XIAOTAI_LOGI(TAG, "cloud online stage=clock_sync ok");

    const uint32_t id_gen_before = xiaotai_identity_generation();
    xiaotai_identity_t id = {.device_id = ""};
    xiaotai_err_t err = xiaotai_identity_get(&id);
    const uint32_t id_gen_after = xiaotai_identity_generation();
    if (err != XIAOTAI_OK) {
        xiaotai_identity_wipe(&id, sizeof(id));
        XIAOTAI_LOGW(TAG, "cloud online stage=identity failed: err=%d", (int)err);
        return err;
    }
    const uint32_t id_gen = (id_gen_before == id_gen_after) ? id_gen_before : 0U;
    (void)cloud_business.device_id(id.device_id);
    XIAOTAI_LOGI(TAG, "cloud online stage=identity ok");

    xiaotai_cloud_service_login_fields login = {.fingerprint = ""};
    cloud_copy_bounded(login.identity.device_id, sizeof(login.identity.device_id), id.device_id);
    cloud_copy_bounded(login.identity.device_key, sizeof(login.identity.device_key), id.device_key);
    err = xiaotai_identity_fingerprint(mac, login.fingerprint, sizeof(login.fingerprint));

    char client_id[XIAOTAI_IDENTITY_CLIENT_ID_MAX + 1U] = {0};
    if (err == XIAOTAI_OK) {
        err = xiaotai_identity_client_id(mac, client_id, sizeof(client_id));
    }
    xiaotai_identity_wipe(&id, sizeof(id));

    bool login_called = false;
    if (err == XIAOTAI_OK) {
        login_called = true;
        err = xiaotai_cloud_service_session_login_with_client_id(
            session, &login, client_id[0] ? client_id : NULL, LIVE_START_HTTP_TIMEOUT_MS);
    }
    xiaotai_cloud_service_identity_clear(&login.identity);
    xiaotai_identity_wipe(&login, sizeof(login));
    xiaotai_identity_wipe(client_id, sizeof(client_id));
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY) {
            cloud_handle_bound_receipt_busy();
        } else if (login_called && (err == XIAOTAI_ERR_NOT_FOUND || err == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND)) {
            if (login_unbound) *login_unbound = true;
            if (login_id_gen) *login_id_gen = id_gen;
            XIAOTAI_LOGW(TAG, "cloud online stage=login unbound (410/6006); signed rebind required");
            return err;
        }
        XIAOTAI_LOGW(TAG, "cloud online stage=login failed: err=%d", (int)err);
        return err;
    }
    XIAOTAI_LOGI(TAG, "cloud online stage=login ok");

    return start_online_session(session, net_gen, id_gen, mac);
}

void cloud_on_net_up_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    cloud_refresh_views(NULL);
    const xiaotai_err_t err = cloud_business.refresh_network();
    xiaotai_media_video_capabilities_t caps = {.up_mask = 0};
    if (cloud_live_video_capabilities(&caps) != XIAOTAI_MEDIA_OK)
        caps = (xiaotai_media_video_capabilities_t){.up_mask = 0};
    cloud_business.video_caps(caps);
    cloud_coord_lock();
    cloud_link.video = caps;
    const bool was_up = cloud_link.net_up;
    const uint32_t old_gen = cloud_link.net_gen;
    cloud_link.net_up = true;
    if (event && event->args.value > 0) {
        cloud_link.net_gen = (uint32_t)event->args.value;
    }
    cloud_net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    if (!was_up || cloud_link.net_gen != old_gen) {
        retire_profile_locked();
        cloud_link.next_retry_us = 0;
        cloud_link.retry_net_gen = 0U;
        cloud_bind_retry_clear_locked();
    }
    const bool replaced = cloud_link.active && cloud_link.net_gen != cloud_link.session_net_gen;
    cloud_coord_unlock();
    if (replaced) cloud_business.cancel_contacts();
    cloud_wake_worker();
}

void cloud_on_net_mac_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != XIAOTAI_IDENTITY_MAC_BYTES) return;
    cloud_coord_lock();
    if (cloud_link.mac_valid && memcmp(cloud_link.mac, event->data, sizeof cloud_link.mac))
        cloud_forget_rebind_locked();
    memcpy(cloud_link.mac, event->data, XIAOTAI_IDENTITY_MAC_BYTES);
    cloud_link.mac_valid = true;
    if (event->args.value > 0 && (uint32_t)event->args.value != cloud_link.net_gen) {
        retire_profile_locked();
        cloud_link.net_gen = (uint32_t)event->args.value;
        cloud_net_refresh_locked(false);
    }
    /* A new link's MAC may arrive before net.up, without an intervening
     * offline snapshot. Retire any fetch still on the old link. */
    const bool replaced = cloud_link.active && cloud_link.net_gen != cloud_link.session_net_gen;
    cloud_coord_unlock();
    if (replaced) cloud_business.cancel_contacts();
    cloud_wake_worker();
}

void cloud_on_net_down_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    cloud_refresh_views(NULL);
    const xiaotai_err_t err = cloud_business.refresh_network();
    cloud_coord_lock();
    retire_profile_locked();
    cloud_link.net_up = false;
    cloud_net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    cloud_link.next_retry_us = 0;
    cloud_link.retry_net_gen = 0U;
    cloud_coord_unlock();
    cloud_business.cancel_contacts();
    cloud_wake_worker();
}

void cloud_on_net_provision_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    const xiaotai_err_t err = cloud_business.refresh_network();
    cloud_coord_lock();
    cloud_net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    cloud_coord_unlock();
    cloud_wake_worker();
}

void cloud_on_call_signal_event(const xiaotai_event_t *event, void *ctx)
{
    if (!event || !event->data) return;
    pending_signal_t sig = {.kind = (uintptr_t)ctx};
    if (sig.kind == VOIP_SIGNAL && event->size == sizeof sig.voip)
        memcpy(&sig.voip, event->data, sizeof sig.voip);
    else if (sig.kind == ROOM_SIGNAL && event->size == sizeof sig.room)
        memcpy(&sig.room, event->data, sizeof sig.room);
    else if (sig.kind == DEVICE_SIGNAL && event->size == sizeof sig.device)
        memcpy(&sig.device, event->data, sizeof sig.device);
    else return;
    cloud_coord_lock();
    if (cloud_binding_snapshot_locked().rebinding) {
        cloud_coord_unlock();
        return;
    }
    if (cloud_link.starting) {
        if (cloud_link.pending_drain_ready) {
            /* online_gen is already armed: drain all earlier buffered handshake
             * signals synchronously on this owner task FIRST so no later signal
             * (e.g. CANCEL) can overtake an earlier buffered signal (e.g. INCOMING). */
            cloud_coord_unlock();
            drain_pending_signals_on_owner();
            cloud_business.deliver(&sig);
            return;
        }
        if (cloud_link.pending_sig_count < LIVE_START_PENDING_SIG_CAP) {
            const size_t tail = (cloud_link.pending_sig_head + cloud_link.pending_sig_count) % LIVE_START_PENDING_SIG_CAP;
            cloud_link.pending_signals[tail] = sig;
            ++cloud_link.pending_sig_count;
        }
        cloud_coord_unlock();
        return;
    }
    cloud_coord_unlock();
    cloud_business.deliver(&sig);
}

void cloud_on_presence_changed_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event) return;
    if (event->args.value == 0) {
        XIAOTAI_LOGW(TAG, "cloud mqtt disconnected (presence.changed=0)");
        cloud_publish_online(false, 0U);
        bool wake = false;
        cloud_coord_lock();
        if (cloud_link.active) {
            cloud_link.stats_log_dirty = true;
            wake = true;
        }
        cloud_coord_unlock();
        if (wake) cloud_wake_worker();
        return;
    }
    cloud_coord_lock();
    const bool active = cloud_link.active && !cloud_binding_snapshot_locked().rebinding;
    const uint64_t online_gen = cloud_link.gen;
    if (active) cloud_link.profile_dirty = true;
    cloud_coord_unlock();
    if (active) {
        if (online_gen != 0U) {
            cloud_publish_online(true, online_gen);
        }
        cloud_wake_worker();
    }
}

void cloud_on_presence_heartbeat_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    cloud_refresh_diagnostics();
    cloud_coord_lock();
    const bool active = cloud_link.active;
    if (active) cloud_link.stats_log_dirty = true;
    cloud_coord_unlock();
    if (active) cloud_wake_worker();
}

void cloud_login_step(xiaotai_cloud_service_session *session, const uint8_t *mac, uint32_t net_gen,
                      uint32_t online_retry_net_gen, int64_t online_next_retry_us, uint32_t idle_wait)
{
    if (online_next_retry_us > 0 && online_retry_net_gen == net_gen) {
        const int64_t now = xiaotai_time_us();
        if (now < online_next_retry_us) {
            const int64_t rem_ms = (online_next_retry_us - now + 999LL) / 1000LL;
            const uint32_t wait_ms = rem_ms > 0LL ? (uint32_t)rem_ms : 1U;
            (void)xiaotai_signal_take(&cloud_worker.sig, wait_ms < idle_wait ? wait_ms : idle_wait);
            return;
        }
    }
    cloud_coord_lock();
    cloud_link.next_retry_us = 0;
    cloud_link.retry_net_gen = 0U;
    cloud_coord_unlock();

    bool login_unbound = false;
    uint32_t login_id_gen = 0U;
    const xiaotai_err_t oerr = login_with_identity(session, mac, net_gen, &login_unbound, &login_id_gen);
    if (oerr != XIAOTAI_OK) {
        if (login_unbound) {
            cloud_confirm_revocation(login_id_gen, net_gen, mac, 0);
            return;
        }
        cloud_coord_lock();
        const bool revoked = cloud_binding_snapshot_locked().rebinding;
        cloud_coord_unlock();
        if (revoked) return;
        const uint32_t wait_ms = (oerr == XIAOTAI_ERR_BUSY) ? LIVE_START_BUSY_RETRY_MS : LIVE_START_RETRY_MS;
        XIAOTAI_LOGW(TAG, "cloud online retry scheduled: err=%d retry_ms=%lu", (int)oerr,
                     (unsigned long)wait_ms);
        cloud_coord_lock();
        if (!cloud_worker.stop && cloud_link.net_up && cloud_link.net_gen == net_gen) {
            cloud_link.next_retry_us = xiaotai_time_us() + (int64_t)wait_ms * 1000LL;
            cloud_link.retry_net_gen = net_gen;
        }
        cloud_coord_unlock();
        return;
    }
}

void cloud_reconnect_profile(xiaotai_cloud_service_session *session)
{
    uint64_t online_gen = 0U;
    const xiaotai_err_t gerr = xiaotai_cloud_service_online_generation(session, &online_gen);
    if (gerr == XIAOTAI_ERR_BUSY) {
        (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
        return;
    }
    cloud_coord_lock();
    cloud_link.profile_dirty = false;
    cloud_link.stats_log_dirty = false;
    if (gerr == XIAOTAI_OK && online_gen != 0U) {
        if (cloud_link.gen != online_gen) retire_profile_locked();
        cloud_link.gen = online_gen;
        cloud_contacts_session_locked(true);
    }
    cloud_coord_unlock();
    if (gerr == XIAOTAI_OK && online_gen != 0U) {
        cloud_publish_online(true, online_gen);
        cloud_log_mqtt_stats(session, "presence_reconnect");
        if (publish_profile(session)) (void)cloud_sync_contacts(session);
    }
}
