// SPDX-License-Identifier: MIT
/* Upper-layer production live startup assembly (L2 core/cloud/assembly).
 *
 * Strictly placed outside core/cloud/src/ so the bare-metal Cortex-M33 probe
 * (tools/probe_m33.py) remains untouched, and built into its own static target
 * xiaotai_live_start so core/desk never reverse-links cloud/ui/console.
 *
 * Production online & binding lifecycle:
 *   - Subscribes to framework events ("net.up", "net.live.mac", "net.down",
 *     "net.provision", "presence.changed", XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL,
 *     XIAOTAI_EVENT_CLOUD_SERVICE_RTC) without ever including xiaotai/net.h or
 *     xiaotai/presence.h.
 *   - Serialized live_online worker drives:
 *       1. Unbound device (ABSENT / INCOMPLETE): configures #152 first binding
 *          via xiaotai_live_start_bind_fingerprint(mac) and triggers
 *          xiaotai_live_first_bind_start(gen) on the owner task.
 *       2. Bound device (VALID, including immediately after #152 BOUND):
 *          synchronizes clock, logs in via xiaotai_cloud_service_session_login_with_client_id(),
 *          starts MQTT online session via xiaotai_cloud_service_online_start(),
 *          publishes device profile via xiaotai_cloud_service_profile() (which
 *          delivers the frame over MQTT via xiaotai_presence_publish()), fetches
 *          contacts into L2, and updates online/resident UI snapshots.
 *       3. Disconnect / teardown: stops cloud online service cleanly via
 *          xiaotai_cloud_service_online_stop() and joins the worker before
 *          destroying s_cloud_session (zero UAF / zero leaks).
 *
 * Never includes xiaotai/net.h, xiaotai/presence.h, xiaotai/esp_app.h,
 * xiaotai/hal.h, xiaotai/port/console.h, or any L1 app header, and never calls
 * xiaotai_console_open() or libc heap functions. */
#include "live_start.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "first_identity.h"
#include "live_binding.h"
#include "live_internal.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/live_business.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/ui_contract.h"

#define TAG "live_start"
#define LIVE_START_RING_TIMEOUT_MS 30000U
#define LIVE_START_ANSWER_TIMEOUT_MS 15000U
#define LIVE_START_HTTP_TIMEOUT_MS 15000U
#define LIVE_START_ONLINE_TIMEOUT_MS 15000U
#define LIVE_START_CLOCK_TIMEOUT_MS 15000U
#define LIVE_START_BIND_BUDGET_MS 180000U
#define LIVE_START_CLEANUP_MARGIN_MS 10000U
#define LIVE_START_BUSY_RETRY_MS 50U
#define LIVE_START_RETRY_MS 2000U
#define LIVE_START_WORKER_STACK_BYTES 8192U
#define LIVE_START_WORKER_PRIORITY 4U
#define LIVE_START_CONTACTS_CAP 64U
#define LIVE_START_URL_MAX 256U

static xiaotai_err_t s_last_err = XIAOTAI_OK;
static char s_url[LIVE_START_URL_MAX];
static xiaotai_cloud_service_session *s_cloud_session;

/* Static lifetime descriptors and tables required by xiaotai_framework_start(). */
static xiaotai_module_t s_identity_mod;
static xiaotai_module_t s_net_mod;
static xiaotai_module_t s_live_mod;
static const xiaotai_module_t *s_modules[3];
static xiaotai_application_t s_ui_app;
static xiaotai_application_t s_console_app;
static const xiaotai_application_t *s_applications[2];

/* Serialized online/binding coordinator state (guarded by s_coord_lock). */
static xiaotai_mutex_t s_coord_lock;
static xiaotai_signal_t s_worker_sig;
static xiaotai_signal_t s_worker_done;
static atomic_bool s_sync_ready;
static bool s_worker_running;
static bool s_worker_stop;
static bool s_net_up;
static uint32_t s_net_gen;
static bool s_mac_valid;
static uint8_t s_mac[XIAOTAI_IDENTITY_MAC_BYTES];
static bool s_online_active;
static uint32_t s_online_net_gen;
static bool s_profile_dirty;
static bool s_bind_started;
static uint64_t s_bind_gen;
static uint64_t s_pending_bind_gen;

static void ensure_sync(void)
{
    if (!atomic_load(&s_sync_ready)) {
        if (xiaotai_mutex_init(&s_coord_lock) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_worker_sig) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_worker_done) == XIAOTAI_OK) {
            atomic_store(&s_sync_ready, true);
        }
    }
}

