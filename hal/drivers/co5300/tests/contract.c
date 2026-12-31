// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../co5300.h"
#include "xiaotai/port/os.h"

#define CHECK(expr, expected)           \
    do {                                \
        int rc_ = (expr);               \
        assert(rc_ == (expected));      \
    } while (0)

#define BAD XIAOTAI_ERR_INVALID_ARG
#define SIZE_ERR XIAOTAI_ERR_INVALID_SIZE
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUP XIAOTAI_ERR_NOT_SUPPORTED
#define BUSY XIAOTAI_ERR_BUSY
#define TIMEOUT XIAOTAI_ERR_TIMEOUT

#define MAX_FRAMES 64U
#define MAX_PAYLOAD 64U

typedef struct {
    uint8_t cmd;
    uint32_t len;
    uint8_t data[MAX_PAYLOAD];
    int64_t time_us;
    uint32_t timeout_ms;
} frame_t;

static unsigned s_tokens[2];
static xiaotai_spi_t *const s_bus = (xiaotai_spi_t *)&s_tokens[0];
static xiaotai_gpio_t *const s_reset = (xiaotai_gpio_t *)&s_tokens[1];

static co5300_t s_dev;
static co5300_config_t s_cfg;
static xiaotai_spi_ops_t s_spi_ops;
static xiaotai_gpio_ops_t s_gpio_ops;
static xiaotai_chip_cap_t s_spi_cap;
static xiaotai_chip_cap_t s_gpio_cap;
static bool s_spi_absent;
static bool s_gpio_absent;

static frame_t s_frames[MAX_FRAMES];
static unsigned s_frame_count;
static unsigned s_calls;
static unsigned s_fail_at;
static int s_fail_code;
static unsigned s_delay_calls;
static uint32_t s_delay_total_ms;
static uint32_t s_transfer_cost_ms;
static uint32_t s_gpio_cost_ms;
static uint32_t s_last_gpio_timeout_ms;
static bool s_short_wakeup;
static int64_t s_now_us;
static int64_t s_reset_low_us;
static int64_t s_reset_high_us;
static unsigned s_reset_writes;
static int s_reset_level;
static bool s_check_reset_hold;
static bool s_check_reenter;

static const uint8_t s_sample_pixels[16] = {
    0xF8U, 0x00U, 0x07U, 0xE0U, 0x00U, 0x1FU, 0xFFU, 0xFFU,
    0x12U, 0x34U, 0x56U, 0x78U, 0x9AU, 0xBCU, 0xDEU, 0xF0U
};

int64_t xiaotai_time_us(void)
{
    return s_now_us;
}

void xiaotai_delay_ms(uint32_t ms)
{
    ++s_delay_calls;
    uint32_t step = ms;
    if (s_short_wakeup && ms > 1U)
        step = ms / 2U;
    s_delay_total_ms += step;
    s_now_us += 1000LL * (int64_t)step;
}

static const xiaotai_chip_cap_t *mock_query(uint32_t id);

static int forbidden_spi_open(uint32_t controller, uint32_t cs, uint32_t mode,
                              uint32_t hz, xiaotai_spi_t **out)
{
    (void)controller;
    (void)cs;
    (void)mode;
    (void)hz;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_spi_close(xiaotai_spi_t *bus)
{
    (void)bus;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_gpio_open(uint32_t pin, uint32_t dir, uint32_t initial,
                               uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)pin;
    (void)dir;
    (void)initial;
    (void)timeout_ms;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_gpio_close(xiaotai_gpio_t *pin)
{
    (void)pin;
    assert(false);
    return XIAOTAI_FAIL;
}

static void assert_reentrancy_blocked(void)
{
    if (!s_check_reenter)
        return;
    uint32_t w = 0U, h = 0U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), BUSY);
    CHECK(co5300_logical_size(&s_dev, &w, &h), BUSY);
    CHECK(co5300_display(&s_dev, true, 0U), BUSY);
    CHECK(co5300_set_brightness(&s_dev, 50U, 0U), BUSY);
    CHECK(co5300_invert(&s_dev, true, 0U), BUSY);
    CHECK(co5300_set_rotation(&s_dev, 0U, 0U, 0U, false, false, 0U), BUSY);
    CHECK(co5300_select_page(&s_dev, 0U, 0U), BUSY);
    CHECK(co5300_power(&s_dev, false, 1000U), BUSY);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), BUSY);
    CHECK(co5300_close(&s_dev, 1000U), BUSY);
}

static int mock_gpio_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t ms)
{
    assert(pin == s_reset && level <= 1U);
    assert_reentrancy_blocked();
    ++s_calls;
    s_last_gpio_timeout_ms = ms;
    if (s_gpio_cost_ms > 0U)
        s_now_us += 1000LL * (int64_t)s_gpio_cost_ms;
    if (s_calls == s_fail_at)
        return s_fail_code;
    ++s_reset_writes;
    s_reset_level = (int)level;
    if (level == 0U) {
        s_reset_low_us = s_now_us;
    } else {
        if (s_check_reset_hold)
            assert(s_now_us - s_reset_low_us >= (int64_t)CO5300_RESET_HOLD_MS * 1000LL);
        s_reset_high_us = s_now_us;
    }
    return XIAOTAI_OK;
}

