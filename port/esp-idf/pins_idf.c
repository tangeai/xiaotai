// SPDX-License-Identifier: MIT
#include "bus_idf.h"
#include "bus_internal.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
#include "esp_private/esp_gpio_reserve.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#include <stdlib.h>

// Static storage, no pthread lazy-allocation sentinel. Only the winning
// task constructs the mutex. A concurrent first caller can retry BUSY.
static StaticSemaphore_t storage;
static SemaphoreHandle_t registry;
static atomic_uint state;
int bus_registry_lock(void)
{
    enum { EMPTY, CREATING, READY };
    unsigned expected = EMPTY;
    if (atomic_compare_exchange_strong(&state, &expected, CREATING)) {
        registry = xSemaphoreCreateMutexStatic(&storage);
        if (!registry) {
            state = EMPTY;
            return XIAOTAI_ERR_NO_MEM;
        }
        state = READY;
    } else if (expected != READY) {
        return XIAOTAI_ERR_BUSY;
    }
    return xSemaphoreTake(registry, portMAX_DELAY) == pdTRUE ? 0 : XIAOTAI_ERR_BUSY;
}
void bus_registry_unlock(void)
{
    if (xSemaphoreGive(registry) != pdTRUE)
        abort(); // Internal ownership invariant, never a recoverable acquisition failure.
}

int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level)
{
    const bool is_pull = dir == XIAOTAI_GPIO_INPUT_NO_PULL ||
                         dir == XIAOTAI_GPIO_INPUT_PULL_UP ||
                         dir == XIAOTAI_GPIO_INPUT_PULL_DOWN;
    if (pin >= 64 || !GPIO_IS_VALID_GPIO((int)pin))
        return is_pull ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_NOT_FOUND;
    if (dir == XIAOTAI_GPIO_OUTPUT) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO((int)pin))
            return XIAOTAI_ERR_NOT_FOUND;
        gpio_config_t cfg = {.pin_bit_mask = UINT64_C(1) << pin,
                             .mode = GPIO_MODE_INPUT_OUTPUT};
        int e = gpio_set_level(pin, level);
        if (!e) {
            e = gpio_config(&cfg);
            if (e)
                (void)gpio_reset_pin(pin);
        }
        return e;
    }
    if (dir == XIAOTAI_GPIO_INPUT) {
        gpio_config_t cfg = {.pin_bit_mask = UINT64_C(1) << pin,
                             .mode = GPIO_MODE_INPUT};
        int e = gpio_config(&cfg);
        if (e)
            (void)gpio_reset_pin(pin);
        return e;
    }
    if (is_pull) {
        if ((dir == XIAOTAI_GPIO_INPUT_PULL_UP || dir == XIAOTAI_GPIO_INPUT_PULL_DOWN) &&
            !GPIO_IS_VALID_OUTPUT_GPIO((int)pin))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        gpio_config_t cfg = {
            .pin_bit_mask = UINT64_C(1) << pin,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = dir == XIAOTAI_GPIO_INPUT_PULL_UP ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = dir == XIAOTAI_GPIO_INPUT_PULL_DOWN ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        int e = gpio_config(&cfg);
        if (e)
            (void)gpio_reset_pin(pin);
        return e;
    }
    return XIAOTAI_ERR_INVALID_ARG;
}
int bus_pin_write(uint32_t pin, uint32_t level) { return gpio_set_level(pin, level); }
int bus_pin_read(uint32_t pin, uint32_t *out)
{
    *out = gpio_get_level(pin);
    return 0;
}
int bus_pin_reset(uint32_t pin) { return gpio_reset_pin(pin); }