static void coord_lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_coord_lock, XIAOTAI_WAIT_FOREVER);
}

static void coord_unlock(void) { xiaotai_mutex_unlock(&s_coord_lock); }

static void wake_worker(void)
{
    if (atomic_load(&s_sync_ready)) {
        xiaotai_signal_give(&s_worker_sig);
    }
}

static void copy_bounded(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strnlen(src, cap - 1U);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool version_text_valid(const char *v)
{
    return v != NULL && v[0] >= '0' && v[0] <= '9';
}

static void build_profile_fields(xiaotai_cloud_service_profile_fields *out)
{
    memset(out, 0, sizeof(*out));
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    copy_bounded(out->version, sizeof(out->version), version_text_valid(fw.version) ? fw.version : "3.0.0-dev");
    copy_bounded(out->chip, sizeof(out->chip), (fw.chip && fw.chip[0]) ? fw.chip : "generic");
    copy_bounded(out->board, sizeof(out->board), "xiaotai");
    copy_bounded(out->family, sizeof(out->family), "xiaotai");
}

static void ensure_clock_synced(void)
{
    if (xiaotai_clock_synced()) return;
    static const char *const k_time_servers[] = {"ntp.aliyun.com", "pool.ntp.org"};
    static const xiaotai_clock_config_t k_clock_cfg = {
        .servers = k_time_servers,
        .server_count = sizeof(k_time_servers) / sizeof(k_time_servers[0]),
        .timezone = "CST-8",
        .probe = true,
    };
    (void)xiaotai_clock_init(&k_clock_cfg);
    (void)xiaotai_clock_sync(LIVE_START_CLOCK_TIMEOUT_MS);
}

static void owner_trigger_first_bind(void *ctx)
{
    (void)ctx;
    coord_lock();
    const uint64_t gen = s_pending_bind_gen;
    s_pending_bind_gen = 0U;
    coord_unlock();
    if (gen == 0U) return;
    const xiaotai_err_t err = xiaotai_live_first_bind_start(gen);
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY) {
        coord_lock();
        s_bind_started = false;
        coord_unlock();
        XIAOTAI_LOGW(TAG, "first bind start returned %d", (int)err);
    }
}

static void publish_profile_and_contacts(xiaotai_cloud_service_session *session, bool fetch_contacts)
{
    xiaotai_cloud_service_profile_fields profile = {0};
    build_profile_fields(&profile);
    const xiaotai_err_t perr = xiaotai_cloud_service_profile(session, &profile);
    if (perr != XIAOTAI_OK) {
        XIAOTAI_LOGW(TAG, "cloud profile publish returned %d", (int)perr);
    }

    if (!fetch_contacts) return;
    xiaotai_cloud_service_contact *items =
        (xiaotai_cloud_service_contact *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof(*items));
    if (!items) return;
    xiaotai_cloud_service_contact_stats stats = {0};
    const xiaotai_err_t cerr = xiaotai_cloud_service_contacts(session, items, LIVE_START_CONTACTS_CAP, &stats);
    if (cerr == XIAOTAI_OK) {
        (void)xiaotai_live_set_contacts(items, stats.count);
    }
    xiaotai_mem_free(items);
}

static void stop_cloud_online_session(xiaotai_cloud_service_session *session)
{
    if (session) {
        (void)xiaotai_cloud_service_online_stop(session);
    }
    coord_lock();
    s_online_active = false;
    s_online_net_gen = 0U;
    s_profile_dirty = false;
    coord_unlock();
    (void)xiaotai_live_set_online(false, 0U);
    (void)xiaotai_live_set_resident(false);
}