static int mock_spi_transfer(xiaotai_spi_t *bus, const xiaotai_spi_segment_t *segs,
                             uint32_t count, uint32_t ms)
{
    assert(bus == s_bus && segs != NULL && (count == 1U || count == 2U));
    assert_reentrancy_blocked();

    uint32_t total = 0U;
    for (uint32_t i = 0U; i < count; ++i) {
        assert(segs[i].tx != NULL && segs[i].rx == NULL && segs[i].bytes > 0U && segs[i].pulse_cs == 0U);
        total += segs[i].bytes;
    }
    assert(total <= s_spi_cap.limit);
    assert(segs[0].bytes == CO5300_QSPI_HEADER_BYTES);
    assert(segs[0].tx[0] == CO5300_QSPI_OPCODE_WRITE_CMD &&
           segs[0].tx[1] == 0x00U && segs[0].tx[3] == 0x00U);

    ++s_calls;
    if (s_transfer_cost_ms > 0U)
        s_now_us += 1000LL * (int64_t)s_transfer_cost_ms;
    if (s_calls == s_fail_at)
        return s_fail_code;

    assert(s_frame_count < MAX_FRAMES);
    frame_t *f = &s_frames[s_frame_count++];
    f->cmd = segs[0].tx[2];
    f->len = count == 2U ? segs[1].bytes : 0U;
    f->time_us = s_now_us;
    f->timeout_ms = ms;
    assert(f->len <= MAX_PAYLOAD);
    if (f->len > 0U)
        memcpy(f->data, segs[1].tx, f->len);
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *mock_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_SPI)
        return s_spi_absent ? NULL : &s_spi_cap;
    if (id == XIAOTAI_CHIP_GPIO)
        return s_gpio_absent ? NULL : &s_gpio_cap;
    return NULL;
}

static void reset_env(void)
{
    memset(&s_dev, 0, sizeof(s_dev));
    s_cfg = (co5300_config_t)CO5300_CONFIG_INIT(368U, 448U);
    s_cfg.reset = s_reset;
    s_cfg.col_offset = 16U;

    s_spi_ops = (xiaotai_spi_ops_t){
        .open = forbidden_spi_open,
        .transfer = mock_spi_transfer,
        .close = forbidden_spi_close
    };
    s_gpio_ops = (xiaotai_gpio_ops_t){
        .open = forbidden_gpio_open,
        .write = mock_gpio_write,
        .close = forbidden_gpio_close
    };
    s_spi_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(s_spi_cap),
        .id = XIAOTAI_CHIP_SPI,
        .major = XIAOTAI_SPI_API_VERSION_MAJOR,
        .limit = 64U,
        .ops_size = sizeof(s_spi_ops),
        .ops = &s_spi_ops
    };
    s_gpio_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(s_gpio_cap),
        .id = XIAOTAI_CHIP_GPIO,
        .major = XIAOTAI_GPIO_API_VERSION_MAJOR,
        .limit = 0U,
        .ops_size = sizeof(s_gpio_ops),
        .ops = &s_gpio_ops
    };
    s_spi_absent = false;
    s_gpio_absent = false;
    s_frame_count = 0U;
    s_calls = 0U;
    s_fail_at = 0U;
    s_fail_code = XIAOTAI_FAIL;
    s_delay_calls = 0U;
    s_delay_total_ms = 0U;
    s_transfer_cost_ms = 0U;
    s_gpio_cost_ms = 0U;
    s_last_gpio_timeout_ms = 0U;
    s_short_wakeup = false;
    s_now_us = 1000000LL;
    s_reset_low_us = 0LL;
    s_reset_high_us = 0LL;
    s_reset_writes = 0U;
    s_reset_level = -1;
    s_check_reset_hold = true;
    s_check_reenter = true;
}

static void enter_fault(bool with_hw_reset)
{
    reset_env();
    s_cfg.reset = with_hw_reset ? s_reset : NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_fail_at = s_calls + 1U;
    s_fail_code = XIAOTAI_FAIL;
    CHECK(co5300_set_brightness(&s_dev, 50U, 0U), XIAOTAI_FAIL);
    assert(s_dev.state == CO5300_FAULT);
    s_fail_at = 0U;
    s_delay_calls = 0U;
    s_delay_total_ms = 0U;
    s_calls = 0U;
    s_frame_count = 0U;
    s_reset_writes = 0U;
    s_last_gpio_timeout_ms = 0U;
}

static void assert_frame0(unsigned idx, uint8_t cmd)
{
    assert(idx < s_frame_count);
    assert(s_frames[idx].cmd == cmd && s_frames[idx].len == 0U);
}

static void assert_frame1(unsigned idx, uint8_t cmd, uint8_t b0)
{
    assert(idx < s_frame_count);
    assert(s_frames[idx].cmd == cmd && s_frames[idx].len == 1U && s_frames[idx].data[0] == b0);
}

static void assert_frame4(unsigned idx, uint8_t cmd, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3)
{
    assert(idx < s_frame_count);
    assert(s_frames[idx].cmd == cmd && s_frames[idx].len == 4U &&
           s_frames[idx].data[0] == b0 && s_frames[idx].data[1] == b1 &&
           s_frames[idx].data[2] == b2 && s_frames[idx].data[3] == b3);
}

