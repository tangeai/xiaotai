// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/os.h"

enum {
    BUS_BYTES = 4092,
    BUS_PINS = 96,
    BUS_PORTS = 4,
    BUS_VIRTUAL = 64,
    PWM_LIMIT = 100000,
    BUS_KV_RO_LIMIT = XIAOTAI_KV_VALUE_MAX,
};
typedef struct {
    int64_t start;
    uint32_t ms;
} bus_budget;
static inline bus_budget budget_start(uint32_t ms) { return (bus_budget){xiaotai_time_us(), ms}; }
static inline uint32_t remaining(bus_budget b)
{
    if (!b.ms || b.ms == UINT32_MAX)
        return b.ms;
    uint64_t elapsed = (xiaotai_time_us() - b.start) / 1000;
    return elapsed >= b.ms ? 0 : b.ms - elapsed;
}
static inline bool expired(bus_budget b) { return b.ms && !remaining(b); }
struct xiaotai_pwm {
    uint32_t pin, timer, channel, hz, duty, resolution_bits, active_low, idle_level;
    bool timer_ready, channel_ready, pin_held, closing;
};
struct xiaotai_spi {
    uint32_t port, cs, hz, mode;
    void *device;
};
#ifndef BUS_I2C_SHARED
struct xiaotai_i2c {
    uint32_t port, hz;
};
#endif

int bus_registry_lock(void);
void bus_registry_unlock(void);

// Caller serializes startup. Only our successful non-IRAM install establishes
// ownership. An already installed service may run with caches disabled.
static inline int bus_claim_irq_service(bool *owned, int (*install)(int))
{
    if (*owned)
        return 0;
    int err = install(0);
    if (!err)
        *owned = true;
    return err == XIAOTAI_ERR_INVALID_STATE ? XIAOTAI_ERR_BUSY : err;
}

int bus_reserve_route(int a, int b, int optional);
int bus_i2c_start(uint32_t port);
int bus_i2c_stop(uint32_t port);
int bus_i2c_io(xiaotai_i2c_t *, uint32_t addr, const uint8_t *, uint32_t, uint8_t *, uint32_t,
               bus_budget);
int bus_spi_add(xiaotai_spi_t *, bool first);
int bus_spi_remove(xiaotai_spi_t *, bool last);
int bus_spi_io(xiaotai_spi_t *, const xiaotai_spi_segment_t *, uint32_t, bus_budget);
int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level);
int bus_pin_read(uint32_t pin, uint32_t *level);
int bus_pin_write(uint32_t pin, uint32_t level);
int bus_pin_reset(uint32_t pin);
int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t, void *);
int bus_unwatch(uint32_t pin, bus_budget);
typedef struct {
    uint32_t timers, channels, max_bits;
    // Nonzero when each timer owns a fixed group of consecutive channels.
    uint32_t channels_per_timer;
    const uint8_t *fixed_pins;
} bus_wave_limits_t;
extern const bus_wave_limits_t bus_wave_limits;
int bus_wave_set(xiaotai_pwm_t *, uint32_t, uint32_t, uint32_t *, uint32_t *);
int bus_wave_stop(xiaotai_pwm_t *);
extern const xiaotai_gpio_ops_t bus_gpio;
extern const xiaotai_kv_ro_ops_t bus_kv_ro;
extern const xiaotai_pwm_config_ops_t bus_pwm;
extern const xiaotai_i2c_ops_t bus_i2c;
extern const xiaotai_i2c_shared_ops_t bus_i2c_shared;
extern const xiaotai_spi_ops_t bus_spi;