static xiaotai_err_t bring_cloud_online(xiaotai_cloud_service_session *session,
                                        const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES], uint32_t net_gen)
{
    (void)xiaotai_live_start_bind_fingerprint(mac);
    ensure_clock_synced();

    xiaotai_identity_t id = {0};
    xiaotai_err_t err = xiaotai_identity_get(&id);
    if (err != XIAOTAI_OK) {
        xiaotai_identity_wipe(&id, sizeof(id));
        return err;
    }

    xiaotai_cloud_service_login_fields login = {0};
    copy_bounded(login.identity.device_id, sizeof(login.identity.device_id), id.device_id);
    copy_bounded(login.identity.device_key, sizeof(login.identity.device_key), id.device_key);
    err = xiaotai_identity_fingerprint(mac, login.fingerprint, sizeof(login.fingerprint));

    char client_id[XIAOTAI_IDENTITY_CLIENT_ID_MAX + 1U] = {0};
    if (err == XIAOTAI_OK) {
        err = xiaotai_identity_client_id(mac, client_id, sizeof(client_id));
    }
    xiaotai_identity_wipe(&id, sizeof(id));

    if (err == XIAOTAI_OK) {
        err = xiaotai_cloud_service_session_login_with_client_id(
            session, &login, client_id[0] ? client_id : NULL, LIVE_START_HTTP_TIMEOUT_MS);
    }
    xiaotai_cloud_service_identity_clear(&login.identity);
    xiaotai_identity_wipe(&login, sizeof(login));
    xiaotai_identity_wipe(client_id, sizeof(client_id));
    if (err != XIAOTAI_OK) {
        if (err != XIAOTAI_ERR_BUSY) {
            XIAOTAI_LOGW(TAG, "cloud login failed: %d", (int)err);
        }
        return err;
    }

    err = xiaotai_cloud_service_online_start(session, LIVE_START_ONLINE_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        if (err != XIAOTAI_ERR_BUSY) {
            XIAOTAI_LOGW(TAG, "cloud online start failed: %d", (int)err);
        }
        return err;
    }

    uint64_t online_gen = 0U;
    (void)xiaotai_cloud_service_online_generation(session, &online_gen);

    coord_lock();
    s_online_active = true;
    s_online_net_gen = net_gen;
    s_profile_dirty = false;
    coord_unlock();

    publish_profile_and_contacts(session, true);
    (void)xiaotai_live_set_online(true, online_gen);
    (void)xiaotai_live_set_resident(true);
    return XIAOTAI_OK;
}

static void live_online_worker(void *arg)
{
    xiaotai_cloud_service_session *session = (xiaotai_cloud_service_session *)arg;
    for (;;) {
        coord_lock();
        const bool stopping = s_worker_stop;
        const bool net_up = s_net_up;
        const uint32_t net_gen = s_net_gen;
        const bool mac_valid = s_mac_valid;
        uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES];
        memcpy(mac, s_mac, sizeof(mac));
        const bool online_active = s_online_active;
        const uint32_t online_net_gen = s_online_net_gen;
        const bool profile_dirty = s_profile_dirty;
        const bool bind_started = s_bind_started;
        coord_unlock();

        if (stopping) {
            if (online_active) stop_cloud_online_session(session);
            break;
        }

        if (!net_up) {
            if (online_active) stop_cloud_online_session(session);
            (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
            continue;
        }

        if (!mac_valid || !session) {
            (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
            continue;
        }

        /* Network generation changed while online: stop old online session first. */
        if (online_active && net_gen != 0U && net_gen != online_net_gen) {
            stop_cloud_online_session(session);
            continue;
        }

        const xiaotai_identity_state_t id_state = xiaotai_identity_state();
        if (id_state == XIAOTAI_IDENTITY_ABSENT || id_state == XIAOTAI_IDENTITY_INCOMPLETE) {
            if (online_active) stop_cloud_online_session(session);
            if (!bind_started) {
                const xiaotai_err_t cfg_err = xiaotai_live_start_bind_fingerprint(mac);
                if (cfg_err == XIAOTAI_OK) {
                    coord_lock();
                    ++s_bind_gen;
                    if (s_bind_gen == 0U) s_bind_gen = 1U;
                    s_bind_started = true;
                    s_pending_bind_gen = s_bind_gen;
                    coord_unlock();
                    if (xiaotai_run(owner_trigger_first_bind, NULL) != XIAOTAI_OK) {
                        coord_lock();
                        s_bind_started = false;
                        s_pending_bind_gen = 0U;
                        coord_unlock();
                        (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_RETRY_MS);
                        continue;
                    }
                } else if (cfg_err != XIAOTAI_ERR_BUSY) {
                    (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_RETRY_MS);
                    continue;
                }
            }
            (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
            continue;
        }

        if (id_state != XIAOTAI_IDENTITY_VALID) {
            (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
            continue;
        }

        if (!online_active) {
            const xiaotai_err_t oerr = bring_cloud_online(session, mac, net_gen);
            if (oerr != XIAOTAI_OK) {
                const uint32_t wait_ms = (oerr == XIAOTAI_ERR_BUSY) ? LIVE_START_BUSY_RETRY_MS : LIVE_START_RETRY_MS;
                (void)xiaotai_signal_take(&s_worker_sig, wait_ms);
                continue;
            }
            continue;
        }

        if (profile_dirty) {
            coord_lock();
            s_profile_dirty = false;
            coord_unlock();
            uint64_t online_gen = 0U;
            if (xiaotai_cloud_service_online_generation(session, &online_gen) == XIAOTAI_OK) {
                publish_profile_and_contacts(session, false);
                (void)xiaotai_live_set_online(true, online_gen);
            }
            continue;
        }

        (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
    }

    coord_lock();
    s_worker_running = false;
    coord_unlock();
    xiaotai_signal_give(&s_worker_done);
    xiaotai_task_exit();
}

static void stop_online_worker(void)
{
    if (!atomic_load(&s_sync_ready)) return;
    coord_lock();
    const bool running = s_worker_running;
    s_worker_stop = true;
    coord_unlock();
    if (running) {
        xiaotai_signal_give(&s_worker_sig);
        (void)xiaotai_signal_take(&s_worker_done, 5000U);
    }
    coord_lock();
    s_worker_stop = false;
    s_net_up = false;
    s_net_gen = 0U;
    s_mac_valid = false;
    memset(s_mac, 0, sizeof(s_mac));
    s_online_active = false;
    s_online_net_gen = 0U;
    s_profile_dirty = false;
    s_bind_started = false;
    s_pending_bind_gen = 0U;
    coord_unlock();
}

static void on_net_up_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    (void)xiaotai_live_refresh_net_snapshot();
    coord_lock();
    s_net_up = true;
    if (event && event->args.value > 0) {
        s_net_gen = (uint32_t)event->args.value;
    }
    coord_unlock();
    wake_worker();
}

static void on_net_mac_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != XIAOTAI_IDENTITY_MAC_BYTES) return;
    coord_lock();
    memcpy(s_mac, event->data, XIAOTAI_IDENTITY_MAC_BYTES);
    s_mac_valid = true;
    if (event->args.value > 0) {
        s_net_gen = (uint32_t)event->args.value;
    }
    coord_unlock();
    wake_worker();
}

static void on_net_down_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    (void)xiaotai_live_refresh_net_snapshot();
    coord_lock();
    s_net_up = false;
    coord_unlock();
    wake_worker();
}

