// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <limits.h>
#include <string.h>
#include "../aw88298.h"
#include "xiaotai/port/os.h"

struct xiaotai_i2c {
    uint16_t reg[0x62];
};

struct xiaotai_gpio {
    uint32_t level;
};

static struct xiaotai_i2c bus;
static struct xiaotai_gpio rst_pin;
static aw88298_t dev;
static aw88298_config_t cfg;
static xiaotai_chip_cap_t i2c_cap;
static xiaotai_chip_cap_t gpio_cap;
static xiaotai_i2c_ops_t i2c_ops;
static xiaotai_gpio_ops_t gpio_ops;

static bool hide_i2c;
static bool hide_gpio;
static bool corrupt_id_after_reset;
static bool enforce_budget_cap;
static uint32_t expected_addr;
static uint32_t last_i2c_ms;
static uint32_t last_gpio_ms;
static int64_t now_us;
static int64_t i2c_cost_us;
static int64_t gpio_cost_us;
static unsigned i2c_calls;
static unsigned i2c_writes;
static unsigned gpio_calls;
static unsigned delay_calls;
static uint32_t delay_total_ms;
static unsigned fail_i2c_at;
static unsigned fail_gpio_at;
static int fail_code;
static unsigned soft_resets;

typedef struct {
    uint8_t kind; /* 1=I2C_RD, 2=I2C_WR, 3=GPIO_WR, 4=DELAY */
    uint8_t reg;
    uint16_t val;
    uint32_t ms;
} trace_ev_t;

static trace_ev_t trace_buf[128];
static unsigned trace_len;

#define CHECK(expr, expected)                                                                    \
    do {                                                                                         \
        int rc_ = (expr);                                                                        \
        assert(rc_ == (expected));                                                               \
    } while (0)

#define TIMEOUT_MS 200U

static void push_ev(uint8_t kind, uint8_t reg, uint16_t val, uint32_t ms)
{
    if (trace_len < (unsigned)(sizeof(trace_buf) / sizeof(trace_buf[0]))) {
        trace_buf[trace_len++] = (trace_ev_t){ kind, reg, val, ms };
    }
}

int64_t xiaotai_time_us(void)
{
    return now_us;
}

void xiaotai_delay_ms(uint32_t ms)
{
    ++delay_calls;
    delay_total_ms += ms;
    now_us += 1000LL * (int64_t)ms;
    push_ev(4U, 0U, (uint16_t)ms, ms);
}

