// SPDX-License-Identifier: MIT
/* hal/adapters/gpio_expander_pca9557.c with the real PCA9557 driver over a
 * simulated chip on the shared bus. Lines as on a board whose expander holds
 * a panel select (0, low selects), an amplifier (1, high on) and a camera
 * supply (2, low on). */
#include "xiaotai/drivers/gpio_expander_pca9557.h"

#include <pthread.h>
#include <string.h>

#include "i2c_bus_esp.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>

struct xiaotai_i2c_bus {
    uint32_t hz;
};
enum { LATCH = 1, INVERT = 2, INPUTS = 3 };

static struct xiaotai_i2c_bus s_bus = {.hz = 100000};
static pthread_mutex_t s_wire = PTHREAD_MUTEX_INITIALIZER;
static uint8_t s_regs[4];
static uint16_t s_writes[16];
static unsigned s_write_count, s_transfers, s_fail_at, s_devices, s_bus_wait_ms;
static xiaotai_err_t s_add_error;
static unsigned s_error_from, s_errors;
static xiaotai_err_t s_wire_error;

static xiaotai_err_t transfer(const uint8_t *tx, size_t tx_size, uint8_t *rx, size_t rx_size)
{
    if (s_bus_wait_ms) xiaotai_delay_ms(s_bus_wait_ms);
    pthread_mutex_lock(&s_wire);
    assert(tx[0] < 4);
    const bool fail = ++s_transfers == s_fail_at;
    if (s_errors && s_transfers >= s_error_from) {
        --s_errors;
        pthread_mutex_unlock(&s_wire);
        return s_wire_error;
    }
    if (!fail && rx) {
        assert(tx_size == 1 && rx_size == 1);
        *rx = s_regs[tx[0]];
    } else if (!fail) {
        assert(tx_size == 2);
        /* No output may start to drive before its level is there. */
        if (tx[0] == INPUTS && tx[1] != 0xff) assert(s_regs[LATCH] == 0x05 && s_regs[INVERT] == 0);
        s_regs[tx[0]] = tx[1];
        if (s_write_count < 16) s_writes[s_write_count++] = (uint16_t)(tx[0] << 8 | tx[1]);
    }
    pthread_mutex_unlock(&s_wire);
    return fail ? XIAOTAI_FAIL : XIAOTAI_OK;
}

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { return bus->hz; }
xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out)
{
    assert(bus == &s_bus && address == 0x19 && hz == s_bus.hz);
    if (s_add_error) return s_add_error;
    ++s_devices;
    *out = s_regs;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    assert(bus == &s_bus && dev == s_regs && s_devices);
    --s_devices;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t size, int ms)
{
    assert(bus == &s_bus && dev == s_regs && ms > 0 && ms <= 100);
    return transfer(tx, size, NULL, 0);
}
xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t size,
                                                   uint8_t *rx, size_t rx_size, int ms)
{
    assert(bus == &s_bus && dev == s_regs && rx && ms > 0 && ms <= 100);
    return transfer(tx, size, rx, rx_size);
}

static xiaotai_gpio_expander_pca9557_t *s_expander;

static void *toggle(void *arg)
{
    const uint8_t line = *(const uint8_t *)arg;
    for (unsigned i = 0; i < 2000; ++i)
        assert(xiaotai_gpio_expander_pca9557_write(s_expander, line, i & 1u) == XIAOTAI_OK);
    return NULL;
}

