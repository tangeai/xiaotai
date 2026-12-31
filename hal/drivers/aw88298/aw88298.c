// SPDX-License-Identifier: MIT
#include "aw88298.h"
#include "xiaotai/port/os.h"

/* Awinic AW88298 Datasheet V1.6 register map (16-bit big-endian registers). */
enum {
    REG_ID = 0x00U,
    REG_SYSST = 0x01U,
    REG_SYSCTRL = 0x04U,
    REG_SYSCTRL2 = 0x05U,
    REG_I2SCTRL = 0x06U,
    REG_HAGCCFG4 = 0x0CU,
    REG_VDD = 0x12U,
    REG_TEMP = 0x13U,
    REG_PVDD = 0x14U,
    REG_BSTCTRL2 = 0x61U,

    I2C_MIN_LIMIT = 3U, /* 1-byte register address + 2-byte big-endian word */
    SOFT_RESET_CMD = 0x55AAU,

    /* SYSCTRL (0x04): bits 15:10 reserved default = 0x10 (0x4000). */
    SYSCTRL_RESERVED_DEFAULT = 0x4000U,
    SYSCTRL_RCV_MODE = (1U << 7),
    SYSCTRL_I2SEN = (1U << 6),
    SYSCTRL_WSINV = (1U << 5),
    SYSCTRL_BCKINV = (1U << 4),
    SYSCTRL_AMPPD = (1U << 1),
    SYSCTRL_PWDN = (1U << 0),

    /* SYSCTRL2 (0x05): bits 15:8 reserved = 0; default 0x0038. */
    SYSCTRL2_HDCCE = (1U << 5),
    SYSCTRL2_HMUTE = (1U << 4),

    /* I2SCTRL (0x06): default 0x14E8. */
    I2SCTRL_INPLEV = (1U << 13),
    I2SCTRL_I2SRXEN = (1U << 12),
    I2SCTRL_CLOCK_MASK = 0x00FFU, /* I2SFS[7:6] | I2SBCK[5:4] | I2SSR[3:0] */

    /* HAGCCFG4 (0x0C): VOL[15:8], HOLDTH[7:0] (default 0x64). */
    HAGCCFG4_HOLDTH_DEFAULT = 0x0064U,

    /* BSTCTRL2 (0x61): BST_TDEG[10:8]=6 (352 ms), reserved[7:6]=1 (0x0040). */
    BSTCTRL2_FIXED_DEFAULT = 0x0640U,
    BSTCTRL2_VOUT_BASE_CODE = 0x0FU, /* 001111b = 5.000 V; 111001b = 10.250 V */

    /* Telemetry 10-bit ADC fields (VDD 0x12, TEMP 0x13, PVDD 0x14). */
    ADC10_MASK = 0x03FFU,
    ADC10_SIGN_BIT = 0x0200U,
    VDD_FULLSCALE_MV = 6025U,
    PVDD_FULLSCALE_MV = 12050U
};

typedef struct {
    aw88298_t *d;
    uint32_t ms;
    int64_t start;
} aw88298_tx_t;

static uint32_t left_ms(aw88298_tx_t t)
{
    if (t.ms == 0U || t.ms == XIAOTAI_WAIT_FOREVER)
        return t.ms;
    const int64_t now = xiaotai_time_us();
    if (now <= t.start)
        return t.ms;
    const uint64_t elapsed = (uint64_t)(now - t.start) / 1000ULL;
    return elapsed >= (uint64_t)t.ms ? 0U : (uint32_t)((uint64_t)t.ms - elapsed);
}

static bool expired(aw88298_tx_t t)
{
    return t.ms != 0U && t.ms != XIAOTAI_WAIT_FOREVER && left_ms(t) == 0U;
}

static int wait_ms(aw88298_tx_t t, uint32_t ms)
{
    if (ms == 0U)
        return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
    const int64_t end = xiaotai_time_us() + 1000LL * (int64_t)ms;
    for (;;) {
        const int64_t us = end - xiaotai_time_us();
        if (us <= 0)
            return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
        const uint32_t rem = (uint32_t)((us + 999LL) / 1000LL);
        /* timeout_ms == 0 yields left_ms(t) == 0 <= rem -> immediate TIMEOUT, never blocks. */
        if (left_ms(t) <= rem)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(rem);
    }
}

