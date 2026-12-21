// SPDX-License-Identifier: MIT
#include "mqtt_stop.h"
#include "xiaotai/port/atomic.h"

/* One active job plus four queued pointers. The executor never takes the
 * submission lock; a blocked cleanup cannot hold up another admission. */
static xiaotai_queue_t jobs;
static xiaotai_task_t executor;
static atomic_bool ready;
static atomic_flag submitting = ATOMIC_FLAG_INIT;
static uint64_t last_ticket;

xiaotai_err_t mqtt_stop_init(mqtt_stop_t *s, const mqtt_stop_ops_t *ops)
{
    *s = (mqtt_stop_t){.ops = ops, .phase = MQTT_STOPPED};
    return xiaotai_events_init(&s->done);
}

void mqtt_stop_deinit(mqtt_stop_t *s)
{
    xiaotai_events_deinit(&s->done);
}

bool mqtt_stop_quiescent(const mqtt_stop_t *s)
{
    return s->phase == MQTT_STOPPED && !s->waiters;
}

bool mqtt_stop_forbidden(void)
{
    return xiaotai_in_isr() || (atomic_load(&ready) && xiaotai_task_is_current(&executor));
}

static mqtt_stop_t *state(xiaotai_mqtt_t *c)
{
    return (mqtt_stop_t *)(void *)c;
}

static xiaotai_err_t finish(xiaotai_mqtt_t *c)
{
    mqtt_stop_t *s = state(c);
    bool ok = s->ops->cleanup(c) == XIAOTAI_OK;
    s->phase = ok ? MQTT_STOPPED : MQTT_ISOLATED;
    if (s->ticket) xiaotai_events_set(&s->done, 1);
    return ok ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static void run(void *unused)
{
    (void)unused;
    for (;;) {
        xiaotai_mqtt_t *c;
        if (!xiaotai_queue_receive(&jobs, &c, XIAOTAI_WAIT_FOREVER)) continue;
        const mqtt_stop_ops_t *ops = state(c)->ops;
        ops->lock(c);
        finish(c);
        ops->unlock(c);
    }
}

static bool ensure_executor(void)
{
    if (atomic_load(&ready)) return true;
    if (xiaotai_queue_init(&jobs, 4, sizeof(xiaotai_mqtt_t *), XIAOTAI_MEM_INTERNAL) != XIAOTAI_OK)
        return false;
    const xiaotai_task_config_t cfg = {
        .name = "mqtt_cleanup", .entry = run, .stack_bytes = 4096,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 4, .core = XIAOTAI_CORE_ANY,
    };
    if (xiaotai_task_create(&cfg, &executor) != XIAOTAI_OK) {
        xiaotai_queue_deinit(&jobs);
        return false;
    }
    atomic_store(&ready, true);
    return true;
}

static xiaotai_err_t stop(xiaotai_mqtt_t *c, uint64_t *out)
{
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    if (mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;
    mqtt_stop_t *s = state(c);
    const mqtt_stop_ops_t *ops = s->ops;
    ops->lock(c);
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (ops->owner(c)) goto done;
    if (!out && s->phase == MQTT_STOPPED) {
        rc = XIAOTAI_OK;
        goto done;
    }
    if (s->phase != MQTT_STARTED &&
        !(s->phase == MQTT_ISOLATED && s->retry_safe && !s->waiters)) goto done;
    if (out) {
        /* Serialize the non-wrapping 64-bit counter even on 32-bit targets.
         * The executor must acquire this client's lock before consuming it. */
        while (atomic_flag_test_and_set(&submitting)) xiaotai_delay_ms(1);
        bool queued = last_ticket != UINT64_MAX && ensure_executor() && xiaotai_queue_send(&jobs, &c, 0);
        if (queued) *out = ++last_ticket;
        atomic_flag_clear(&submitting);
        if (!queued) {
            rc = XIAOTAI_ERR_NO_MEM;
            goto done;
        }
        xiaotai_events_clear(&s->done, 1);
    }
    s->ticket = out ? *out : 0;
    s->retry_safe = false;
    s->phase = MQTT_STOPPING;
    rc = out ? XIAOTAI_OK : finish(c);
done:
    ops->unlock(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_stop(xiaotai_mqtt_t *c)
{
    return stop(c, NULL);
}

xiaotai_err_t xiaotai_mqtt_request_stop(xiaotai_mqtt_t *c, xiaotai_mqtt_stop_ticket_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = 0;
    return stop(c, out);
}

xiaotai_err_t xiaotai_mqtt_wait_stopped(xiaotai_mqtt_t *c, xiaotai_mqtt_stop_ticket_t ticket, uint32_t ms)
{
    if (!c || !ticket) return XIAOTAI_ERR_INVALID_ARG;
    if (mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;
    const uint64_t start = (uint64_t)xiaotai_time_us();
    const uint64_t budget = (uint64_t)ms * 1000;
    mqtt_stop_t *s = state(c);
    const mqtt_stop_ops_t *ops = s->ops;
    ops->lock(c);
    if (ticket != s->ticket || ops->owner(c)) {
        ops->unlock(c);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    ++s->waiters;
    while (s->phase == MQTT_STOPPING) {
        const uint64_t elapsed = (uint64_t)xiaotai_time_us() - start;
        if (elapsed >= budget) break;
        const uint64_t left = budget - elapsed;
        /* Avoid WAIT_FOREVER and overflow in tick conversions. */
        uint32_t slice = left > 60000000 ? 60000 : (uint32_t)((left + 999) / 1000);
        ops->unlock(c);
        xiaotai_events_wait(&s->done, 1, true, false, slice);
        ops->lock(c);
    }
    --s->waiters;
    xiaotai_err_t rc = s->phase == MQTT_STOPPING ? XIAOTAI_ERR_TIMEOUT :
                       s->phase == MQTT_STOPPED ? XIAOTAI_OK : XIAOTAI_FAIL;
    ops->unlock(c);
    return rc;
}