static void test_validation_and_caps(void)
{
    reset_env();
    uint32_t lw = 77U, lh = 88U;

    /* NULL argument guards on every public API. */
    CHECK(co5300_driver.open(NULL, mock_query, s_bus, &s_cfg, 1000U), BAD);
    CHECK(co5300_driver.open(&s_dev, NULL, s_bus, &s_cfg, 1000U), BAD);
    CHECK(co5300_driver.open(&s_dev, mock_query, NULL, &s_cfg, 1000U), BAD);
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, NULL, 1000U), BAD);
    CHECK(co5300_logical_size(NULL, &lw, &lh), BAD);
    CHECK(co5300_logical_size(&s_dev, NULL, &lh), BAD);
    CHECK(co5300_logical_size(&s_dev, &lw, NULL), BAD);
    CHECK(co5300_logical_size(&s_dev, &lw, &lh), STATE);
    assert(lw == 77U && lh == 88U);
    CHECK(co5300_display(NULL, true, 0U), BAD);
    CHECK(co5300_set_brightness(NULL, 50U, 0U), BAD);
    CHECK(co5300_invert(NULL, true, 0U), BAD);
    CHECK(co5300_set_rotation(NULL, 0U, 0U, 0U, false, false, 0U), BAD);
    CHECK(co5300_select_page(NULL, 0U, 0U), BAD);
    CHECK(co5300_power(NULL, true, 1000U), BAD);
    CHECK(co5300_write(NULL, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, NULL, 8U, 0U), BAD);
    CHECK(co5300_close(NULL, 1000U), BAD);

    /* Closed-state guards. */
    CHECK(co5300_display(&s_dev, true, 0U), STATE);
    CHECK(co5300_set_brightness(&s_dev, 50U, 0U), STATE);
    CHECK(co5300_invert(&s_dev, true, 0U), STATE);
    CHECK(co5300_set_rotation(&s_dev, 0U, 0U, 0U, false, false, 0U), STATE);
    CHECK(co5300_select_page(&s_dev, 0U, 0U), STATE);
    CHECK(co5300_power(&s_dev, true, 1000U), STATE);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), STATE);
    CHECK(co5300_close(&s_dev, 0U), XIAOTAI_OK);

    /* Config validation: even geometry, bounds, rotation, brightness, init_cmds. */
    co5300_config_t saved = s_cfg;
#define REJECT(assign, expected)                                                      \
    do {                                                                              \
        assign;                                                                       \
        CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), expected);\
        s_cfg = saved;                                                                \
    } while (0)
    REJECT(s_cfg.width = 0U, BAD);
    REJECT(s_cfg.height = 0U, BAD);
    REJECT(s_cfg.width = 367U, BAD);
    REJECT(s_cfg.height = 449U, BAD);
    REJECT(s_cfg.width = 65538U, BAD);
    REJECT(s_cfg.height = 65538U, BAD);
    REJECT(s_cfg.col_offset = 1U, BAD);
    REJECT(s_cfg.row_offset = 3U, BAD);
    REJECT(s_cfg.col_offset = 65536U - 366U, BAD);
    REJECT(s_cfg.row_offset = 65536U - 446U, BAD);
    REJECT(s_cfg.rotation = 90U; s_cfg.col_offset = 65536U - 446U, BAD);
    REJECT(s_cfg.rotation = 45U, BAD);
    REJECT(s_cfg.rotation = 360U, BAD);
    REJECT(s_cfg.rotation = UINT32_MAX, BAD);
    REJECT(s_cfg.brightness_percent = 101U, BAD);
    REJECT(s_cfg.brightness_percent = 255U, BAD);
    static const uint8_t p1[1] = { 0x00U };
    static const co5300_init_cmd_t valid_cmd = { 0xFEU, 1U, 0U, p1 };
    static const co5300_init_cmd_t null_param_cmd = { 0xFEU, 1U, 0U, NULL };
    static const co5300_init_cmd_t oversized_cmd = { 0xB0U, 61U, 0U, p1 };
    REJECT(s_cfg.init_cmds = &valid_cmd; s_cfg.init_cmds_count = 0U, BAD);
    REJECT(s_cfg.init_cmds = NULL; s_cfg.init_cmds_count = 1U, BAD);
    REJECT(s_cfg.init_cmds = &valid_cmd; s_cfg.init_cmds_count = 65536U, BAD);
    REJECT(s_cfg.init_cmds = &null_param_cmd; s_cfg.init_cmds_count = 1U, BAD);
    REJECT(s_cfg.init_cmds = &oversized_cmd; s_cfg.init_cmds_count = 1U, SIZE_ERR);
#undef REJECT

    /* SPI & GPIO capability contract checks. */
    xiaotai_chip_cap_t orig_spi = s_spi_cap;
    xiaotai_chip_cap_t orig_gpio = s_gpio_cap;
    s_spi_absent = true;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_absent = false;
    s_spi_cap.major = 2U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    s_spi_cap.id = 99U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    --s_spi_cap.struct_size;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    --s_spi_cap.ops_size;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    s_spi_cap.ops = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    s_spi_cap.limit = CO5300_MIN_SPI_LIMIT - 1U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_cap = orig_spi;
    s_spi_ops.transfer = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_ops.transfer = mock_spi_transfer;
    s_spi_ops.open = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_ops.open = forbidden_spi_open;
    s_spi_ops.close = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_spi_ops.close = forbidden_spi_close;

    s_gpio_absent = true;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_gpio_absent = false;
    s_gpio_cap.major = 2U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_gpio_cap = orig_gpio;
    s_gpio_ops.write = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), UNSUP);
    s_gpio_ops.write = mock_gpio_write;

    assert(s_calls == 0U && s_delay_calls == 0U && s_dev.state == CO5300_CLOSED);
}