static int gpio_write(aw88298_tx_t t, uint32_t level)
{
    const uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U)
        return XIAOTAI_ERR_TIMEOUT;
    const int err = t.d->gpio->write(t.d->reset, level, ms);
    if (err == XIAOTAI_OK && expired(t))
        return XIAOTAI_ERR_TIMEOUT;
    return err;
}

static int read_reg(aw88298_tx_t t, uint8_t reg, uint16_t *out)
{
    const uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U)
        return XIAOTAI_ERR_TIMEOUT;
    uint8_t rx[2] = { 0U, 0U };
    const int err = t.d->i2c->transfer(t.d->bus, t.d->address, &reg, 1U, rx, 2U, ms);
    if (err != XIAOTAI_OK)
        return err;
    if (expired(t))
        return XIAOTAI_ERR_TIMEOUT;
    *out = (uint16_t)(((uint32_t)rx[0] << 8) | (uint32_t)rx[1]);
    return XIAOTAI_OK;
}

static int write_reg(aw88298_tx_t t, uint8_t reg, uint16_t value)
{
    const uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U)
        return XIAOTAI_ERR_TIMEOUT;
    const uint8_t tx[3] = {
        reg,
        (uint8_t)((uint32_t)value >> 8),
        (uint8_t)((uint32_t)value & 0xFFU)
    };
    const int err = t.d->i2c->transfer(t.d->bus, t.d->address, tx, 3U, NULL, 0U, ms);
    if (err != XIAOTAI_OK)
        return err;
    if (expired(t))
        return XIAOTAI_ERR_TIMEOUT;
    return XIAOTAI_OK;
}

/* Best-effort mute + standby power-down. Attempts both writes even if the first
 * fails. Once a positive deadline expires, degrades to poll (ms=0) so cleanup
 * never blocks past the caller's budget. */
static int shutdown_amp(aw88298_tx_t t)
{
    if (expired(t))
        t.ms = 0U;
    int first = write_reg(t, REG_SYSCTRL2, (uint16_t)(t.d->sysctrl2_base | SYSCTRL2_HMUTE));
    if (expired(t))
        t.ms = 0U;
    const int second = write_reg(t, REG_SYSCTRL,
                                 (uint16_t)(t.d->sysctrl_base | SYSCTRL_AMPPD | SYSCTRL_PWDN));
    if (first == XIAOTAI_OK)
        first = second;
    return first;
}

static int encode_rate(uint32_t rate_hz, uint16_t *code)
{
    static const uint32_t rates[] = {
        8000U, 11025U, 12000U, 16000U, 22050U, 24000U,
        32000U, 44100U, 48000U, 96000U, 192000U
    };
    for (uint16_t i = 0U; i < (uint16_t)(sizeof(rates) / sizeof(rates[0])); ++i) {
        if (rates[i] == rate_hz) {
            *code = i;
            return XIAOTAI_OK;
        }
    }
    return XIAOTAI_ERR_INVALID_ARG;
}

