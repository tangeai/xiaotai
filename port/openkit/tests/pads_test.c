// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include "openkit_pads.h"
#include "liot_gpio2.h"
#include "liot_os.h"

/* A failing registration must stop at exactly the failing operation.
 * Polling must not switch the shared display rail or enable GPIO IRQs. */
static int step, fail, poll_mode, level[3];
static edge_fn irq[3];

static int advance(int expected)
{
    assert(++step == expected);
    return step == fail ? 22 : 0;
}

int Liot_AonPowerCtl(bool on)
{
    assert(!poll_mode && on);
    return advance(1);
}

int Liot_SetVoltage(int domain, int voltage)
{
    assert(domain == L_DOMAIN_ALL && voltage == L_VOLT_3_30V);
    return advance(2);
}

int Liot_SetPinFunc(int pin, int mode)
{
    assert((pin == 5 || pin == 19) && mode == L_PIN_FUNC_0);
    return advance((poll_mode ? 1 : 4) + (pin == 19));
}

int Liot_GpioInit(int pin, int mode, int value, liot_intcb_t *cb)
{
    assert(value == L_IO_HIGH);
    if (pin == L_GPIO_25) {
        assert(!poll_mode && !cb && mode == L_IO_OUTPUT);
        return advance(3);
    }
    assert((pin == L_GPIO_20 || pin == L_GPIO_22) && mode == L_IO_INPUT);
    int i = pin == L_GPIO_22;
    if (poll_mode) assert(!cb);
    else {
        assert(cb && !cb->arg && cb->signal == L_INT_EDGE_FALL);
        irq[i] = cb->callback;
    }
    return advance((poll_mode ? 3 : 6) + i);
}

int Liot_GpioIntEnable(void)
{
    assert(!poll_mode);
    return advance(8);
}

int Liot_WakeupIntInit(int pad, liot_wakeup_cfg_t cfg, edge_fn fn, void *arg)
{
    assert(pad == L_WAKEUPAD_0 && cfg.wakeup_pull == LIOT_FORCE_PULL_UP);
    assert(cfg.wakeup_edge == L_INT_EDGE_FALL && !arg && fn);
    irq[2] = fn;
    return advance(poll_mode ? 1 : 9);
}

int Liot_WakeupPadGetLevel(int pad)
{
    assert(pad == L_WAKEUPAD_0);
    return level[2];
}

int Liot_GpioGetLevel(int pin)
{
    assert(pin == L_GPIO_20 || pin == L_GPIO_22);
    return level[pin == L_GPIO_22];
}

uint32_t liot_rtos_get_system_tick(void) { return UINT32_MAX; }

static void first(void *ctx) { (void)ctx; level[0]++; }
static void second(void *ctx) { (void)ctx; level[1]++; }
static void third(void *ctx) { (void)ctx; level[2]++; }

int main(void)
{
    for (fail = 9; fail >= 0; fail--) {
        step = 0;
        assert(openkit_pads_listen(first, second, third) == -fail);
        assert(step == (fail ? fail : 9));
    }
    assert(irq[0] == first && irq[1] == second && irq[2] == third);
    assert(openkit_pads_tick() == UINT32_MAX);
    poll_mode = 1;
    for (fail = 4; fail >= 0; fail--) {
        step = 0;
        assert(openkit_pads_open() == -fail);
        assert(step == (fail ? fail : 4));
    }
    for (fail = 1; fail >= 0; fail--) {
        step = 0;
        assert(openkit_wake_open() == (fail ? 22 : 0));
    }
    for (int a = -1; a <= 2; a++) {
        level[2] = level[0] = a;
        assert(openkit_wake_read() == (a == 0 ? 1 : a == 1 ? 0 : -1));
        for (int b = -1; b <= 2; b++) {
            level[1] = b;
            int mask = a < 0 || a > 1 || b < 0 || b > 1 ? -1 : !a + 2 * !b;
            assert(openkit_pads_read() == mask);
        }
    }
    return 0;
}