static unsigned test_open_sequence_and_controls(void)
{
    /* Waveshare ESP32-C6-Touch-AMOLED-1.8 V2 profile: 368x448, col_offset=16, HW reset. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    const unsigned open_steps = s_calls;
    assert(s_dev.state == CO5300_ACTIVE);
    assert(s_reset_writes == 2U && s_reset_level == 1);
    assert(s_frames[0].time_us - s_reset_high_us >= (int64_t)CO5300_HW_RESET_SETTLE_MS * 1000LL);
    assert(s_frame_count == 13U);
    assert_frame1(0U, 0xFEU, 0x00U); /* Page 0 */
    assert_frame1(1U, 0xC4U, 0x80U); /* SPI SRAM write enable */
    assert_frame1(2U, 0x36U, 0x00U); /* MADCTL rot=0 RGB */
    assert_frame1(3U, 0x3AU, 0x55U); /* COLMOD RGB565 */
    assert_frame1(4U, 0x35U, 0x00U); /* TEON mode 0 */
    assert_frame1(5U, 0x53U, 0x20U); /* WRCTRLD BCTRL */
    assert_frame1(6U, 0x51U, 0xFFU); /* WRDISBV 100% */
    assert_frame1(7U, 0x63U, 0xFFU); /* WRHBMDISBV */
    assert_frame0(8U, 0x20U);        /* INVOFF */
    assert_frame4(9U, 0x2AU, 0x00U, 0x10U, 0x01U, 0x7FU);  /* CASET 16..383 */
    assert_frame4(10U, 0x2BU, 0x00U, 0x00U, 0x01U, 0xBFU); /* RASET 0..447 */
    assert_frame0(11U, 0x11U);       /* SLPOUT */
    assert_frame0(12U, 0x29U);       /* DISPON */
    assert(s_frames[12].time_us - s_frames[11].time_us >= (int64_t)CO5300_SLEEP_SETTLE_MS * 1000LL);

    /* Double open rejected. */
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), STATE);

    /* Logical size query. */
    uint32_t lw = 0U, lh = 0U;
    CHECK(co5300_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
    assert(lw == 368U && lh == 448U);

    /* Brightness mapping + invalid value defense (poll timeout_ms=0 allowed). */
    s_frame_count = 0U;
    CHECK(co5300_set_brightness(&s_dev, 101U, 0U), BAD);
    assert(s_frame_count == 0U && s_dev.brightness_percent == 100U);
    CHECK(co5300_set_brightness(&s_dev, 0U, 0U), XIAOTAI_OK);
    CHECK(co5300_set_brightness(&s_dev, 1U, 0U), XIAOTAI_OK);
    CHECK(co5300_set_brightness(&s_dev, 50U, 0U), XIAOTAI_OK);
    CHECK(co5300_set_brightness(&s_dev, 100U, 0U), XIAOTAI_OK);
    assert(s_frame_count == 4U);
    assert_frame1(0U, 0x51U, 0x00U);
    assert_frame1(1U, 0x51U, 0x03U);
    assert_frame1(2U, 0x51U, 0x80U);
    assert_frame1(3U, 0x51U, 0xFFU);
    assert(s_frames[0].timeout_ms == 0U);

    /* Invert & display blanking (idempotent when unchanged). */
    s_frame_count = 0U;
    CHECK(co5300_invert(&s_dev, true, 0U), XIAOTAI_OK);
    CHECK(co5300_invert(&s_dev, false, 0U), XIAOTAI_OK);
    CHECK(co5300_display(&s_dev, true, 0U), XIAOTAI_OK); /* no-op */
    CHECK(co5300_display(&s_dev, false, 0U), XIAOTAI_OK);
    CHECK(co5300_display(&s_dev, false, 0U), XIAOTAI_OK); /* no-op */
    CHECK(co5300_display(&s_dev, true, 0U), XIAOTAI_OK);
    assert(s_frame_count == 4U);
    assert_frame0(0U, 0x21U);
    assert_frame0(1U, 0x20U);
    assert_frame0(2U, 0x28U);
    assert_frame0(3U, 0x29U);

    /* Command page switch (0xFE) and automatic return to Page 0 before DCS commands. */
    s_frame_count = 0U;
    CHECK(co5300_select_page(&s_dev, 0x20U, 0U), XIAOTAI_OK);
    assert(s_dev.page == 0x20U);
    CHECK(co5300_set_brightness(&s_dev, 75U, 0U), XIAOTAI_OK);
    assert(s_dev.page == 0x00U && s_frame_count == 3U);
    assert_frame1(0U, 0xFEU, 0x20U);
    assert_frame1(1U, 0xFEU, 0x00U);
    assert_frame1(2U, 0x51U, 191U);

    /* Dynamic rotation + MADCTL + logical size update + invalid rotation guard. */
    s_frame_count = 0U;
    CHECK(co5300_set_rotation(&s_dev, 45U, 0U, 0U, false, false, 0U), BAD);
    CHECK(co5300_set_rotation(&s_dev, 90U, 1U, 0U, false, false, 0U), BAD);
    CHECK(co5300_set_rotation(&s_dev, 90U, 0U, 16U, true, false, 0U), XIAOTAI_OK);
    assert(s_frame_count == 1U);
    /* rot=90 (0x60) XOR MX (0x40) = 0x20 */
    assert_frame1(0U, 0x36U, 0x20U);
    CHECK(co5300_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
    assert(lw == 448U && lh == 368U);

    /* Sleep & wake cycle (idempotent sleep, blocked writes while asleep, restore on wake). */
    s_frame_count = 0U;
    CHECK(co5300_power(&s_dev, false, 500U), XIAOTAI_OK);
    CHECK(co5300_power(&s_dev, false, 0U), XIAOTAI_OK); /* idempotent even at 0 ms */
    assert(s_dev.state == CO5300_SLEEP && s_frame_count == 2U);
    assert_frame0(0U, 0x28U);
    assert_frame0(1U, 0x10U);
    CHECK(co5300_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
    assert(lw == 448U && lh == 368U);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), STATE);
    CHECK(co5300_set_brightness(&s_dev, 50U, 0U), STATE);
    CHECK(co5300_invert(&s_dev, true, 0U), STATE);
    CHECK(co5300_display(&s_dev, true, 0U), STATE);
    CHECK(co5300_select_page(&s_dev, 0U, 0U), STATE);
    CHECK(co5300_set_rotation(&s_dev, 0U, 0U, 0U, false, false, 0U), STATE);

    s_frame_count = 0U;
    CHECK(co5300_power(&s_dev, true, 500U), XIAOTAI_OK);
    CHECK(co5300_power(&s_dev, true, 0U), XIAOTAI_OK); /* idempotent */
    assert(s_dev.state == CO5300_ACTIVE && s_frame_count == 8U);
    assert_frame1(0U, 0xFEU, 0x00U);
    assert_frame0(1U, 0x11U);
    assert_frame1(2U, 0x36U, 0x20U);
    assert_frame1(3U, 0x3AU, 0x55U);
    assert_frame1(4U, 0x53U, 0x20U);
    assert_frame1(5U, 0x51U, 191U);
    assert_frame0(6U, 0x20U);
    assert_frame0(7U, 0x29U);
    assert(s_frames[2].time_us - s_frames[1].time_us >= (int64_t)CO5300_SLEEP_SETTLE_MS * 1000LL);

    /* Close active panel cleanly detaches borrowed bus without closing SPI/GPIO. */
    s_frame_count = 0U;
    CHECK(co5300_close(&s_dev, 500U), XIAOTAI_OK);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
    assert(s_frame_count == 2U);
    assert_frame0(0U, 0x28U);
    assert_frame0(1U, 0x10U);
    CHECK(co5300_close(&s_dev, 0U), XIAOTAI_OK);

    return open_steps;
}