static int encode_i2s_clock(uint32_t rate_hz, uint32_t bits, uint32_t bck_fs, uint16_t *out)
{
    uint16_t sr_code = 0U;
    if (encode_rate(rate_hz, &sr_code) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;

    uint16_t fs_code = 0U;
    uint32_t auto_bck = 0U;
    switch (bits) {
    case 16U:
        fs_code = 0U;
        auto_bck = 32U;
        break;
    case 20U:
        fs_code = 1U;
        auto_bck = 48U;
        break;
    case 24U:
        fs_code = 2U;
        auto_bck = 48U;
        break;
    case 32U:
        fs_code = 3U;
        auto_bck = 64U;
        break;
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }

    const uint32_t eff_bck = (bck_fs == 0U) ? auto_bck : bck_fs;
    if (eff_bck < bits * 2U)
        return XIAOTAI_ERR_INVALID_ARG;

    uint16_t bck_code = 0U;
    switch (eff_bck) {
    case 32U:
        bck_code = 0U;
        break;
    case 48U:
        bck_code = 1U;
        break;
    case 64U:
        bck_code = 2U;
        break;
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }

    *out = (uint16_t)(((uint32_t)fs_code << 6) | ((uint32_t)bck_code << 4) | (uint32_t)sr_code);
    return XIAOTAI_OK;
}

static uint8_t vol_half_db_to_reg(int half_db)
{
    /* Datasheet p. 35 HAGCCFG4.VOL [15:8]: [7:4] = -6 dB (12 half-dB),
     * [3:0] = -0.5 dB (1 half-dB). For -90..-96 dB (180..192 half-dB),
     * hi clamps at 15 (-90 dB) and lo carries 0..12 -> 0xF0..0xFC. */
    const uint32_t atten = (uint32_t)(-half_db);
    uint32_t hi = atten / 12U;
    if (hi > 15U)
        hi = 15U;
    const uint32_t lo = atten - hi * 12U;
    return (uint8_t)((hi << 4) | lo);
}

static int vol_reg_to_half_db(uint8_t reg_vol, int *half_db)
{
    const uint32_t hi = (uint32_t)reg_vol >> 4;
    const uint32_t lo = (uint32_t)reg_vol & 0x0FU;
    const uint32_t atten = hi * 12U + lo;
    if (atten > (uint32_t)(-AW88298_VOL_MIN_HALF_DB))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    *half_db = -(int)atten;
    return XIAOTAI_OK;
}

static uint16_t make_hagccfg4(int half_db)
{
    const uint32_t vol = (uint32_t)vol_half_db_to_reg(half_db);
    return (uint16_t)((vol << 8) | HAGCCFG4_HOLDTH_DEFAULT);
}

static int validate_and_build_regs(const aw88298_config_t *cfg, uint32_t *addr_out,
                                   uint16_t *sysctrl_base, uint16_t *sysctrl2_base,
                                   uint16_t *i2sctrl_out, uint16_t *bstctrl2_out)
{
    const uint32_t addr = (cfg->address == 0U) ? AW88298_I2C_ADDR_DEFAULT : cfg->address;
    if (addr < AW88298_I2C_ADDR_MIN || addr > AW88298_I2C_ADDR_MAX)
        return XIAOTAI_ERR_INVALID_ARG;

    if ((unsigned)cfg->format > (unsigned)AW88298_FMT_RIGHT_JUSTIFIED ||
        (unsigned)cfg->channel > (unsigned)AW88298_CH_RIGHT ||
        (unsigned)cfg->boost > (unsigned)AW88298_BOOST_SMART_2 ||
        (unsigned)cfg->mode > (unsigned)AW88298_MODE_RECEIVER)
        return XIAOTAI_ERR_INVALID_ARG;

    if (cfg->initial_vol_half_db < AW88298_VOL_MIN_HALF_DB ||
        cfg->initial_vol_half_db > AW88298_VOL_MAX_HALF_DB)
        return XIAOTAI_ERR_INVALID_ARG;

    const uint32_t rate_hz = (cfg->rate_hz == 0U) ? 16000U : cfg->rate_hz;
    const uint32_t bits = (cfg->bits == 0U) ? 16U : cfg->bits;
    uint16_t clock_bits = 0U;
    if (encode_i2s_clock(rate_hz, bits, cfg->bck_fs, &clock_bits) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;

    const uint32_t vout_mv = (cfg->boost_vout_mv == 0U) ? AW88298_BOOST_VOUT_DEFAULT_MV
                                                        : cfg->boost_vout_mv;
    if (vout_mv < AW88298_BOOST_VOUT_MIN_MV || vout_mv > AW88298_BOOST_VOUT_MAX_MV ||
        ((vout_mv - AW88298_BOOST_VOUT_MIN_MV) % AW88298_BOOST_VOUT_STEP_MV) != 0U)
        return XIAOTAI_ERR_INVALID_ARG;

    const uint32_t ipeak_ma = (cfg->boost_ipeak_ma == 0U) ? AW88298_IPEAK_DEFAULT_MA
                                                          : cfg->boost_ipeak_ma;
    if (ipeak_ma < AW88298_IPEAK_MIN_MA || ipeak_ma > AW88298_IPEAK_MAX_MA ||
        ((ipeak_ma - AW88298_IPEAK_MIN_MA) % AW88298_IPEAK_STEP_MA) != 0U)
        return XIAOTAI_ERR_INVALID_ARG;

    static const uint32_t chsel_hw[3] = { 3U, 1U, 2U }; /* MONO_MIX=11b, L=01b, R=10b */
    static const uint32_t boost_hw[4] = { 0U, 1U, 5U, 6U }; /* Trans/Force/Smart1/Smart2 */

    const uint32_t ipeak_code = (ipeak_ma - AW88298_IPEAK_MIN_MA) / AW88298_IPEAK_STEP_MA;
    const uint32_t vout_code = BSTCTRL2_VOUT_BASE_CODE +
                               (vout_mv - AW88298_BOOST_VOUT_MIN_MV) / AW88298_BOOST_VOUT_STEP_MV;

    *addr_out = addr;
    *sysctrl_base = (uint16_t)(SYSCTRL_RESERVED_DEFAULT |
                               (cfg->mode == AW88298_MODE_RECEIVER ? SYSCTRL_RCV_MODE : 0U) |
                               (cfg->ws_invert ? SYSCTRL_WSINV : 0U) |
                               (cfg->bck_invert ? SYSCTRL_BCKINV : 0U));
    *sysctrl2_base = (uint16_t)((cfg->hdcc_enable ? SYSCTRL2_HDCCE : 0U) | ipeak_code);
    *i2sctrl_out = (uint16_t)((cfg->input_atten_6db ? I2SCTRL_INPLEV : 0U) | I2SCTRL_I2SRXEN |
                              (chsel_hw[(unsigned)cfg->channel] << 10) |
                              ((uint32_t)cfg->format << 8) | (uint32_t)clock_bits);
    *bstctrl2_out = (uint16_t)((boost_hw[(unsigned)cfg->boost] << 12) | BSTCTRL2_FIXED_DEFAULT |
                               vout_code);
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t *query_i2c_ops(xiaotai_chip_query_t query)
{
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || cap->limit < I2C_MIN_LIMIT)
        return NULL;
    const xiaotai_i2c_ops_t *ops = (const xiaotai_i2c_ops_t *)cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return NULL;
    return ops;
}

static const xiaotai_gpio_ops_t *query_gpio_ops(xiaotai_chip_query_t query)
{
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_GPIO);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_GPIO ||
        cap->major != XIAOTAI_GPIO_API_VERSION_MAJOR || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_gpio_ops_t) || cap->limit < 1U)
        return NULL;
    const xiaotai_gpio_ops_t *ops = (const xiaotai_gpio_ops_t *)cap->ops;
    if (!ops->write)
        return NULL;
    return ops;
}

