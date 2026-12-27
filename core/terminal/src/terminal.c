// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/terminal.h"

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai_terminal_config.h"
#include "terminal_product.h"

/* The framework owner registers and switches applications. Rendering and
 * input handling stay in the UI and use only snapshots and actions. */
static const char *const dependencies[] = {"terminal", NULL};
static const xiaotai_application_t home = {
    .name = XIAOTAI_PRODUCT_HOME, .modules = dependencies,
    .needs = XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY,
};
static const xiaotai_application_t communication = {
    .name = "voice_intercom", .modules = dependencies,
    .needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT,
};
#if XT_ENABLE_RECORDER
static const xiaotai_application_t capture = {
    .name = "recorder", .modules = dependencies,
    .needs = XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_PCM_IN,
};
#endif
static const xiaotai_application_t *const applications[] = {
    &home, &communication,
#if XT_ENABLE_RECORDER
    &capture,
#endif
};

static void select_application(xiaotai_terminal_actor_t actor)
{
    const char *name = actor == XT_IDLE || actor == XT_AI ? home.name : communication.name;
#if XT_ENABLE_RECORDER
    if (actor == XT_RECORDER) name = capture.name;
#endif
    (void)xiaotai_app_switch(name);
}

/* One mailbox per independent acquisition, never a pointer to a waiter's
 * stack. A caller can abandon a request even after the owner has dequeued it.
 * Only the owner writes the session and lease keys. */
enum { FREE, PREPARING, WAITING, DECIDING, REPLIED, ABANDONED };
enum { HANDOFF_MS = 250, REAP_MS = 500 };
typedef struct {
    atomic_uint phase;
    xiaotai_signal_t reply;
    xiaotai_terminal_actor_t requested;
    int64_t until;
    _Atomic uint32_t ticket;
    xiaotai_lease_key_t key;
    uint32_t resources;
} channel_t;

static channel_t channels[XT_PATH_COUNT];
static xiaotai_terminal_state_t session;
static xiaotai_lease_key_t link;
static uint32_t watchdog;
static atomic_bool ready;

static const char *activity(xiaotai_terminal_actor_t actor)
{
    switch (actor) {
    case XT_AI:       return XIAOTAI_ENABLE_AI_TALK ? "ai_talk" : NULL;
    case XT_WECHAT:   return XIAOTAI_ENABLE_WECHAT ? "wechat" : NULL;
    case XT_CALL:     return XIAOTAI_ENABLE_CALL ? "call" : NULL;
    case XT_ROOM:     return XIAOTAI_ENABLE_ROOM ? "room" : NULL;
    /* Audio monitoring is also available on a voice-only product. */
    case XT_LIVE:     return XT_ENABLE_MONITOR ? "monitor" : NULL;
    case XT_RECORDER: return XT_ENABLE_RECORDER ? "recorder" : NULL;
    default:          return NULL;
    }
}

static bool allowed(xiaotai_terminal_path_t path, xiaotai_terminal_actor_t actor)
{
    if (!activity(actor) || (session.actor != XT_IDLE && session.actor != actor)) return false;
    switch (path) {
    case XT_CAPTURE:
        return actor == XT_RECORDER && session.paths == 0;
    case XT_AUDIO:
        return actor != XT_RECORDER || (session.paths & (1u << XT_CAPTURE));
    case XT_VIDEO:
        return actor == XT_LIVE ? XIAOTAI_ENABLE_LIVE_VIEW :
               (actor == XT_WECHAT || actor == XT_CALL) && XIAOTAI_ENABLE_VIDEO_CALL;
    default:
        return false;
    }
}

static bool give_back(xiaotai_lease_key_t *key, uint32_t mask)
{
    if (!key->id) return true;
    xiaotai_err_t err = xiaotai_lease_confirm_return(*key, mask);
    if (err != XIAOTAI_OK) {
        xiaotai_lease_snapshot_t state;
        if (xiaotai_lease_snapshot(*key, &state) != XIAOTAI_OK ||
            (state.recovering & mask) != mask ||
            xiaotai_lease_confirm_recovery(*key, mask) != XIAOTAI_OK) return false;
    }
    *key = (xiaotai_lease_key_t){0};
    return true;
}

static void reap(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < XT_PATH_COUNT; ++i) {
        channel_t *c = &channels[i];
        if ((session.paths & (1u << i)) && !atomic_load(&c->ticket) &&
            give_back(&c->key, c->resources)) session.paths &= ~(1u << i);
    }
    if (!session.paths && give_back(&link, XIAOTAI_RESOURCE_LINK) && session.actor != XT_IDLE) {
        session.actor = XT_IDLE;
        select_application(XT_IDLE);
    }
}

/* Normally close posts reap immediately. A saturated queue must not strand
 * released hardware. Only active sessions need a fallback timer. */
static void recover(void *unused)
{
    watchdog = 0;
    reap(unused);
    if (session.paths || link.id) (void)xiaotai_timer_start(REAP_MS, recover, NULL, &watchdog);
}