static void on_net_provision_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    (void)xiaotai_live_refresh_net_snapshot();
}

static void on_call_signal_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_call_signal)) return;
    xiaotai_cloud_service_call_signal sig;
    memcpy(&sig, event->data, sizeof(sig));
    (void)xiaotai_live_feed_call_signal(&sig);
}

static void on_rtc_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}

static void on_presence_changed_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event) return;
    if (event->args.value == 0) {
        (void)xiaotai_live_set_online(false, 0U);
        return;
    }
    coord_lock();
    const bool active = s_online_active;
    if (active) s_profile_dirty = true;
    coord_unlock();
    if (active) wake_worker();
}

static xiaotai_err_t live_bind_action_bridge(xiaotai_ui_action_t action, uint64_t generation, bool from_external,
                                             void *ctx)
{
    (void)ctx;
    return xiaotai_live_binding_action(action, generation, from_external);
}

static void live_bind_state_bridge(const xiaotai_ui_binding_t *binding, void *ctx)
{
    (void)ctx;
    if (!binding) return;
    (void)xiaotai_live_set_binding(binding);
    if (binding->state == XIAOTAI_UI_BOUND) {
        coord_lock();
        s_bind_started = false;
        coord_unlock();
        wake_worker();
    } else if (binding->state == XIAOTAI_UI_BIND_FAILED || binding->state == XIAOTAI_UI_UNBOUND) {
        coord_lock();
        s_bind_started = false;
        coord_unlock();
    }
}

static void live_start_cleanup_session(void)
{
    stop_online_worker();
    xiaotai_live_binding_reset();
    xiaotai_live_set_bind_hooks(NULL);
    xiaotai_live_set_cloud(NULL, NULL);
    xiaotai_live_set_media(NULL);
    if (s_cloud_session != NULL) {
        for (unsigned tries = 0U; tries < 50U && s_cloud_session != NULL; ++tries) {
            const xiaotai_err_t derr = xiaotai_cloud_service_session_destroy(&s_cloud_session);
            if (derr == XIAOTAI_OK) break;
            xiaotai_delay_ms(10U);
        }
        s_cloud_session = NULL;
    }
}

