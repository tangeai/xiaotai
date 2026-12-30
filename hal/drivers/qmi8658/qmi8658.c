// SPDX-License-Identifier: MIT
#include "qmi8658.h"
#include <stddef.h>

// QST QMI8658A register map, sections 4 and 5.
enum {
    WHO_AM_I = 0, REVISION_ID = 1, CTRL1 = 2, CTRL2 = 3, CTRL3 = 4, CTRL7 = 8,
    TEMP_L = 0x33, AX_L = 0x35, RESET = 0x60,
    AUTO_INCREMENT_LE = 0x40, ENABLE_BOTH = 3, SLOW_CLOCK = 0x0c
};

static int finish(qmi8658_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

static int read_regs(qmi8658_t *d, uint8_t reg, uint8_t *out, uint32_t n, uint32_t ms)
{
    return d->ops->transfer(d->bus, d->address, &reg, 1, out, n, ms);
}

static int write_reg(qmi8658_t *d, uint8_t reg, uint8_t value, uint32_t ms)
{
    const uint8_t tx[] = {reg, value};
    return d->ops->transfer(d->bus, d->address, tx, 2, NULL, 0, ms);
}

static void detach(qmi8658_t *d)
{
    d->ops = NULL;
    d->bus = NULL;
    d->delay_ms = NULL;
}

static int shutdown_sensor(qmi8658_t *d, uint32_t ms)
{
    d->active = false;
    int e = write_reg(d, CTRL7, 0, ms);
    if (e) return e;
    // Wait out t6 (up to two sample periods) before changing clocks.
    d->delay_ms(50);
    e = write_reg(d, CTRL2, SLOW_CLOCK, ms);
    if (!e) detach(d);
    return e;
}

static int initialize(qmi8658_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const qmi8658_config_t *cfg, uint32_t ms)
{
    if (!d || !query || !bus || !cfg || !cfg->delay_ms ||
        (cfg->address != 0x6a && cfg->address != 0x6b) ||
        (unsigned)cfg->accel > QMI8658_16G || (unsigned)cfg->gyro > QMI8658_2048DPS ||
        cfg->odr > 7) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C ||
        c->major != XIAOTAI_I2C_API_VERSION_MAJOR || c->limit < 13 ||
        c->ops_size < sizeof(*d->ops) || !c->ops) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = c->ops;
    if (!ops->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->bus = bus;
    d->address = cfg->address;
    d->delay_ms = cfg->delay_ms;

    uint8_t id, rev;
    int e = read_regs(d, WHO_AM_I, &id, 1, ms);
    if (!e && id != 5) e = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!e) e = read_regs(d, REVISION_ID, &rev, 1, ms);
    if (!e && cfg->check_revision && rev != cfg->expected_revision)
        e = XIAOTAI_ERR_INVALID_RESPONSE;
    if (e) {
        detach(d);
        return finish(d, e);
    }

    e = write_reg(d, RESET, 0xb0, ms);
    // Even a timed-out reset may have landed. Respect t0 before any write.
    d->delay_ms(cfg->fast_boot_a ? 20 : 1800);
    if (!e) e = write_reg(d, CTRL1, AUTO_INCREMENT_LE, ms);
    if (!e) e = write_reg(d, CTRL2, (cfg->accel << 4) | cfg->odr, ms);
    if (!e) e = write_reg(d, CTRL3, (cfg->gyro << 4) | cfg->odr, ms);
    if (!e) e = write_reg(d, CTRL7, ENABLE_BOTH, ms);
    if (e) {
        // Reset is destructive; roll back to standby, not prior settings.
        (void)shutdown_sensor(d, ms);
    } else {
        d->revision = rev;
        d->active = true;
    }
    return finish(d, e);
}

const qmi8658_driver_t qmi8658_driver = {"QMI8658", initialize};

static int16_t signed_le(const uint8_t *p)
{
    int32_t v = p[0] + 256L * p[1];
    return (int16_t)(v >= 32768 ? v - 65536 : v);
}

int qmi8658_read(qmi8658_t *d, qmi8658_sample_t *out, uint32_t ms)
{
    if (!d || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->active) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t buf[12];
    int e = read_regs(d, AX_L, buf, sizeof(buf), ms);
    if (!e) {
        for (unsigned i = 0; i < 3; ++i) {
            out->accel[i] = signed_le(buf + 2 * i);
            out->gyro[i] = signed_le(buf + 6 + 2 * i);
        }
    }
    return finish(d, e);
}

int qmi8658_temperature(qmi8658_t *d, int16_t *raw_q8, uint32_t ms)
{
    if (!d || !raw_q8) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->active) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t buf[2];
    int e = read_regs(d, TEMP_L, buf, sizeof(buf), ms);
    if (!e) *raw_q8 = signed_le(buf);
    return finish(d, e);
}

int qmi8658_close(qmi8658_t *d, uint32_t ms)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    return finish(d, d->bus ? shutdown_sensor(d, ms) : XIAOTAI_OK);
}