static bool grant(channel_t *c)
{
    const xiaotai_terminal_path_t path = (xiaotai_terminal_path_t)(c - channels);
    const xiaotai_terminal_actor_t actor = c->requested;
    const uint32_t bit = 1u << path;
    reap(NULL);
    if ((session.paths & bit) || !allowed(path, actor) || xiaotai_time_us() >= c->until) return false;
    if (!watchdog && xiaotai_timer_start(REAP_MS, recover, NULL, &watchdog) != XIAOTAI_OK) return false;
    const uint32_t id = xiaotai_generation_next();
    xiaotai_lease_request_t req = {
        .name = activity(actor), .generation = id, .deadline_us = c->until,
        .resources = XIAOTAI_RESOURCE_LINK, .may_preempt = false,
    };
    /* The shared link outlives either half of a video call, and outlives
     * pause/save/upload on the recorder page. No competing call may steal it. */
    if (!session.paths && (link.id || xiaotai_lease_request(&req, &link) != XIAOTAI_OK)) return false;
    if (path != XT_CAPTURE) {
        req.resources = path == XT_VIDEO ? XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_SCREEN :
                                         XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT;
        if (xiaotai_lease_request(&req, &c->key) != XIAOTAI_OK) {
            reap(NULL);
            return false;
        }
        c->resources = req.resources;
    }
    atomic_store(&c->ticket, id);
    session.paths |= bit;
    if (session.actor != actor) {
        session.actor = actor;
        select_application(actor);
    }
    return true;
}

static void decide(void *ctx)
{
    channel_t *c = ctx;
    unsigned expected = WAITING;
    if (atomic_compare_exchange_strong(&c->phase, &expected, DECIDING)) {
        const bool granted = grant(c);
        expected = DECIDING;
        if (atomic_compare_exchange_strong(&c->phase, &expected, REPLIED)) {
            xiaotai_signal_give(&c->reply);
            return;
        }
        if (granted) {
            atomic_store(&c->ticket, 0);
            reap(NULL);
        }
    }
    atomic_store(&c->phase, FREE);
}

uint32_t xiaotai_terminal_open(xiaotai_terminal_path_t path, xiaotai_terminal_actor_t actor)
{
    if ((unsigned)path >= XT_PATH_COUNT || !atomic_load(&ready) ||
        xiaotai_on_owner() || xiaotai_in_isr()) return 0;
    channel_t *c = &channels[path];
    unsigned expected = FREE;
    if (!atomic_compare_exchange_strong(&c->phase, &expected, PREPARING)) return 0;
    if (atomic_load(&c->ticket)) {
        atomic_store(&c->phase, FREE);
        return 0;
    }
    c->requested = actor;
    c->until = xiaotai_time_us() + HANDOFF_MS * 1000;
    atomic_store(&c->phase, WAITING);
    if (xiaotai_run(decide, c) != XIAOTAI_OK) {
        atomic_store(&c->phase, FREE);
        return 0;
    }
    for (;;) {
        unsigned phase = atomic_load(&c->phase);
        if (phase == REPLIED) {
            uint32_t ticket = atomic_load(&c->ticket);
            atomic_store(&c->phase, FREE);
            return ticket;
        }
        int64_t left = c->until - xiaotai_time_us();
        if (left <= 0) {
            if (atomic_compare_exchange_strong(&c->phase, &phase, ABANDONED)) return 0;
        } else {
            /* phase, not a possibly delayed wakeup, identifies the reply. */
            (void)xiaotai_signal_take(&c->reply, (uint32_t)((left + 999) / 1000));
        }
    }
}

bool xiaotai_terminal_close(xiaotai_terminal_path_t path, uint32_t ticket)
{
    if ((unsigned)path >= XT_PATH_COUNT || !ticket) return false;
    if (!atomic_compare_exchange_strong(&channels[path].ticket, &ticket, 0)) return false;
    (void)xiaotai_run(reap, NULL);
    return true;
}

xiaotai_terminal_state_t xiaotai_terminal_state(void)
{
    return xiaotai_on_owner() ? session : (xiaotai_terminal_state_t){0};
}

static xiaotai_err_t guard(const char *reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    reap(NULL);
    return session.paths || link.id ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t init(void)
{
    xiaotai_err_t err = xiaotai_quiesce_guard_register("terminal", guard, NULL);
    if (err != XIAOTAI_OK) return err;
    for (unsigned i = 0; i < XT_PATH_COUNT; ++i) {
        err = xiaotai_signal_init(&channels[i].reply);
        if (err != XIAOTAI_OK) {
            while (i) xiaotai_signal_deinit(&channels[--i].reply);
            return err;
        }
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_terminal_launch(void)
{
    static const xiaotai_module_t terminal = {
        .name = "terminal", .needs = XIAOTAI_PRODUCT_NEEDS_MASK, .init = init,
    };
    static const xiaotai_module_t *const modules[] = {&terminal};
    const xiaotai_framework_config_t config = {
        .modules = modules, .module_count = 1,
        .applications = applications, .application_count = sizeof(applications) / sizeof(applications[0]),
        .home = XIAOTAI_PRODUCT_HOME, .available_needs = XT_AVAILABLE_NEEDS,
        .local_on_storage_boot_failure = true, .reserve_owner_terminal = true,
    };
    xiaotai_err_t err = xiaotai_framework_start(&config);
    if (err == XIAOTAI_OK) atomic_store(&ready, true);
    return err;
}
