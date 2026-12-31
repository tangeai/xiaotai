// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "bus_host.h"
#include "panel_internal.h"
#include "xiaotai_mem_host.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/os.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lcd_st7796.h"
#include "esp_lcd_co5300.h"

static esp_lcd_panel_io_spi_config_t config;
static int bus, handle, io, profile, defaults, gap, brightness, cmd, reset_error, new_error;
static int deletes, io_deletes, frees, fail_step, draw_error, drain_error;
static atomic_int queued, calls;
static atomic_bool hold;
static bool persistent;
static unsigned drains, draws;
static uint32_t init_delay_ms, invert_delay_ms;
static unsigned invert_calls, swap_calls, mirror_calls, gap_calls, disp_calls;
static const uint8_t *pending;
static _Thread_local bool in_interrupt;
static const uint8_t *loan;

esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *c, int dma)
{
    assert(host == 1 && !bus && dma == SPI_DMA_CH_AUTO && c->sclk_io_num == 0);
    assert(c->data0_io_num == 1 && c->data3_io_num == (profile == 3 ? 4 : -1));
    assert(c->max_transfer_sz >= 8);
    ++bus;
    return 0;
}

esp_err_t spi_bus_free(int host)
{
    assert(host == 1 && bus && !io && !handle);
    if (fail_step == 3) return ESP_ERR_TIMEOUT;
    ++frees;
    --bus;
    return 0;
}

esp_err_t esp_lcd_new_panel_io_spi(int host, const esp_lcd_panel_io_spi_config_t *c, void **out)
{
    assert(host == 1 && bus && c->on_color_trans_done && c->user_ctx && c->lcd_param_bits == 8);
    assert(c->flags.quad_mode == (profile == 3) && c->lcd_cmd_bits == (profile == 3 ? 32 : 8));
    assert(c->cs_gpio_num == 5 && c->dc_gpio_num == (profile == 3 ? -1 : 6));
    assert(c->pclk_hz == 40000000 && c->trans_queue_depth > 0);
    config = *c;
    *out = &io;
    ++io;
    return 0;
}

esp_err_t esp_lcd_panel_io_del(void *h)
{
    assert(h == &io && io && !handle && (!queued || persistent));
    if (fail_step == 2) return ESP_FAIL;
    /* IDF reaps outstanding SPI transactions on successful IO deletion. */
    if (queued) assert(pending[0] == 0xab);
    queued = 0;
    ++io_deletes;
    --io;
    return 0;
}

static int create(void *h, const esp_lcd_panel_dev_config_t *c, void **out)
{
    assert(io && !handle && h == &io && c->bits_per_pixel == 16 && c->reset_gpio_num == -1);
    if (new_error) return new_error;
    ++handle;
    *out = &handle;
    return 0;
}

esp_err_t esp_lcd_new_panel_st7789(void *h, const esp_lcd_panel_dev_config_t *c, void **out)
{
    assert(profile <= 1);
    return create(h, c, out);
}
esp_err_t esp_lcd_new_panel_st7796(void *h, const esp_lcd_panel_dev_config_t *c, void **out)
{
    assert(profile == 2);
    return create(h, c, out);
}
esp_err_t esp_lcd_new_panel_co5300(void *h, const esp_lcd_panel_dev_config_t *c, void **out)
{
    const co5300_vendor_config_t *v = c->vendor_config;
    assert(profile == 3 && v && v->flags.use_qspi_interface);
    for (unsigned i = 0; i < v->init_cmds_size; ++i) assert(v->init_cmds[i].cmd != 0x29);
    return create(h, c, out);
}
esp_err_t esp_lcd_panel_del(void *h)
{
    assert(h == &handle && handle && (!queued || persistent));
    if (fail_step == 1) return ESP_FAIL;
    ++deletes;
    --handle;
    return 0;
}
esp_err_t esp_lcd_panel_reset(void *h) { assert(h == &handle); return reset_error; }
esp_err_t esp_lcd_panel_init(void *h)
{
    assert(h == &handle);
    ++defaults;
    if (init_delay_ms) xiaotai_delay_ms(init_delay_ms);
    return 0;
}
esp_err_t esp_lcd_panel_set_gap(void *h, int x, int y) { assert(h && !y); ++gap_calls; gap = x; return 0; }
esp_err_t esp_lcd_panel_mirror(void *h, bool x, bool y) { assert(h && !x && y); ++mirror_calls; return 0; }
esp_err_t esp_lcd_panel_swap_xy(void *h, bool swap) { assert(h && !swap); ++swap_calls; return 0; }
esp_err_t esp_lcd_panel_invert_color(void *h, bool invert)
{
    assert(h && invert);
    ++invert_calls;
    if (invert_delay_ms) xiaotai_delay_ms(invert_delay_ms);
    return 0;
}
esp_err_t esp_lcd_panel_disp_on_off(void *h, bool on) { assert(h && !on); ++disp_calls; return 0; }
esp_err_t esp_lcd_panel_co5300_set_brightness(void *h, uint8_t v) { assert(h); brightness = v; return 0; }

