// SPDX-License-Identifier: MIT
#pragma once
/* Private to the cloud startup worker and its owner callbacks. The owner
 * creates one session. Join the worker before releasing that session. */
#include "live_start.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "live_binding.h"
#include "xiaotai/live_business.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/ui_contract.h"

#define TAG "live_start"
#ifndef XIAOTAI_BOARD_ID
#define XIAOTAI_BOARD_ID "xiaotai"
#endif
/* Set only for boards whose manifest writes "profile_model": the model name
 * already deployed firmware reported for this hardware. */
#ifndef XIAOTAI_PROFILE_MODEL
#define XIAOTAI_PROFILE_MODEL XIAOTAI_BOARD_ID
#endif
#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
#define LIVE_START_RING_TIMEOUT_MS (XIAOTAI_PRODUCT_RING_TIMEOUT_S * 1000U)
#else
#define LIVE_START_RING_TIMEOUT_MS 30000U
#endif
#define LIVE_START_ANSWER_TIMEOUT_MS 15000U
#define LIVE_START_HTTP_TIMEOUT_MS 15000U
#define LIVE_START_ONLINE_TIMEOUT_MS 15000U
#define LIVE_START_CLOCK_TIMEOUT_MS 15000U
#define LIVE_START_BIND_CLOCK_TIMEOUT_MS 1000U
#define LIVE_START_CLOCK_STEP_MS 50U
#define LIVE_START_BIND_BUDGET_MS 180000U
#define LIVE_START_CLEANUP_MARGIN_MS 10000U
#define LIVE_START_BUSY_RETRY_MS 50U
#define LIVE_START_RETRY_MS 2000U
#define LIVE_START_BIND_RETRY_MAX_MS 60000U
#define LIVE_START_CONTACTS_RETRY_BASE_MS 2000U
#define LIVE_START_CONTACTS_RETRY_MAX_MS 60000U
#define LIVE_START_WORKER_STACK_BYTES 8192U
#define LIVE_START_WORKER_STACK_BYTES_EXTERNAL 16384U
#define LIVE_START_WORKER_PRIORITY 4U
#define LIVE_START_CONTACTS_CAP 64U
#define LIVE_START_PENDING_SIG_CAP 8U
#define LIVE_START_FACTORY_RESET_NET_TIMEOUT_MS 5000U
#define LIVE_START_FACTORY_RESET_OWNER_RETRY_MS 20U
#define LIVE_START_FACTORY_RESET_OWNER_RETRY_MAX 50U
#define LIVE_START_FACTORY_RESET_STOP_RETRY_MAX 10U

/* Startup may finish after the first profile reply. Neither alone is enough. */
enum {
    BOOT_STARTED = 1U,
    BOOT_FAILED = 2U,
    BOOT_UNBOUND = 4U,
    BOOT_BOUND = 8U,
    BOOT_PROFILE_ACCEPTED = 16U,
};
typedef struct {
    enum { DEVICE_SIGNAL, VOIP_SIGNAL, ROOM_SIGNAL } kind;
    union {
        xiaotai_cloud_service_call_signal device;
        xiaotai_cloud_service_voip_signal voip;
        xiaotai_cloud_service_room_signal room;
    };
} pending_signal_t;

/* The worker and owner take cloud_coord_lock for shared link and worker
 * fields. The worker owns session rotation until it joins at shutdown. */
typedef struct {
    bool net_up;
    uint32_t net_gen;
    int64_t net_refresh_due_us;
    uint32_t net_refresh_gen, net_refresh_job, net_refresh_serial;
    bool mac_valid;
    uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES];
    bool active;
    bool starting;
    bool pending_drain_ready;
    bool stop_pending;
    uint32_t session_net_gen;
    uint64_t gen;
    uint32_t identity_gen;
    uint8_t login_mac[XIAOTAI_IDENTITY_MAC_BYTES];
    uint64_t revoked_login;
    xiaotai_cloud_service_connection notices[LIVE_START_PENDING_SIG_CAP];
    size_t notice_count;
    uint64_t pending_drain_gen;
    int64_t next_retry_us;
    uint32_t retry_net_gen;
    bool profile_dirty;
    bool stats_log_dirty;
    pending_signal_t pending_signals[LIVE_START_PENDING_SIG_CAP];
    size_t pending_sig_head;
    size_t pending_sig_count;
    xiaotai_media_video_capabilities_t video;
} cloud_link_t;
extern cloud_link_t cloud_link;

typedef struct {
    xiaotai_signal_t sig;
    xiaotai_signal_t done;
    bool running;
    bool stop;
} cloud_worker_t;
extern cloud_worker_t cloud_worker;

extern atomic_uint cloud_boot_health;
void cloud_accept_profile_locked(uint32_t identity);
extern atomic_bool cloud_sync_ready;

/* Cross-unit operations. All *_locked calls require the coordinator lock. */
void cloud_reset_step(xiaotai_cloud_service_session *session, uint32_t factory_reset_gen,
                      bool factory_reset_finish_pending, bool needs_stop);
