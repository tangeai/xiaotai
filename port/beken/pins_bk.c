// SPDX-License-Identifier: MIT
/* Beken BK7258 GPIO (with XIAOTAI_GPIO_TASK interrupt dispatcher) and PWM
 * backends under port/common/bus.c. */
#include "bus_internal.h"
#include "bk_internal.h"

#include <driver/gpio.h>
#include <driver/pwm.h>
#include <gpio_driver.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai/port/os.h"

#define BK_GPIO_PIN_COUNT 56U
#define BK_PWM_CLOCK_HZ 26000000U
#define BK_GPIO_EVENT_QUEUE_DEPTH 32U
#define BK_GPIO_DISPATCH_STACK 3072U
#define BK_GPIO_DISPATCH_PRIO 5U

/* Registry lock protecting port/common/bus.c reservations. */
enum { REG_EMPTY = 0U, REG_INIT = 1U, REG_READY = 2U };
static atomic_uint s_reg_state XIAOTAI_BK_SPINLOCK_ATTR;
static xiaotai_mutex_t s_reg_mutex;

int bus_registry_lock(void)
{
    unsigned expected = REG_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_reg_state, &expected, REG_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        const xiaotai_err_t err = xiaotai_mutex_init(&s_reg_mutex);
        if (err != XIAOTAI_OK) {
            atomic_store_explicit(&s_reg_state, REG_EMPTY, memory_order_release);
            return err;
        }
        atomic_store_explicit(&s_reg_state, REG_READY, memory_order_release);
    } else if (expected != REG_READY) {
        return XIAOTAI_ERR_BUSY;
    }
    return xiaotai_mutex_lock(&s_reg_mutex, XIAOTAI_WAIT_FOREVER) ? XIAOTAI_OK : XIAOTAI_ERR_BUSY;
}

void bus_registry_unlock(void)
{
    xiaotai_mutex_unlock(&s_reg_mutex);
}

static xiaotai_err_t gpio_err_to_xiaotai(bk_err_t rc)
{
    switch (rc) {
    case BK_OK: return XIAOTAI_OK;
    case BK_ERR_GPIO_CHAN_ID:
    case BK_ERR_GPIO_INVALID_ID:
    case BK_ERR_GPIO_INVALID_MODE:
    case BK_ERR_GPIO_INVALID_OPERATE: return XIAOTAI_ERR_NOT_SUPPORTED;
    case BK_ERR_GPIO_INTERNAL_USED: return XIAOTAI_ERR_BUSY;
    default: return bk_err_to_xiaotai(rc);
    }
}

static bk_err_t pin_reset_hw(gpio_id_t id)
{
    (void)bk_gpio_disable_interrupt(id);
    (void)bk_gpio_disable_pull(id);
    (void)bk_gpio_disable_output(id);
    return gpio_dev_unmap(id);
}