static int begin_state(aw88298_t *d, bool allow_standby, aw88298_state_t *saved)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == AW88298_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (!d->bus || !d->i2c)
        return XIAOTAI_ERR_INVALID_STATE;
    if (d->state == AW88298_ACTIVE || (allow_standby && d->state == AW88298_STANDBY)) {
        *saved = d->state;
        d->state = AW88298_BUSY;
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_INVALID_STATE;
}

static int finish_write(aw88298_tx_t t, aw88298_state_t ok_state, int err)
{
    if (err != XIAOTAI_OK) {
        (void)shutdown_amp(t);
        t.d->muted = true;
        t.d->state = AW88298_FAULT;
        return err;
    }
    t.d->state = ok_state;
    return XIAOTAI_OK;
}

static int power_up_muted(aw88298_tx_t t)
{
    /* Datasheet Table 2: keep HMUTE=1 -> PWDN=0, I2SEN=1 (Config) -> AMPPD=0 (Operating). */
    int err = write_reg(t, REG_SYSCTRL2, (uint16_t)(t.d->sysctrl2_base | SYSCTRL2_HMUTE));
    if (!err)
        err = write_reg(t, REG_SYSCTRL,
                        (uint16_t)(t.d->sysctrl_base | SYSCTRL_I2SEN | SYSCTRL_AMPPD));
    if (!err)
        err = write_reg(t, REG_SYSCTRL, (uint16_t)(t.d->sysctrl_base | SYSCTRL_I2SEN));
    return err;
}