void cloud_coord_lock(void);
void cloud_coord_unlock(void);
void cloud_wake_worker(void);
void cloud_copy_bounded(char *dst, size_t cap, const char *src);
void cloud_refresh_diagnostics(void);
void cloud_refresh_views(void *ctx);
void cloud_publish_online(bool online, uint64_t generation);
xiaotai_media_status_t cloud_live_video_capabilities(xiaotai_media_video_capabilities_t *out);
void cloud_net_refresh_locked(bool busy);
void cloud_retry_net_refresh(void);
void cloud_log_mqtt_stats(xiaotai_cloud_service_session *session, const char *reason);
xiaotai_err_t cloud_stop_session(xiaotai_cloud_service_session *session);
void cloud_on_net_up_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_net_mac_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_net_down_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_net_provision_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_call_signal_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_presence_changed_event(const xiaotai_event_t *event, void *ctx);
void cloud_on_presence_heartbeat_event(const xiaotai_event_t *event, void *ctx);
void cloud_bind_retry_clear_locked(void);
void cloud_handle_bound_receipt_busy(void);
uint32_t cloud_rebind_pending(void);
void cloud_post_rebind(void);
void cloud_on_unbind(const xiaotai_event_t *event, void *ctx);
void cloud_on_revoked_login(const xiaotai_event_t *event, void *ctx);
void cloud_revoke_login(uint64_t online);
bool cloud_check_revocation(xiaotai_cloud_service_session *session);
bool cloud_replace_session(xiaotai_cloud_service_session **session);
void cloud_confirm_revocation(uint32_t identity, uint32_t network, const uint8_t *mac, uint64_t online);
void cloud_finish_rebind(void);
void cloud_forget_rebind_locked(void);
void cloud_binding_stop_locked(void);
bool cloud_local_confirm_locked(void);
typedef struct {
    bool started;
    bool cancelled;
    bool rebinding;
    bool draining;
    int64_t next_retry_us;
} cloud_bind_snapshot_t;
cloud_bind_snapshot_t cloud_binding_snapshot_locked(void);
bool cloud_reset_pending_locked(void);
uint32_t cloud_reset_snapshot_locked(bool *finish_pending);
uint32_t cloud_reset_stop_locked(bool *release_hold);
xiaotai_err_t cloud_live_bind_action_bridge(uint8_t action, uint64_t generation, bool from_external,
                                             void *ctx);
void cloud_cancel_pending_bind(void);
void cloud_live_bind_expiry_bridge(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason, void *ctx);
void cloud_live_bind_state_bridge(const xiaotai_ui_binding_t *binding, void *ctx);
xiaotai_err_t cloud_sync_contacts(xiaotai_cloud_service_session *session);
xiaotai_err_t cloud_live_contacts_refresh_bridge(void *ctx);
void cloud_on_contacts_updated(const xiaotai_event_t *event, void *ctx);
xiaotai_err_t cloud_live_reprovision_bridge(void *ctx);
void cloud_on_net_reprovision_done_event(const xiaotai_event_t *event, void *ctx);
xiaotai_err_t cloud_live_factory_reset_bridge(void *ctx);
void cloud_online_worker(void *arg);
void cloud_stop_online_worker(void);

bool cloud_ensure_clock_synced(uint32_t timeout_ms, uint32_t net_gen);
void cloud_request_binding(const uint8_t *mac, const cloud_bind_snapshot_t *binding, uint32_t idle_wait);
void cloud_login_step(xiaotai_cloud_service_session *session, const uint8_t *mac, uint32_t net_gen,
                      uint32_t online_retry_net_gen, int64_t online_next_retry_us, uint32_t idle_wait);
void cloud_reconnect_profile(xiaotai_cloud_service_session *session);
void cloud_contacts_session_locked(bool connected);
bool cloud_contacts_due_locked(int64_t *next_us);

/* Only the startup adapter knows the live implementation. The worker
 * borrows these callbacks for the lifetime of the session. */
typedef struct {
    void (*deliver)(const pending_signal_t *);
    void (*profile)(xiaotai_cloud_service_profile_fields *);
    xiaotai_err_t (*refresh_network)(void);
    void (*video_caps)(xiaotai_media_video_capabilities_t);
    xiaotai_err_t (*clock_ready)(bool, int64_t);
    xiaotai_err_t (*resident)(bool);
    xiaotai_err_t (*device_id)(const char *);
    xiaotai_err_t (*binding)(const xiaotai_ui_binding_t *);
    xiaotai_err_t (*expiry)(const xiaotai_cloud_service_expiry *, uint8_t);
    void (*reset_failed)(void);
    bool (*online)(void);
    void (*wipe)(void *, size_t);
    uint64_t (*begin_contacts)(uint64_t);
    void (*cancel_contacts)(void);
    xiaotai_err_t (*commit_contacts)(uint64_t, const xiaotai_cloud_service_contact *, size_t,
                                     const xiaotai_cloud_service_wechat_entry *, size_t);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    void (*pause)(void);
    void (*resume)(void);
    bool (*idle)(void);
#endif
} cloud_business_t;
extern const cloud_business_t cloud_business;