esp_err_t esp_lcd_panel_io_tx_param(void *h, int command, const void *data, size_t bytes)
{
    assert(h == &io);
    if (command == -1) {
        assert(!data && !bytes);
        while (hold && queued) xiaotai_delay_ms(1);
        ++drains;
        if (drain_error) {
            int err = drain_error;
            drain_error = 0;
            return err;
        }
        if (persistent) return ESP_FAIL;
        queued = 0;
    } else {
        cmd = command;
        if (bytes) assert(bytes == 1 && *(const uint8_t *)data == 0x55);
    }
    return 0;
}

static void interrupt(void)
{
    in_interrupt = true;
    config.on_color_trans_done(&io, NULL, config.user_ctx);
    in_interrupt = false;
}

esp_err_t esp_lcd_panel_draw_bitmap(void *h, int x, int y, int end_x, int end_y, const void *data)
{
    assert(h == &handle && x == 2 && y == 0 && end_x == 4 && (end_y == 1 || end_y == 2));
    assert(!queued && !memcmp(data, loan, 4U * end_y));
    ++draws;
    queued = 1;
    pending = data;
    interrupt();
    interrupt();
    return draw_error;
}

static void complete(void *ctx)
{
    assert(ctx == &calls && !in_interrupt && (!queued || (persistent && pending != loan)));
    ++calls;
}

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    xiaotai_mem_host_clear();
    const xiaotai_spi_panel_ops_t *o = xiaotai_chip_query(XIAOTAI_CHIP_SPI)->ops;
    xiaotai_spi_panel_config_t c = {
        .struct_size = sizeof(c), .controller = 1, .hz = 40000000, .cs = 5, .dc = 6,
        .reset = UINT32_MAX, .data = {1, UINT32_MAX, UINT32_MAX, UINT32_MAX},
        .width = 4, .height = 2, .gap_x = 16, .max_bytes = 8,
        .flags = XIAOTAI_SPI_PANEL_MIRROR_Y | XIAOTAI_SPI_PANEL_INVERT,
    };
    xiaotai_spi_panel_t *p = NULL;
    uint32_t align = 17;
    new_error = ESP_ERR_NO_MEM;
    fail_step = 2;
    CHECK(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_NO_MEM && !p && align == 17);
    assert(bus && io && !handle);
    fail_step = new_error = 0;
    for (profile = 0; profile <= 3; ++profile) {
        c.profile = profile;
        if (profile == 3) {
            c.dc = UINT32_MAX;
            for (unsigned i = 1; i < 4; ++i) c.data[i] = i + 1;
            ++c.gap_x;
            CHECK(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_ARG);
            --c.gap_x;
        }
        CHECK(!o->open_panel(&c, &p, &align) && align == 1);
        reset_error = ESP_ERR_INVALID_RESPONSE;
        CHECK(o->control(p, 0, 0, 500) == XIAOTAI_ERR_INVALID_RESPONSE);
        reset_error = 0;
        CHECK(!o->control(p, 0, 0, 500));
        uint8_t val = 0x55;
        xiaotai_spi_panel_cmd_t seq[] = {{0x11, 0, 1, NULL}, {0x3a, 1, 0, &val}};
        if (profile == 0 || profile == 3) {
            CHECK(!o->init(p, seq, 2, 500));
            assert(cmd == (profile ? 0x02003a00 : 0x3a));
        } else CHECK(!o->init(p, NULL, 0, 500));
        assert(gap == 16);
        if (profile == 3) {
            CHECK(!o->control(p, XIAOTAI_SPI_PANEL_BRIGHTNESS, 37, 500) && brightness == 37);
            CHECK(!o->control(p, XIAOTAI_SPI_PANEL_SLEEP, 1, 500) && cmd == 0x02001000);
            CHECK(!o->control(p, XIAOTAI_SPI_PANEL_SLEEP, 0, 500) && cmd == 0x02001100);
            CHECK(!o->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 500));
            seq[0].delay_ms = 120;
            CHECK(o->init(p, seq, 2, 10) == XIAOTAI_ERR_TIMEOUT);
            CHECK(o->init(p, NULL, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
            CHECK(!o->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 500));
            CHECK(!o->init(p, NULL, 0, 500));
        }
        void *dev, *channel;
        CHECK(!o->binding(p, &dev, &channel) && dev == &handle && channel == &io);
        xiaotai_spi_panel_rect_t r = {2, 0, 2, 2};
        uint8_t data[9] = {0, 0xab, 0xcd};
        loan = data + 1;
        if (profile == 3) {
            r.x = 1;
            CHECK(o->submit(p, &r, loan, 8, complete, &calls) == XIAOTAI_ERR_INVALID_ARG);
            r.x = 2;
        }
        int64_t baseline = xiaotai_mem_host_outstanding();
        int result;
        /* Exercise OOM both on first allocation and while growing a strip. */
        if (profile == 0) {
            r.height = 1;
            CHECK(!o->submit(p, &r, loan, 4, complete, &calls));
            CHECK(!o->wait(p, 500, &result) && !result);
            assert(xiaotai_mem_host_outstanding() == baseline + 1);
            r.height = 2;
        }
        int initial_calls = calls;
        unsigned before = draws;
        xiaotai_mem_host_fail_nth(1);
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        CHECK(!o->wait(p, 500, &result) && result == XIAOTAI_FAIL);
        assert(!xiaotai_mem_host_fail_pending() && draws == before && !queued);
        assert(xiaotai_mem_host_outstanding() == baseline && calls == initial_calls + 1);
        hold = true;
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        result = 42;
        CHECK(o->wait(p, 5, &result) == XIAOTAI_ERR_TIMEOUT && result == 42);
        CHECK(o->cancel(p, 0) == XIAOTAI_ERR_TIMEOUT);
        CHECK(o->wait(p, 0, &result) == XIAOTAI_ERR_INVALID_STATE);
        hold = false;
        CHECK(!o->cancel(p, 500));
        uint32_t allocations = xiaotai_mem_host_allocations();
        for (int strip = 0; strip < 8; ++strip) {
            CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
            CHECK(!o->wait(p, 500, &result) && !result);
        }
        assert(xiaotai_mem_host_allocations() == allocations);
        assert(xiaotai_mem_host_outstanding() == baseline + 1);
        interrupt(); /* stale completion must not collect the next strip */
        draw_error = ESP_ERR_TIMEOUT;
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        CHECK(!o->wait(p, 500, &result) && result == XIAOTAI_ERR_TIMEOUT);
        draw_error = 0;
        drain_error = ESP_FAIL;
        drains = 0;
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        CHECK(!o->wait(p, 500, &result) && result == XIAOTAI_FAIL);
        assert(!queued && drains == 2 && calls == initial_calls + 12);
        persistent = true;
        drains = 0;
        if (profile == 0) draw_error = ESP_ERR_TIMEOUT;
        if (profile == 1) drain_error = ESP_ERR_TIMEOUT;
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        CHECK(!o->wait(p, 500, &result));
        assert(result == (profile < 2 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
        assert(drains == 4 && calls == initial_calls + 13);
        draw_error = 0;
        data[1] = 0;
        assert(queued && pending[0] == 0xab);
        const uint8_t *saved = pending;
        before = draws;
        CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
        CHECK(!o->wait(p, 500, &result) && result == XIAOTAI_FAIL);
        assert(drains == 5 && draws == before && calls == initial_calls + 14);
        assert(queued && pending == saved && pending[0] == 0xab);
        assert(xiaotai_mem_host_allocations() == allocations);
        assert(xiaotai_mem_host_outstanding() == baseline + 1);
        if (profile == 3) {
            persistent = false;
            CHECK(!o->submit(p, &r, loan, 8, complete, &calls));
            CHECK(!o->wait(p, 500, &result) && !result && !queued);
        }
        for (fail_step = 1; fail_step <= 3; ++fail_step) {
            CHECK(o->close_panel(p, 500) == (fail_step == 3 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
            CHECK(o->submit(p, &r, loan, 8, complete, &calls) == XIAOTAI_ERR_INVALID_STATE);
        }
        fail_step = 0;
        CHECK(!o->close_panel(p, 500) && !bus && !handle && !io);
        assert(xiaotai_mem_host_outstanding() == 0);
        persistent = false;
    }
    assert(defaults == 3 && deletes == 4 && io_deletes == 5 && frees == 5);
    assert(xiaotai_mem_host_outstanding() == 0);

    /* P1 regression: panel_hw_init() must return XIAOTAI_ERR_TIMEOUT whenever
     * budget is zero/already expired or expires mid-init, instead of skipping
     * panel configuration steps and returning 0 for a half-initialized panel. */
    profile = 1;
    c.profile = XIAOTAI_SPI_PANEL_ST7789;
    c.dc = 6;
    c.data[1] = c.data[2] = c.data[3] = UINT32_MAX;
    p = NULL;
    CHECK(!o->open_panel(&c, &p, &align) && p != NULL);
    CHECK(!o->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 500));

    /* 1a. Already-expired budget before esp_lcd_panel_init (count == 0). */
    bus_budget stale_b = budget_start(1);
    xiaotai_delay_ms(5);
    int def_before = defaults;
    unsigned inv_before = invert_calls;
    CHECK(panel_hw_init(p, NULL, 0, stale_b) == XIAOTAI_ERR_TIMEOUT);
    CHECK(defaults == def_before && invert_calls == inv_before);

    /* 1b. Zero-ms budget with count == 0 must not execute init or return OK. */
    unsigned disp_before = disp_calls;
    CHECK(panel_hw_init(p, NULL, 0, budget_start(0)) == XIAOTAI_ERR_TIMEOUT);
    CHECK(defaults == def_before && disp_calls == disp_before);

    /* 1c. Budget expires inside esp_lcd_panel_init -> skip config & return TIMEOUT. */
    init_delay_ms = 20;
    inv_before = invert_calls;
    unsigned swap_before = swap_calls;
    unsigned mir_before = mirror_calls;
    unsigned gap_before = gap_calls;
    disp_before = disp_calls;
    CHECK(panel_hw_init(p, NULL, 0, budget_start(5)) == XIAOTAI_ERR_TIMEOUT);
    init_delay_ms = 0;
    CHECK(defaults == def_before + 1);
    CHECK(invert_calls == inv_before && swap_calls == swap_before &&
          mirror_calls == mir_before && gap_calls == gap_before && disp_calls == disp_before);

    /* 1d. Budget expires inside invert_color -> skip swap/mirror/gap/disp & return TIMEOUT. */
    invert_delay_ms = 20;
    swap_before = swap_calls;
    mir_before = mirror_calls;
    gap_before = gap_calls;
    disp_before = disp_calls;
    CHECK(panel_hw_init(p, NULL, 0, budget_start(5)) == XIAOTAI_ERR_TIMEOUT);
    invert_delay_ms = 0;
    CHECK(swap_calls == swap_before && mirror_calls == mir_before &&
          gap_calls == gap_before && disp_calls == disp_before);

    /* 1e. Public o->init() propagates timeout and keeps panel unready until reset. */
    invert_delay_ms = 20;
    swap_before = swap_calls;
    CHECK(o->init(p, NULL, 0, 5) == XIAOTAI_ERR_TIMEOUT);
    invert_delay_ms = 0;
    CHECK(swap_calls == swap_before);
    CHECK(o->init(p, NULL, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!o->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 500));
    CHECK(!o->init(p, NULL, 0, 500));
    CHECK(!o->close_panel(p, 500) && !bus && !handle && !io);
    assert(xiaotai_mem_host_outstanding() == 0);
    return 0;
}