static void test_window_and_chunked_write(void)
{
    reset_env();
    /* Odd SPI limit (11 bytes) => header 4 + max even pixel chunk 6 = 10 <= 11. */
    s_spi_cap.limit = 11U;
    s_cfg.col_offset = 16U;
    s_cfg.row_offset = 6U;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    assert(s_dev.pixel_chunk == 6U);

    /* Reject odd coordinates/dimensions, zero dims, out-of-bounds, overflow, wrong bytes. */
    s_frame_count = 0U;
    CHECK(co5300_write(&s_dev, 1U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 1U, 2U, 2U, s_sample_pixels, 8U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 1U, 2U, s_sample_pixels, 4U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 3U, s_sample_pixels, 12U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 0U, 2U, s_sample_pixels, 0U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 0U, s_sample_pixels, 0U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 366U, 0U, 4U, 2U, s_sample_pixels, 16U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 448U, 2U, 2U, s_sample_pixels, 8U, 0U), BAD);
    CHECK(co5300_write(&s_dev, UINT32_MAX - 1U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 6U, 0U), BAD);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 10U, 0U), BAD);
    assert(s_frame_count == 0U);

    /* Valid 4x2 even window (16 bytes) -> CASET, RASET, RAMWR(6), RAMWRC(6), RAMWRC(4). */
    CHECK(co5300_write(&s_dev, 2U, 4U, 4U, 2U, s_sample_pixels, 16U, 0U), XIAOTAI_OK);
    assert(s_frame_count == 5U);
    /* col: 16+2=18 (0x0012) .. 18+4-1=21 (0x0015) */
    assert_frame4(0U, 0x2AU, 0x00U, 0x12U, 0x00U, 0x15U);
    /* row: 6+4=10 (0x000A) .. 10+2-1=11 (0x000B) */
    assert_frame4(1U, 0x2BU, 0x00U, 0x0AU, 0x00U, 0x0BU);
    assert(s_frames[2].cmd == 0x2CU && s_frames[2].len == 6U);
    assert(s_frames[3].cmd == 0x3CU && s_frames[3].len == 6U);
    assert(s_frames[4].cmd == 0x3CU && s_frames[4].len == 4U);

    uint8_t rebuilt[16];
    memcpy(rebuilt, s_frames[2].data, 6U);
    memcpy(rebuilt + 6U, s_frames[3].data, 6U);
    memcpy(rebuilt + 12U, s_frames[4].data, 4U);
    assert(memcmp(rebuilt, s_sample_pixels, sizeof(rebuilt)) == 0);

    CHECK(co5300_close(&s_dev, 500U), XIAOTAI_OK);
}