static int open_amp(aw88298_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                    const aw88298_config_t *cfg, uint32_t timeout_ms)
{
    if (!d || !query || !bus || !cfg)
        return XIAOTAI_ERR_INVALID_ARG;

    uint32_t addr = 0U;
    uint16_t sysctrl_base = 0U, sysctrl2_base = 0U, i2sctrl = 0U, bstctrl2 = 0U;
    int err = validate_and_build_regs(cfg, &addr, &sysctrl_base, &sysctrl2_base, &i2sctrl,
                                      &bstctrl2);
    if (err != XIAOTAI_OK)
        return err;

    if (d->state == AW88298_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (d->state != AW88298_CLOSED || d->bus != NULL)
        return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_i2c_ops_t *i2c_ops = query_i2c_ops(query);
    if (!i2c_ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_gpio_ops_t *gpio_ops = NULL;
    if (cfg->reset != NULL) {
        gpio_ops = query_gpio_ops(query);
        if (!gpio_ops)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const uint32_t need_ms = AW88298_SOFT_RESET_MS +
                             (cfg->reset ? (AW88298_HW_RESET_LOW_MS + AW88298_HW_RESET_SETTLE_MS)
                                         : 0U);
    if (timeout_ms != XIAOTAI_WAIT_FOREVER && timeout_ms <= need_ms)
        return XIAOTAI_ERR_TIMEOUT;

    aw88298_tx_t t = { d, timeout_ms, xiaotai_time_us() };
    d->state = AW88298_BUSY;
    d->bus = bus;
    d->i2c = i2c_ops;
    d->reset = cfg->reset;
    d->gpio = gpio_ops;
    d->address = addr;
    d->sysctrl_base = sysctrl_base;
    d->sysctrl2_base = sysctrl2_base;
    d->i2sctrl = i2sctrl;
    d->bstctrl2 = bstctrl2;
    d->vol_half_db = cfg->initial_vol_half_db;
    d->muted = true;

    bool touched_regs = false;
    if (cfg->reset != NULL) {
        err = gpio_write(t, 0U);
        if (!err)
            err = wait_ms(t, AW88298_HW_RESET_LOW_MS);
        if (!err)
            err = gpio_write(t, 1U);
        if (!err)
            err = wait_ms(t, AW88298_HW_RESET_SETTLE_MS);
    }

    /* Verify silicon ID (0x1852) before writing software reset. */
    uint16_t chip_id = 0U;
    if (!err)
        err = read_reg(t, REG_ID, &chip_id);
    if (!err && chip_id != AW88298_CHIP_ID)
        err = XIAOTAI_ERR_NOT_FOUND;

    if (!err) {
        touched_regs = true;
        err = write_reg(t, REG_ID, SOFT_RESET_CMD);
    }
    if (!err)
        err = wait_ms(t, AW88298_SOFT_RESET_MS);
    if (!err) {
        chip_id = 0U;
        err = read_reg(t, REG_ID, &chip_id);
        if (!err && chip_id != AW88298_CHIP_ID)
            err = XIAOTAI_ERR_INVALID_RESPONSE;
    }

    /* Configure data path & boost in Standby (HMUTE=1, PWDN=1, AMPPD=1), then power up muted. */
    if (!err)
        err = write_reg(t, REG_I2SCTRL, d->i2sctrl);
    if (!err)
        err = write_reg(t, REG_HAGCCFG4, make_hagccfg4(d->vol_half_db));
    if (!err)
        err = write_reg(t, REG_BSTCTRL2, d->bstctrl2);
    if (!err)
        err = power_up_muted(t);

    if (err != XIAOTAI_OK) {
        if (touched_regs)
            (void)shutdown_amp(t);
        *d = (aw88298_t){ 0 };
        return err;
    }
    d->state = AW88298_ACTIVE;
    return XIAOTAI_OK;
}

const aw88298_driver_t aw88298_driver = { "AW88298", open_amp };

int aw88298_set_mute(aw88298_t *dev, bool mute, uint32_t timeout_ms)
{
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, false, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const uint16_t val = (uint16_t)(dev->sysctrl2_base | (mute ? SYSCTRL2_HMUTE : 0U));
    err = write_reg(t, REG_SYSCTRL2, val);
    if (err == XIAOTAI_OK)
        dev->muted = mute;
    return finish_write(t, saved, err);
}

int aw88298_set_volume(aw88298_t *dev, int half_db, uint32_t timeout_ms)
{
    if (half_db < AW88298_VOL_MIN_HALF_DB || half_db > AW88298_VOL_MAX_HALF_DB)
        return XIAOTAI_ERR_INVALID_ARG;
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, false, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    err = write_reg(t, REG_HAGCCFG4, make_hagccfg4(half_db));
    if (err == XIAOTAI_OK)
        dev->vol_half_db = (int16_t)half_db;
    return finish_write(t, saved, err);
}

int aw88298_set_volume_percent(aw88298_t *dev, int percent, uint32_t timeout_ms)
{
    if (percent < 0 || percent > 100)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t atten = ((uint32_t)(100 - percent) * 192U + 50U) / 100U;
    return aw88298_set_volume(dev, -(int)atten, timeout_ms);
}

int aw88298_get_volume(aw88298_t *dev, int *half_db, uint32_t timeout_ms)
{
    if (!half_db)
        return XIAOTAI_ERR_INVALID_ARG;
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, true, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    uint16_t raw = 0U;
    err = read_reg(t, REG_HAGCCFG4, &raw);
    if (err == XIAOTAI_OK) {
        int decoded = 0;
        err = vol_reg_to_half_db((uint8_t)((uint32_t)raw >> 8), &decoded);
        if (err == XIAOTAI_OK)
            *half_db = decoded;
    }
    dev->state = saved;
    return err;
}

int aw88298_set_i2s_clock(aw88298_t *dev, uint32_t rate_hz, uint32_t bits, uint32_t bck_fs,
                          uint32_t timeout_ms)
{
    uint16_t clock_bits = 0U;
    if (encode_i2s_clock(rate_hz, bits, bck_fs, &clock_bits) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;

    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, true, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const uint16_t next = (uint16_t)((dev->i2sctrl & (uint16_t)~I2SCTRL_CLOCK_MASK) | clock_bits);
    err = write_reg(t, REG_I2SCTRL, next);
    if (err == XIAOTAI_OK)
        dev->i2sctrl = next;
    return finish_write(t, saved, err);
}

int aw88298_get_status(aw88298_t *dev, uint16_t *sysst, uint32_t timeout_ms)
{
    if (!sysst)
        return XIAOTAI_ERR_INVALID_ARG;
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, true, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    uint16_t raw = 0U;
    err = read_reg(t, REG_SYSST, &raw);
    if (err == XIAOTAI_OK)
        *sysst = raw;
    dev->state = saved;
    return err;
}

int aw88298_get_telemetry(aw88298_t *dev, aw88298_telemetry_t *out, uint32_t timeout_ms)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, true, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    uint16_t sysst = 0U, vdd = 0U, temp = 0U, pvdd = 0U;
    err = read_reg(t, REG_SYSST, &sysst);
    if (!err)
        err = read_reg(t, REG_VDD, &vdd);
    if (!err)
        err = read_reg(t, REG_TEMP, &temp);
    if (!err)
        err = read_reg(t, REG_PVDD, &pvdd);

    if (err == XIAOTAI_OK) {
        const uint32_t vdd10 = (uint32_t)(vdd & ADC10_MASK);
        const uint32_t pvdd10 = (uint32_t)(pvdd & ADC10_MASK);
        const uint32_t temp10 = (uint32_t)(temp & ADC10_MASK);
        out->sysst = sysst;
        out->vdd_mv = (uint16_t)((vdd10 * VDD_FULLSCALE_MV + 511U) / 1023U);
        out->pvdd_mv = (uint16_t)((pvdd10 * PVDD_FULLSCALE_MV + 511U) / 1023U);
        out->temp_c = (temp10 & ADC10_SIGN_BIT) ? (int16_t)((int32_t)temp10 - 1024)
                                                : (int16_t)temp10;
    }
    dev->state = saved;
    return err;
}

int aw88298_standby(aw88298_t *dev, uint32_t timeout_ms)
{
    aw88298_state_t saved = AW88298_CLOSED;
    int err = begin_state(dev, false, &saved);
    if (err != XIAOTAI_OK)
        return err;

    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    err = shutdown_amp(t);
    dev->muted = true;
    dev->state = (err == XIAOTAI_OK) ? AW88298_STANDBY : AW88298_FAULT;
    return err;
}

int aw88298_wake(aw88298_t *dev, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == AW88298_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != AW88298_STANDBY || !dev->bus || !dev->i2c)
        return XIAOTAI_ERR_INVALID_STATE;

    dev->state = AW88298_BUSY;
    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const int err = power_up_muted(t);
    dev->muted = true;
    return finish_write(t, AW88298_ACTIVE, err);
}

int aw88298_close(aw88298_t *dev, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == AW88298_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state == AW88298_CLOSED)
        return XIAOTAI_OK;
    if (!dev->bus || !dev->i2c)
        return XIAOTAI_ERR_INVALID_STATE;

    dev->state = AW88298_BUSY;
    aw88298_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const int err = shutdown_amp(t);
    if (err != XIAOTAI_OK) {
        dev->muted = true;
        dev->state = AW88298_FAULT;
        return err;
    }
    *dev = (aw88298_t){ 0 };
    return XIAOTAI_OK;
}
