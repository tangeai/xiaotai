// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../cst92xx.h"

struct xiaotai_i2c {
    bool in_cmd_mode;
    bool asleep;
    uint32_t checkcode;
    uint16_t res_x;
    uint16_t res_y;
    uint16_t project_id;
    uint16_t chip_id;
    uint32_t fw_version;
    uint8_t report[12];
};

static struct xiaotai_i2c bus;
static cst92xx_t dev;
static cst92xx_config_t cfg;
static xiaotai_chip_cap_t cap;
static xiaotai_i2c_ops_t ops;
static bool absent;
static bool fail_reset;
static int reset_err;
static unsigned calls, fail_at, resets, delays, acks, reads, enter_cmds, exit_cmds, sleep_cmds;
static uint32_t last_read_len, last_delay_ms;
static int fail_code;

#define CHECK(expr, expected) do { int rc_ = (expr); assert(rc_ == (expected)); } while (0)
#define TIMEOUT_MS 29U

static const xiaotai_chip_cap_t *query(uint32_t id);

static void assert_busy_guards(void)
{
    cst92xx_frame_t f = { 0 };
    cst92xx_info_t info = { 0 };
    CHECK(cst92xx_driver.open(&dev, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(cst92xx_read(&dev, &f, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(cst92xx_get_info(&dev, &info), XIAOTAI_ERR_BUSY);
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(cst92xx_close(&dev), XIAOTAI_ERR_BUSY);
}

static int forbidden_open(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)controller;
    (void)hz;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_close(xiaotai_i2c_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static int mock_reset(void *ctx, uint32_t ms)
{
    assert(ctx == &bus && ms == TIMEOUT_MS);
    assert_busy_guards();
    ++resets;
    if (fail_reset)
        return reset_err;
    bus.in_cmd_mode = false;
    bus.asleep = false;
    return XIAOTAI_OK;
}

static void mock_delay(void *ctx, uint32_t ms)
{
    assert(ctx == &bus && ms == CST92XX_MODE_SETTLE_MS);
    assert_busy_guards();
    ++delays;
    last_delay_ms = ms;
}

static void put_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)(v >> 24);
}

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == CST92XX_I2C_ADDR && ms == TIMEOUT_MS && tx && n >= 2U);
    assert(n + len <= cap.limit);
    assert_busy_guards();

    ++calls;
    if (calls == fail_at)
        return fail_code;

    const uint16_t reg = (uint16_t)(((uint16_t)tx[0] << 8) | tx[1]);
    if (rx) {
        assert(n == 2U && len >= 1U);
        if (reg == 0xD000U) {
            assert(!b->in_cmd_mode && !b->asleep);
            assert(len == 7U || len == 12U);
            ++reads;
            last_read_len = len;
            memcpy(rx, b->report, len);
            return XIAOTAI_OK;
        }
        assert(b->in_cmd_mode && !b->asleep && len == 4U);
        if (reg == 0xD1FCU) {
            put_le32(rx, b->checkcode);
            return XIAOTAI_OK;
        }
        if (reg == 0xD1F8U) {
            put_le16(rx, b->res_x);
            put_le16(rx + 2, b->res_y);
            return XIAOTAI_OK;
        }
        if (reg == 0xD204U) {
            put_le16(rx, b->project_id);
            put_le16(rx + 2, b->chip_id);
            return XIAOTAI_OK;
        }
        if (reg == 0xD208U) {
            put_le32(rx, b->fw_version);
            return XIAOTAI_OK;
        }
        assert(false);
        return XIAOTAI_FAIL;
    }

    assert(len == 0U);
    if (reg == 0xD000U) {
        assert(n == 3U && tx[2] == 0xABU && !b->in_cmd_mode && !b->asleep);
        ++acks;
        return XIAOTAI_OK;
    }
    assert(n == 2U);
    if (reg == 0xD101U) {
        assert(!b->asleep);
        ++enter_cmds;
        b->in_cmd_mode = true;
        return XIAOTAI_OK;
    }
    if (reg == 0xD109U) {
        assert(b->in_cmd_mode);
        ++exit_cmds;
        b->in_cmd_mode = false;
        return XIAOTAI_OK;
    }
    if (reg == 0xD105U) {
        assert(b->in_cmd_mode);
        ++sleep_cmds;
        b->in_cmd_mode = false;
        b->asleep = true;
        return XIAOTAI_OK;
    }
    assert(false);
    return XIAOTAI_FAIL;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

static void reset_env(void)
{
    memset(&bus, 0, sizeof(bus));
    memset(&dev, 0, sizeof(dev));
    bus.checkcode = 0xCACA1234U;
    bus.res_x = 480U;
    bus.res_y = 480U;
    bus.project_id = 0x204EU;
    bus.chip_id = CST92XX_CHIP_ID_9217;
    bus.fw_version = 0x01020304U;
    cfg = (cst92xx_config_t)CST92XX_CONFIG_DEFAULT;
    cfg.width = 480U;
    cfg.height = 480U;
    ops = (xiaotai_i2c_ops_t){ forbidden_open, transfer, forbidden_close };
    cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(cap),
        .id = XIAOTAI_CHIP_I2C,
        .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 14U,
        .ops_size = sizeof(ops),
        .ops = &ops
    };
    absent = false;
    fail_reset = false;
    reset_err = XIAOTAI_FAIL;
    calls = fail_at = resets = delays = acks = reads = 0U;
    enter_cmds = exit_cmds = sleep_cmds = 0U;
    last_read_len = last_delay_ms = 0U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
}

static int start(void)
{
    return cst92xx_driver.open(&dev, query, &bus, &cfg, TIMEOUT_MS);
}

static void encode_point(uint8_t *slot, uint8_t id, uint8_t status,
                         uint16_t x, uint16_t y, uint8_t pressure)
{
    slot[0] = (uint8_t)(((id & 0x0FU) << 4) | (status & 0x0FU));
    slot[1] = (uint8_t)((x >> 4) & 0xFFU);
    slot[2] = (uint8_t)((y >> 4) & 0xFFU);
    slot[3] = (uint8_t)(((x & 0x0FU) << 4) | (y & 0x0FU));
    slot[4] = pressure;
}

static void clear_report(void)
{
    memset(bus.report, 0, sizeof(bus.report));
}

static void test_args_and_caps(void)
{
    reset_env();
    assert(strcmp(cst92xx_driver.model, "CST92XX") == 0);
    assert(strcmp(cst92xx_model_name(CST92XX_CHIP_ID_9217), "CST9217") == 0);
    assert(strcmp(cst92xx_model_name(CST92XX_CHIP_ID_9220), "CST9220") == 0);
    assert(strcmp(cst92xx_model_name(0x0000U), "UNKNOWN") == 0);
    assert(!cst92xx_needs_recovery(NULL));
    assert(!cst92xx_needs_recovery(&dev));

    CHECK(cst92xx_driver.open(NULL, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_driver.open(&dev, NULL, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_driver.open(&dev, query, NULL, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_driver.open(&dev, query, &bus, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    cfg.address = 0x15U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x5BU;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x15AU;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = CST92XX_I2C_ADDR;

    cfg.width = CST92XX_MAX_DIM + 1U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 480U;
    cfg.height = CST92XX_MAX_DIM + 1U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.height = 480U;
    cfg.max_points = 3U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.max_points = 0U;

    cst92xx_frame_t frame = { .ready = true, .count = 1U };
    cst92xx_info_t info = { .chip_id = 0x1234U };
    CHECK(cst92xx_read(NULL, &frame, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_read(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_get_info(NULL, &info), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_get_info(&dev, NULL), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_sleep(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_wake(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(cst92xx_close(NULL), XIAOTAI_ERR_INVALID_ARG);

    /* Closed state rejection preserves caller outputs and generates zero bus traffic. */
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(cst92xx_get_info(&dev, &info), XIAOTAI_ERR_INVALID_STATE);
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    assert(frame.ready && frame.count == 1U && info.chip_id == 0x1234U);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    assert(calls == 0U);

    /* Capability table checks for both 2-point (limit >= 14) and 1-point (limit >= 9). */
    reset_env();
    absent = true;
    CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    absent = false;
#define REJECT_CAP(field, val) do { \
    reset_env(); (field) = (val); CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED); \
    assert(calls == 0U && dev.state == CST92XX_CLOSED && dev.bus == NULL); \
} while (0)
    REJECT_CAP(cap.struct_size, sizeof(cap) - 1U);
    REJECT_CAP(cap.id, XIAOTAI_CHIP_SPI);
    REJECT_CAP(cap.major, 2U);
    REJECT_CAP(cap.limit, 13U);
    REJECT_CAP(cap.ops_size, sizeof(ops) - 1U);
    REJECT_CAP(cap.ops, NULL);
    REJECT_CAP(ops.open, NULL);
    REJECT_CAP(ops.transfer, NULL);
    REJECT_CAP(ops.close, NULL);
#undef REJECT_CAP

    reset_env();
    cfg.max_points = 1U;
    cap.limit = 8U;
    CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 9U;
    CHECK(start(), XIAOTAI_OK);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);
}

static void test_open_identify_and_cleanup(void)
{
    /* CST9217 and CST9220 both open cleanly, adopt zero-init defaults, and exit command mode. */
    const uint16_t chip_ids[] = { CST92XX_CHIP_ID_9217, CST92XX_CHIP_ID_9220 };
    for (size_t i = 0; i < sizeof(chip_ids) / sizeof(*chip_ids); ++i) {
        reset_env();
        bus.chip_id = chip_ids[i];
        bus.res_x = 466U;
        bus.res_y = 466U;
        cfg = (cst92xx_config_t){ 0 };
        cfg.reset = mock_reset;
        cfg.delay_ms = mock_delay;
        cfg.ctx = &bus;

        CHECK(start(), XIAOTAI_OK);
        assert(dev.state == CST92XX_ACTIVE && !bus.in_cmd_mode);
        assert(resets == 1U && enter_cmds == 1U && exit_cmds == 1U && delays == 2U);
        assert(last_delay_ms == CST92XX_MODE_SETTLE_MS);

        /* Double open rejected without extra I2C calls. */
        const unsigned prev_calls = calls;
        CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
        assert(calls == prev_calls);

        cst92xx_info_t info = { 0 };
        CHECK(cst92xx_get_info(&dev, &info), XIAOTAI_OK);
        assert(info.chip_id == chip_ids[i] && info.project_id == 0x204EU);
        assert(info.fw_version == 0x01020304U && info.checkcode == 0xCACA1234U);
        assert(info.res_x == 466U && info.res_y == 466U);
        assert(info.width == 466U && info.height == 466U);

        CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    }

    /* Validation failures in command mode still send 0xD109 exit and clean up device state. */
    reset_env();
    bus.checkcode = 0x12345678U;
    CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST92XX_CLOSED && dev.bus == NULL && !bus.in_cmd_mode && exit_cmds == 1U);

    reset_env();
    bus.chip_id = 0x9216U;
    CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST92XX_CLOSED && dev.bus == NULL && !bus.in_cmd_mode && exit_cmds == 1U);

    reset_env();
    bus.fw_version = 0xA5A5A5A5U;
    CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST92XX_CLOSED && dev.bus == NULL && !bus.in_cmd_mode && exit_cmds == 1U);

    /* Auto-resolution (width=0 or height=0) rejects invalid 0 or >4096 chip dimensions. */
    const uint16_t bad_dims[][2] = { { 0U, 480U }, { 480U, 0U }, { 4097U, 480U }, { 480U, 4097U } };
    for (size_t i = 0; i < sizeof(bad_dims) / sizeof(*bad_dims); ++i) {
        reset_env();
        cfg.width = 0U;
        cfg.height = 0U;
        bus.res_x = bad_dims[i][0];
        bus.res_y = bad_dims[i][1];
        CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(dev.state == CST92XX_CLOSED && dev.bus == NULL && !bus.in_cmd_mode && exit_cmds == 1U);
    }

    /* Partial auto-resolution adopts only the zero axis while keeping the explicit axis. */
    reset_env();
    cfg.width = 320U;
    cfg.height = 0U;
    bus.res_x = 480U;
    bus.res_y = 640U;
    CHECK(start(), XIAOTAI_OK);
    cst92xx_info_t partial_info = { 0 };
    CHECK(cst92xx_get_info(&dev, &partial_info), XIAOTAI_OK);
    assert(partial_info.width == 320U && partial_info.height == 640U);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);

    /* Reset callback failure aborts open cleanly before any I2C traffic. */
    reset_env();
    cfg.reset = mock_reset;
    cfg.ctx = &bus;
    fail_reset = true;
    reset_err = XIAOTAI_ERR_TIMEOUT;
    CHECK(start(), XIAOTAI_ERR_TIMEOUT);
    assert(resets == 1U && calls == 0U && dev.state == CST92XX_CLOSED && dev.bus == NULL);

    /* Bus fault injection at every single I2C transaction (steps 1..6) cleans up completely. */
    for (unsigned step = 1U; step <= 6U; ++step) {
        reset_env();
        fail_at = step;
        fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
        CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(dev.state == CST92XX_CLOSED && dev.bus == NULL);
        if (step >= 2U && step <= 5U) {
            /* Once 0xD101 succeeded, open issues best-effort 0xD109 exit on read failure. */
            assert(exit_cmds == 1U && !bus.in_cmd_mode);
        }
    }
}

static void test_report_parsing_and_filtering(void)
{
    reset_env();
    CHECK(start(), XIAOTAI_OK);

    /* Idle frames: all-zero buffer and echoed 0xAB ACK return ready=false, still ACKed. */
    cst92xx_frame_t frame = { .ready = true, .cover = true, .count = 2U };
    clear_report();
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(!frame.ready && !frame.cover && frame.count == 0U && reads == 1U && acks == 1U);
    assert(last_read_len == 12U);

    bus.report[0] = 0xABU;
    bus.report[6] = 0xABU;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(!frame.ready && !frame.cover && frame.count == 0U && acks == 2U);

    /* Valid synchronized release frame (count=0, marker=0xAB). */
    clear_report();
    bus.report[5] = 0x80U; /* bit 7 ignored -> 0 contacts */
    bus.report[6] = 0xABU;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && !frame.cover && frame.count == 0U);

    /* Palm / cover gesture flag in byte 4 bit 7 clears points and reports cover=true. */
    clear_report();
    encode_point(bus.report, 0U, 0x06U, 100U, 200U, 0x85U);
    bus.report[5] = 1U;
    bus.report[6] = 0xABU;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.cover && frame.count == 0U);

    /* Dual-point parsing with 12-bit coordinates, bit-7 count flag, and pressure. */
    clear_report();
    encode_point(bus.report, 1U, 0x06U, 0x12BU, 0x03CU, 0x24U);
    bus.report[5] = 0x82U;
    bus.report[6] = 0xABU;
    encode_point(bus.report + 7, 2U, 0x06U, 479U, 0U, 0x55U);
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && !frame.cover && frame.count == 2U);
    assert(frame.points[0].id == 1U && frame.points[0].x == 0x12BU && frame.points[0].y == 0x03CU &&
           frame.points[0].pressure == 0x24U && frame.points[0].event == CST92XX_EVENT_PRESSED);
    assert(frame.points[1].id == 2U && frame.points[1].x == 479U && frame.points[1].y == 0U &&
           frame.points[1].pressure == 0x55U && frame.points[1].event == CST92XX_EVENT_PRESSED);

    /* Reported count 3..5 clamps to max_points (2) without failing. */
    bus.report[5] = 5U;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.count == 2U);

    /* Invalid status nibbles (0x00 released, 0x01, 0x07, 0x0F) filtered while valid sibling kept. */
    const uint8_t bad_status[] = { 0x00U, 0x01U, 0x07U, 0x0FU };
    for (size_t i = 0; i < sizeof(bad_status); ++i) {
        clear_report();
        encode_point(bus.report, 0U, bad_status[i], 10U, 20U, 0x10U);
        bus.report[5] = 2U;
        bus.report[6] = 0xABU;
        encode_point(bus.report + 7, 3U, 0x06U, 40U, 50U, 0x22U);
        CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
        assert(frame.ready && frame.count == 1U && frame.points[0].id == 3U &&
               frame.points[0].x == 40U && frame.points[0].y == 50U);
    }

    /* Duplicate track ID in same frame filters the second duplicate slot. */
    clear_report();
    encode_point(bus.report, 4U, 0x06U, 10U, 20U, 0x11U);
    bus.report[5] = 2U;
    bus.report[6] = 0xABU;
    encode_point(bus.report + 7, 4U, 0x06U, 30U, 40U, 0x22U);
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.count == 1U && frame.points[0].x == 10U && frame.points[0].y == 20U);

    /* Default (clamp_bounds=false): out-of-range points are filtered, valid sibling kept. */
    clear_report();
    encode_point(bus.report, 0U, 0x06U, 480U, 10U, 0x10U);
    bus.report[5] = 2U;
    bus.report[6] = 0xABU;
    encode_point(bus.report + 7, 1U, 0x06U, 100U, 479U, 0x20U);
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.count == 1U && frame.points[0].id == 1U &&
           frame.points[0].x == 100U && frame.points[0].y == 479U);

    clear_report();
    encode_point(bus.report, 0U, 0x06U, 100U, 480U, 0x10U);
    bus.report[5] = 1U;
    bus.report[6] = 0xABU;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.count == 0U);

    /* Corrupt sync marker and corrupt count (> 5): ACK still sent, output preserved, stays ACTIVE. */
    cst92xx_frame_t sentinel = { .ready = true, .count = 1U };
    sentinel.points[0].x = 77U;
    clear_report();
    encode_point(bus.report, 0U, 0x06U, 50U, 60U, 0x10U);
    bus.report[5] = 1U;
    bus.report[6] = 0x55U;
    const unsigned acks_before = acks;
    CHECK(cst92xx_read(&dev, &sentinel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(acks == acks_before + 1U && sentinel.points[0].x == 77U);
    assert(dev.state == CST92XX_ACTIVE && !cst92xx_needs_recovery(&dev));

    bus.report[6] = 0xABU;
    bus.report[5] = 6U;
    CHECK(cst92xx_read(&dev, &sentinel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(acks == acks_before + 2U && sentinel.points[0].x == 77U);
    assert(dev.state == CST92XX_ACTIVE && !cst92xx_needs_recovery(&dev));

    bus.report[5] = 0x7FU;
    CHECK(cst92xx_read(&dev, &sentinel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST92XX_ACTIVE && !cst92xx_needs_recovery(&dev));

    /* Non-zero tail bytes with missing 0xAB marker are rejected rather than treated as idle. */
    clear_report();
    bus.report[7] = 0x16U;
    CHECK(cst92xx_read(&dev, &sentinel, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(sentinel.points[0].x == 77U && dev.state == CST92XX_ACTIVE);

    CHECK(cst92xx_close(&dev), XIAOTAI_OK);
}

static void test_clamping_transforms_and_single_point(void)
{
    /* Single-point mode (max_points=1) reads only 7 bytes and clamps count=2 to 1. */
    reset_env();
    cfg.width = 4096U;
    cfg.height = 4096U;
    cfg.max_points = 1U;
    CHECK(start(), XIAOTAI_OK);

    clear_report();
    encode_point(bus.report, 0U, 0x06U, 4095U, 4095U, 0x33U);
    bus.report[5] = 2U;
    bus.report[6] = 0xABU;
    encode_point(bus.report + 7, 1U, 0x06U, 10U, 20U, 0x44U);
    cst92xx_frame_t frame = { 0 };
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(last_read_len == 7U && frame.ready && frame.count == 1U);
    assert(frame.points[0].x == 4095U && frame.points[0].y == 4095U);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);

    /* Minimum 1x1 boundary with clamp + mirror + swap (no unsigned underflow). */
    reset_env();
    cfg.width = 1U;
    cfg.height = 1U;
    cfg.clamp_bounds = true;
    cfg.mirror_x = true;
    cfg.mirror_y = true;
    cfg.swap_xy = true;
    CHECK(start(), XIAOTAI_OK);
    clear_report();
    encode_point(bus.report, 0U, 0x06U, 4095U, 4095U, 0x10U);
    bus.report[5] = 1U;
    bus.report[6] = 0xABU;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
    assert(frame.ready && frame.count == 1U && frame.points[0].x == 0U && frame.points[0].y == 0U);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);

    /* Asymmetric panel (320x480) with clamp_bounds + all mirror/swap combinations. */
    for (unsigned mask = 0U; mask < 8U; ++mask) {
        reset_env();
        cfg.width = 320U;
        cfg.height = 480U;
        cfg.clamp_bounds = true;
        cfg.mirror_x = (mask & 1U) != 0U;
        cfg.mirror_y = (mask & 2U) != 0U;
        cfg.swap_xy = (mask & 4U) != 0U;
        CHECK(start(), XIAOTAI_OK);

        clear_report();
        /* Point 0: in-range (50, 120); Point 1: out-of-bounds (4095, 600) -> clamped to (319, 479). */
        encode_point(bus.report, 0U, 0x06U, 50U, 120U, 0x10U);
        bus.report[5] = 2U;
        bus.report[6] = 0xABU;
        encode_point(bus.report + 7, 1U, 0x06U, 4095U, 600U, 0x20U);

        CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
        assert(frame.ready && frame.count == 2U);

        uint16_t ex0 = cfg.mirror_x ? (uint16_t)(319U - 50U) : 50U;
        uint16_t ey0 = cfg.mirror_y ? (uint16_t)(479U - 120U) : 120U;
        uint16_t ex1 = cfg.mirror_x ? 0U : 319U;
        uint16_t ey1 = cfg.mirror_y ? 0U : 479U;
        if (cfg.swap_xy) {
            uint16_t t = ex0; ex0 = ey0; ey0 = t;
            t = ex1; ex1 = ey1; ey1 = t;
        }
        assert(frame.points[0].x == ex0 && frame.points[0].y == ey0);
        assert(frame.points[1].x == ex1 && frame.points[1].y == ey1);
        CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    }
}

static void test_fault_recovery_sleep_wake_and_soak(void)
{
    reset_env();
    cfg.reset = mock_reset;
    cfg.delay_ms = mock_delay;
    cfg.ctx = &bus;
    CHECK(start(), XIAOTAI_OK);

    /* Bus NACK on read transitions to RECOVERY (needs_recovery=true) without sending ACK. */
    cst92xx_frame_t frame = { .ready = true, .count = 1U };
    frame.points[0].x = 99U;
    fail_at = calls + 1U;
    fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
    const unsigned acks_before = acks;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(acks == acks_before && frame.points[0].x == 99U);
    assert(dev.state == CST92XX_RECOVERY && cst92xx_needs_recovery(&dev));
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    /* Cached chip info remains readable during RECOVERY. */
    cst92xx_info_t info = { 0 };
    CHECK(cst92xx_get_info(&dev, &info), XIAOTAI_OK);
    assert(info.chip_id == CST92XX_CHIP_ID_9217);

    /* Failed wake keeps RECOVERY state, and subsequent wake recovers cleanly to ACTIVE. */
    fail_reset = true;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_FAIL);
    assert(dev.state == CST92XX_RECOVERY && cst92xx_needs_recovery(&dev));
    fail_reset = false;
    fail_at = calls + 2U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST92XX_RECOVERY && !bus.in_cmd_mode);

    fail_at = 0U;
    bus.chip_id = CST92XX_CHIP_ID_9220;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == CST92XX_ACTIVE && !cst92xx_needs_recovery(&dev));
    CHECK(cst92xx_get_info(&dev, &info), XIAOTAI_OK);
    assert(info.chip_id == CST92XX_CHIP_ID_9220);

    /* ACK write failure after successful read transitions to RECOVERY and preserves *out. */
    clear_report();
    encode_point(bus.report, 0U, 0x06U, 12U, 34U, 0x10U);
    bus.report[5] = 1U;
    bus.report[6] = 0xABU;
    fail_at = calls + 2U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(frame.points[0].x == 99U && dev.state == CST92XX_RECOVERY);

    fail_at = 0U;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);

    /* Sleep command failure at step 1 or step 2 moves to RECOVERY; success moves to SLEEP. */
    fail_at = calls + 1U;
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST92XX_RECOVERY);
    fail_at = 0U;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);

    fail_at = calls + 2U;
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST92XX_RECOVERY);
    fail_at = 0U;
    CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);

    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == CST92XX_SLEEP && bus.asleep && sleep_cmds == 1U);
    CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);

    /* Close detaches cleanly with zero bus traffic and allows reopen. */
    const unsigned before_close = calls;
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    assert(calls == before_close && dev.state == CST92XX_CLOSED && dev.bus == NULL);

    /* 100-cycle lifecycle soak (open -> read -> sleep -> wake -> close). */
    for (unsigned i = 0; i < 100U; ++i) {
        cfg.max_points = (uint8_t)((i % 2U) + 1U);
        CHECK(start(), XIAOTAI_OK);
        clear_report();
        encode_point(bus.report, 0U, 0x06U, (uint16_t)(i * 3U), (uint16_t)(i * 4U), 0x20U);
        bus.report[5] = 1U;
        bus.report[6] = 0xABU;
        CHECK(cst92xx_read(&dev, &frame, TIMEOUT_MS), XIAOTAI_OK);
        assert(frame.ready && frame.count == 1U &&
               frame.points[0].x == (uint16_t)(i * 3U) &&
               frame.points[0].y == (uint16_t)(i * 4U));
        CHECK(cst92xx_sleep(&dev, TIMEOUT_MS), XIAOTAI_OK);
        CHECK(cst92xx_wake(&dev, TIMEOUT_MS), XIAOTAI_OK);
        CHECK(cst92xx_close(&dev), XIAOTAI_OK);
    }
}

int main(void)
{
    test_args_and_caps();
    test_open_identify_and_cleanup();
    test_report_parsing_and_filtering();
    test_clamping_transforms_and_single_point();
    test_fault_recovery_sleep_wake_and_soak();
    return 0;
}
