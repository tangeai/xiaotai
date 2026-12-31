// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../ssd1306.h"

struct xiaotai_i2c {
    uint8_t gddram[SSD1306_MAX_PAGES][SSD1306_WIDTH];
    uint8_t col_start, col_end, cur_col;
    uint8_t page_start, page_end, cur_page;
};

static struct xiaotai_i2c bus;
static ssd1306_t panel;
static ssd1306_config_t cfg;
static xiaotai_chip_cap_t cap;
static xiaotai_i2c_ops_t ops;
static bool absent;
static uint32_t expected_addr;
static unsigned calls, fail_at, second_fail_at;
static int fail_code, second_fail_code;

static struct {
    uint32_t n;
    uint8_t bytes[129];
} log_tx[512];

#define CHECK(expr, expected) do { int rc_ = (expr); assert(rc_ == (expected)); } while (0)
#define TIMEOUT_MS 41U

static int forbidden_open(uint32_t id, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)id; (void)hz; (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_close(xiaotai_i2c_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static const xiaotai_chip_cap_t *query(uint32_t id);

static int dummy_fill(void *ctx, uint32_t col, uint32_t page, uint8_t *dst, size_t len)
{
    (void)ctx; (void)col; (void)page; (void)dst; (void)len;
    return XIAOTAI_OK;
}

static void assert_reentrant_busy(void)
{
    static const uint8_t probe_buf[128] = { 0 };
    CHECK(ssd1306_driver.open(&panel, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_contrast(&panel, 0x40U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_invert(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_mirror(&panel, true, true, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_write_frame(&panel, probe_buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_write_pages(&panel, 0U, probe_buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 1U, probe_buf, 1U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_fill_window(&panel, 0U, 0U, 1U, 1U, 0U, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 1U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
}

static void apply_wire_to_model(struct xiaotai_i2c *m, const uint8_t *tx, uint32_t n)
{
    if (tx[0] == 0x00U) {
        if (n == 4U && tx[1] == 0x21U) {
            m->col_start = tx[2];
            m->col_end = tx[3];
            m->cur_col = tx[2];
        } else if (n == 4U && tx[1] == 0x22U) {
            m->page_start = tx[2];
            m->page_end = tx[3];
            m->cur_page = tx[2];
        }
        return;
    }
    assert(tx[0] == 0x40U);
    for (uint32_t i = 1U; i < n; ++i) {
        assert(m->cur_page < SSD1306_MAX_PAGES && m->cur_col < SSD1306_WIDTH);
        m->gddram[m->cur_page][m->cur_col] = tx[i];
        if (m->cur_col == m->col_end) {
            m->cur_col = m->col_start;
            m->cur_page = (m->cur_page == m->page_end) ? m->page_start : (uint8_t)(m->cur_page + 1U);
        } else {
            ++m->cur_col;
        }
    }
}

static int transfer(xiaotai_i2c_t *handle, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t rx_len, uint32_t ms)
{
    assert(handle == &bus && address == expected_addr && !rx && rx_len == 0U && ms == TIMEOUT_MS);
    assert(tx && n >= 2U && n <= cap.limit && n <= 129U);
    assert(tx[0] == 0x00U || tx[0] == 0x40U);
    assert_reentrant_busy();

    if (calls < 512U) {
        log_tx[calls].n = n;
        memcpy(log_tx[calls].bytes, tx, n);
    }
    ++calls;
    if (calls == fail_at)
        return fail_code;
    if (calls == second_fail_at)
        return second_fail_code;

    apply_wire_to_model(handle, tx, n);
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

static void reset_env(void)
{
    memset(&bus, 0xA5, sizeof(bus));
    bus.col_start = bus.col_end = bus.cur_col = 0U;
    bus.page_start = bus.page_end = bus.cur_page = 0U;
    memset(&panel, 0, sizeof(panel));
    cfg = (ssd1306_config_t)SSD1306_CONFIG_DEFAULT;
    expected_addr = SSD1306_I2C_ADDR_PRIMARY;
    ops = (xiaotai_i2c_ops_t){ forbidden_open, transfer, forbidden_close };
    cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(cap),
        .id = XIAOTAI_CHIP_I2C,
        .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 129U,
        .ops_size = sizeof(ops),
        .ops = &ops
    };
    absent = false;
    calls = fail_at = second_fail_at = 0U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
    second_fail_code = XIAOTAI_FAIL;
}

static int start(void)
{
    expected_addr = cfg.address ? cfg.address : SSD1306_I2C_ADDR_PRIMARY;
    return ssd1306_driver.open(&panel, query, &bus, &cfg, TIMEOUT_MS);
}

static void expect_pkt(unsigned idx, const uint8_t *bytes, size_t len)
{
    assert(idx < calls && idx < 512U);
    assert(log_tx[idx].n == len && memcmp(log_tx[idx].bytes, bytes, len) == 0);
}
#define PKT(i, ...) expect_pkt((i), (const uint8_t[]){ __VA_ARGS__ }, sizeof((uint8_t[]){ __VA_ARGS__ }))

static void test_args_and_caps(void)
{
    reset_env();
    assert(strcmp(ssd1306_driver.model, "SSD1306") == 0);

    CHECK(ssd1306_driver.open(NULL, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_driver.open(&panel, NULL, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_driver.open(&panel, query, NULL, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_driver.open(&panel, query, &bus, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    const uint32_t bad_addrs[] = { 0x3BU, 0x3EU, 0x78U, 0x7AU, 0x13CU, UINT32_MAX };
    for (size_t i = 0; i < sizeof(bad_addrs) / sizeof(*bad_addrs); ++i) {
        reset_env();
        cfg.address = bad_addrs[i];
        CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    }

    const uint32_t bad_dims[][2] = {
        { 0U, 0U }, { 0U, 64U }, { 128U, 0U }, { 64U, 64U }, { 128U, 48U },
        { 128U, 128U }, { 0x10080U, 64U }, { 128U, 0x10040U }
    };
    for (size_t i = 0; i < sizeof(bad_dims) / sizeof(*bad_dims); ++i) {
        reset_env();
        cfg.width = bad_dims[i][0];
        cfg.height = bad_dims[i][1];
        CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    }

    reset_env();
    cfg.charge_pump = (ssd1306_charge_pump_t)2;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    reset_env();
    cfg.com_pins = (ssd1306_com_pins_t)5;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);

    uint8_t buf[128] = { 0 };
    CHECK(ssd1306_write_frame(NULL, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_frame(&panel, NULL, 1024U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_pages(NULL, 0U, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_pages(&panel, 0U, NULL, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_window(NULL, 0U, 0U, 1U, 1U, buf, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 1U, NULL, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_fill_window(NULL, 0U, 0U, 1U, 1U, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_flush_window(NULL, 0U, 0U, 1U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 1U, 1U, NULL, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_contrast(NULL, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_invert(NULL, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_mirror(NULL, false, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_power(NULL, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_close(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    /* Closed state rejection and idempotent close. */
    reset_env();
    CHECK(ssd1306_write_frame(&panel, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_pages(&panel, 0U, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 1U, buf, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_fill_window(&panel, 0U, 0U, 1U, 1U, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 1U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_contrast(&panel, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_invert(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_mirror(&panel, true, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_power(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    assert(calls == 0U);

    /* Capability table checks. */
    reset_env();
    absent = true;
    CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    absent = false;
#define REJECT_CAP(field, val) do {                                             \
    reset_env(); (field) = (val); CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);    \
    assert(calls == 0U && panel.state == SSD1306_CLOSED && panel.bus == NULL);  \
} while (0)
    REJECT_CAP(cap.struct_size, sizeof(cap) - 1U);
    REJECT_CAP(cap.id, XIAOTAI_CHIP_SPI);
    REJECT_CAP(cap.major, 2U);
    REJECT_CAP(cap.limit, 0U);
    REJECT_CAP(cap.limit, 3U);
    REJECT_CAP(cap.ops_size, sizeof(ops) - 1U);
    REJECT_CAP(cap.ops, NULL);
    REJECT_CAP(ops.open, NULL);
    REJECT_CAP(ops.transfer, NULL);
    REJECT_CAP(ops.close, NULL);
#undef REJECT_CAP
}

static void test_open_128x64_and_controls(void)
{
    reset_env();
    cfg.address = 0U; /* 0 defaults to 0x3C */
    CHECK(start(), XIAOTAI_OK);
    assert(panel.state == SSD1306_ACTIVE && panel.address == 0x3CU && panel.pages == 8U);
    assert(calls == 27U);

    PKT(0, 0x00, 0xAE);
    PKT(1, 0x00, 0x2E);
    PKT(2, 0x00, 0xD5, 0x80);
    PKT(3, 0x00, 0xA8, 0x3F);
    PKT(4, 0x00, 0xD3, 0x00);
    PKT(5, 0x00, 0x40);
    PKT(6, 0x00, 0x8D, 0x14);
    PKT(7, 0x00, 0x20, 0x00);
    PKT(8, 0x00, 0xA0);
    PKT(9, 0x00, 0xC0);
    PKT(10, 0x00, 0xDA, 0x12);
    PKT(11, 0x00, 0x81, 0x7F);
    PKT(12, 0x00, 0xD9, 0xF1);
    PKT(13, 0x00, 0xDB, 0x20);
    PKT(14, 0x00, 0xA4);
    PKT(15, 0x00, 0xA6);
    PKT(16, 0x00, 0x21, 0x00, 0x7F);
    PKT(17, 0x00, 0x22, 0x00, 0x07);
    uint8_t zero_pkt[129] = { 0x40U };
    for (unsigned p = 0U; p < 8U; ++p)
        expect_pkt(18U + p, zero_pkt, sizeof(zero_pkt));
    PKT(26, 0x00, 0xAF);
    /* Entire 128x64 GDDRAM cleared to 0x00 on open. */
    uint8_t expected_clear[8][128] = { { 0 } };
    assert(memcmp(bus.gddram, expected_clear, sizeof(expected_clear)) == 0);

    /* Double open rejected with zero bus traffic. */
    calls = 0U;
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
    assert(calls == 0U);

    /* Full 1-bpp framebuffer write and size checks. */
    uint8_t fb[SSD1306_MAX_FRAME_BYTES];
    for (size_t i = 0; i < sizeof(fb); ++i)
        fb[i] = (uint8_t)((i * 37U) ^ (i >> 3));
    CHECK(ssd1306_write_frame(&panel, fb, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_frame(&panel, fb, 512U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_frame(&panel, fb, 1023U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_frame(&panel, fb, SIZE_MAX, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    assert(calls == 0U);
    CHECK(ssd1306_write_frame(&panel, fb, sizeof(fb), TIMEOUT_MS), XIAOTAI_OK);
    assert(memcmp(bus.gddram, fb, sizeof(fb)) == 0);

    /* Contrast, invert, mirror, sleep/wake idempotency. */
    calls = 0U;
    CHECK(ssd1306_contrast(&panel, 0x00U, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_contrast(&panel, 0xFFU, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_invert(&panel, true, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_invert(&panel, false, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_mirror(&panel, true, false, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_mirror(&panel, false, true, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_mirror(&panel, true, true, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_power(&panel, true, TIMEOUT_MS), XIAOTAI_OK); /* Already active: no-op */
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_OK); /* Already asleep: no-op */
    assert(calls == 8U && panel.state == SSD1306_SLEEP);
    PKT(0, 0x00, 0x81, 0x00);
    PKT(1, 0x00, 0x81, 0xFF);
    PKT(2, 0x00, 0xA7);
    PKT(3, 0x00, 0xA6);
    PKT(4, 0x00, 0xA1, 0xC0);
    PKT(5, 0x00, 0xA0, 0xC8);
    PKT(6, 0x00, 0xA1, 0xC8);
    PKT(7, 0x00, 0xAE);

    /* Asleep rejects draws and settings. */
    CHECK(ssd1306_write_frame(&panel, fb, sizeof(fb), TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_pages(&panel, 0U, fb, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 1U, fb, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_fill_window(&panel, 0U, 0U, 1U, 1U, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 1U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_contrast(&panel, 0x10U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_invert(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_mirror(&panel, false, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    assert(calls == 8U);

    /* Wake, then close sends 0xAE; second close is idempotent. */
    CHECK(ssd1306_power(&panel, true, TIMEOUT_MS), XIAOTAI_OK);
    PKT(8, 0x00, 0xAF);
    assert(panel.state == SSD1306_ACTIVE);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    PKT(9, 0x00, 0xAE);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    assert(calls == 10U && panel.state == SSD1306_CLOSED && panel.bus == NULL);

    /* Closing from SLEEP sends zero bus traffic. */
    reset_env();
    CHECK(start(), XIAOTAI_OK);
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_OK);
    calls = 0U;
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    assert(calls == 0U && panel.state == SSD1306_CLOSED && panel.bus == NULL);
}

static void test_128x32_and_panel_variants(void)
{
    reset_env();
    cfg = (ssd1306_config_t)SSD1306_CONFIG_128X32_DEFAULT;
    CHECK(start(), XIAOTAI_OK);
    assert(panel.state == SSD1306_ACTIVE && panel.pages == 4U && calls == 23U);
    PKT(3, 0x00, 0xA8, 0x1F);
    PKT(10, 0x00, 0xDA, 0x02);
    PKT(17, 0x00, 0x22, 0x00, 0x03);
    PKT(22, 0x00, 0xAF);

    /* 128x32 enforces 4-page / 512-byte ceiling on all write APIs. */
    uint8_t fb[SSD1306_MAX_FRAME_BYTES];
    for (size_t i = 0; i < sizeof(fb); ++i)
        fb[i] = (uint8_t)(i + 1U);
    calls = 0U;
    CHECK(ssd1306_write_frame(&panel, fb, 1024U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_pages(&panel, 4U, fb, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_pages(&panel, 3U, fb, 256U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_pages(&panel, 0U, fb, 640U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_window(&panel, 0U, 4U, 1U, 1U, fb, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_write_window(&panel, 0U, 2U, 1U, 3U, fb, 3U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_fill_window(&panel, 0U, 4U, 1U, 1U, 0xFFU, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ssd1306_flush_window(&panel, 0U, 3U, 1U, 2U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    assert(calls == 0U);

    CHECK(ssd1306_write_frame(&panel, fb, 512U, TIMEOUT_MS), XIAOTAI_OK);
    assert(memcmp(bus.gddram[0], fb, 512U) == 0);
    /* Pages 4..7 were never touched by 128x32 init or frame write (still 0xA5 sentinel). */
    for (unsigned p = 4U; p < 8U; ++p)
        for (unsigned c = 0U; c < 128U; ++c)
            assert(bus.gddram[p][c] == 0xA5U);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);

    /* Secondary address 0x3D, external VCC, flipped/inverted, explicit COM pin encodings. */
    const struct {
        ssd1306_com_pins_t mode;
        uint8_t wire;
    } com_cases[] = {
        { SSD1306_COM_PINS_SEQ, 0x02U },
        { SSD1306_COM_PINS_ALT, 0x12U },
        { SSD1306_COM_PINS_SEQ_REMAP, 0x22U },
        { SSD1306_COM_PINS_ALT_REMAP, 0x32U }
    };
    for (size_t i = 0; i < sizeof(com_cases) / sizeof(*com_cases); ++i) {
        reset_env();
        cfg.address = SSD1306_I2C_ADDR_SECONDARY;
        cfg.charge_pump = SSD1306_CHARGE_PUMP_EXTERNAL;
        cfg.com_pins = com_cases[i].mode;
        cfg.contrast = 0x00U;
        cfg.mirror_x = true;
        cfg.mirror_y = true;
        cfg.invert = true;
        CHECK(start(), XIAOTAI_OK);
        PKT(6, 0x00, 0x8D, 0x10);
        PKT(8, 0x00, 0xA1);
        PKT(9, 0x00, 0xC8);
        PKT(10, 0x00, 0xDA, com_cases[i].wire);
        PKT(11, 0x00, 0x81, 0x00);
        PKT(12, 0x00, 0xD9, 0x22);
        PKT(15, 0x00, 0xA7);
        CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    }
}

typedef struct {
    uint32_t win_col, win_page, win_w, win_p;
    size_t max_chunk;
    unsigned invocations;
    unsigned fail_on;
    int err_to_return;
} flush_ctx_t;

static int pattern_fill(void *raw, uint32_t col, uint32_t page, uint8_t *dst, size_t len)
{
    flush_ctx_t *fc = (flush_ctx_t *)raw;
    assert_reentrant_busy();
    assert(len >= 1U && len <= fc->max_chunk);
    assert(col >= fc->win_col && col + len <= fc->win_col + fc->win_w);
    assert(page >= fc->win_page && page < fc->win_page + fc->win_p);
    ++fc->invocations;
    if (fc->fail_on && fc->invocations == fc->fail_on)
        return fc->err_to_return;
    for (size_t i = 0; i < len; ++i)
        dst[i] = (uint8_t)(((page & 7U) << 5) ^ ((col + i) & 0x7FU));
    return XIAOTAI_OK;
}

static int null_ctx_fill(void *raw, uint32_t col, uint32_t page, uint8_t *dst, size_t len)
{
    assert(raw == NULL);
    for (size_t i = 0; i < len; ++i)
        dst[i] = (uint8_t)(0x50U + page + (col + i));
    return XIAOTAI_OK;
}

static void test_windows_chunking_and_callback_flush(void)
{
    /* Test across minimal cap.limit=4 (max_data=3), mid=17 (max_data=16), and large=1024 (clamped 128). */
    const uint32_t limits[] = { 4U, 17U, 1024U };
    for (size_t li = 0; li < sizeof(limits) / sizeof(*limits); ++li) {
        reset_env();
        cap.limit = limits[li];
        CHECK(start(), XIAOTAI_OK);
        const size_t expect_max = (limits[li] - 1U > 128U) ? 128U : (size_t)(limits[li] - 1U);
        assert(panel.max_data == expect_max);

        /* Boundary & overflow checks produce zero bus traffic. */
        uint8_t scratch[256] = { 0 };
        calls = 0U;
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 0U, 1U, scratch, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 0U, scratch, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 128U, 0U, 1U, 1U, scratch, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, UINT32_MAX, 0U, 1U, 1U, scratch, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 120U, 0U, 9U, 1U, scratch, 9U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 1U, 0U, UINT32_MAX, 1U, scratch, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 8U, 1U, 1U, scratch, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 6U, 1U, 3U, scratch, 3U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 1U, 1U, UINT32_MAX, scratch, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 4U, 2U, scratch, 7U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 4U, 2U, scratch, 9U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 4U, 2U, scratch, SIZE_MAX, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 0U, scratch, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 0U, scratch, 127U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 0U, scratch, 129U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 7U, scratch, 256U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 8U, scratch, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, UINT32_MAX, scratch, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_write_pages(&panel, 0U, scratch, SIZE_MAX, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_fill_window(&panel, 127U, 0U, 2U, 1U, 0xFFU, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        CHECK(ssd1306_flush_window(&panel, 0U, 7U, 1U, 2U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
        assert(calls == 0U);

        /* Partial window write + page write + fill + right-edge single pixel column. */
        uint8_t rect[3U * 11U];
        for (size_t i = 0; i < sizeof(rect); ++i)
            rect[i] = (uint8_t)(0x80U + i);
        CHECK(ssd1306_write_window(&panel, 13U, 2U, 11U, 3U, rect, sizeof(rect), TIMEOUT_MS), XIAOTAI_OK);
        for (unsigned p = 0U; p < 3U; ++p)
            assert(memcmp(&bus.gddram[2U + p][13U], rect + p * 11U, 11U) == 0);
        assert(bus.gddram[2U][12U] == 0x00U && bus.gddram[2U][24U] == 0x00U);

        /* Write two consecutive pages (pages 6..7). */
        uint8_t two_pages[256];
        for (size_t i = 0; i < sizeof(two_pages); ++i)
            two_pages[i] = (uint8_t)(i ^ 0x5AU);
        CHECK(ssd1306_write_pages(&panel, 6U, two_pages, sizeof(two_pages), TIMEOUT_MS), XIAOTAI_OK);
        assert(memcmp(bus.gddram[6], two_pages, 128U) == 0);
        assert(memcmp(bus.gddram[7], two_pages + 128U, 128U) == 0);

        /* Fill single rightmost column across page 0 and verify adjacent col 126 untouched. */
        CHECK(ssd1306_fill_window(&panel, 127U, 0U, 1U, 1U, 0xE7U, TIMEOUT_MS), XIAOTAI_OK);
        assert(bus.gddram[0][127] == 0xE7U && bus.gddram[0][126] == 0x00U);

        /* Callback flush with ctx == NULL. */
        CHECK(ssd1306_flush_window(&panel, 5U, 1U, 7U, 1U, null_ctx_fill, NULL, TIMEOUT_MS), XIAOTAI_OK);
        for (unsigned c = 0U; c < 7U; ++c)
            assert(bus.gddram[1][5U + c] == (uint8_t)(0x50U + 1U + 5U + c));

        /* Callback flush across multi-page non-aligned sub-window. */
        flush_ctx_t fc = { 10U, 3U, 19U, 2U, expect_max, 0U, 0U, 0 };
        CHECK(ssd1306_flush_window(&panel, 10U, 3U, 19U, 2U, pattern_fill, &fc, TIMEOUT_MS), XIAOTAI_OK);
        for (unsigned p = 3U; p < 5U; ++p)
            for (unsigned c = 10U; c < 29U; ++c)
                assert(bus.gddram[p][c] == (uint8_t)(((p & 7U) << 5) ^ (c & 0x7FU)));

        /* Callback failure on first chunk sends ZERO bus traffic and keeps ACTIVE. */
        calls = 0U;
        fc = (flush_ctx_t){ 0U, 0U, 10U, 2U, expect_max, 0U, 1U, XIAOTAI_ERR_NO_MEM };
        CHECK(ssd1306_flush_window(&panel, 0U, 0U, 10U, 2U, pattern_fill, &fc, TIMEOUT_MS), XIAOTAI_ERR_NO_MEM);
        assert(calls == 0U && panel.state == SSD1306_ACTIVE);

        /* Callback failure mid-stream aborts cleanly and keeps ACTIVE. */
        fc = (flush_ctx_t){ 0U, 0U, 10U, 2U, expect_max, 0U, 2U, XIAOTAI_ERR_INVALID_RESPONSE };
        CHECK(ssd1306_flush_window(&panel, 0U, 0U, 10U, 2U, pattern_fill, &fc, TIMEOUT_MS),
              XIAOTAI_ERR_INVALID_RESPONSE);
        assert(panel.state == SSD1306_ACTIVE);

        CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    }
}

static void assert_close_only_and_recover(void)
{
    uint8_t buf[128] = { 0 };
    assert(panel.state == SSD1306_CLOSE_ONLY);
    const unsigned before = calls;
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_power(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_contrast(&panel, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_invert(&panel, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_mirror(&panel, false, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_frame(&panel, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_pages(&panel, 0U, buf, 128U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_write_window(&panel, 0U, 0U, 1U, 1U, buf, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_fill_window(&panel, 0U, 0U, 1U, 1U, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 1U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    assert(calls == before);

    fail_at = second_fail_at = 0U;
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    PKT(before, 0x00, 0xE3, 0xE3, 0xAE);
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_OK);
    assert(calls == before + 1U && panel.state == SSD1306_CLOSED && panel.bus == NULL);
}

static void test_fault_injection_and_recovery(void)
{
    /* Exhaustive open() fault injection across all 27 steps of 128x64 init. */
    for (unsigned step = 1U; step <= 27U; ++step) {
        /* 1) Step fails, rollback recovery succeeds -> cleanly CLOSED. */
        reset_env();
        fail_at = step;
        fail_code = XIAOTAI_ERR_TIMEOUT;
        CHECK(start(), XIAOTAI_ERR_TIMEOUT);
        assert(panel.state == SSD1306_CLOSED && panel.bus == NULL && calls == step + 1U);
        PKT(step, 0x00, 0xE3, 0xE3, 0xAE);

        /* 2) Step fails AND rollback fails -> original error preserved, CLOSE_ONLY fenced. */
        reset_env();
        fail_at = step;
        fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
        second_fail_at = step + 1U;
        second_fail_code = XIAOTAI_FAIL;
        CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(calls == step + 1U);
        assert_close_only_and_recover();
    }

    /* Data-phase failure keeps ACTIVE and allows immediate clean retry. */
    reset_env();
    CHECK(start(), XIAOTAI_OK);
    uint8_t pages[256];
    for (size_t i = 0; i < sizeof(pages); ++i)
        pages[i] = (uint8_t)(0x33U + i);
    calls = 0U;
    fail_at = 4U; /* 1=0x21, 2=0x22, 3=page0 data, 4=page1 data fails */
    CHECK(ssd1306_write_pages(&panel, 2U, pages, sizeof(pages), TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(calls == 4U && panel.state == SSD1306_ACTIVE);
    fail_at = 0U;
    CHECK(ssd1306_write_pages(&panel, 2U, pages, sizeof(pages), TIMEOUT_MS), XIAOTAI_OK);
    assert(memcmp(bus.gddram[2], pages, 128U) == 0 && memcmp(bus.gddram[3], pages + 128U, 128U) == 0);

    /* Data-phase failure on write_frame, fill_window, and flush_window also keeps ACTIVE. */
    uint8_t full_fb[SSD1306_MAX_FRAME_BYTES];
    for (size_t i = 0; i < sizeof(full_fb); ++i)
        full_fb[i] = (uint8_t)(0x71U ^ i);
    calls = 0U;
    fail_at = 5U; /* 1=0x21, 2=0x22, 3..4=pages 0..1, 5=page 2 data fails */
    CHECK(ssd1306_write_frame(&panel, full_fb, sizeof(full_fb), TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(panel.state == SSD1306_ACTIVE);
    fail_at = 0U;
    CHECK(ssd1306_write_frame(&panel, full_fb, sizeof(full_fb), TIMEOUT_MS), XIAOTAI_OK);
    assert(memcmp(bus.gddram, full_fb, sizeof(full_fb)) == 0);

    calls = 0U;
    fail_at = 3U; /* 1=0x21, 2=0x22, 3=data */
    CHECK(ssd1306_fill_window(&panel, 0U, 0U, 8U, 1U, 0xFFU, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(panel.state == SSD1306_ACTIVE);
    calls = 0U;
    fail_at = 3U;
    CHECK(ssd1306_flush_window(&panel, 0U, 0U, 8U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(panel.state == SSD1306_ACTIVE);

    /* Command-phase window failure (0x21 or 0x22) fences to CLOSE_ONLY across all window APIs. */
    for (unsigned wstep = 1U; wstep <= 2U; ++wstep) {
        reset_env();
        CHECK(start(), XIAOTAI_OK);
        calls = 0U;
        fail_at = wstep;
        CHECK(ssd1306_write_frame(&panel, full_fb, sizeof(full_fb), TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert_close_only_and_recover();

        CHECK(start(), XIAOTAI_OK);
        calls = 0U;
        fail_at = wstep;
        CHECK(ssd1306_write_window(&panel, 0U, 0U, 8U, 1U, pages, 8U, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert_close_only_and_recover();

        CHECK(start(), XIAOTAI_OK);
        calls = 0U;
        fail_at = wstep;
        CHECK(ssd1306_fill_window(&panel, 0U, 0U, 8U, 1U, 0xAAU, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert_close_only_and_recover();

        CHECK(start(), XIAOTAI_OK);
        calls = 0U;
        fail_at = wstep;
        CHECK(ssd1306_flush_window(&panel, 0U, 0U, 8U, 1U, dummy_fill, NULL, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert_close_only_and_recover();
    }

    /* Settings and power command errors fence to CLOSE_ONLY. */
    reset_env();
    CHECK(start(), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_contrast(&panel, 0x55U, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();

    CHECK(start(), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_invert(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();

    CHECK(start(), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_mirror(&panel, true, false, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();

    CHECK(start(), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();

    CHECK(start(), XIAOTAI_OK);
    CHECK(ssd1306_power(&panel, false, TIMEOUT_MS), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_power(&panel, true, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();

    /* Close failure from ACTIVE fences to CLOSE_ONLY and succeeds on retry with recovery. */
    CHECK(start(), XIAOTAI_OK);
    fail_at = calls + 1U;
    CHECK(ssd1306_close(&panel, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert_close_only_and_recover();
}

int main(void)
{
    test_args_and_caps();
    test_open_128x64_and_controls();
    test_128x32_and_panel_variants();
    test_windows_chunking_and_callback_flush();
    test_fault_injection_and_recovery();
    return 0;
}
