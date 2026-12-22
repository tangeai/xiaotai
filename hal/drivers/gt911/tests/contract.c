// SPDX-License-Identifier: MIT
#include "../gt911.h"
#include "bus_host.h"
#include "xiaotai/port/os.h"
#include <string.h>
#undef NDEBUG
#include <assert.h>

static gt911_t dev;
static xiaotai_i2c_t *bus;
static gt911_config_t cfg = {.address = 0x5d, .width = 480, .height = 800};
static uint8_t info[] = {'9', '1', '1', 0, 0x40, 0x10, 0xe0, 1, 0x20, 3};
static uint8_t status, points[40];
static int64_t start;
enum op { NONE, INFO, STATUS, POINTS, ACK };
static enum op fail, trace[4];
static unsigned calls;
static bool slow;

static int respond(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(addr == cfg.address && n >= 2 && tx[0] == 0x81 && calls < 4);
    gt911_frame_t nested;
    assert(gt911_close(&dev, 0) == XIAOTAI_ERR_BUSY);
    assert(gt911_read(&dev, &nested, 0) == XIAOTAI_ERR_BUSY);
    assert(gt911_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 0) == XIAOTAI_ERR_BUSY);
    enum op op;
    if (n == 3) {
        assert(tx[1] == 0x4e && !tx[2] && !len && (status & 0x80));
        op = ACK;
        if (fail != ACK)
            status = 0;
    } else {
        assert(n == 2 && rx);
        if (tx[1] == 0x40) {
            assert(!calls && len == sizeof info && xiaotai_time_us() - start >= 50000);
            assert(ms && ms <= 950);
            op = INFO;
            memcpy(rx, info, len);
        } else if (tx[1] == 0x4e) {
            assert(!calls && len == 1);
            op = STATUS;
            *rx = status;
            if (slow)
                xiaotai_delay_ms(10);
        } else {
            assert(tx[1] == 0x4f && calls == 1 && trace[0] == STATUS && (status & 0x80));
            assert(len && len <= sizeof points && len == 8u * (status & 15));
            op = POINTS;
            memcpy(rx, points, len);
        }
    }
    trace[calls++] = op;
    return op == fail ? XIAOTAI_FAIL : 0;
}

static int open_device(void)
{
    calls = 0;
    start = xiaotai_time_us();
    return gt911_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 1000);
}
static const xiaotai_chip_cap_t *limited(uint32_t id)
{
    static xiaotai_chip_cap_t cap;
    cap = *xiaotai_chip_query(id);
    cap.limit = 41;
    return &cap;
}
static gt911_frame_t poll_frame(uint8_t flags, int expected, unsigned transactions)
{
    gt911_frame_t frame;
    memset(&frame, 0x55, sizeof frame);
    uint8_t before[sizeof frame];
    memcpy(before, &frame, sizeof frame);
    status = flags;
    calls = 0;
    assert(gt911_read(&dev, &frame, slow ? 5 : 1000) == expected);
    assert(calls == transactions);
    if (calls)
        assert(trace[0] == STATUS);
    if (expected) {
        assert(!memcmp(before, &frame, sizeof frame));
        return (gt911_frame_t){0};
    }
    return frame;
}
static void check_open(void)
{
    assert(!strcmp(gt911_driver.model, "GT911"));
    poll_frame(0, XIAOTAI_ERR_INVALID_STATE, 0);
    assert(gt911_read(NULL, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(gt911_close(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0xba;
    assert(open_device() == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg.address = 0x5d;
    cfg.width = 1;
    assert(open_device() == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg.width = 480;
    assert(gt911_driver.open(&dev, limited, bus, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gt911_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 50) == XIAOTAI_ERR_TIMEOUT && !calls);
    fail = INFO;
    assert(open_device() == XIAOTAI_FAIL);
    fail = NONE;
    info[3] = '0'; // GT9110 is not GT911
    assert(open_device() == XIAOTAI_ERR_INVALID_RESPONSE);
    info[3] = 0;
    info[6] = info[7] = 0;
    assert(open_device() == XIAOTAI_ERR_INVALID_RESPONSE);
    info[6] = 0xe0;
    info[7] = 1;
    assert(!open_device() && calls == 1 && trace[0] == INFO);
    assert(open_device() == XIAOTAI_ERR_INVALID_STATE && !calls);
}
int main(void)
{
    const xiaotai_i2c_ops_t *i = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    assert(!i->open(0, 100000, &bus));
    bus_host_i2c(0, respond);
    check_open();
    assert(!poll_frame(1, 0, 1).ready && status == 1);
    gt911_frame_t f = poll_frame(0x80, 0, 2);
    assert(f.ready && !f.count && !status && trace[1] == ACK);
    for (unsigned j = 0; j < 5; j++)
        points[8 * j] = j;
    const uint8_t last[] = {4, 0xdf, 1, 0x1f, 3, 0x34, 0x12, 0};
    memcpy(points + 32, last, sizeof last);
    f = poll_frame(0x85, 0, 3);
    assert(f.ready && f.count == 5 && !status && trace[1] == POINTS && trace[2] == ACK);
    assert(f.points[4].id == 4 && f.points[4].x == 479 && f.points[4].y == 799 &&
           f.points[4].size == 0x1234);

    const uint8_t bad[] = {0x86, 0x8f, 0xc1, 0xa1, 0x91};
    for (unsigned j = 0; j < sizeof bad; j++) {
        poll_frame(bad[j], XIAOTAI_ERR_INVALID_RESPONSE, 2);
        assert(!status && trace[1] == ACK);
    }
    points[8] = 0;
    poll_frame(0x82, XIAOTAI_ERR_INVALID_RESPONSE, 3);
    points[8] = 32;
    poll_frame(0x82, XIAOTAI_ERR_INVALID_RESPONSE, 3);
    points[8] = 1;
    points[33]++;
    poll_frame(0x85, XIAOTAI_ERR_INVALID_RESPONSE, 3);
    points[33]--;
    points[35]++;
    poll_frame(0x85, XIAOTAI_ERR_INVALID_RESPONSE, 3);
    points[35]--;
    for (enum op op = STATUS; op <= ACK; op++) {
        fail = op;
        poll_frame(0x81, XIAOTAI_FAIL, op - STATUS + 1);
        assert(status == 0x81);
        fail = NONE;
        assert(poll_frame(status, 0, 3).count == 1 && !status);
    }
    slow = true;
    poll_frame(0x81, XIAOTAI_ERR_TIMEOUT, 1);
    slow = false;
    assert(!gt911_close(&dev, 0));
    poll_frame(0x81, XIAOTAI_ERR_INVALID_STATE, 0);
    cfg.address = 0x14;
    cfg.width = 240;
    cfg.height = 400;
    cfg.swap_xy = cfg.mirror_x = true;
    for (unsigned j = 0; j < 100; j++) {
        assert(!open_device());
        f = poll_frame(0x85, 0, 3);
        assert(f.points[0].x == 0 && f.points[0].y == 239);
        assert(f.points[4].x == 399 && f.points[4].y == 0);
        assert(!gt911_close(&dev, 0));
    }
    assert(!i->close(bus));
    return 0;
}