static int forbidden_i2c_open(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)controller;
    (void)hz;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_i2c_close(xiaotai_i2c_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_gpio_open(uint32_t pin, uint32_t dir, uint32_t init, uint32_t ms,
                               xiaotai_gpio_t **out)
{
    (void)pin;
    (void)dir;
    (void)init;
    (void)ms;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_gpio_close(xiaotai_gpio_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static const xiaotai_chip_cap_t *query(uint32_t id);

static void check_reentry_busy(void)
{
    uint16_t st = 0U;
    int vol = 0;
    CHECK(aw88298_driver.open(&dev, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_set_mute(&dev, true, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_set_volume(&dev, -12, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_get_volume(&dev, &vol, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_set_i2s_clock(&dev, 16000U, 16U, 32U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_get_status(&dev, &st, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
}

static void load_chip_por_defaults(void)
{
    memset(bus.reg, 0, sizeof(bus.reg));
    bus.reg[0x00] = AW88298_CHIP_ID;
    bus.reg[0x01] = 0x0000U;
    bus.reg[0x03] = 0xEFBFU;
    bus.reg[0x04] = 0x4003U; /* Reserved[15:10]=0x10, AMPPD=1, PWDN=1 */
    bus.reg[0x05] = 0x0038U; /* HDCCE=1, HMUTE=1, BST_IPEAK=8 */
    bus.reg[0x06] = 0x14E8U; /* I2SRXEN=1, CHSEL=01, I2SFS=11, I2SBCK=10, I2SSR=8 */
    bus.reg[0x07] = 0x0330U;
    bus.reg[0x0C] = 0x0064U; /* VOL=0 dB, HOLDTH=0x64 */
    bus.reg[0x12] = 0x0263U; /* ~3.6 V */
    bus.reg[0x13] = 0x0019U; /* +25 C */
    bus.reg[0x14] = 0x0263U; /* ~7.2 V */
    bus.reg[0x60] = 0x0402U;
    bus.reg[0x61] = 0x6673U; /* Smart Boost 2, TDEG=6, VOUT=9.5 V */
}

static int i2c_transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t tx_len,
                        uint8_t *rx, uint32_t rx_len, uint32_t ms)
{
    assert(b == &bus && addr == expected_addr && tx != NULL);
    assert(tx_len + rx_len <= i2c_cap.limit);
    assert(rx ? (tx_len == 1U && rx_len == 2U) : (tx_len == 3U && rx_len == 0U));
    if (enforce_budget_cap)
        assert(ms <= TIMEOUT_MS);

    check_reentry_busy();
    last_i2c_ms = ms;
    now_us += i2c_cost_us;
    ++i2c_calls;

    const uint8_t reg = tx[0];
    assert(reg < (unsigned)(sizeof(b->reg) / sizeof(b->reg[0])));

    if (rx) {
        push_ev(1U, reg, b->reg[reg], ms);
        if (i2c_calls == fail_i2c_at)
            return fail_code;
        rx[0] = (uint8_t)(b->reg[reg] >> 8);
        rx[1] = (uint8_t)(b->reg[reg] & 0xFFU);
        return XIAOTAI_OK;
    }

    const uint16_t val = (uint16_t)(((uint32_t)tx[1] << 8) | (uint32_t)tx[2]);
    ++i2c_writes;
    push_ev(2U, reg, val, ms);
    if (i2c_calls == fail_i2c_at)
        return fail_code;

    if (reg == 0x00U && val == 0x55AAU) {
        ++soft_resets;
        load_chip_por_defaults();
        if (corrupt_id_after_reset)
            bus.reg[0x00] = 0x1853U;
    } else {
        b->reg[reg] = val;
    }
    return XIAOTAI_OK;
}

static int gpio_write_cb(xiaotai_gpio_t *g, uint32_t level, uint32_t ms)
{
    assert(g == &rst_pin && level <= 1U);
    check_reentry_busy();
    last_gpio_ms = ms;
    now_us += gpio_cost_us;
    ++gpio_calls;
    push_ev(3U, 0U, (uint16_t)level, ms);
    if (gpio_calls == fail_gpio_at)
        return fail_code;
    g->level = level;
    if (level == 0U)
        load_chip_por_defaults();
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_I2C)
        return hide_i2c ? NULL : &i2c_cap;
    if (id == XIAOTAI_CHIP_GPIO)
        return hide_gpio ? NULL : &gpio_cap;
    assert(false);
    return NULL;
}

static void reset_env(void)
{
    load_chip_por_defaults();
    rst_pin.level = 1U;
    memset(&dev, 0, sizeof(dev));
    cfg = (aw88298_config_t)AW88298_CONFIG_DEFAULT;
    i2c_ops = (xiaotai_i2c_ops_t){ forbidden_i2c_open, i2c_transfer, forbidden_i2c_close };
    gpio_ops = (xiaotai_gpio_ops_t){
        .open = forbidden_gpio_open,
        .read = NULL,
        .write = gpio_write_cb,
        .subscribe = NULL,
        .unsubscribe = NULL,
        .close = forbidden_gpio_close,
        .bind = NULL,
        .unbind = NULL
    };
    i2c_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(i2c_cap),
        .id = XIAOTAI_CHIP_I2C,
        .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 3U,
        .ops_size = sizeof(i2c_ops),
        .ops = &i2c_ops
    };
    gpio_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(gpio_cap),
        .id = XIAOTAI_CHIP_GPIO,
        .major = XIAOTAI_GPIO_API_VERSION_MAJOR,
        .limit = 1U,
        .ops_size = sizeof(gpio_ops),
        .ops = &gpio_ops
    };
    hide_i2c = hide_gpio = corrupt_id_after_reset = false;
    enforce_budget_cap = true;
    expected_addr = AW88298_I2C_ADDR_DEFAULT;
    last_i2c_ms = last_gpio_ms = 0U;
    now_us = 1000000LL;
    i2c_cost_us = 0LL;
    gpio_cost_us = 0LL;
    i2c_calls = i2c_writes = gpio_calls = delay_calls = delay_total_ms = 0U;
    fail_i2c_at = fail_gpio_at = soft_resets = trace_len = 0U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
}

static int start_dev(uint32_t ms)
{
    return aw88298_driver.open(&dev, query, &bus, &cfg, ms);
}

static void test_args_and_caps(void)
{
    reset_env();
    assert(strcmp(aw88298_driver.model, "AW88298") == 0);

    CHECK(aw88298_driver.open(NULL, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_driver.open(&dev, NULL, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_driver.open(&dev, query, NULL, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_driver.open(&dev, query, &bus, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

#define BAD_CFG(field, val)                                                                      \
    do {                                                                                         \
        aw88298_config_t saved_ = cfg;                                                           \
        cfg.field = (val);                                                                       \
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);                                   \
        cfg = saved_;                                                                            \
    } while (0)
    BAD_CFG(address, 0x33U);
    BAD_CFG(address, 0x38U);
    BAD_CFG(address, 0x6CU); /* shifted 8-bit address trap */
    BAD_CFG(address, 0x136U);
    BAD_CFG(rate_hz, 1U);
    BAD_CFG(rate_hz, 4000U);
    BAD_CFG(rate_hz, 48001U);
    BAD_CFG(rate_hz, 384000U);
    BAD_CFG(bits, 8U);
    BAD_CFG(bits, 18U);
    BAD_CFG(bits, 40U);
    BAD_CFG(bck_fs, 16U);
    BAD_CFG(bck_fs, 96U);
    BAD_CFG(format, (aw88298_format_t)3);
    BAD_CFG(channel, (aw88298_channel_t)3);
    BAD_CFG(boost, (aw88298_boost_mode_t)4);
    BAD_CFG(mode, (aw88298_output_mode_t)2);
    BAD_CFG(boost_vout_mv, 4875U);
    BAD_CFG(boost_vout_mv, 5001U);
    BAD_CFG(boost_vout_mv, 10375U);
    BAD_CFG(boost_ipeak_ma, 1250U);
    BAD_CFG(boost_ipeak_ma, 3600U);
    BAD_CFG(boost_ipeak_ma, 4500U);
    BAD_CFG(initial_vol_half_db, -193);
    BAD_CFG(initial_vol_half_db, 1);
#undef BAD_CFG

    /* Invalid (bits, bck_fs) where bck_fs < 2 * bits. */
    const uint32_t bad_clk[][2] = { { 20U, 32U }, { 24U, 32U }, { 32U, 32U }, { 32U, 48U } };
    for (size_t i = 0; i < sizeof(bad_clk) / sizeof(bad_clk[0]); ++i) {
        cfg.bits = bad_clk[i][0];
        cfg.bck_fs = bad_clk[i][1];
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    }
    cfg = (aw88298_config_t)AW88298_CONFIG_DEFAULT;

    uint16_t st = 0U;
    int vol = 0;
    aw88298_telemetry_t tel = { 0 };
    CHECK(aw88298_set_mute(NULL, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume(NULL, 0, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume_percent(NULL, 50, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_volume(NULL, &vol, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_volume(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_i2s_clock(NULL, 16000U, 16U, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_status(NULL, &st, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_status(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_telemetry(NULL, &tel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_get_telemetry(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_standby(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_wake(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_close(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    /* Closed-state rejection and idempotent close with zero bus traffic. */
    CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_set_volume(&dev, -24, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_get_volume(&dev, &vol, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_set_i2s_clock(&dev, 16000U, 16U, 32U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_get_status(&dev, &st, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_get_telemetry(&dev, &tel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(i2c_calls == 0U && gpio_calls == 0U && delay_calls == 0U);

    /* Capability validation for I2C and optional GPIO. */
#define REJECT_CAP(setup_stmt)                                                                   \
    do {                                                                                         \
        reset_env();                                                                             \
        setup_stmt;                                                                              \
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_NOT_SUPPORTED);                                 \
        assert(i2c_calls == 0U && gpio_calls == 0U && dev.state == AW88298_CLOSED &&             \
               dev.bus == NULL);                                                                 \
    } while (0)
    REJECT_CAP(hide_i2c = true);
    REJECT_CAP(i2c_cap.struct_size = sizeof(i2c_cap) - 1U);
    REJECT_CAP(i2c_cap.id = XIAOTAI_CHIP_SPI);
    REJECT_CAP(i2c_cap.major = 2U);
    REJECT_CAP(i2c_cap.limit = 2U); /* Need >= 3 for 1-byte reg + 2-byte word */
    REJECT_CAP(i2c_cap.ops_size = sizeof(i2c_ops) - 1U);
    REJECT_CAP(i2c_cap.ops = NULL);
    REJECT_CAP(i2c_ops.open = NULL);
    REJECT_CAP(i2c_ops.transfer = NULL);
    REJECT_CAP(i2c_ops.close = NULL);
    REJECT_CAP({ cfg.reset = &rst_pin; hide_gpio = true; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.struct_size = sizeof(gpio_cap) - 1U; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.id = XIAOTAI_CHIP_I2C; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.major = 2U; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.limit = 0U; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.ops_size = sizeof(gpio_ops) - 1U; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_cap.ops = NULL; });
    REJECT_CAP({ cfg.reset = &rst_pin; gpio_ops.write = NULL; });
#undef REJECT_CAP
}

static void test_chip_id_reset_and_configs(void)
{
    /* Wrong silicon ID returns NOT_FOUND with zero register writes. */
    const uint16_t wrong_ids[] = { 0x0000U, 0xFFFFU, 0x1851U, 0x2013U };
    for (size_t i = 0; i < sizeof(wrong_ids) / sizeof(wrong_ids[0]); ++i) {
        reset_env();
        bus.reg[0x00] = wrong_ids[i];
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_NOT_FOUND);
        assert(i2c_calls == 1U && i2c_writes == 0U && soft_resets == 0U);
        assert(dev.state == AW88298_CLOSED && dev.bus == NULL);
    }

    /* Corrupt ID after software reset fails open cleanly after best-effort shutdown. */
    reset_env();
    corrupt_id_after_reset = true;
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(soft_resets == 1U && dev.state == AW88298_CLOSED && dev.bus == NULL);
    assert((bus.reg[0x05] & 0x0010U) != 0U && (bus.reg[0x04] & 0x0003U) == 0x0003U);

    /* Zero-initialized config uses safe conservative defaults and starts muted. */
    reset_env();
    cfg = (aw88298_config_t){ 0 };
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == AW88298_ACTIVE && dev.muted && soft_resets == 1U);
    assert(delay_calls == 1U && delay_total_ms == AW88298_SOFT_RESET_MS);
    assert(bus.reg[0x04] == 0x4040U); /* Reserved 0x4000 | I2SEN=1, AMPPD=0, PWDN=0 */
    assert(bus.reg[0x05] == 0x0018U); /* HMUTE=1, BST_IPEAK=3.5A (0x8) */
    assert(bus.reg[0x06] == 0x1C03U); /* I2SRXEN=1, MONO_MIX, I2S, 16-bit, 32fs, 16 kHz */
    assert(bus.reg[0x0C] == 0x0064U); /* 0.0 dB, HOLDTH=0x64 */
    assert(bus.reg[0x61] == 0x0673U); /* Transparent boost, TDEG=6, VOUT=9.5 V */
    /* Verify Table 2 power-up order: HMUTE=1 -> Config (0x4042) -> Operating (0x4040). */
    assert(trace_len == 10U);
    assert(trace_buf[7].kind == 2U && trace_buf[7].reg == 0x05U && trace_buf[7].val == 0x0018U);
    assert(trace_buf[8].kind == 2U && trace_buf[8].reg == 0x04U && trace_buf[8].val == 0x4042U);
    assert(trace_buf[9].kind == 2U && trace_buf[9].reg == 0x04U && trace_buf[9].val == 0x4040U);
    /* Double open rejected. */
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == AW88298_CLOSED && dev.bus == NULL);

    /* M5Stack CoreS3-Lite 64fs shared-BCLK profile + borrowed RSTN GPIO pulse. */
    reset_env();
    cfg.bck_fs = 64U;
    cfg.input_atten_6db = true;
    cfg.reset = &rst_pin;
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
    assert(gpio_calls == 2U && rst_pin.level == 1U);
    assert(delay_calls == 3U &&
           delay_total_ms ==
               (AW88298_HW_RESET_LOW_MS + AW88298_HW_RESET_SETTLE_MS + AW88298_SOFT_RESET_MS));
    assert(trace_buf[0].kind == 3U && trace_buf[0].val == 0U);
    assert(trace_buf[1].kind == 4U && trace_buf[1].val == AW88298_HW_RESET_LOW_MS);
    assert(trace_buf[2].kind == 3U && trace_buf[2].val == 1U);
    assert(trace_buf[3].kind == 4U && trace_buf[3].val == AW88298_HW_RESET_SETTLE_MS);
    assert(bus.reg[0x06] == 0x3C23U); /* INPLEV=1, I2SRXEN=1, MONO, I2S, 16-bit, 64fs, 16 kHz */
    assert(bus.reg[0x0C] == 0x4064U); /* -24.0 dB = 4 * -6 dB */
    assert(bus.reg[0x61] == 0x0673U);
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);

    /* All 4 I2C addresses (0x34..0x37), receiver/boost/format/channel/ipeak/vout combinations. */
    const uint16_t boost_bits[4] = { 0x0000U, 0x1000U, 0x5000U, 0x6000U };
    for (uint32_t i = 0U; i < 4U; ++i) {
        reset_env();
        expected_addr = AW88298_I2C_ADDR_MIN + i;
        cfg.address = expected_addr;
        cfg.boost = (aw88298_boost_mode_t)i;
        cfg.boost_vout_mv = (i == 0U) ? 5000U : (i == 3U) ? 10250U : 9500U;
        cfg.boost_ipeak_ma = (i == 0U) ? 1500U : (i == 3U) ? 4250U : 3500U;
        cfg.mode = (i & 1U) ? AW88298_MODE_RECEIVER : AW88298_MODE_SPEAKER;
        cfg.hdcc_enable = (i & 1U) != 0U;
        cfg.ws_invert = (i == 2U);
        cfg.bck_invert = (i == 3U);
        cfg.format = (aw88298_format_t)(i % 3U);
        cfg.channel = (aw88298_channel_t)(i % 3U);
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
        const uint16_t exp_vout = (i == 0U) ? 0x0FU : (i == 3U) ? 0x39U : 0x33U;
        const uint16_t exp_ipeak = (i == 0U) ? 0x0U : (i == 3U) ? 0xBU : 0x8U;
        assert(bus.reg[0x61] == (uint16_t)(boost_bits[i] | 0x0640U | exp_vout));
        assert(bus.reg[0x05] == (uint16_t)((cfg.hdcc_enable ? 0x0020U : 0U) | 0x0010U | exp_ipeak));
        const uint16_t exp_sys = (uint16_t)(0x4040U | (cfg.mode ? 0x0080U : 0U) |
                                            (cfg.ws_invert ? 0x0020U : 0U) |
                                            (cfg.bck_invert ? 0x0010U : 0U));
        assert(bus.reg[0x04] == exp_sys);
        CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
    }
}

static void test_volume_mute_clock_and_telemetry(void)
{
    reset_env();
    cfg.hdcc_enable = true;
    cfg.boost_ipeak_ma = 4000U; /* 0xA */
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);

    /* Exhaustive round-trip across all 193 half-dB steps (-96.0 dB .. 0.0 dB). */
    for (int half_db = AW88298_VOL_MIN_HALF_DB; half_db <= AW88298_VOL_MAX_HALF_DB; ++half_db) {
        CHECK(aw88298_set_volume(&dev, half_db, TIMEOUT_MS), XIAOTAI_OK);
        assert((bus.reg[0x0C] & 0x00FFU) == 0x0064U);
        const uint8_t vol_byte = (uint8_t)(bus.reg[0x0C] >> 8);
        const uint32_t atten = (uint32_t)(-half_db);
        const uint32_t exp_hi = (atten / 12U > 15U) ? 15U : (atten / 12U);
        const uint32_t exp_lo = atten - exp_hi * 12U;
        assert(vol_byte == (uint8_t)((exp_hi << 4) | exp_lo));
        int readback = 1234;
        CHECK(aw88298_get_volume(&dev, &readback, TIMEOUT_MS), XIAOTAI_OK);
        assert(readback == half_db);
    }
    /* Key spot checks on datasheet split-nibble encoding ([7:4]=-6dB, [3:0]=-0.5dB). */
    CHECK(aw88298_set_volume(&dev, 0, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x0064U);
    CHECK(aw88298_set_volume(&dev, -11, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x0B64U);
    CHECK(aw88298_set_volume(&dev, -12, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x1064U);
    CHECK(aw88298_set_volume(&dev, -180, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0xF064U);
    CHECK(aw88298_set_volume(&dev, -192, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0xFC64U);

    /* Percentage mapping & invalid argument rejection (zero bus traffic). */
    const unsigned before = i2c_calls;
    CHECK(aw88298_set_volume(&dev, -193, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume(&dev, 1, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume(&dev, INT_MIN, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume(&dev, INT_MAX, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume_percent(&dev, -1, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(aw88298_set_volume_percent(&dev, 101, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    assert(i2c_calls == before);

    CHECK(aw88298_set_volume_percent(&dev, 0, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0xFC64U);
    CHECK(aw88298_set_volume_percent(&dev, 50, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x8064U); /* -48.0 dB = 8 * -6 dB */
    CHECK(aw88298_set_volume_percent(&dev, 75, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x4064U); /* -24.0 dB = 4 * -6 dB */
    CHECK(aw88298_set_volume_percent(&dev, 100, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x0C] == 0x0064U);

    /* Corrupt volume register (> 96 dB: 0xFD..0xFF) preserves output and stays ACTIVE. */
    bus.reg[0x0C] = 0xFF64U;
    int keep_vol = -12;
    CHECK(aw88298_get_volume(&dev, &keep_vol, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(keep_vol == -12 && dev.state == AW88298_ACTIVE);

    /* Mute / unmute preserves HDCCE and BST_IPEAK. */
    CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_OK);
    assert(!dev.muted && bus.reg[0x05] == 0x002AU);
    CHECK(aw88298_set_mute(&dev, true, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.muted && bus.reg[0x05] == 0x003AU);

    /* All 11 sample rates and valid bit/BCK combinations preserve upper I2SCTRL bits. */
    const uint32_t rates[11] = {
        8000U, 11025U, 12000U, 16000U, 22050U, 24000U,
        32000U, 44100U, 48000U, 96000U, 192000U
    };
    for (uint16_t i = 0U; i < 11U; ++i) {
        CHECK(aw88298_set_i2s_clock(&dev, rates[i], 24U, 0U, TIMEOUT_MS), XIAOTAI_OK);
        /* Upper bits 0x1C00 (I2SRXEN + MONO_MIX + I2S), 24-bit=0x80, auto 48fs=0x10. */
        assert(bus.reg[0x06] == (uint16_t)(0x1C90U | i));
    }
    CHECK(aw88298_set_i2s_clock(&dev, 48000U, 20U, 64U, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x06] == 0x1C68U);
    CHECK(aw88298_set_i2s_clock(&dev, 96000U, 32U, 0U, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x06] == 0x1CE9U);
    CHECK(aw88298_set_i2s_clock(&dev, 16000U, 32U, 48U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    /* Status & telemetry decoding including negative temperatures and reserved upper bits. */
    bus.reg[0x01] = (uint16_t)(AW88298_SYSST_PLLS | AW88298_SYSST_CLKS | AW88298_SYSST_SWS |
                               AW88298_SYSST_BSTS);
    bus.reg[0x12] = 0xFC00U | 0x0263U; /* Upper reserved noise + 0x263 (~3.6 V) */
    bus.reg[0x13] = 0xFC00U | 0x03D8U; /* -40 C (datasheet p. 36 example) */
    bus.reg[0x14] = 0xFC00U | 0x0263U; /* ~7.2 V */
    uint16_t st = 0U;
    aw88298_telemetry_t tel = { 0 };
    CHECK(aw88298_get_status(&dev, &st, TIMEOUT_MS), XIAOTAI_OK);
    assert(st == bus.reg[0x01]);
    CHECK(aw88298_get_telemetry(&dev, &tel, TIMEOUT_MS), XIAOTAI_OK);
    assert(tel.sysst == st && tel.vdd_mv == 3599U && tel.pvdd_mv == 7197U && tel.temp_c == -40);

    const uint16_t temp_raws[] = { 0x0000U, 0x0001U, 0x0019U, 0x0037U, 0x03FFU, 0x0200U, 0x01FFU };
    const int16_t temp_exp[] = { 0, 1, 25, 55, -1, -512, 511 };
    for (size_t i = 0; i < sizeof(temp_raws) / sizeof(temp_raws[0]); ++i) {
        bus.reg[0x13] = temp_raws[i];
        CHECK(aw88298_get_telemetry(&dev, &tel, TIMEOUT_MS), XIAOTAI_OK);
        assert(tel.temp_c == temp_exp[i]);
    }
    bus.reg[0x12] = 0x03FFU;
    bus.reg[0x14] = 0x03FFU;
    CHECK(aw88298_get_telemetry(&dev, &tel, TIMEOUT_MS), XIAOTAI_OK);
    assert(tel.vdd_mv == 6025U && tel.pvdd_mv == 12050U);

    /* Read errors preserve outputs and do NOT fault the amplifier. */
    fail_i2c_at = i2c_calls + 1U;
    fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
    st = 0xBEEFU;
    CHECK(aw88298_get_status(&dev, &st, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(st == 0xBEEFU && dev.state == AW88298_ACTIVE);

    fail_i2c_at = i2c_calls + 3U; /* Fail on TEMP read inside get_telemetry */
    aw88298_telemetry_t keep_tel = { 0x1111U, 3300U, 5000U, 22 };
    CHECK(aw88298_get_telemetry(&dev, &keep_tel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(keep_tel.sysst == 0x1111U && keep_tel.vdd_mv == 3300U && keep_tel.temp_c == 22);
    assert(dev.state == AW88298_ACTIVE);

    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
}

static void test_timeout_zero_and_deadline_contract(void)
{
    /* timeout_ms == 0 on open (with & without reset GPIO) NEVER blocks and touches nothing. */
    reset_env();
    CHECK(start_dev(0U), XIAOTAI_ERR_TIMEOUT);
    assert(delay_calls == 0U && i2c_calls == 0U && gpio_calls == 0U && dev.state == AW88298_CLOSED);
    CHECK(start_dev(AW88298_SOFT_RESET_MS), XIAOTAI_ERR_TIMEOUT);
    assert(delay_calls == 0U && i2c_calls == 0U && dev.state == AW88298_CLOSED);

    reset_env();
    cfg.reset = &rst_pin;
    CHECK(start_dev(0U), XIAOTAI_ERR_TIMEOUT);
    CHECK(start_dev(AW88298_HW_RESET_LOW_MS + AW88298_HW_RESET_SETTLE_MS + AW88298_SOFT_RESET_MS),
          XIAOTAI_ERR_TIMEOUT);
    assert(delay_calls == 0U && i2c_calls == 0U && gpio_calls == 0U && dev.state == AW88298_CLOSED);

    /* Mid-open budget exhaustion reaching wait_ms(t, 2): left_ms(t) <= rem -> 0 delay calls! */
    reset_env();
    i2c_cost_us = 1500LL; /* 2 I2C calls consume 3 ms -> left_ms = 2 <= 2 before soft-reset wait */
    CHECK(start_dev(5U), XIAOTAI_ERR_TIMEOUT);
    assert(delay_calls == 0U && dev.state == AW88298_CLOSED && dev.bus == NULL);
    /* Best-effort shutdown ran after soft reset wrote 0x55AA, using non-blocking/remaining ms. */
    assert((bus.reg[0x05] & 0x0010U) != 0U && (bus.reg[0x04] & 0x0003U) == 0x0003U);

    /* Mid-open budget exhaustion during HW reset settling wait (left_ms <= 50). */
    reset_env();
    cfg.reset = &rst_pin;
    gpio_cost_us = 5000LL; /* 2 GPIO writes = 10 ms + 10 ms low wait = 20 ms -> 65-20 = 45 <= 50 */
    CHECK(start_dev(65U), XIAOTAI_ERR_TIMEOUT);
    assert(delay_calls == 1U && delay_total_ms == AW88298_HW_RESET_LOW_MS);
    assert(i2c_calls == 0U && dev.state == AW88298_CLOSED && dev.bus == NULL);

    /* XIAOTAI_WAIT_FOREVER (UINT32_MAX) succeeds and passes UINT32_MAX through. */
    reset_env();
    enforce_budget_cap = false;
    cfg.reset = &rst_pin;
    CHECK(start_dev(XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    assert(last_i2c_ms == XIAOTAI_WAIT_FOREVER && last_gpio_ms == XIAOTAI_WAIT_FOREVER);
    CHECK(aw88298_close(&dev, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    assert(last_i2c_ms == XIAOTAI_WAIT_FOREVER);

    /* Non-blocking poll (timeout_ms == 0) on I2C-only APIs: 0 delays, passes ms == 0 to I2C. */
    reset_env();
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
    delay_calls = 0U;
    uint16_t st = 0U;
    int vol = 0;
    aw88298_telemetry_t tel = { 0 };
    CHECK(aw88298_set_mute(&dev, false, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U && !dev.muted);
    CHECK(aw88298_set_volume(&dev, -24, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U);
    CHECK(aw88298_get_volume(&dev, &vol, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U && vol == -24);
    CHECK(aw88298_set_i2s_clock(&dev, 48000U, 16U, 64U, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U);
    CHECK(aw88298_get_status(&dev, &st, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U);
    CHECK(aw88298_get_telemetry(&dev, &tel, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U);
    CHECK(aw88298_standby(&dev, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U && dev.state == AW88298_STANDBY);
    CHECK(aw88298_wake(&dev, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U && dev.state == AW88298_ACTIVE && dev.muted);
    CHECK(aw88298_close(&dev, 0U), XIAOTAI_OK);
    assert(last_i2c_ms == 0U && dev.state == AW88298_CLOSED && delay_calls == 0U);

    /* Expired positive deadline during write falls back to non-blocking poll (ms == 0) cleanup. */
    reset_env();
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
    i2c_cost_us = 10000LL; /* 10 ms per transfer expires a 5 ms budget immediately */
    CHECK(aw88298_set_volume(&dev, -12, 5U), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == AW88298_FAULT && last_i2c_ms == 0U);
    assert((bus.reg[0x05] & 0x0010U) != 0U && (bus.reg[0x04] & 0x0003U) == 0x0003U);
    i2c_cost_us = 0LL;
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
}

static void test_standby_wake_and_fault_recovery(void)
{
    /* Standby / wake lifecycle: wake leaves amp muted and preserves volume & clock. */
    reset_env();
    CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
    CHECK(aw88298_set_volume(&dev, -36, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_OK);
    assert(!dev.muted);

    CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == AW88298_STANDBY && dev.muted);
    assert((bus.reg[0x05] & 0x0010U) != 0U && bus.reg[0x04] == 0x4003U);
    /* Playback mutations rejected in STANDBY; clock & reads permitted. */
    CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_set_volume(&dev, -12, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_set_i2s_clock(&dev, 44100U, 16U, 32U, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x06] == 0x1C07U);

    trace_len = 0U;
    CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == AW88298_ACTIVE && dev.muted);
    assert(trace_len == 3U);
    assert(trace_buf[0].reg == 0x05U && trace_buf[0].val == 0x0018U); /* HMUTE=1 */
    assert(trace_buf[1].reg == 0x04U && trace_buf[1].val == 0x4042U); /* Config */
    assert(trace_buf[2].reg == 0x04U && trace_buf[2].val == 0x4040U); /* Operating */
    int vol = 0;
    CHECK(aw88298_get_volume(&dev, &vol, TIMEOUT_MS), XIAOTAI_OK);
    assert(vol == -36);
    CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);

    /* Fault injection at every I2C step of open (9 I2C calls total without reset). */
    for (unsigned step = 1U; step <= 9U; ++step) {
        reset_env();
        fail_i2c_at = step;
        fail_code = (step % 2U) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_RESPONSE;
        CHECK(start_dev(TIMEOUT_MS), fail_code);
        assert(dev.state == AW88298_CLOSED && dev.bus == NULL);
        fail_i2c_at = 0U;
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
        CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
    }

    /* Fault injection at both GPIO writes of open with reset pin. */
    for (unsigned step = 1U; step <= 2U; ++step) {
        reset_env();
        cfg.reset = &rst_pin;
        fail_gpio_at = step;
        fail_code = XIAOTAI_FAIL;
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_FAIL);
        assert(dev.state == AW88298_CLOSED && dev.bus == NULL);
    }

    /* Runtime write failures transition to FAULT, block non-close ops, recover via close. */
    for (unsigned op = 0U; op < 5U; ++op) {
        reset_env();
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_OK);
        if (op == 4U)
            CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_OK);
        fail_i2c_at = i2c_calls + 1U;
        fail_code = XIAOTAI_FAIL;
        if (op == 0U)
            CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_FAIL);
        else if (op == 1U)
            CHECK(aw88298_set_volume(&dev, -12, TIMEOUT_MS), XIAOTAI_FAIL);
        else if (op == 2U)
            CHECK(aw88298_set_i2s_clock(&dev, 48000U, 16U, 32U, TIMEOUT_MS), XIAOTAI_FAIL);
        else if (op == 3U)
            CHECK(aw88298_standby(&dev, TIMEOUT_MS), XIAOTAI_FAIL);
        else
            CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_FAIL);

        assert(dev.state == AW88298_FAULT && dev.muted);
        assert((bus.reg[0x05] & 0x0010U) != 0U && (bus.reg[0x04] & 0x0003U) == 0x0003U);
        uint16_t st = 0U;
        CHECK(aw88298_set_mute(&dev, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
        CHECK(aw88298_get_status(&dev, &st, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
        CHECK(aw88298_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
        CHECK(start_dev(TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);

        /* Failed close keeps FAULT for retry; second close succeeds and detaches. */
        fail_i2c_at = i2c_calls + 1U;
        fail_code = XIAOTAI_ERR_TIMEOUT;
        CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert(dev.state == AW88298_FAULT && dev.bus == &bus);
        /* Even when first close write (mute) failed, second write (powerdown) still ran. */
        assert((bus.reg[0x04] & 0x0003U) == 0x0003U);

        fail_i2c_at = 0U;
        CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
        assert(dev.state == AW88298_CLOSED && dev.bus == NULL);
        CHECK(aw88298_close(&dev, TIMEOUT_MS), XIAOTAI_OK);
    }
}

int main(void)
{
    test_args_and_caps();
    test_chip_id_reset_and_configs();
    test_volume_mute_clock_and_telemetry();
    test_timeout_zero_and_deadline_contract();
    test_standby_wake_and_fault_recovery();
    return 0;
}
