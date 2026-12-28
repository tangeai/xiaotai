// SPDX-License-Identifier: MIT
/* BR28 task-context input. Only PB1 has a verified route in this profile. */
#ifdef XIAOTAI_BYLE_GPIO_SDK_HEADER
#include XIAOTAI_BYLE_GPIO_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#include "asm/gpio.h"
#endif

#include "byle_gpio.h"
#if defined(XIAOTAI_BYLE_BLE_PROVISION) && XIAOTAI_BYLE_BLE_PROVISION
#include "ble_gatt_internal.h"
#endif
#if defined(XIAOTAI_BYLE_PCM) && XIAOTAI_BYLE_PCM
#include "pcm_internal.h"
#endif
#include "bus_internal.h"

_Static_assert(BYLE_GPIO_PB1 == IO_PORTB_01 && IO_GROUP_NUM == 16, "BR28 PB1 numbering");
enum { MASK = 1U << (IO_PORTB_01 % IO_GROUP_NUM) };

struct xiaotai_gpio {
    bool claimed, active, restore;
    bool die, up, down;
};

static struct xiaotai_gpio s_pin;
static DEFINE_SPINLOCK(s_lock);

/* Reserve before touching hardware. The SDK takes its own GPIO spinlock;
 * never call into it with our registry lock held. */
static bool claim(void)
{
    spin_lock(&s_lock);
    bool available = !s_pin.claimed;
    if (available) s_pin.claimed = true;
    spin_unlock(&s_lock);
    return available;
}

static void release(void)
{
    spin_lock(&s_lock);
    s_pin.claimed = false;
    spin_unlock(&s_lock);
}

/* Restore only the borrowed bit. A failed open has no handle to retry with,
 * so preserve its original settings until cleanup succeeds on a later open. */
static bool restore_input(void)
{
    if (!s_pin.restore) return true;
    if (!(JL_PORTB->DIR & MASK) ||
        gpio_set_pull_up(IO_PORTB_01, s_pin.up) ||
        gpio_set_pull_down(IO_PORTB_01, s_pin.down) ||
        gpio_set_die(IO_PORTB_01, s_pin.die)) return false;
    s_pin.restore = false;
    return true;
}

static xiaotai_err_t configure_input(bus_budget budget)
{
    if (!(JL_PORTB->DIR & MASK)) return XIAOTAI_ERR_BUSY; /* never take over an output */
    if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;

    s_pin.die = (JL_PORTB->DIE & MASK) != 0;
    s_pin.up = (JL_PORTB->PU & MASK) != 0;
    s_pin.down = (JL_PORTB->PD & MASK) != 0;
    s_pin.restore = true;
    if (gpio_set_direction(IO_PORTB_01, 1) || gpio_set_die(IO_PORTB_01, 1) ||
        gpio_set_pull_down(IO_PORTB_01, 0) || gpio_set_pull_up(IO_PORTB_01, 1)) return XIAOTAI_FAIL;
    return expired(budget) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static xiaotai_err_t pin_open(uint32_t pin, uint32_t dir, uint32_t initial,
                              uint32_t ms, xiaotai_gpio_t **out)
{
    if (!out || dir > XIAOTAI_GPIO_INPUT_PULL_DOWN ||
        initial > (dir == XIAOTAI_GPIO_OUTPUT ? 1U : 0U)) return XIAOTAI_ERR_INVALID_ARG;
    if (pin != IO_PORTB_01 || (dir != XIAOTAI_GPIO_INPUT && dir != XIAOTAI_GPIO_INPUT_PULL_UP))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    bus_budget budget = budget_start(ms);
    if (!claim()) return XIAOTAI_ERR_BUSY;

    if (!restore_input()) {
        release();
        return XIAOTAI_FAIL;
    }
    xiaotai_err_t err = configure_input(budget);
    if (err == XIAOTAI_OK) {
        s_pin.active = true;
        *out = &s_pin;
    } else {
        if (!restore_input()) err = XIAOTAI_FAIL;
        release();
    }
    return err;
}

static xiaotai_err_t pin_read(xiaotai_gpio_t *pin, uint32_t *level, uint32_t ms)
{
    if (pin != &s_pin || !level) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || !pin->active) return XIAOTAI_ERR_INVALID_STATE;
    bus_budget budget = budget_start(ms);
    int value = gpio_read(IO_PORTB_01);
    if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    if (value < 0) return XIAOTAI_FAIL;
    if (value > 1) return XIAOTAI_ERR_INVALID_RESPONSE;
    *level = (uint32_t)value;
    return XIAOTAI_OK;
}

static xiaotai_err_t pin_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t ms)
{
    (void)ms;
    if (pin != &s_pin || level > 1) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_ERR_INVALID_STATE; /* no output handle */
}

static xiaotai_err_t pin_close(xiaotai_gpio_t *pin)
{
    if (pin != &s_pin) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || !pin->claimed) return XIAOTAI_ERR_INVALID_STATE;
    pin->active = false;
    if (!restore_input()) return XIAOTAI_FAIL;
    release();
    return XIAOTAI_OK;
}

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_gpio_ops_t ops = {
        .open = pin_open, .read = pin_read, .write = pin_write, .close = pin_close,
    };
    static const xiaotai_chip_cap_t discovery = {
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY,
        .major = XIAOTAI_CHIP_API_VERSION_MAJOR, .minor = XIAOTAI_CHIP_API_VERSION_MINOR,
        .patch = XIAOTAI_CHIP_API_VERSION_PATCH,
    };
    static const xiaotai_chip_cap_t gpio = {
        .struct_size = sizeof(gpio), .id = XIAOTAI_CHIP_GPIO,
        .major = XIAOTAI_GPIO_API_VERSION_MAJOR, .minor = XIAOTAI_GPIO_API_VERSION_MINOR,
        .patch = XIAOTAI_GPIO_API_VERSION_PATCH, .features = XIAOTAI_GPIO_PULL,
        .ops_size = sizeof(ops), .ops = &ops,
    };
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
#if defined(XIAOTAI_BYLE_BLE_PROVISION) && XIAOTAI_BYLE_BLE_PROVISION
    if (id == XIAOTAI_CHIP_BLE_PROVISION) return byle_ble_provision_cap();
#endif
#if defined(XIAOTAI_BYLE_PCM) && XIAOTAI_BYLE_PCM
    if (id == XIAOTAI_CHIP_PCM) return byle_pcm_cap();
#endif
    return id == XIAOTAI_CHIP_GPIO ? &gpio : NULL;
}