static void test_custom_init_and_start_blank_and_swreset(void)
{
    reset_env();
    /* No reset GPIO -> GPIO capability not required at all, uses SWRESET (0x01). */
    s_cfg.reset = NULL;
    s_gpio_absent = true;
    s_cfg.tearing_effect = false;
    s_cfg.start_blank = true;
    s_cfg.invert = true;

    /* Stack-allocated custom init table switching to page 0x20 without returning to 0x00. */
    uint8_t p20[1] = { 0x20U };
    uint8_t vreg[2] = { 0xAAU, 0x55U };
    co5300_init_cmd_t custom[2] = {
        { 0xFEU, 1U, 0U, p20 },
        { 0x19U, 2U, 15U, vreg }
    };
    s_cfg.init_cmds = custom;
    s_cfg.init_cmds_count = 2U;

    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    /* Clobber stack init table to prove open() retains no dangling pointer. */
    memset(custom, 0xEE, sizeof(custom));
    memset(p20, 0xEE, sizeof(p20));
    memset(vreg, 0xEE, sizeof(vreg));
    assert(s_dev.cfg.init_cmds == NULL && s_dev.cfg.init_cmds_count == 0U);
    assert(s_reset_writes == 0U);

    /* Verify FE 00 -> SWRESET -> FE 00 -> C4 80 -> custom FE 20 -> custom 19 (15 ms) -> auto FE 00
     * -> ... -> TEOFF (0x34) -> INVON (0x21) -> CASET -> RASET -> SLPOUT (no DISPON!). */
    assert(s_frame_count == 17U);
    assert_frame1(0U, 0xFEU, 0x00U); /* Ensure Page 0 before SWRESET */
    assert_frame0(1U, 0x01U);        /* SWRESET */
    assert(s_frames[2].time_us - s_frames[1].time_us >= (int64_t)CO5300_SW_RESET_SETTLE_MS * 1000LL);
    assert_frame1(2U, 0xFEU, 0x00U);
    assert_frame1(3U, 0xC4U, 0x80U);
    assert_frame1(4U, 0xFEU, 0x20U);
    assert(s_frames[5].cmd == 0x19U && s_frames[5].len == 2U &&
           s_frames[5].data[0] == 0xAAU && s_frames[5].data[1] == 0x55U);
    assert(s_frames[6].time_us - s_frames[5].time_us >= 15000LL);
    assert_frame1(6U, 0xFEU, 0x00U); /* Auto-restored Page 0 */
    assert_frame0(9U, 0x34U);        /* TEOFF */
    assert_frame0(13U, 0x21U);       /* INVON */
    assert_frame0(16U, 0x11U);       /* SLPOUT, no DISPON */
    assert(!s_dev.display_on);

    /* GRAM is writable while blanked, and sleep+wake preserves display_on == false. */
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), XIAOTAI_OK);
    CHECK(co5300_power(&s_dev, false, 500U), XIAOTAI_OK);
    s_frame_count = 0U;
    CHECK(co5300_power(&s_dev, true, 500U), XIAOTAI_OK);
    assert(s_frame_count == 7U); /* No trailing DISPON */
    assert_frame0(6U, 0x21U);
    assert(!s_dev.display_on);

    /* Explicitly unblank via co5300_display(true). */
    s_frame_count = 0U;
    CHECK(co5300_display(&s_dev, true, 0U), XIAOTAI_OK);
    assert(s_frame_count == 1U);
    assert_frame0(0U, 0x29U);
    assert(s_dev.display_on);
    CHECK(co5300_close(&s_dev, 500U), XIAOTAI_OK);
}