// IRQ records contain no pointers into caller storage. A generation cookie
// also invalidates samples queued before a previous detach on the same pin.
typedef struct {
    uint32_t key, level;
    uint64_t stamp;
} sample;
typedef struct {
    uint32_t key;
    xiaotai_gpio_irq_t fn;
    void *ctx;
    bool running, attached, busy;
} listener;
#ifndef BUS_GPIO_LISTENERS
#define BUS_GPIO_LISTENERS BUS_PINS
#endif
_Static_assert(BUS_GPIO_LISTENERS > 0 && (unsigned)BUS_GPIO_LISTENERS <= BUS_PINS, "invalid IRQ capacity");
static listener slots[BUS_GPIO_LISTENERS];
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t samples;
static uint32_t dropped;
static void edge(void *arg)
{
    uint32_t key = (uintptr_t)arg;
    sample s = {key, gpio_get_level(key & 255), esp_timer_get_time()};
    BaseType_t wake = pdFALSE;
    if (xQueueSendFromISR(samples, &s, &wake) != pdTRUE) {
        portENTER_CRITICAL_ISR(&guard);
        dropped++;
        portEXIT_CRITICAL_ISR(&guard);
    }
    if (wake)
        portYIELD_FROM_ISR();
}
static void deliver(void *arg)
{
    (void)arg;
    sample s;
    for (;;) {
        if (xQueueReceive(samples, &s, portMAX_DELAY) != pdTRUE)
            continue;
        if ((s.key & 255) >= BUS_GPIO_LISTENERS) continue;
        listener *l = slots + (s.key & 255);
        portENTER_CRITICAL(&guard);
        xiaotai_gpio_irq_t fn = l->key == s.key ? l->fn : NULL;
        void *ctx = l->ctx;
        if (fn)
            l->running = true;
        portEXIT_CRITICAL(&guard);
        if (fn) {
            fn(ctx, s.level, s.stamp);
            portENTER_CRITICAL(&guard);
            l->running = false;
            portEXIT_CRITICAL(&guard);
        }
    }
}
// Never attach flash-backed handlers to a foreign (possibly IRAM) service.
// The owned service lives for the process lifetime, including allocation
// retries. No handler is registered until both queue and worker exist.
static int start_dispatcher(void)
{
    static bool owned;
    int e = bus_registry_lock();
    if (e)
        return e;
    if (!samples) {
        e = bus_claim_irq_service(&owned, gpio_install_isr_service);
        if (!e) {
            samples = xQueueCreate(32, sizeof(sample));
            if (!samples)
                e = XIAOTAI_ERR_NO_MEM;
            else if (xTaskCreate(deliver, "gpio_events", 3072, NULL, 5, NULL) != pdPASS) {
                vQueueDelete(samples);
                samples = NULL;
                e = XIAOTAI_ERR_NO_MEM;
            }
        }
    }
    bus_registry_unlock();
    return e;
}
int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t fn, void *ctx)
{
    if (pin >= BUS_GPIO_LISTENERS) return XIAOTAI_ERR_NOT_FOUND;
    int e = start_dispatcher();
    if (e)
        return e;
    listener *l = slots + pin;
    portENTER_CRITICAL(&guard);
    if (l->busy || l->attached || l->running) {
        portEXIT_CRITICAL(&guard);
        return XIAOTAI_ERR_BUSY;
    }
    l->busy = true;
    uint32_t key = ((l->key + 256u) & ~255u) | pin;
    portEXIT_CRITICAL(&guard);

    e = gpio_set_intr_type(pin, edges == 3   ? GPIO_INTR_ANYEDGE
                                : edges == 1 ? GPIO_INTR_POSEDGE
                                             : GPIO_INTR_NEGEDGE);
    if (e) {
        portENTER_CRITICAL(&guard);
        l->busy = false;
        portEXIT_CRITICAL(&guard);
        return e;
    }
    e = gpio_isr_handler_add(pin, edge, (void *)(uintptr_t)key);
    if (e) {
        (void)gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
        portENTER_CRITICAL(&guard);
        l->busy = false;
        portEXIT_CRITICAL(&guard);
        return e;
    }
    /* Publish without touching l->running (owned solely by deliver()). */
    portENTER_CRITICAL(&guard);
    l->key = key;
    l->fn = fn;
    l->ctx = ctx;
    l->attached = true;
    l->busy = false;
    portEXIT_CRITICAL(&guard);
    return 0;
}
int bus_unwatch(uint32_t pin, bus_budget b)
{
    if (pin >= BUS_GPIO_LISTENERS) return XIAOTAI_ERR_NOT_FOUND;
    listener *l = slots + pin;
    bool attached = false;
    for (;;) {
        portENTER_CRITICAL(&guard);
        if (!l->busy) {
            attached = l->attached;
            l->fn = NULL;
            l->ctx = NULL;
            if (attached)
                l->busy = true;
            portEXIT_CRITICAL(&guard);
            break;
        }
        portEXIT_CRITICAL(&guard);
        if (!remaining(b))
            return XIAOTAI_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    if (attached) {
        int e = gpio_isr_handler_remove(pin);
        portENTER_CRITICAL(&guard);
        if (!e)
            l->attached = false;
        l->busy = false;
        portEXIT_CRITICAL(&guard);
        if (e)
            return e;
    }
    for (;;) {
        portENTER_CRITICAL(&guard);
        bool running = l->running;
        portEXIT_CRITICAL(&guard);
        if (!running)
            return 0;
        if (!remaining(b))
            return XIAOTAI_ERR_TIMEOUT;
        vTaskDelay(1);
    }
}

#define SPEED LEDC_LOW_SPEED_MODE
static int release_timer(uint32_t i)
{
    int e = ledc_timer_pause(SPEED, i);
    if (e)
        return e;
    ledc_timer_config_t cfg = {.speed_mode = SPEED, .timer_num = i, .deconfigure = true};
    return ledc_timer_config(&cfg);
}
// LEDC uses an 18-bit divider with eight fractional bits. Compare
// actual frequencies before rounding to Hz. Prefer the finer duty grid
// when several resolutions yield the same frequency.
static uint32_t resolution(uint32_t hz, uint32_t requested)
{
    const uint64_t clock = (uint64_t)CONFIG_XTAL_FREQ * 1000000 * 256;
    uint32_t best = 0;
    double error = 0, actual = 0;
    for (uint32_t bits = 1; bits <= SOC_LEDC_TIMER_BIT_WIDTH; bits++) {
        if (requested && bits != requested)
            continue;
        uint64_t target = (uint64_t)hz << bits;
        uint64_t div = (clock + target / 2) / target;
        if (div < 256 || div > 0x3ffff)
            continue;
        double f = (double)clock / (div << bits);
        double delta = f > hz ? f - hz : hz - f;
        if (!best || delta < error || (delta == error && f <= actual)) {
            best = bits;
            error = delta;
            actual = f;
        }
    }
    return best;
}
static void pwm_pin_revoke(uint32_t pin)
{
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
    if (pin < 64)
        (void)esp_gpio_revoke(UINT64_C(1) << pin);
#else
    (void)pin;
#endif
}
static void pwm_pin_reserve(uint32_t pin)
{
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
    if (pin < 64)
        (void)esp_gpio_reserve(UINT64_C(1) << pin);
#else
    (void)pin;
#endif
}
const bus_wave_limits_t bus_wave_limits = {
    .timers = LEDC_TIMER_MAX, .channels = LEDC_CHANNEL_MAX, .max_bits = SOC_LEDC_TIMER_BIT_WIDTH,
};

// Keep teardown progress so a failed close can resume after partial release.
static int detach_wave(xiaotai_pwm_t *d)
{
    if (d->channel_ready) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 1, 0)
        ledc_channel_config_t cfg = {.speed_mode = SPEED, .channel = d->channel, .deconfigure = true};
        int e = ledc_channel_config(&cfg);
        if (e)
            return e;
#else
        pwm_pin_revoke(d->pin);
#endif
        d->channel_ready = false;
    }
    if (d->timer_ready) {
        int e = release_timer(d->timer);
        if (e)
            return e;
        d->timer_ready = false;
    }
    return 0;
}