static xiaotai_err_t live_module_init(void)
{
    ensure_sync();
    live_start_cleanup_session();

    if (s_url[0] != '\0') {
        xiaotai_cloud_service_session_options opts = {
            .http_ms = LIVE_START_HTTP_TIMEOUT_MS,
            .bind_budget_ms = LIVE_START_BIND_BUDGET_MS,
            .cleanup_margin_ms = LIVE_START_CLEANUP_MARGIN_MS,
        };
        const size_t url_len = strnlen(s_url, sizeof(opts.builtin_url));
        if (url_len >= sizeof(opts.builtin_url)) {
            XIAOTAI_LOGE(TAG, "discovery url exceeds cloud session capacity");
            return XIAOTAI_ERR_INVALID_SIZE;
        }
        memcpy(opts.builtin_url, s_url, url_len + 1U);
        const xiaotai_err_t serr = xiaotai_cloud_service_session_create(&opts, &s_cloud_session);
        if (serr != XIAOTAI_OK) {
            XIAOTAI_LOGE(TAG, "cloud session create failed: %d", (int)serr);
            return serr;
        }
    }

    const xiaotai_live_media_ops_t media_ops = xiaotai_live_media_ops_production();
    const xiaotai_live_cloud_ops_t cloud_ops = xiaotai_live_cloud_ops_production();
    const xiaotai_live_bind_hooks_t bind_hooks = {
        .on_action = live_bind_action_bridge,
        .ctx = NULL,
    };
    xiaotai_live_set_media(&media_ops);
    xiaotai_live_set_cloud(s_cloud_session, &cloud_ops);
    xiaotai_live_set_bind_hooks(&bind_hooks);

    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof(cfg),
        .ring_timeout_ms = LIVE_START_RING_TIMEOUT_MS,
        .answer_timeout_ms = LIVE_START_ANSWER_TIMEOUT_MS,
    };
    xiaotai_err_t err = xiaotai_live_register(&cfg);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.up", on_net_up_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.live.mac", on_net_mac_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.down", on_net_down_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.provision", on_net_provision_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.changed", on_presence_changed_event, NULL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, on_call_signal_event, NULL);
    }
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, on_rtc_event, NULL);
    }
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE(TAG, "live module init failed: %d", (int)err);
        live_start_cleanup_session();
        return err;
    }

    xiaotai_ui_binding_t initial_bind = {0};
    initial_bind.state = (xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID)
                             ? (uint8_t)XIAOTAI_UI_BOUND
                             : (uint8_t)XIAOTAI_UI_UNBOUND;
    (void)xiaotai_live_set_binding(&initial_bind);
    return XIAOTAI_OK;
}

static void live_module_start(void)
{
    (void)xiaotai_live_refresh_net_snapshot();
    if (!s_cloud_session || !atomic_load(&s_sync_ready)) return;

    coord_lock();
    if (s_worker_running) {
        coord_unlock();
        return;
    }
    s_worker_stop = false;
    s_worker_running = true;
    coord_unlock();
    while (xiaotai_signal_take(&s_worker_done, 0U)) {}

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_online",
        .entry = live_online_worker,
        .arg = s_cloud_session,
        .stack_bytes = LIVE_START_WORKER_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = LIVE_START_WORKER_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        coord_lock();
        s_worker_running = false;
        coord_unlock();
        XIAOTAI_LOGE(TAG, "live online worker create failed: %d", (int)err);
    }
}

xiaotai_err_t xiaotai_live_start_bind_fingerprint(const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES])
{
    if (!mac) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_cloud_session) return XIAOTAI_ERR_INVALID_STATE;

    char fingerprint[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U];
    const xiaotai_err_t fperr = xiaotai_identity_fingerprint(mac, fingerprint, sizeof(fingerprint));
    if (fperr != XIAOTAI_OK) return fperr;

    const xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s_cloud_session,
        fingerprint,
        LIVE_START_HTTP_TIMEOUT_MS,
        LIVE_START_BIND_BUDGET_MS,
        first_identity_read,
        first_identity_install,
        first_identity_hold,
        first_identity_release,
        live_bind_state_bridge,
        NULL);
    return xiaotai_live_binding_configure(&env);
}

xiaotai_err_t xiaotai_live_start_last_error(void) { return s_last_err; }

