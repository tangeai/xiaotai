// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/chip.h"

int xiaotai_board_hook_init(xiaotai_i2c_bus_t *);
int xiaotai_board_hook_amp_power(void *, bool);
static uint8_t regs[256];
static unsigned calls, fail_at, writes, closes, delays;
static int token;
static int start(const xiaotai_i2c_config_t *c, xiaotai_i2c_t **out)
{
    assert(c->controller == 2 && c->sda == 7 && c->scl == 6 && c->hz == 100000);
    *out = (void *)&token;
    return 0;
}
static int xfer(xiaotai_i2c_t *b, uint32_t address, const uint8_t *tx, uint32_t n,
                uint8_t *rx, uint32_t m, uint32_t timeout)
{
    assert(b == (void *)&token && address == 0x34 && timeout == 100);
    if (++calls == fail_at) return XIAOTAI_ERR_TIMEOUT;
    unsigned r = tx[0];
    assert(r == 0x90 || r == 0x95 || r == 0x96 || r == 0x97);
    if (rx) {
        assert(n == 1 && m == 1);
        *rx = regs[r];
    } else {
        assert(n == 2 && !m);
        if (r == 0x90) {
            assert(regs[0x97] == 0xbc);
            if (tx[1] & 16) assert(regs[0x96] == 0xdc && (regs[0x90] & 32));
        }
        regs[r] = tx[1];
        ++writes;
    }
    return 0;
}
static int stop(xiaotai_i2c_t *b) { assert(b == (void *)&token); ++closes; return 0; }
void xiaotai_delay_ms(uint32_t ms) { assert(ms >= 10); ++delays; }
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_i2c_shared_ops_t ops = {
        .open_config = start, .base = {.transfer = xfer, .close = stop}
    };
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1, .minor = 1,
        .features = XIAOTAI_I2C_SHARED, .limit = 32, .ops_size = sizeof(ops), .ops = &ops
    };
    return id == cap.id ? &cap : NULL;
}
static void reset(void)
{
    memset(regs, 0, sizeof(regs));
    regs[0x90] = 0x41;
    regs[0x96] = 0xc0;
    regs[0x97] = 0xa0;
    calls = closes = writes = delays = 0;
}
int main(void)
{
    reset();
    assert(!xiaotai_board_hook_init(NULL));
    assert(regs[0x90] == 0x71 && writes == 4 && closes == 1 && delays);
    unsigned count = calls;
    assert(!xiaotai_board_hook_init(NULL) && writes == 4 && closes == 2);
    assert(!xiaotai_board_hook_amp_power(NULL, true));
    assert(regs[0x95] == 28 && regs[0x90] == 0x79);
    assert(!xiaotai_board_hook_amp_power(NULL, false) && regs[0x90] == 0x71);
    for (fail_at = 1; fail_at <= count; ++fail_at) {
        reset();
        assert(xiaotai_board_hook_init(NULL) == XIAOTAI_ERR_TIMEOUT);
        assert(calls == fail_at && closes == 1);
    }
    reset();
    regs[0x90] |= 32;
    assert(xiaotai_board_hook_init(NULL) != 0 && !writes && closes == 1);
}