static void test_timeout_contract(void)
{
    /* 1. open(..., 0) with HW reset: 0 blocking, 0 bus/GPIO calls, remains CLOSED. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 0U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    /* 2. open(..., 0) without HW reset (SWRESET path): 0 blocking, 0 bus calls. */
    reset_env();
    s_cfg.reset = NULL;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 0U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U);
    assert(s_dev.state == CO5300_CLOSED);

    /* 3. open(..., positive < mandatory waits): 0 blocking, 0 bus calls. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 280U), TIMEOUT);
    assert(s_delay_calls == 0U && s_calls == 0U && s_dev.state == CO5300_CLOSED);

    /* 4. Mid-open SPI latency exhausts remaining budget before SLPOUT wait:
     *    no oversleep, clean rollback to CLOSED. */
    reset_env();
    s_cfg.reset = NULL;
    s_transfer_cost_ms = 20U; /* 12 SPI transfers * 20 ms = 240 ms > 300 - 120 */
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 300U), TIMEOUT);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
    assert(s_delay_total_ms <= 120U);

    /* 4b. Timeout exhausting budget on DISPON triggers bounded non-zero DISPOFF rollback. */
    reset_env();
    s_cfg.reset = NULL;
    s_transfer_cost_ms = 1U; /* 14 pre-DISPON frames + 240 ms waits = 254 ms; DISPON hits 255 ms. */
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 255U), TIMEOUT);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
    assert(s_frame_count >= 2U);
    assert(s_frames[s_frame_count - 2U].cmd == 0x29U);
    assert(s_frames[s_frame_count - 1U].cmd == 0x28U);
    assert(s_frames[s_frame_count - 1U].timeout_ms > 0U &&
           s_frames[s_frame_count - 1U].timeout_ms <= 10U);

    /* 5. power(false, 0) & power(false, 120): 0 blocking, 0 SPI calls, state preserved.
     *    Exact boundary 121 ms succeeds with 120 ms wait. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_delay_calls = s_delay_total_ms = s_calls = 0U;
    CHECK(co5300_power(&s_dev, false, 0U), TIMEOUT);
    CHECK(co5300_power(&s_dev, false, 120U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U);
    assert(s_dev.state == CO5300_ACTIVE);
    CHECK(co5300_power(&s_dev, false, 121U), XIAOTAI_OK);
    assert(s_delay_total_ms == 120U && s_dev.state == CO5300_SLEEP);
    CHECK(co5300_power(&s_dev, true, 121U), XIAOTAI_OK);
    assert(s_dev.state == CO5300_ACTIVE);

    /* 6. power(false, 130) when SPI latency leaves <= 120 ms before delay_ms(120):
     *    delay_ms returns TIMEOUT with 0 blocking and latches FAULT. */
    s_delay_calls = s_delay_total_ms = 0U;
    s_transfer_cost_ms = 10U; /* 2 commands * 10 ms = 20 ms -> left 110 <= 120 */
    CHECK(co5300_power(&s_dev, false, 130U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U);
    assert(s_dev.state == CO5300_FAULT);

    /* 7. close(FAULT, 0): 0 blocking, returns TIMEOUT, detaches borrowed bus cleanly. */
    s_transfer_cost_ms = 0U;
    CHECK(co5300_close(&s_dev, 0U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    /* 7b. close(FAULT) pre-checks mandatory wait budget (HW: 280 ms, SW: 240 ms)
     *     with zero blocking and never pulls RESX low when budget is insufficient. */
    enter_fault(true);
    CHECK(co5300_close(&s_dev, 125U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U && s_reset_writes == 0U);
    assert(s_reset_level != 0);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    enter_fault(true);
    CHECK(co5300_close(&s_dev, 280U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U && s_reset_writes == 0U);
    assert(s_reset_level != 0);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    enter_fault(true);
    CHECK(co5300_close(&s_dev, 281U), XIAOTAI_OK);
    assert(s_delay_total_ms ==
           CO5300_SLEEP_SETTLE_MS + CO5300_RESET_HOLD_MS + CO5300_HW_RESET_SETTLE_MS);
    assert(s_reset_writes == 2U && s_reset_level == 1);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    enter_fault(false);
    CHECK(co5300_close(&s_dev, 240U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U && s_calls == 0U && s_frame_count == 0U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    enter_fault(false);
    CHECK(co5300_close(&s_dev, 241U), XIAOTAI_OK);
    assert(s_delay_total_ms == CO5300_SLEEP_SETTLE_MS + CO5300_SW_RESET_SETTLE_MS);
    assert(s_frame_count == 2U);
    assert_frame1(0U, 0xFEU, 0x00U);
    assert_frame0(1U, 0x01U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    /* 7c. panel_reset() mid-reset abort (timeout during hold, immediate expiry after
     *     pull-low, or abort during fault close): releases borrowed RESX high using a
     *     bounded non-zero cleanup budget without blocking or consuming timeout. */
    reset_env();
    s_gpio_cost_ms = 271U; /* Leaves 10 ms <= CO5300_RESET_HOLD_MS before delay_ms(10). */
    s_check_reset_hold = false;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 281U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U);
    assert(s_reset_writes == 2U && s_reset_level == 1);
    assert(s_last_gpio_timeout_ms > 0U && s_last_gpio_timeout_ms <= 10U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    reset_env();
    s_gpio_cost_ms = 281U; /* Budget expires immediately on RESX pull-low write. */
    s_check_reset_hold = false;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 281U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U);
    assert(s_reset_writes == 2U && s_reset_level == 1);
    assert(s_last_gpio_timeout_ms > 0U && s_last_gpio_timeout_ms <= 10U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    enter_fault(true);
    s_gpio_cost_ms = 151U; /* After 120 ms wait (161 ms left), leaves 10 ms before hold delay. */
    s_check_reset_hold = false;
    CHECK(co5300_close(&s_dev, 281U), TIMEOUT);
    assert(s_delay_total_ms == CO5300_SLEEP_SETTLE_MS);
    assert(s_reset_writes == 2U && s_reset_level == 1);
    assert(s_last_gpio_timeout_ms > 0U && s_last_gpio_timeout_ms <= 10U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    /* 8. close(ACTIVE, 0) & close(ACTIVE, 120): non-blocking DISPOFF+SLPIN, 0 delay_ms blocking,
     *    detaches cleanly; exact boundary 121 ms succeeds with 120 ms wait. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_delay_calls = s_delay_total_ms = s_frame_count = 0U;
    CHECK(co5300_close(&s_dev, 0U), TIMEOUT);
    assert(s_delay_calls == 0U && s_delay_total_ms == 0U);
    assert(s_frame_count == 2U);
    assert_frame0(0U, 0x28U);
    assert_frame0(1U, 0x10U);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_delay_calls = s_delay_total_ms = 0U;
    CHECK(co5300_close(&s_dev, 120U), TIMEOUT);
    assert(s_delay_calls == 0U && s_dev.state == CO5300_CLOSED);

    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_delay_calls = s_delay_total_ms = 0U;
    CHECK(co5300_close(&s_dev, 121U), XIAOTAI_OK);
    assert(s_delay_total_ms == 120U && s_dev.state == CO5300_CLOSED);

    /* 9. power(true, 0) while SLEEP: 0 blocking, stays SLEEP; close(SLEEP, 0) succeeds. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    CHECK(co5300_power(&s_dev, false, 500U), XIAOTAI_OK);
    s_delay_calls = s_delay_total_ms = s_calls = 0U;
    CHECK(co5300_power(&s_dev, true, 0U), TIMEOUT);
    assert(s_delay_calls == 0U && s_calls == 0U && s_dev.state == CO5300_SLEEP);
    CHECK(co5300_close(&s_dev, 0U), XIAOTAI_OK);
    assert(s_delay_calls == 0U && s_calls == 0U && s_dev.state == CO5300_CLOSED);

    /* 10. XIAOTAI_WAIT_FOREVER with spurious short delay wakeups succeeds end-to-end. */
    reset_env();
    s_short_wakeup = true;
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    assert(s_delay_total_ms >= CO5300_RESET_HOLD_MS + CO5300_HW_RESET_SETTLE_MS + CO5300_SLEEP_SETTLE_MS);
    CHECK(co5300_power(&s_dev, false, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    CHECK(co5300_power(&s_dev, true, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    CHECK(co5300_close(&s_dev, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
}

static void test_fault_injection(unsigned open_steps)
{
    /* Fault every single step of open() -> exact error preserved, clean CLOSED rollback,
     * and borrowed RESX is never left stuck low. */
    for (unsigned step = 1U; step <= open_steps; ++step) {
        reset_env();
        s_fail_at = step;
        s_fail_code = (step % 2U == 0U) ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_FAIL;
        CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), s_fail_code);
        assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
        assert(s_reset_level != 0);
        if (step == 2U) {
            /* Failed RESX release write triggers bounded non-zero cleanup release. */
            assert(s_reset_level == 1 && s_last_gpio_timeout_ms > 0U &&
                   s_last_gpio_timeout_ms <= 10U);
        }
        if (step == open_steps) {
            /* Failed DISPON triggers bounded non-zero best-effort DISPOFF blanking. */
            assert(s_frame_count > 0U && s_frames[s_frame_count - 1U].cmd == 0x28U &&
                   s_frames[s_frame_count - 1U].timeout_ms > 0U &&
                   s_frames[s_frame_count - 1U].timeout_ms <= 10U);
        }
        CHECK(co5300_close(&s_dev, 0U), XIAOTAI_OK);
    }

    /* Fault during write() -> latches FAULT, blocks all ops except close(), close recovers via reset. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_fail_at = s_calls + 3U; /* Fail on RAMWR */
    s_fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 50U), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(s_dev.state == CO5300_FAULT);

    uint32_t lw = 0U, lh = 0U;
    CHECK(co5300_logical_size(&s_dev, &lw, &lh), STATE);
    CHECK(co5300_display(&s_dev, false, 0U), STATE);
    CHECK(co5300_set_brightness(&s_dev, 10U, 0U), STATE);
    CHECK(co5300_invert(&s_dev, true, 0U), STATE);
    CHECK(co5300_set_rotation(&s_dev, 0U, 0U, 0U, false, false, 0U), STATE);
    CHECK(co5300_select_page(&s_dev, 0U, 0U), STATE);
    CHECK(co5300_power(&s_dev, false, 500U), STATE);
    CHECK(co5300_write(&s_dev, 0U, 0U, 2U, 2U, s_sample_pixels, 8U, 0U), STATE);
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), STATE);

    s_fail_at = 0U;
    s_reset_writes = 0U;
    CHECK(co5300_close(&s_dev, 1000U), XIAOTAI_OK);
    assert(s_reset_writes == 2U && s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);

    /* Fault during brightness/invert/rotation/page/display/power preserves original state fields & faults. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_fail_at = s_calls + 1U;
    s_fail_code = XIAOTAI_FAIL;
    CHECK(co5300_set_brightness(&s_dev, 20U, 0U), XIAOTAI_FAIL);
    assert(s_dev.state == CO5300_FAULT && s_dev.brightness_percent == 100U);
    s_fail_at = 0U;
    CHECK(co5300_close(&s_dev, 1000U), XIAOTAI_OK);

    /* Fault during close(ACTIVE) still detaches borrowed bus and propagates error. */
    reset_env();
    CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
    s_fail_at = s_calls + 1U;
    s_fail_code = XIAOTAI_FAIL;
    CHECK(co5300_close(&s_dev, 500U), XIAOTAI_FAIL);
    assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
}

static void test_hundred_cycles_and_orientations(void)
{
    static const struct {
        uint32_t w, h, col, row;
    } panels[3] = {
        { 368U, 448U, 16U, 0U }, /* Waveshare 1.8" V2 */
        { 466U, 466U, 6U, 0U },  /* 1.43"/1.75" Round */
        { 410U, 502U, 22U, 0U }  /* 2.06" AMOLED */
    };
    static const uint8_t bgr_orient[4] = { 0x08U, 0x68U, 0xC8U, 0xA8U };

    for (unsigned i = 0U; i < 100U; ++i) {
        reset_env();
        const unsigned p = i % 3U;
        const unsigned r = i % 4U;
        s_cfg = (co5300_config_t)CO5300_CONFIG_INIT(panels[p].w, panels[p].h);
        s_cfg.reset = (i % 2U == 0U) ? s_reset : NULL;
        s_cfg.rotation = r * 90U;
        s_cfg.col_offset = (r % 2U == 0U) ? panels[p].col : panels[p].row;
        s_cfg.row_offset = (r % 2U == 0U) ? panels[p].row : panels[p].col;
        s_cfg.bgr = true;
        s_cfg.mirror_y = (i == 5U);
        s_cfg.brightness_percent = (uint8_t)(i % 101U);

        CHECK(co5300_driver.open(&s_dev, mock_query, s_bus, &s_cfg, 1000U), XIAOTAI_OK);
        const uint8_t expected_madctl = (i == 5U) ? (uint8_t)(bgr_orient[r] ^ 0x80U) : bgr_orient[r];
        const unsigned madctl_idx = (s_cfg.reset != NULL) ? 2U : 4U;
        assert_frame1(madctl_idx, 0x36U, expected_madctl);

        uint32_t lw = 0U, lh = 0U;
        CHECK(co5300_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
        assert(lw == (r % 2U ? panels[p].h : panels[p].w));
        assert(lh == (r % 2U ? panels[p].w : panels[p].h));

        CHECK(co5300_write(&s_dev, lw - 2U, lh - 2U, 2U, 2U, s_sample_pixels, 8U, 0U), XIAOTAI_OK);
        CHECK(co5300_power(&s_dev, false, 500U), XIAOTAI_OK);
        CHECK(co5300_close(&s_dev, 0U), XIAOTAI_OK);
        assert(s_dev.state == CO5300_CLOSED && s_dev.bus == NULL);
    }
}

int main(void)
{
    assert(strcmp(co5300_driver.model, "CO5300") == 0);
    test_validation_and_caps();
    const unsigned open_steps = test_open_sequence_and_controls();
    test_window_and_chunked_write();
    test_custom_init_and_start_blank_and_swreset();
    test_timeout_contract();
    test_fault_injection(open_steps);
    test_hundred_cycles_and_orientations();
    return 0;
}