void xiaotai_live_start_reset(void)
{
    live_start_cleanup_session();
    memset(s_url, 0, sizeof(s_url));
    memset(&s_identity_mod, 0, sizeof(s_identity_mod));
    memset(&s_net_mod, 0, sizeof(s_net_mod));
    memset(&s_live_mod, 0, sizeof(s_live_mod));
    memset(s_modules, 0, sizeof(s_modules));
    memset(&s_ui_app, 0, sizeof(s_ui_app));
    memset(&s_console_app, 0, sizeof(s_console_app));
    memset(s_applications, 0, sizeof(s_applications));
    s_last_err = XIAOTAI_OK;
}

void xiaotai_esp_app_start(const char *url, void (*boot)(void))
{
    if (xiaotai_framework_active()) {
        s_last_err = XIAOTAI_ERR_INVALID_STATE;
        XIAOTAI_LOGE(TAG, "cannot start: framework already active");
        return;
    }

    s_last_err = XIAOTAI_OK;

    /* Step 1: Run optional board boot hook once before HAL initialization. */
    if (boot != NULL) {
        boot();
    }

    /* Step 2: Prepare board HAL capabilities and handle-less display/input callbacks. */
    uint32_t available_needs = 0U;
    xiaotai_live_display_t display = {0};
    xiaotai_err_t err = xiaotai_hal_live_prepare(&available_needs, &display);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "hal live prepare failed: %d", (int)err);
        return;
    }

    /* Step 3: Acquire generation-scoped L4a media frame pump callbacks. */
    xiaotai_live_pump_t pump = {0};
    err = xiaotai_net_live_pump_get(&pump);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "net live pump get failed: %d", (int)err);
        return;
    }

    /* Step 4: Install display/input value callbacks into L1 status_panel. */
    err = xiaotai_live_ui_install(&display);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "live ui install failed: %d", (int)err);
        return;
    }

    /* Step 5: Install L4a network snapshot and media pump callbacks into L2 business. */
    err = xiaotai_live_business_install(xiaotai_net_live_snapshot, &pump);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "live business install failed: %d", (int)err);
        return;
    }

    /* Step 6: Assemble static module/application descriptors and start framework. */
    xiaotai_module_t net_mod = {0};
    err = xiaotai_net_live_module(url, &net_mod);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "net live module failed: %d", (int)err);
        return;
    }

    xiaotai_application_t ui_app = {0};
    err = xiaotai_live_ui_app(&ui_app);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "live ui app failed: %d", (int)err);
        return;
    }

    xiaotai_application_t console_app = {0};
    err = xiaotai_live_console_app(&console_app);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "live console app failed: %d", (int)err);
        return;
    }

    memset(s_url, 0, sizeof(s_url));
    if (url != NULL && url[0] != '\0') {
        const size_t url_len = strnlen(url, sizeof(s_url));
        if (url_len >= sizeof(s_url)) {
            s_last_err = XIAOTAI_ERR_INVALID_SIZE;
            XIAOTAI_LOGE(TAG, "discovery url too long");
            return;
        }
        memcpy(s_url, url, url_len + 1U);
    }

    s_identity_mod = (xiaotai_module_t){
        .name = "identity",
        .init = xiaotai_engine_identity_init,
    };
    s_net_mod = net_mod;
    s_live_mod = (xiaotai_module_t){
        .name = "live",
        .init = live_module_init,
        .start = live_module_start,
    };
    s_modules[0] = &s_identity_mod;
    s_modules[1] = &s_net_mod;
    s_modules[2] = &s_live_mod;

    s_ui_app = ui_app;
    s_console_app = console_app;
    s_applications[0] = &s_ui_app;
    s_applications[1] = &s_console_app;

    const xiaotai_framework_config_t fw_cfg = {
        .modules = s_modules,
        .module_count = sizeof(s_modules) / sizeof(s_modules[0]),
        .applications = s_applications,
        .application_count = sizeof(s_applications) / sizeof(s_applications[0]),
        .available_needs = available_needs,
        .reserve_owner_terminal = true,
    };
    err = xiaotai_framework_start(&fw_cfg);
    if (err != XIAOTAI_OK) {
        s_last_err = err;
        XIAOTAI_LOGE(TAG, "framework start failed: %d", (int)err);
        live_start_cleanup_session();
        memset(s_url, 0, sizeof(s_url));
        return;
    }
}