static void test_arguments(xiaotai_gpio_expander_pca9557_config_t good)
{
    xiaotai_gpio_expander_pca9557_t *out = NULL;
    assert(xiaotai_gpio_expander_pca9557_open(NULL, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_gpio_expander_pca9557_open(&good, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_gpio_expander_pca9557_config_t bad[5];
    for (size_t i = 0; i < 5; ++i) bad[i] = good;
    bad[0].bus = NULL;
    bad[1].address = 0x17;
    bad[2].address = 0x20;
    bad[3].outputs = bad[3].levels = 0;
    bad[4].levels = 0x08;
    for (size_t i = 0; i < 5; ++i)
        assert(xiaotai_gpio_expander_pca9557_open(&bad[i], &out) == XIAOTAI_ERR_INVALID_ARG);
    static const uint32_t bad_hz[] = {0, 400001};
    for (size_t i = 0; i < sizeof(bad_hz) / sizeof(bad_hz[0]); ++i) {
        s_bus.hz = bad_hz[i];
        assert(xiaotai_gpio_expander_pca9557_open(&good, &out) == XIAOTAI_ERR_INVALID_ARG);
    }
    s_bus.hz = 100000;
    assert(!out && !s_transfers && !s_devices);
}

int main(void)
{
    const xiaotai_gpio_expander_pca9557_config_t config = {
        .bus = &s_bus, .address = 0x19, .outputs = 0x07, .levels = 0x05,
    };
    test_arguments(config);

    /* A failed open gives everything back, wherever it fails; more failures
     * than slots, so a leaked slot would end in NO_MEM. */
    xiaotai_gpio_expander_pca9557_t *out = NULL;
    s_add_error = XIAOTAI_ERR_BUSY;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_ERR_BUSY);
    s_add_error = XIAOTAI_OK;
    for (unsigned step = 1; step <= 4; ++step) {
        s_transfers = 0;
        s_fail_at = step;
        assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_FAIL);
        assert(!out && !s_devices && s_transfers == step);
    }

    /* Persistent NACKs and timeouts must not block boot or retain the bus device. */
    s_fail_at = s_transfers = 0;
    s_wire_error = XIAOTAI_ERR_INVALID_RESPONSE;
    s_errors = 10;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!out && !s_devices && s_transfers == 3);
    s_wire_error = XIAOTAI_ERR_TIMEOUT;
    s_transfers = 0;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_ERR_TIMEOUT);
    assert(!out && !s_devices && s_transfers == 3);
    s_errors = 0;

    /* A warm restart: the chip still drives what the last run left. Outputs
     * are released, the levels set, then driven. */
    const uint8_t left_over[4] = {0, 0x02, 0xf0, 0xf8};
    memcpy(s_regs, left_over, sizeof(s_regs));
    s_fail_at = s_write_count = 0;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &s_expander) == XIAOTAI_OK && s_expander);
    const uint16_t sequence[] = {0x03ff, 0x0105, 0x0200, 0x03f8};
    assert(s_write_count == 4 && !memcmp(s_writes, sequence, sizeof(sequence)));

    /* Each switch moves its own line only. */
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 0, false) == XIAOTAI_OK && s_regs[LATCH] == 0x04);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 1, true) == XIAOTAI_OK && s_regs[LATCH] == 0x06);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 2, false) == XIAOTAI_OK && s_regs[LATCH] == 0x02);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 0, true) == XIAOTAI_OK && s_regs[LATCH] == 0x03);
    assert(s_regs[INPUTS] == 0xf8);

    const unsigned before = s_transfers;
    assert(xiaotai_gpio_expander_pca9557_write(NULL, 0, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 3, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 8, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 32, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(s_transfers == before);

    /* A bus error is reported, and does not stop the next switch. */
    s_fail_at = s_transfers + 1;
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 1, false) == XIAOTAI_FAIL && s_regs[LATCH] == 0x03);
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 1, false) == XIAOTAI_OK && s_regs[LATCH] == 0x01);

    /* A bus kept busy by other devices delays a switch, and never fails it. */
    s_bus_wait_ms = 90;
    assert(xiaotai_gpio_expander_pca9557_write(s_expander, 1, true) == XIAOTAI_OK && s_regs[LATCH] == 0x03);
    s_bus_wait_ms = 0;

    /* The display, audio and camera tasks switch at the same time: nobody
     * sees BUSY, and nobody undoes a neighbour's line. */
    pthread_t tasks[3];
    const uint8_t lines[3] = {0, 1, 2};
    for (size_t i = 0; i < 3; ++i) assert(!pthread_create(&tasks[i], NULL, toggle, (void *)&lines[i]));
    for (size_t i = 0; i < 3; ++i) assert(!pthread_join(tasks[i], NULL));
    assert(s_regs[LATCH] == 0x07 && s_regs[INPUTS] == 0xf8);

    /* One more chip fits; the third does not, and costs no bus traffic. */
    /* Even a timeout on the final direction write must restart with
     * tri-state and replay the whole sequence, not just enable pins. */
    memset(s_regs, 0, sizeof(s_regs));
    s_write_count = s_transfers = 0;
    s_error_from = 4;
    s_errors = 1;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_OK && out && out != s_expander);
    assert(s_transfers == 8 && s_write_count == 7 && !memcmp(s_writes + 3, sequence, sizeof(sequence)));
    out = NULL;
    assert(xiaotai_gpio_expander_pca9557_open(&config, &out) == XIAOTAI_ERR_NO_MEM && !out && s_devices == 2);
    return 0;
}