int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level)
{
    const bool is_pull = dir == XIAOTAI_GPIO_INPUT_NO_PULL ||
                         dir == XIAOTAI_GPIO_INPUT_PULL_UP ||
                         dir == XIAOTAI_GPIO_INPUT_PULL_DOWN;
    if (pin >= BK_GPIO_PIN_COUNT) {
        return is_pull ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_NOT_FOUND;
    }
    const gpio_id_t id = (gpio_id_t)pin;
    bk_err_t rc = gpio_dev_unmap(id);
    if (rc != BK_OK) return gpio_err_to_xiaotai(rc);
    if (dir == XIAOTAI_GPIO_OUTPUT) {
        rc = bk_gpio_enable_output(id);
        if (rc == BK_OK) {
            rc = level ? bk_gpio_set_output_high(id) : bk_gpio_set_output_low(id);
        }
    } else if (dir == XIAOTAI_GPIO_INPUT) {
        rc = bk_gpio_disable_output(id);
        if (rc == BK_OK) rc = bk_gpio_enable_input(id);
    } else if (is_pull) {
        const gpio_config_t cfg = {
            .io_mode = GPIO_INPUT_ENABLE,
            .pull_mode = dir == XIAOTAI_GPIO_INPUT_PULL_UP     ? GPIO_PULL_UP_EN
                         : dir == XIAOTAI_GPIO_INPUT_PULL_DOWN ? GPIO_PULL_DOWN_EN
                                                               : GPIO_PULL_DISABLE,
            .func_mode = GPIO_SECOND_FUNC_DISABLE,
        };
        rc = bk_gpio_set_config(id, &cfg);
    } else {
        (void)pin_reset_hw(id);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (rc != BK_OK) {
        (void)pin_reset_hw(id);
    }
    return gpio_err_to_xiaotai(rc);
}

int bus_pin_write(uint32_t pin, uint32_t level)
{
    if (pin >= BK_GPIO_PIN_COUNT) return XIAOTAI_ERR_NOT_FOUND;
    const bk_err_t rc = level ? bk_gpio_set_output_high((gpio_id_t)pin)
                              : bk_gpio_set_output_low((gpio_id_t)pin);
    return bk_err_to_xiaotai(rc);
}

int bus_pin_read(uint32_t pin, uint32_t *out)
{
    if (pin >= BK_GPIO_PIN_COUNT || !out) return XIAOTAI_ERR_INVALID_ARG;
    *out = bk_gpio_get_input((gpio_id_t)pin) ? 1U : 0U;
    return XIAOTAI_OK;
}

int bus_pin_reset(uint32_t pin)
{
    if (pin >= BK_GPIO_PIN_COUNT) return XIAOTAI_ERR_NOT_FOUND;
    return gpio_err_to_xiaotai(pin_reset_hw((gpio_id_t)pin));
}

/* GPIO task-mode IRQ dispatcher. Generation cookies invalidate stale queued
 * samples after unsubscribe so callbacks never fire after unwatch returns. */
typedef struct {
    uint32_t key;
    uint32_t level;
    uint64_t stamp_us;
} gpio_event_sample_t;

typedef struct {
    uint32_t key;
    uint32_t edges;
    xiaotai_gpio_irq_t fn;
    void *ctx;
    bool running;
    bool attached;
} gpio_listener_t;

static gpio_listener_t s_listeners[BK_GPIO_PIN_COUNT];
static xiaotai_critical_t s_irq_guard;
static xiaotai_queue_t s_event_queue;
static xiaotai_task_t s_dispatch_task;
static atomic_bool s_dispatch_stop XIAOTAI_BK_SPINLOCK_ATTR;
static atomic_bool s_dispatch_running XIAOTAI_BK_SPINLOCK_ATTR;
static bool s_dispatcher_ready;
static uint32_t s_irq_dropped;

static void gpio_isr_cb(gpio_id_t gpio_id)
{
    if ((uint32_t)gpio_id >= BK_GPIO_PIN_COUNT) return;
    const uint32_t level = bk_gpio_get_input(gpio_id) ? 1U : 0U;

    xiaotai_critical_enter(&s_irq_guard);
    const uint32_t key = s_listeners[gpio_id].key;
    const uint32_t edges = s_listeners[gpio_id].edges;
    const bool active = s_listeners[gpio_id].fn != NULL;
    xiaotai_critical_exit(&s_irq_guard);
    if (!active) return;

    /* BK7258 gpio_int_type_t has single-edge hardware triggers only; emulate
     * dual-edge (RISING | FALLING) by re-arming the opposite edge from current level. */
    if (edges == (XIAOTAI_GPIO_RISING | XIAOTAI_GPIO_FALLING)) {
        const gpio_int_type_t next_type =
            level ? GPIO_INT_TYPE_FALLING_EDGE : GPIO_INT_TYPE_RISING_EDGE;
        (void)bk_gpio_set_interrupt_type(gpio_id, next_type);
    }

    const gpio_event_sample_t sample = {
        .key = key,
        .level = level,
        .stamp_us = (uint64_t)xiaotai_time_us(),
    };
    if (!xiaotai_queue_send(&s_event_queue, &sample, 0U)) {
        xiaotai_critical_enter(&s_irq_guard);
        ++s_irq_dropped;
        xiaotai_critical_exit(&s_irq_guard);
    }
}

static void gpio_dispatch_worker(void *arg)
{
    (void)arg;
    gpio_event_sample_t sample;
    while (!atomic_load_explicit(&s_dispatch_stop, memory_order_acquire)) {
        if (!xiaotai_queue_receive(&s_event_queue, &sample, 20U)) continue;
        const uint32_t pin = sample.key & 0xFFU;
        if (pin >= BK_GPIO_PIN_COUNT) continue;
        gpio_listener_t *l = &s_listeners[pin];
        xiaotai_critical_enter(&s_irq_guard);
        xiaotai_gpio_irq_t fn = (l->key == sample.key) ? l->fn : NULL;
        void *ctx = l->ctx;
        if (fn) l->running = true;
        xiaotai_critical_exit(&s_irq_guard);
        if (fn) {
            fn(ctx, sample.level, sample.stamp_us);
            xiaotai_critical_enter(&s_irq_guard);
            l->running = false;
            xiaotai_critical_exit(&s_irq_guard);
        }
    }
    atomic_store_explicit(&s_dispatch_running, false, memory_order_release);
    xiaotai_task_exit();
}

static int start_dispatcher(void)
{
    int err = bus_registry_lock();
    if (err != XIAOTAI_OK) return err;
    if (!s_dispatcher_ready) {
        xiaotai_critical_init(&s_irq_guard);
        err = xiaotai_queue_init(&s_event_queue, BK_GPIO_EVENT_QUEUE_DEPTH,
                                 sizeof(gpio_event_sample_t), XIAOTAI_MEM_INTERNAL);
        if (err == XIAOTAI_OK) {
            atomic_store_explicit(&s_dispatch_stop, false, memory_order_relaxed);
            atomic_store_explicit(&s_dispatch_running, true, memory_order_release);
            const xiaotai_task_config_t cfg = {
                .name = "bk_gpio_irq",
                .entry = gpio_dispatch_worker,
                .arg = NULL,
                .stack_bytes = BK_GPIO_DISPATCH_STACK,
                .stack = XIAOTAI_MEM_INTERNAL,
                .priority = BK_GPIO_DISPATCH_PRIO,
                .core = XIAOTAI_CORE_ANY,
            };
            err = xiaotai_task_create(&cfg, &s_dispatch_task);
            if (err != XIAOTAI_OK) {
                atomic_store_explicit(&s_dispatch_running, false, memory_order_release);
                xiaotai_queue_deinit(&s_event_queue);
            } else {
                s_dispatcher_ready = true;
            }
        }
    }
    bus_registry_unlock();
    return err;
}

int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t fn, void *ctx)
{
    if (pin >= BK_GPIO_PIN_COUNT) return XIAOTAI_ERR_NOT_FOUND;
    const int err = start_dispatcher();
    if (err != XIAOTAI_OK) return err;

    const gpio_id_t id = (gpio_id_t)pin;
    gpio_int_type_t type = GPIO_INT_TYPE_FALLING_EDGE;
    if (edges == (XIAOTAI_GPIO_RISING | XIAOTAI_GPIO_FALLING)) {
        /* Arm opposite edge from current input level; gpio_isr_cb flips polarity on each edge. */
        type = bk_gpio_get_input(id) ? GPIO_INT_TYPE_FALLING_EDGE : GPIO_INT_TYPE_RISING_EDGE;
    } else if (edges == XIAOTAI_GPIO_RISING) {
        type = GPIO_INT_TYPE_RISING_EDGE;
    } else {
        type = GPIO_INT_TYPE_FALLING_EDGE;
    }

    gpio_listener_t *l = &s_listeners[pin];
    const uint32_t key = ((l->key + 256U) & ~255U) | pin;
    xiaotai_critical_enter(&s_irq_guard);
    *l = (gpio_listener_t){
        .key = key,
        .edges = edges,
        .fn = fn,
        .ctx = ctx,
        .running = false,
        .attached = true,
    };
    xiaotai_critical_exit(&s_irq_guard);

    bk_err_t rc = bk_gpio_set_interrupt_type(id, type);
    if (rc == BK_OK) rc = bk_gpio_register_isr(id, gpio_isr_cb);
    if (rc == BK_OK) rc = bk_gpio_enable_interrupt(id);
    if (rc != BK_OK) {
        xiaotai_critical_enter(&s_irq_guard);
        l->fn = NULL;
        l->ctx = NULL;
        l->attached = false;
        xiaotai_critical_exit(&s_irq_guard);
        return bk_err_to_xiaotai(rc);
    }
    return XIAOTAI_OK;
}