static int program(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *ppm, bool *attempted)
{
    uint32_t bits = resolution(hz, d->resolution_bits);
    if (!bits)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t scale = 1u << bits;
    uint32_t ticks = ((uint64_t)duty * scale + 499999) / 1000000;
    if (duty && duty < 1000000 && (!ticks || ticks == scale))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    ledc_timer_config_t timer = {.speed_mode = SPEED,
                                 .timer_num = d->timer,
                                 .freq_hz = hz,
                                 .duty_resolution = bits,
                                 .clk_cfg = LEDC_USE_XTAL_CLK};
    *attempted = true;
    int e = ledc_timer_config(&timer);
    if (e)
        return e;
    d->timer_ready = true;
    if (!d->channel_ready) {
        /* Hand over IDF's GPIO reservation from p_open()'s bus_pin_setup() to
         * LEDC without calling gpio_reset_pin(), keeping the pin actively
         * driven inactive and avoiding duplicate-reserve warnings. */
        pwm_pin_revoke(d->pin);
        ledc_channel_config_t channel = {.speed_mode = SPEED,
                                         .timer_sel = d->timer,
                                         .channel = d->channel,
                                         .gpio_num = d->pin,
                                         .duty = ticks == scale ? 0 : ticks,
                                         .flags.output_invert = d->active_low};
        e = ledc_channel_config(&channel);
        if (e) {
            pwm_pin_reserve(d->pin);
            (void)detach_wave(d);
            return e;
        }
        d->channel_ready = true;
        if (!ticks || ticks == scale)
            e = ledc_stop(SPEED, d->channel, ticks == scale);
        if (e) {
            if (!detach_wave(d))
                (void)bus_pin_setup(d->pin, XIAOTAI_GPIO_OUTPUT, d->active_low);
            return e;
        }
    } else if (!ticks || ticks == scale) {
        e = ledc_stop(SPEED, d->channel, ticks == scale);
    } else {
        e = ledc_set_duty(SPEED, d->channel, ticks);
        if (!e)
            e = ledc_update_duty(SPEED, d->channel);
    }
    if (!e)
        *ppm = ((uint64_t)ticks * 1000000 + scale / 2) / scale;
    return e;
}
int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *freq, uint32_t *ppm)
{
    uint32_t quantized;
    bool attempted = false;
    int e = program(d, hz, duty, &quantized, &attempted);
    if (e) {
        if (d->hz && attempted)
            (void)program(d, d->hz, d->duty, &quantized, &attempted);
        return e;
    }
    d->hz = hz;
    d->duty = duty;
    *freq = ledc_get_freq(SPEED, d->timer);
    *ppm = quantized;
    return 0;
}
int bus_wave_stop(xiaotai_pwm_t *d)
{
    if (d->channel_ready && !d->pin_held) {
        // Preload the GPIO latch. The channel idle value precedes matrix inversion.
        int e = bus_pin_write(d->pin, d->idle_level);
        if (!e)
            e = ledc_stop(SPEED, d->channel, d->idle_level ^ d->active_low);
        // LEDC channel deletion disables output. Hold the physical idle
        // level through deletion, including any failed GPIO setup retry.
        if (!e)
            e = gpio_hold_en(d->pin);
        if (e)
            return e;
        d->pin_held = true;
    }
    int e = detach_wave(d);
    if (e)
        return e;
    pwm_pin_revoke(d->pin);
    e = bus_pin_setup(d->pin, XIAOTAI_GPIO_OUTPUT, d->idle_level);
    if (!e && d->pin_held)
        e = gpio_hold_dis(d->pin);
    if (!e)
        pwm_pin_revoke(d->pin);
    return e;
}