int bus_unwatch(uint32_t pin, bus_budget b)
{
    if (pin >= BK_GPIO_PIN_COUNT) return XIAOTAI_ERR_NOT_FOUND;
    gpio_listener_t *l = &s_listeners[pin];
    xiaotai_critical_enter(&s_irq_guard);
    const bool attached = l->attached;
    l->fn = NULL;
    l->ctx = NULL;
    xiaotai_critical_exit(&s_irq_guard);

    if (attached) {
        const bk_err_t rc = bk_gpio_disable_interrupt((gpio_id_t)pin);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        (void)bk_gpio_register_isr((gpio_id_t)pin, NULL);
        l->attached = false;
    }

    for (;;) {
        xiaotai_critical_enter(&s_irq_guard);
        const bool running = l->running;
        xiaotai_critical_exit(&s_irq_guard);
        if (!running) return XIAOTAI_OK;
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1U);
    }
}

/* Each pair of channels shares one timer. Armino derives ticks from Hz. */
// BK7258 default GPIO routes selected by bk_pwm_init, in PWM ID order.
static const uint8_t pwm_pins[] = {18, 19, 8, 9, 24, 25, 32, 33, 34, 35, 36, 37};
_Static_assert(sizeof(pwm_pins) == PWM_ID_MAX, "check PWM pin routes for this SDK");
const bus_wave_limits_t bus_wave_limits = {
    .timers = PWM_ID_MAX / 2, .channels = PWM_ID_MAX, .channels_per_timer = 2,
    .fixed_pins = pwm_pins,
};

static int program_wave(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty,
                        uint32_t *freq, uint32_t *ppm, bool *attempted)
{
    if (!d || !freq || !ppm || hz == 0U || hz > PWM_LIMIT || duty > 1000000U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint32_t period = (BK_PWM_CLOCK_HZ + hz / 2U) / hz;
    if (period < 2U) return XIAOTAI_ERR_NOT_SUPPORTED;
    const uint32_t duty_ticks = (uint32_t)(((uint64_t)duty * period + 499999ULL) / 1000000ULL);
    if (duty > 0U && duty < 1000000U && (duty_ticks == 0U || duty_ticks >= period)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const pwm_init_config_t cfg = {
        .period_cycle = period,
        .duty_cycle = d->active_low ? period - duty_ticks : duty_ticks,
        .duty2_cycle = 0U,
        .duty3_cycle = 0U,
    };
    *attempted = true;
    bk_err_t rc = bk_pwm_init((pwm_chan_t)d->channel, &cfg);
    if (rc != BK_OK) return bk_err_to_xiaotai(rc);
    d->channel_ready = true;
    rc = bk_pwm_start((pwm_chan_t)d->channel);
    if (rc != BK_OK) return bk_err_to_xiaotai(rc);

    d->hz = hz;
    d->duty = duty;
    *freq = (BK_PWM_CLOCK_HZ + period / 2U) / period;
    *ppm = (uint32_t)(((uint64_t)duty_ticks * 1000000ULL + period / 2ULL) / period);
    return XIAOTAI_OK;
}

int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *freq, uint32_t *ppm)
{
    bool attempted = false;
    int e = program_wave(d, hz, duty, freq, ppm, &attempted);
    if (e && attempted) {
        if (d->hz) {
            uint32_t old_hz, old_ppm;
            (void)program_wave(d, d->hz, d->duty, &old_hz, &old_ppm, &attempted);
        } else {
            d->idle_level = d->active_low;
            (void)bus_wave_stop(d);
        }
    }
    return e;
}

int bus_wave_stop(xiaotai_pwm_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    // Prepare the output latch before switching the mux away from PWM.
    const gpio_id_t pin = (gpio_id_t)d->pin;
    bk_err_t gpio_rc = bk_gpio_enable_output(pin);
    if (gpio_rc != BK_OK) return gpio_err_to_xiaotai(gpio_rc);
    int e = bus_pin_write(d->pin, d->idle_level);
    if (e) return e;
    gpio_rc = gpio_dev_unmap(pin);
    if (gpio_rc != BK_OK) return gpio_err_to_xiaotai(gpio_rc);
    if (d->hz != 0U) {
        bk_err_t rc = bk_pwm_stop((pwm_chan_t)d->channel);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        d->hz = 0U;
    }
    if (d->channel_ready) {
        bk_err_t rc = bk_pwm_deinit((pwm_chan_t)d->channel);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        d->channel_ready = false;
    }
    return XIAOTAI_OK;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void pins_bk_test_shutdown(void)
{
    if (s_dispatcher_ready) {
        atomic_store_explicit(&s_dispatch_stop, true, memory_order_release);
        while (atomic_load_explicit(&s_dispatch_running, memory_order_acquire)) {
            xiaotai_delay_ms(1U);
        }
        xiaotai_queue_deinit(&s_event_queue);
        s_dispatcher_ready = false;
    }
    memset(s_listeners, 0, sizeof(s_listeners));
    s_irq_dropped = 0U;
}
#endif