static int map_esp_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NOT_SUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

/* Reboot-safe backlight shutdown hook: drives the registered backlight pin to
 * its inactive level and latches it with gpio_hold_en() inside esp_restart()
 * before DPI/DMA teardown stops panel clocks. Next boot releases the hold via
 * gpio_hold_dis() in bus_register_backlight_shutdown() before display init.
 *
 * All handler-read state (armed, off_level, pin) is packed into a single
 * atomic_uint word so dual-core updates and shutdown snapshots never tear. */
enum {
    BL_STATE_ARMED = 1u << 16,
    BL_STATE_OFF_HIGH = 1u << 8,
    BL_STATE_PIN_MASK = 0x7fu,
};

static atomic_uint s_bl_shutdown_state = 0u;
static bool s_bl_handler_registered = false;

static unsigned int bl_pack_state(int pin, uint32_t off_level)
{
    return BL_STATE_ARMED | (off_level ? BL_STATE_OFF_HIGH : 0u) | ((unsigned int)pin & BL_STATE_PIN_MASK);
}

static void backlight_shutdown_handler(void)
{
    const unsigned int state = atomic_exchange_explicit(&s_bl_shutdown_state, 0u, memory_order_acq_rel);
    if ((state & BL_STATE_ARMED) == 0u)
        return;
    const int pin = (int)(state & BL_STATE_PIN_MASK);
    const uint32_t off_level = (state & BL_STATE_OFF_HIGH) ? 1u : 0u;
    if (pin < 0 || pin >= 64 || !GPIO_IS_VALID_OUTPUT_GPIO(pin))
        return;

    /* Lock-free and non-blocking: preload OFF latch, switch GPIO matrix away
     * from any active LEDC channel directly to GPIO output, then latch pad
     * across soft reboot until next boot calls gpio_hold_dis(). */
    (void)gpio_set_level((gpio_num_t)pin, off_level);
    pwm_pin_revoke((uint32_t)pin);
    gpio_config_t cfg = {
        .pin_bit_mask = UINT64_C(1) << (uint32_t)pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    (void)gpio_config(&cfg);
    (void)gpio_hold_dis((gpio_num_t)pin);
    (void)gpio_hold_en((gpio_num_t)pin);
}

int bus_register_backlight_shutdown(int pin, bool active_low)
{
    if (pin < 0)
        return XIAOTAI_OK;
    if (pin >= 64 || !GPIO_IS_VALID_OUTPUT_GPIO(pin))
        return XIAOTAI_ERR_INVALID_ARG;

    const uint32_t off_level = active_low ? 1u : 0u;
    const unsigned int desired = bl_pack_state(pin, off_level);
    int lock_err = bus_registry_lock();
    if (lock_err)
        return lock_err;

    if (atomic_load_explicit(&s_bl_shutdown_state, memory_order_acquire) == desired) {
        bus_registry_unlock();
        return XIAOTAI_OK;
    }

    /* Preload OFF level and configure GPIO output before releasing any pad
     * hold from a previous soft reboot so the backlight stays dark without
     * glitches, then revoke IDF's reservation so display GPIO/LEDC open sees
     * zero duplicate-reserve warnings. */
    gpio_config_t cfg = {
        .pin_bit_mask = UINT64_C(1) << (uint32_t)pin,
        .mode = GPIO_MODE_INPUT_OUTPUT,
    };
    pwm_pin_revoke((uint32_t)pin);
    esp_err_t e = gpio_set_level((gpio_num_t)pin, off_level);
    if (e == ESP_OK)
        e = gpio_config(&cfg);
    esp_err_t hold_err = gpio_hold_dis((gpio_num_t)pin);
    pwm_pin_revoke((uint32_t)pin);
    if (e != ESP_OK) {
        bus_registry_unlock();
        return map_esp_err(e);
    }
    if (hold_err != ESP_OK && hold_err != ESP_ERR_NOT_SUPPORTED) {
        bus_registry_unlock();
        return map_esp_err(hold_err);
    }

    if (!s_bl_handler_registered) {
        esp_err_t reg_err = esp_register_shutdown_handler(backlight_shutdown_handler);
        if (reg_err != ESP_OK && reg_err != ESP_ERR_INVALID_STATE) {
            bus_registry_unlock();
            return map_esp_err(reg_err);
        }
        s_bl_handler_registered = true;
    }
    atomic_store_explicit(&s_bl_shutdown_state, desired, memory_order_release);
    bus_registry_unlock();
    return XIAOTAI_OK;
}
