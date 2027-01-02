// SPDX-License-Identifier: MIT
/* MIPI-DSI and LDO, with and without display capabilities. */
#undef NDEBUG
#include <assert.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_idf.h"
#include "bus_internal.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "cache_internal.h"
#include "xiaotai_os_host.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/os.h"

static pthread_mutex_t s_reg_lock = PTHREAD_MUTEX_INITIALIZER;
int bus_registry_lock(void) { return pthread_mutex_lock(&s_reg_lock) == 0 ? XIAOTAI_OK : XIAOTAI_FAIL; }
void bus_registry_unlock(void) { (void)pthread_mutex_unlock(&s_reg_lock); }

/* Other capabilities in the registry. */
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};
const xiaotai_pwm_config_ops_t bus_pwm = {0};
const xiaotai_i2c_ops_t bus_i2c = {0};
const xiaotai_spi_ops_t bus_spi = {0};

/* ----------------------------------------------------- mock IDF DSI + LDO */

static struct {
    int ldo_live;
    int ldo_acquires;
    int ldo_releases;
    int last_ldo_chan;
    int last_ldo_mv;
    esp_err_t ldo_acquire_err;
    esp_err_t ldo_release_err;

    int bus_live;
    int last_lanes;
    float last_lane_mbps;
    esp_err_t new_bus_err;
    esp_err_t del_bus_err;

    int io_live;
    unsigned dcs_calls;
    uint8_t last_cmd;
    uint8_t last_params[32];
    size_t last_param_len;
    esp_err_t new_io_err;
    esp_err_t tx_param_err;
    esp_err_t del_io_err;

    int dpi_live;
    uint32_t last_h, last_v;
    uint8_t last_fbs;
    bool dma2d_enabled;
    unsigned disable_dma2d_calls;
    bool panel_inited;
    esp_lcd_dpi_panel_color_trans_done_cb_t done_cb;
    void *done_ctx;
    bool fire_done_on_draw;
    unsigned draw_calls;
    int last_x0, last_y0, last_x1, last_y1;
    const void *last_color_data;
    uint16_t captured_pixels[64];
    esp_err_t new_dpi_err;
    esp_err_t reg_cb_err;
    esp_err_t dma2d_err;
    esp_err_t disable_dma2d_err;
    esp_err_t panel_init_err;
    esp_err_t draw_err;
    esp_err_t del_dpi_err;
    unsigned log_errors;
    int current_core;
    pthread_t dpi_open_thread;
    atomic_bool hold_in_draw;
    atomic_bool in_draw;
    atomic_bool hold_in_panel_del;
    atomic_bool in_panel_del;
    atomic_int panel_del_calls;
} s_dsi_mock;

static atomic_bool stall_open;
static _Thread_local bool in_isr;
TickType_t xTaskGetTickCount(void)
{
    assert(!in_isr);
    return (TickType_t)(xiaotai_time_us() / 1000);
}

TickType_t xTaskGetTickCountFromISR(void)
{
    assert(in_isr);
    return (TickType_t)(xiaotai_time_us() / 1000);
}
BaseType_t xPortInIsrContext(void) { return in_isr; }

BaseType_t xPortGetCoreID(void)
{
    return s_dsi_mock.current_core;
}

void dsi_test_record_log_error(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
    ++s_dsi_mock.log_errors;
}

static char warning[256];
static unsigned warnings;
void dsi_test_record_warning(const char *tag, const char *fmt, ...)
{
    assert(!strcmp(tag, "xiaotai_dsi"));
    ++warnings;
    va_list args;
    va_start(args, fmt);
    vsnprintf(warning, sizeof(warning), fmt, args);
    va_end(args);
}

static int s_ldo_token, s_bus_token, s_io_token, s_dpi_token;
static _Alignas(128) uint16_t fb[800 * 480];
static size_t sync_bytes, sync_calls, invalidations;
static bool fail_sync;
static size_t invalidated_begin, invalidated_size;
static int64_t now;

esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t count, void **out, ...)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token && count == 1);
    *out = fb;
    return ESP_OK;
}

static xiaotai_err_t clean_lines(const void *addr, uint32_t size)
{
    assert((uintptr_t)addr >= (uintptr_t)fb && (uintptr_t)addr + size <= (uintptr_t)fb + sizeof(fb));
    assert(size && !(((uintptr_t)addr | size) & 127));
    sync_bytes += size;
    ++sync_calls;
    return fail_sync ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t invalidate_lines(void *addr, uint32_t size)
{
    invalidated_begin = (uintptr_t)addr - (uintptr_t)fb;
    invalidated_size = size;
    ++invalidations;
    return clean_lines(addr, size);
}

const xiaotai_chip_cap_t *bus_cache_query(void)
{
    static const xiaotai_cache_ops_t ops = {clean_lines, invalidate_lines};
    static const xiaotai_chip_cap_t cap = CACHE_CAP(128, ops);
    return &cap;
}

#ifndef XIAOTAI_TEST_NO_MIPI_DSI
int64_t __real_xiaotai_time_us(void);
static int64_t test_time_us(void) { return now ? now : __real_xiaotai_time_us(); }
int64_t __wrap_xiaotai_time_us(void)
{
    assert(!in_isr);
    return test_time_us();
}
#if defined(CONFIG_ESP_TIMER_IN_IRAM) && CONFIG_ESP_TIMER_IN_IRAM
int64_t esp_timer_get_time(void) { return test_time_us(); }
#endif
#endif

esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out_handle)
{
    assert(config && out_handle);
    s_dsi_mock.last_ldo_chan = config->chan_id;
    s_dsi_mock.last_ldo_mv = config->voltage_mv;
    if (s_dsi_mock.ldo_acquire_err != ESP_OK) return s_dsi_mock.ldo_acquire_err;
    ++s_dsi_mock.ldo_acquires;
    ++s_dsi_mock.ldo_live;
    *out_handle = (esp_ldo_channel_handle_t)&s_ldo_token;
    return ESP_OK;
}

esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan)
{
    assert(chan == (esp_ldo_channel_handle_t)&s_ldo_token && s_dsi_mock.ldo_live > 0);
    if (s_dsi_mock.ldo_release_err != ESP_OK) return s_dsi_mock.ldo_release_err;
    --s_dsi_mock.ldo_live;
    ++s_dsi_mock.ldo_releases;
    return ESP_OK;
}

esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *bus_config, esp_lcd_dsi_bus_handle_t *ret_bus)
{
    assert(bus_config && ret_bus);
    s_dsi_mock.last_lanes = bus_config->num_data_lanes;
    s_dsi_mock.last_lane_mbps = bus_config->lane_bit_rate_mbps;
    if (s_dsi_mock.new_bus_err != ESP_OK) return s_dsi_mock.new_bus_err;
    ++s_dsi_mock.bus_live;
    *ret_bus = (esp_lcd_dsi_bus_handle_t)&s_bus_token;
    return ESP_OK;
}

esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && s_dsi_mock.bus_live > 0);
    if (s_dsi_mock.del_bus_err != ESP_OK) return s_dsi_mock.del_bus_err;
    --s_dsi_mock.bus_live;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *io_config,
                                   esp_lcd_panel_io_handle_t *ret_io)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && io_config && ret_io);
    assert(io_config->lcd_cmd_bits == 8 && io_config->lcd_param_bits == 8);
    if (s_dsi_mock.new_io_err != ESP_OK) return s_dsi_mock.new_io_err;
    ++s_dsi_mock.io_live;
    *ret_io = (esp_lcd_panel_io_handle_t)&s_io_token;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int lcd_cmd, const void *param, size_t param_size)
{
    assert(io == (esp_lcd_panel_io_handle_t)&s_io_token && s_dsi_mock.io_live == 1);
    ++s_dsi_mock.dcs_calls;
    s_dsi_mock.last_cmd = (uint8_t)lcd_cmd;
    s_dsi_mock.last_param_len = param_size;
    if (param_size > 0 && param_size <= sizeof(s_dsi_mock.last_params)) {
        assert(param != NULL);
        memcpy(s_dsi_mock.last_params, param, param_size);
    }
    return s_dsi_mock.tx_param_err;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    assert(io == (esp_lcd_panel_io_handle_t)&s_io_token && s_dsi_mock.io_live > 0);
    if (s_dsi_mock.del_io_err != ESP_OK) return s_dsi_mock.del_io_err;
    --s_dsi_mock.io_live;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_dpi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dpi_panel_config_t *panel_config,
                                esp_lcd_panel_handle_t *ret_panel)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && panel_config && ret_panel);
    while (atomic_load(&stall_open)) {
        xiaotai_os_host_advance_us(2100000);
        xiaotai_delay_ms(1);
    }
    s_dsi_mock.dpi_open_thread = pthread_self();
    s_dsi_mock.last_h = panel_config->video_timing.h_size;
    s_dsi_mock.last_v = panel_config->video_timing.v_size;
    s_dsi_mock.last_fbs = panel_config->num_fbs;
    if (s_dsi_mock.new_dpi_err != ESP_OK) return s_dsi_mock.new_dpi_err;
    ++s_dsi_mock.dpi_live;
    *ret_panel = (esp_lcd_panel_handle_t)&s_dpi_token;
    return ESP_OK;
}

#if defined(__ELF__) && (defined(__GNUC__) || defined(__clang__))
extern const char __start_xiaotai_test_iram[];
extern const char __stop_xiaotai_test_iram[];

/* Keeps section xiaotai_test_iram present even if a regression strips IRAM_ATTR. */
static void IRAM_ATTR __attribute__((used)) test_iram_anchor(void) {}
#endif

esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t dpi_panel,
                                                     const esp_lcd_dpi_panel_event_callbacks_t *cbs,
                                                     void *user_ctx)
{
    assert(dpi_panel == (esp_lcd_panel_handle_t)&s_dpi_token && cbs);
    if (s_dsi_mock.reg_cb_err != ESP_OK) return s_dsi_mock.reg_cb_err;
#if defined(__ELF__) && (defined(__GNUC__) || defined(__clang__))
    if (cbs->on_color_trans_done) {
        const uintptr_t fn = (uintptr_t)cbs->on_color_trans_done;
        const uintptr_t lo = (uintptr_t)__start_xiaotai_test_iram;
        const uintptr_t hi = (uintptr_t)__stop_xiaotai_test_iram;
        if (fn < lo || fn >= hi) return ESP_ERR_INVALID_STATE;
    }
#endif
    s_dsi_mock.done_cb = cbs->on_color_trans_done;
    s_dsi_mock.done_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t esp_lcd_dpi_panel_enable_dma2d(esp_lcd_panel_handle_t dpi_panel)
{
    assert(dpi_panel == (esp_lcd_panel_handle_t)&s_dpi_token);
    if (s_dsi_mock.dma2d_err != ESP_OK) return s_dsi_mock.dma2d_err;
    s_dsi_mock.dma2d_enabled = true;
    return ESP_OK;
}

esp_err_t esp_lcd_dpi_panel_disable_dma2d(esp_lcd_panel_handle_t dpi_panel)
{
    assert(dpi_panel == (esp_lcd_panel_handle_t)&s_dpi_token && s_dsi_mock.dma2d_enabled);
    ++s_dsi_mock.disable_dma2d_calls;
    if (s_dsi_mock.disable_dma2d_err != ESP_OK) return s_dsi_mock.disable_dma2d_err;
    s_dsi_mock.dma2d_enabled = false;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token);
    if (s_dsi_mock.panel_init_err != ESP_OK) return s_dsi_mock.panel_init_err;
    s_dsi_mock.panel_inited = true;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start, int y_start,
                                    int x_end, int y_end, const void *color_data)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token && s_dsi_mock.dpi_live == 1 && color_data);
    if (now) now += 2750;
    ++s_dsi_mock.draw_calls;
    s_dsi_mock.last_x0 = x_start;
    s_dsi_mock.last_y0 = y_start;
    s_dsi_mock.last_x1 = x_end;
    s_dsi_mock.last_y1 = y_end;
    s_dsi_mock.last_color_data = color_data;
    if (atomic_load_explicit(&s_dsi_mock.hold_in_draw, memory_order_acquire)) {
        atomic_store_explicit(&s_dsi_mock.in_draw, true, memory_order_release);
        while (atomic_load_explicit(&s_dsi_mock.hold_in_draw, memory_order_acquire)) {
            xiaotai_delay_ms(1);
        }
        atomic_store_explicit(&s_dsi_mock.in_draw, false, memory_order_release);
    }
    assert(s_dsi_mock.dpi_live == 1);
    const size_t pixels = (size_t)(x_end - x_start) * (size_t)(y_end - y_start);
    if (pixels <= 64u) memcpy(s_dsi_mock.captured_pixels, color_data, pixels * sizeof(uint16_t));
    if (s_dsi_mock.draw_err != ESP_OK) return s_dsi_mock.draw_err;
    if (s_dsi_mock.fire_done_on_draw && s_dsi_mock.done_cb) {
        esp_lcd_dpi_panel_event_data_t ev = {0};
        s_dsi_mock.done_cb(panel, &ev, s_dsi_mock.done_ctx);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token && s_dsi_mock.dpi_live > 0);
    /* Mirror real ESP-IDF v6.1.1 esp_lcd_panel_dpi.c:371-374: deleting a DPI
     * panel while DMA2D is still enabled is rejected with ESP_ERR_INVALID_STATE. */
    if (s_dsi_mock.dma2d_enabled) return ESP_ERR_INVALID_STATE;
    if (s_dsi_mock.del_dpi_err != ESP_OK) return s_dsi_mock.del_dpi_err;
    if (atomic_load_explicit(&s_dsi_mock.hold_in_panel_del, memory_order_acquire)) {
        atomic_store_explicit(&s_dsi_mock.in_panel_del, true, memory_order_release);
        while (atomic_load_explicit(&s_dsi_mock.hold_in_panel_del, memory_order_acquire)) {
            xiaotai_delay_ms(1);
        }
        atomic_store_explicit(&s_dsi_mock.in_panel_del, false, memory_order_release);
    }
    assert(s_dsi_mock.dpi_live == 1);
    atomic_fetch_add_explicit(&s_dsi_mock.panel_del_calls, 1, memory_order_acq_rel);
    --s_dsi_mock.dpi_live;
    s_dsi_mock.panel_inited = false;
    s_dsi_mock.done_cb = NULL;
    return ESP_OK;
}

#ifndef XIAOTAI_TEST_NO_MIPI_DSI
typedef struct {
    const uint16_t *pixels;
    size_t count;
    uint16_t expected_first;
    xiaotai_signal_t release_gate;
    bool verified;
} delayed_dma_ctx_t;

static void fire_dma_done(void)
{
    esp_lcd_dpi_panel_event_data_t ev = {0};
    assert(s_dsi_mock.done_cb != NULL);
    in_isr = true;
    s_dsi_mock.done_cb((esp_lcd_panel_handle_t)&s_dpi_token, &ev, s_dsi_mock.done_ctx);
    in_isr = false;
}

static void *delayed_dma_worker(void *arg)
{
    delayed_dma_ctx_t *ctx = (delayed_dma_ctx_t *)arg;
    assert(xiaotai_signal_take(&ctx->release_gate, XIAOTAI_WAIT_FOREVER));
    /* Simulate hardware DMA reading borrowed caller pixels right before firing
     * on_color_trans_done; ASan catches any premature caller free/overwrite. */
    bool ok = (ctx->pixels[0] == ctx->expected_first);
    for (size_t i = 0; i < ctx->count; ++i) {
        if (ctx->pixels[i] == 0xCCCCu) ok = false;
    }
    ctx->verified = ok;
    fire_dma_done();
    return NULL;
}

typedef struct {
    const xiaotai_display_ops_t *disp;
    xiaotai_stream_t *stream;
    const uint8_t *pixels;
    const xiaotai_buffer_t *buf;
    xiaotai_job_t *job;
    xiaotai_err_t err;
    xiaotai_err_t wait_res;
    uint32_t wait_prod;
} concurrent_disp_ctx_t;

static void *submit_worker(void *arg)
{
    concurrent_disp_ctx_t *c = (concurrent_disp_ctx_t *)arg;
    c->err = c->disp->submit(c->stream, c->pixels, c->buf, NULL, NULL, 0, &c->job);
    return NULL;
}

static void *close_worker(void *arg)
{
    concurrent_disp_ctx_t *c = (concurrent_disp_ctx_t *)arg;
    c->err = c->disp->close(c->stream, 100);
    return NULL;
}

static void *wait_worker(void *arg)
{
    concurrent_disp_ctx_t *c = (concurrent_disp_ctx_t *)arg;
    c->err = c->disp->wait(c->job, 5000, &c->wait_res, &c->wait_prod);
    return NULL;
}

static void test_dsi_concurrent_disp_lifecycle(const xiaotai_dsi_ops_t *dsi,
                                               const xiaotai_display_ops_t *disp,
                                               const xiaotai_stream_config_t *scfg)
{
    xiaotai_dsi_t *h = NULL;
    xiaotai_stream_t *stream = NULL;
    uint32_t align = 0;
    uint16_t pixels[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    xiaotai_buffer_t buf = {
        .struct_size = sizeof(buf), .capacity = sizeof(pixels), .bytes = sizeof(pixels),
        .stride = 4, .x = 10, .y = 20, .width = 2, .height = 2,
    };

    assert(dsi->open(0, &h) == XIAOTAI_OK && h != NULL);

    /* Case 1: Concurrent disp_close() while disp_submit() is mid-draw_bitmap()
     * MUST return BUSY without tearing down dpi_panel or done_sem (no UAF). */
    s_dsi_mock.fire_done_on_draw = true;
    assert(disp->open(scfg, &stream, &align) == XIAOTAI_OK && stream != NULL);
    atomic_store(&s_dsi_mock.hold_in_draw, true);
    atomic_store(&s_dsi_mock.in_draw, false);
    concurrent_disp_ctx_t sub = {.disp = disp, .stream = stream,
                                 .pixels = (const uint8_t *)pixels, .buf = &buf};
    pthread_t th;
    assert(pthread_create(&th, NULL, submit_worker, &sub) == 0);
    while (!atomic_load_explicit(&s_dsi_mock.in_draw, memory_order_acquire)) xiaotai_delay_ms(1);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_BUSY);
    assert(s_dsi_mock.dpi_live == 1 && s_dsi_mock.dma2d_enabled);
    atomic_store_explicit(&s_dsi_mock.hold_in_draw, false, memory_order_release);
    assert(pthread_join(th, NULL) == 0);
    assert(sub.err == XIAOTAI_OK && sub.job != NULL);
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 99;
    assert(disp->wait(sub.job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);
    /* Close stopped admission per stream contract; retry close now succeeds. */
    xiaotai_job_t *after_job = NULL;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &after_job) ==
           XIAOTAI_ERR_INVALID_STATE);
    assert(disp->close(stream, 100) == XIAOTAI_OK && s_dsi_mock.dpi_live == 0);

    /* Case 2: Concurrent disp_close() vs disp_close() MUST serialize teardown so
     * esp_lcd_panel_del() / vSemaphoreDelete() is called exactly once (no double-free). */
    assert(disp->open(scfg, &stream, &align) == XIAOTAI_OK && stream != NULL);
    atomic_store(&s_dsi_mock.panel_del_calls, 0);
    atomic_store(&s_dsi_mock.hold_in_panel_del, true);
    atomic_store(&s_dsi_mock.in_panel_del, false);
    concurrent_disp_ctx_t cls = {.disp = disp, .stream = stream};
    assert(pthread_create(&th, NULL, close_worker, &cls) == 0);
    while (!atomic_load_explicit(&s_dsi_mock.in_panel_del, memory_order_acquire)) xiaotai_delay_ms(1);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_BUSY);
    atomic_store_explicit(&s_dsi_mock.hold_in_panel_del, false, memory_order_release);
    assert(pthread_join(th, NULL) == 0);
    assert(cls.err == XIAOTAI_OK);
    assert(atomic_load(&s_dsi_mock.panel_del_calls) == 1 && s_dsi_mock.dpi_live == 0);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_INVALID_STATE);

    /* Case 3: disp_wait() blocked on done_sem MUST NOT hold slot->lock so
     * concurrent disp_close() returns BUSY immediately (no deadlock, no UAF),
     * and concurrent second disp_wait() returns BUSY cleanly. */
    s_dsi_mock.fire_done_on_draw = false;
    assert(disp->open(scfg, &stream, &align) == XIAOTAI_OK && stream != NULL);
    xiaotai_job_t *job = NULL;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    concurrent_disp_ctx_t wctx = {.disp = disp, .stream = stream, .job = job,
                                  .wait_res = XIAOTAI_FAIL, .wait_prod = 99};
    assert(pthread_create(&th, NULL, wait_worker, &wctx) == 0);
    xiaotai_delay_ms(15);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_BUSY);
    xiaotai_err_t res2 = XIAOTAI_FAIL;
    uint32_t prod2 = 77;
    assert(disp->wait(job, 5, &res2, &prod2) == XIAOTAI_ERR_BUSY);
    fire_dma_done();
    assert(pthread_join(th, NULL) == 0);
    assert(wctx.err == XIAOTAI_OK && wctx.wait_res == XIAOTAI_OK && wctx.wait_prod == 0);
    assert(disp->close(stream, 100) == XIAOTAI_OK && s_dsi_mock.dpi_live == 0);

    /* Case 4: Repeated submit/close race stress under ASan/UBSan. */
    s_dsi_mock.fire_done_on_draw = true;
    for (int iter = 0; iter < 50; ++iter) {
        assert(disp->open(scfg, &stream, &align) == XIAOTAI_OK && stream != NULL);
        concurrent_disp_ctx_t s2 = {.disp = disp, .stream = stream,
                                    .pixels = (const uint8_t *)pixels, .buf = &buf};
        concurrent_disp_ctx_t c2 = {.disp = disp, .stream = stream};
        pthread_t ts, tc;
        assert(pthread_create(&ts, NULL, submit_worker, &s2) == 0);
        assert(pthread_create(&tc, NULL, close_worker, &c2) == 0);
        assert(pthread_join(ts, NULL) == 0);
        assert(pthread_join(tc, NULL) == 0);
        if (s2.err == XIAOTAI_OK) {
            assert(c2.err == XIAOTAI_ERR_BUSY && s2.job != NULL);
            assert(disp->wait(s2.job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
            assert(disp->close(stream, 100) == XIAOTAI_OK);
        } else {
            assert(s2.err == XIAOTAI_ERR_INVALID_STATE && c2.err == XIAOTAI_OK);
        }
        assert(s_dsi_mock.dpi_live == 0);
    }

    assert(dsi->close(h) == XIAOTAI_OK);
    assert(s_dsi_mock.io_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.ldo_live == 0);
}

static void check_vertical_bands(const xiaotai_display_ops_t *disp, xiaotai_stream_t *stream)
{
    static uint16_t pixels[76 * 654];
    const unsigned draws = s_dsi_mock.draw_calls;
    const unsigned widths[] = {76, 76, 76, 76, 76, 74, 26};
    size_t expected = 0;
    memset(fb, 0xab, sizeof(fb));
    xiaotai_job_t *job;
    xiaotai_err_t result;
    uint32_t produced;
    xiaotai_buffer_t b = {.struct_size = sizeof(b), .height = 654, .y = 73};
    for (unsigned i = 0; i < 7; ++i) {
        b.width = widths[i];
        b.stride = b.width * 2;
        b.bytes = b.capacity = b.stride * b.height;
        for (unsigned y = 0; y < b.height; ++y) {
            const size_t off = ((b.y + y) * 480 + b.x) * 2;
            expected += ((off + b.stride + 127) & ~(size_t)127) - (off & ~(size_t)127);
            for (unsigned x = 0; x < b.width; ++x)
                pixels[y * b.width + x] = (uint16_t)((y + b.y) * 480 + b.x + x);
        }
        assert(disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &job) == XIAOTAI_OK);
        assert(disp->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
        b.x += b.width;
    }
    assert(s_dsi_mock.draw_calls == draws && sync_calls == 7 * 654 && sync_bytes == expected);
    assert(sync_bytes < 7 * 653 * 960 / 3);
    for (unsigned i = 0; i < 480 * 800; ++i)
        assert(fb[i] == (i / 480 >= 73 && i / 480 < 727 ? (uint16_t)i : 0xabab));
    /* Interleave an IDF draw. No CPU writes may overlap the loan, and
     * speculative reads are discarded once on return to narrow bands. */
    b.x = 0;
    xiaotai_buffer_t patch = b;
    patch.height = 1;
    patch.bytes = patch.capacity = patch.stride;
    s_dsi_mock.fire_done_on_draw = false;
    assert(disp->submit(stream, (uint8_t *)pixels, &patch, NULL, NULL, 0, &job) == XIAOTAI_OK);
    xiaotai_job_t *other = NULL;
    assert(disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &other) == XIAOTAI_ERR_BUSY);
    assert(!invalidations && sync_bytes == expected);
    fire_dma_done();
    assert(disp->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    s_dsi_mock.fire_done_on_draw = true;
    for (unsigned i = 0; i < 2; ++i) {
        assert(disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &job) == XIAOTAI_OK);
        assert(disp->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
        assert(invalidations == 1);
    }
    /* Four packed quarter-width bands must issue four draws, with one
     * invalidate of their union when we next touch the framebuffer on CPU. */
    static uint16_t quarter[121 * 800];
    const unsigned heights[] = {654, 640, 800};
    for (unsigned i = 0; i < 3; ++i) {
        const size_t before = sync_calls, inv = invalidations;
        const unsigned start = s_dsi_mock.draw_calls;
        xiaotai_buffer_t q = {.struct_size = sizeof(q), .width = 120, .height = heights[i],
                              .stride = 240, .y = (800 - heights[i]) / 2};
        q.capacity = q.bytes = q.stride * q.height;
        for (unsigned col = 0; col < 4; ++col) {
            q.x = col * 120;
            assert(!disp->submit(stream, (uint8_t *)quarter, &q, NULL, NULL, 0, &job));
            assert(!disp->wait(job, 0, &result, &produced) && !result);
            assert(s_dsi_mock.draw_calls == start + col + 1 && sync_calls == before);
            assert(s_dsi_mock.last_y1 == (int)(q.y + q.height) && s_dsi_mock.last_x1 == (int)q.x + 120);
        }
        q.stride += 2;
        q.capacity = q.bytes = q.stride * q.height;
        assert(!disp->submit(stream, (uint8_t *)quarter, &q, NULL, NULL, 0, &job));
        assert(!disp->wait(job, 0, &result, &produced) && !result);
        assert(invalidations == inv + 1 && sync_calls == before + 1 + q.height);
        assert(invalidated_begin == (q.y * 960U & ~127U));
        assert(invalidated_begin + invalidated_size == (((q.y + q.height) * 960U + 127U) & ~127U));
        assert(s_dsi_mock.draw_calls == start + 4);
    }
    /* One packed video job, followed by a narrow CPU band. */
    static _Alignas(128) uint16_t video[480 * 640];
    const xiaotai_buffer_t v = {.struct_size = sizeof(v), .width = 480, .height = 640,
                                 .y = 80, .stride = 960, .capacity = sizeof(video), .bytes = sizeof(video)};
    const unsigned start = s_dsi_mock.draw_calls;
    assert(!disp->submit(stream, (uint8_t *)video, &v, NULL, NULL, 0, &job));
    assert(!disp->wait(job, 1000, &result, &produced) && !result);
    assert(s_dsi_mock.draw_calls == start + 1 && s_dsi_mock.last_color_data == video);
    assert(s_dsi_mock.last_y0 == 80 && s_dsi_mock.last_y1 == 720 && s_dsi_mock.last_x1 == 480);
    assert(!disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &job));
    assert(!disp->wait(job, 0, &result, &produced) && !result);
    assert(invalidated_begin == 80 * 960 && invalidated_size == sizeof(video));
    fail_sync = true;
    assert(disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_FAIL);
    fail_sync = false;
    assert(disp->submit(stream, (uint8_t *)pixels, &b, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    assert(s_dsi_mock.draw_calls == draws + 12 + 1 + 2); /* recovery via IDF */
}

static void test_dsi_and_ldo3(void)
{
    memset(&s_dsi_mock, 0, sizeof(s_dsi_mock));
    s_dsi_mock.fire_done_on_draw = true;

    const xiaotai_chip_cap_t *dsi_cap = xiaotai_chip_query(XIAOTAI_CHIP_DSI);
    const xiaotai_chip_cap_t *disp_cap = xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY);
    assert(dsi_cap && dsi_cap->id == XIAOTAI_CHIP_DSI && dsi_cap->major == 1 && dsi_cap->limit >= 16);
    assert(disp_cap && disp_cap->id == XIAOTAI_CHIP_DISPLAY && disp_cap->major == 1);
    assert((disp_cap->features & (XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION)) ==
           (XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION));

    const xiaotai_dsi_ops_t *dsi = (const xiaotai_dsi_ops_t *)dsi_cap->ops;
    const xiaotai_display_ops_t *disp = (const xiaotai_display_ops_t *)disp_cap->ops;
    assert(dsi && dsi->open && dsi->write_dcs && dsi->close);
    assert(disp && disp->open && disp->submit && disp->wait && disp->cancel && disp->close);

    /* Unrouted endpoint fails cleanly */
    xiaotai_dsi_t *h = (xiaotai_dsi_t *)0x1234;
    assert(dsi->open(0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->open(0, &h) == XIAOTAI_ERR_NOT_FOUND && h == (xiaotai_dsi_t *)0x1234);

    /* Invalid routes rejected */
    bus_dsi_route_t route = {
        .bus_id = 0, .lanes = 2, .lane_mbps = 500, .ldo_channel = 3, .ldo_mv = 2500,
        .pixel_clock_hz = 30000000, .h_size = 480, .v_size = 800,
        .hsync = 12, .hbp = 42, .hfp = 42, .vsync = 8, .vbp = 2, .vfp = 60, .buffers = 2,
    };
    route.lanes = 3;
    assert(bus_route_dsi(0, &route) == XIAOTAI_ERR_INVALID_ARG);
    route.lanes = 2;
    route.ldo_mv = 0; /* ldo_channel set without voltage */
    assert(bus_route_dsi(0, &route) == XIAOTAI_ERR_INVALID_ARG);
    route.ldo_mv = 2500;
    assert(bus_route_dsi(0, &route) == XIAOTAI_OK);

    /* Rollback on partial failure: LDO3 must NEVER leak if new_dsi_bus or new_panel_io_dbi fails */
    s_dsi_mock.new_bus_err = ESP_ERR_NO_MEM;
    h = (xiaotai_dsi_t *)0x5678;
    assert(dsi->open(0, &h) == XIAOTAI_ERR_NO_MEM && h == (xiaotai_dsi_t *)0x5678);
    assert(s_dsi_mock.ldo_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.io_live == 0);
    s_dsi_mock.new_bus_err = ESP_OK;

    s_dsi_mock.new_io_err = ESP_FAIL;
    assert(dsi->open(0, &h) == XIAOTAI_FAIL && h == (xiaotai_dsi_t *)0x5678);
    assert(s_dsi_mock.ldo_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.io_live == 0);
    s_dsi_mock.new_io_err = ESP_OK;

    /* Normal open acquires LDO3 2500 mV + 2-lane 500 Mbps DSI bus + DBI IO */
    assert(dsi->open(0, &h) == XIAOTAI_OK && h != NULL);
    assert(s_dsi_mock.ldo_live == 1 && s_dsi_mock.last_ldo_chan == 3 && s_dsi_mock.last_ldo_mv == 2500);
    assert(s_dsi_mock.bus_live == 1 && s_dsi_mock.last_lanes == 2 && s_dsi_mock.last_lane_mbps == 500.0f);
    assert(s_dsi_mock.io_live == 1);

    /* Second open returns BUSY and leaves output untouched */
    xiaotai_dsi_t *dup = (xiaotai_dsi_t *)0x9999;
    assert(dsi->open(0, &dup) == XIAOTAI_ERR_BUSY && dup == (xiaotai_dsi_t *)0x9999);

    /* DCS command validation & transmission */
    const uint8_t params[] = {0x77, 0x01, 0x00, 0x00, 0x13};
    assert(dsi->write_dcs(NULL, 0x11, NULL, 0, 100) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->write_dcs(h, 0xFF, NULL, 5, 100) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->write_dcs(h, 0xFF, params, dsi_cap->limit + 1u, 100) == XIAOTAI_ERR_INVALID_SIZE);
    assert(dsi->write_dcs(h, 0xFF, params, sizeof(params), 100) == XIAOTAI_OK);
    assert(s_dsi_mock.last_cmd == 0xFF && s_dsi_mock.last_param_len == 5 &&
           memcmp(s_dsi_mock.last_params, params, 5) == 0);
    assert(dsi->write_dcs(h, 0x11, NULL, 0, 100) == XIAOTAI_OK);
    assert(s_dsi_mock.last_cmd == 0x11 && s_dsi_mock.last_param_len == 0);

    /* P1 regression: disp_open() rollback after enable_dma2d() MUST call
     * esp_lcd_dpi_panel_disable_dma2d() before esp_lcd_panel_del(), otherwise
     * ESP-IDF v6.1.1 rejects panel_del and leaks the panel/DSI/LDO3. */
    xiaotai_stream_config_t scfg = {
        .struct_size = sizeof(scfg), .endpoint = 0, .mode = XIAOTAI_DISPLAY_REGION,
        .format = XIAOTAI_FORMAT_RGB565LE, .width = 480, .height = 800,
    };
    xiaotai_stream_t *stream = NULL;
    uint32_t align = 0;
    s_dsi_mock.panel_init_err = ESP_FAIL;
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_FAIL && stream == NULL);
    assert(s_dsi_mock.disable_dma2d_calls == 1 && !s_dsi_mock.dma2d_enabled && s_dsi_mock.dpi_live == 0);
    s_dsi_mock.panel_init_err = ESP_OK;

    /* Normal open DPI display stream bound to same endpoint */
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_OK && stream != NULL && align == 4u);
    assert(s_dsi_mock.dpi_live == 1 && s_dsi_mock.last_h == 480 && s_dsi_mock.last_v == 800 &&
           s_dsi_mock.last_fbs == 2 && s_dsi_mock.dma2d_enabled && s_dsi_mock.panel_inited);

    check_vertical_bands(disp, stream);

    /* DSI control cannot close while display stream is scanning */
    assert(dsi->close(h) == XIAOTAI_ERR_BUSY);

    /* P1 regression: stride==0, stride<row_bytes, and bytes/capacity overflow rejections */
    uint16_t pixels[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    xiaotai_job_t *job = NULL;
    xiaotai_buffer_t bad = {
        .struct_size = sizeof(bad), .capacity = sizeof(pixels), .bytes = sizeof(pixels),
        .stride = 0, .x = 0, .y = 0, .width = 2, .height = 2,
    };
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_ARG);
    bad.stride = 2;
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_ARG);
    bad.stride = UINT32_MAX;
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    bad.stride = (1280u * 800u * 2u) / 2u + 1u;
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    bad.stride = 4;
    bad.bytes = 6; /* != stride * height */
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    bad.bytes = 12;
    bad.capacity = 12; /* > expected_bytes */
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    bad.bytes = sizeof(pixels);
    bad.capacity = 4; /* bytes > capacity */
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    bad.capacity = 1280u * 800u * 2u + 2u; /* capacity > DSI_DISPLAY_MAX_BYTES */
    assert(disp->submit(stream, (const uint8_t *)pixels, &bad, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);

    /* Submit REGION rectangle & wait */
    xiaotai_buffer_t buf = {
        .struct_size = sizeof(buf), .capacity = sizeof(pixels), .bytes = sizeof(pixels),
        .stride = 4, .x = 10, .y = 20, .width = 2, .height = 2,
    };
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(s_dsi_mock.last_x0 == 10 && s_dsi_mock.last_y0 == 20 && s_dsi_mock.last_x1 == 12 && s_dsi_mock.last_y1 == 22);
    assert(memcmp(s_dsi_mock.captured_pixels, pixels, sizeof(pixels)) == 0);
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 99;
    assert(disp->wait(job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);

    /* Strided submit (zero heap allocation, row-by-row copy) and cancel path */
    uint16_t strided[8] = {0x1111, 0x2222, 0xDEAD, 0xBEEF, 0x3333, 0x4444, 0xDEAD, 0xBEEF};
    xiaotai_buffer_t sbuf = {
        .struct_size = sizeof(sbuf), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .stride = 8, .x = 4, .y = 6, .width = 2, .height = 2,
    };
    assert(disp->submit(stream, (const uint8_t *)strided, &sbuf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(disp->cancel(job, 100) == XIAOTAI_OK);

    /* ISR arrives at 3.25 ms, task resumes at 48.50 ms. Subtract before rounding. */
    unsigned before = warnings;
    s_dsi_mock.fire_done_on_draw = false;
    now = 1000000;
    for (unsigned i = 1; i <= 64; ++i) {
        assert(disp->submit(stream, (uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK);
        now += 500;
        fire_dma_done();
        now += 45250;
        assert(disp->wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
        assert(warnings == before + (i == 64 ? 2 : 1));
#if defined(CONFIG_ESP_TIMER_IN_IRAM) && CONFIG_ESP_TIMER_IN_IRAM
        assert(strstr(warning, "dsi_submit_ms=2 dsi_done_ms=3 wait_ms=45"));
#else
        assert(strstr(warning, "dsi_submit_ms=2 dsi_done_ms=-1 wait_ms=45"));
#endif
    }
    now = 0;

    /* P0 regression 1: delayed DMA callback timeout MUST keep job active and
     * refuse to release borrowed pixels until on_color_trans_done arrives. */
    s_dsi_mock.fire_done_on_draw = false;
    uint16_t *heap_pixels = (uint16_t *)malloc(sizeof(pixels));
    assert(heap_pixels != NULL);
    memcpy(heap_pixels, pixels, sizeof(pixels));
    assert(disp->submit(stream, (const uint8_t *)heap_pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    delayed_dma_ctx_t dctx = {
        .pixels = heap_pixels, .count = 4, .expected_first = 0xF800, .verified = false,
    };
    assert(xiaotai_signal_init(&dctx.release_gate) == XIAOTAI_OK);
    pthread_t dma_th;
    assert(pthread_create(&dma_th, NULL, delayed_dma_worker, &dctx) == 0);
    /* Short wait/cancel timeout MUST NOT clear job->active or allow concurrent submit */
    assert(disp->wait(job, 5, &res, &produced) == XIAOTAI_ERR_TIMEOUT);
    assert(strstr(warning, "stage=wait") && strstr(warning, "timeouts=1"));
    assert(strstr(warning, "dsi_done_ms=-1"));
    assert(disp->cancel(job, 5) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_job_t *dup_job = NULL;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &dup_job) == XIAOTAI_ERR_BUSY);
    /* Release DMA callback only after all timeout/BUSY assertions complete. */
    xiaotai_delay_ms(75); /* Exercise slow completion diagnostics with the loan held. */
    xiaotai_signal_give(&dctx.release_gate);
    /* Blocking wait completes only after DMA callback confirms buffer release */
    assert(disp->wait(job, 5000, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);
    assert(warnings == before + 3); /* 65th slow draw suppressed */
    memset(heap_pixels, 0xCC, sizeof(pixels));
    free(heap_pixels);
    assert(pthread_join(dma_th, NULL) == 0 && dctx.verified);
    xiaotai_signal_deinit(&dctx.release_gate);

    /* A late completion does not grant a second loan. */
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 80, &res, &produced) == XIAOTAI_ERR_TIMEOUT);
    fire_dma_done();
    assert(disp->cancel(job, 0) == XIAOTAI_OK);

    /* P0 regression 2: strided row-0 timeout in disp_submit() MUST keep
     * dma_pending = true so wait()/cancel() still drains DMA before release. */
    uint16_t *heap_strided = (uint16_t *)malloc(sizeof(strided));
    assert(heap_strided != NULL);
    memcpy(heap_strided, strided, sizeof(strided));
    delayed_dma_ctx_t sctx = {
        .pixels = heap_strided, .count = 8, .expected_first = 0x1111, .verified = false,
    };
    assert(xiaotai_signal_init(&sctx.release_gate) == XIAOTAI_OK);
    const unsigned draws_before_strided = s_dsi_mock.draw_calls;
    assert(pthread_create(&dma_th, NULL, delayed_dma_worker, &sctx) == 0);
    assert(disp->submit(stream, (const uint8_t *)heap_strided, &sbuf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    /* Row 0 timed out in disp_submit() without advancing to row 1; DMA remains
     * in flight until the gate releases on_color_trans_done. */
    assert(s_dsi_mock.draw_calls == draws_before_strided + 1u);
    assert(disp->wait(job, 10, &res, &produced) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_signal_give(&sctx.release_gate);
    assert(disp->wait(job, 5000, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_ERR_TIMEOUT && produced == 0);
    memset(heap_strided, 0xCC, sizeof(strided));
    free(heap_strided);
    assert(pthread_join(dma_th, NULL) == 0 && sctx.verified);
    xiaotai_signal_deinit(&sctx.release_gate);
    s_dsi_mock.fire_done_on_draw = true;

    /* Out-of-bounds rejected before closing */
    buf.x = 479;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_ARG);
    buf.x = 10;

    /* Close while job outstanding returns BUSY and stops further admission */
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_BUSY);
    assert(disp->wait(job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_STATE);

    /* P1 regression: disp_close() MUST disable DMA2D before panel_del, and
     * retain dma2d_enabled for clean retry if disable_dma2d fails once. */
    s_dsi_mock.disable_dma2d_err = ESP_FAIL;
    assert(disp->close(stream, 100) == XIAOTAI_FAIL);
    assert(s_dsi_mock.dma2d_enabled && s_dsi_mock.dpi_live == 1);
    s_dsi_mock.disable_dma2d_err = ESP_OK;

    assert(disp->close(stream, 100) == XIAOTAI_OK);
    assert(!s_dsi_mock.dma2d_enabled && s_dsi_mock.dpi_live == 0);

    /* Core-1 caller regression: disp_open() dispatches esp_lcd_new_panel_dpi()
     * onto a Core-0 worker thread so "dw_gdma0" is deterministically bound to Core 0. */
    assert(pthread_equal(s_dsi_mock.dpi_open_thread, pthread_self()));
    s_dsi_mock.current_core = 1;
    stream = NULL;
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_OK && stream != NULL);
    assert(s_dsi_mock.dpi_live == 1);
    assert(!pthread_equal(s_dsi_mock.dpi_open_thread, pthread_self()));

    /* A failed invalidation after DMA must disable direct writes until reopen. */
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    const unsigned draws = s_dsi_mock.draw_calls;
    const size_t prior = invalidations;
    uint16_t band[2 * 32] = {0};
    xiaotai_buffer_t narrow = buf;
    narrow.height = 32;
    narrow.capacity = narrow.bytes = sizeof(band);
    fail_sync = true;
    assert(disp->submit(stream, (const uint8_t *)band, &narrow, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_FAIL);
    fail_sync = false;
    assert(invalidations == prior + 1 && s_dsi_mock.draw_calls == draws);
    assert(disp->submit(stream, (const uint8_t *)band, &narrow, NULL, NULL, 0, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(invalidations == prior + 1 && s_dsi_mock.draw_calls == draws + 1);
    assert(disp->close(stream, 100) == XIAOTAI_OK);
    assert(!s_dsi_mock.dma2d_enabled && s_dsi_mock.dpi_live == 0);
    /* Faulted cross-core creation cannot borrow a stack object, release
     * the bus prematurely or leak a panel when the worker returns late. */
    atomic_store(&stall_open, true);
    stream = NULL;
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_ERR_TIMEOUT && !stream);
    assert(dsi->close(h) == XIAOTAI_ERR_BUSY);
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_ERR_BUSY);
    atomic_store(&stall_open, false);
    for (unsigned i = 0; i < 500 && !stream; ++i) {
        xiaotai_delay_ms(1);
        xiaotai_err_t e = disp->open(&scfg, &stream, &align);
        assert(e == XIAOTAI_ERR_BUSY || e == XIAOTAI_OK);
    }
    assert(stream && s_dsi_mock.dpi_live == 1);
    assert(disp->close(stream, 100) == XIAOTAI_OK && !s_dsi_mock.dpi_live);
    s_dsi_mock.current_core = 0;

    assert(dsi->close(h) == XIAOTAI_OK);
    assert(s_dsi_mock.io_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.ldo_live == 0);
    assert(s_dsi_mock.ldo_acquires == s_dsi_mock.ldo_releases);

    /* P1 regression: concurrent disp_submit/disp_wait/disp_close synchronization. */
    test_dsi_concurrent_disp_lifecycle(dsi, disp, &scfg);

    /* P1 regression: if disp_open() rollback itself fails (disable_dma2d fails),
     * log ESP_LOGE and retain live panel/slot state instead of blindly clearing
     * it so hardware cannot be reopened or DSI/LDO torn down underneath it. */
    assert(dsi->open(0, &h) == XIAOTAI_OK && h != NULL);
    s_dsi_mock.log_errors = 0;
    s_dsi_mock.panel_init_err = ESP_FAIL;
    s_dsi_mock.disable_dma2d_err = ESP_FAIL;
    stream = NULL;
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_FAIL && stream == NULL);
    assert(s_dsi_mock.log_errors == 1u && s_dsi_mock.dma2d_enabled && s_dsi_mock.dpi_live == 1);
    s_dsi_mock.panel_init_err = ESP_OK;
    s_dsi_mock.disable_dma2d_err = ESP_OK;
    /* Retained slot must reject both reopen and DSI bus close with BUSY. */
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_ERR_BUSY && stream == NULL);
    assert(dsi->close(h) == XIAOTAI_ERR_BUSY);
}
#else
static void test_non_dsi_target(void)
{
    assert(xiaotai_chip_query(XIAOTAI_CHIP_DSI) == NULL);
    assert(xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY) == NULL);
}
#endif

int main(void)
{
#ifndef XIAOTAI_TEST_NO_MIPI_DSI
    test_dsi_and_ldo3();
    puts("port_dsi_idf: ok");
#else
    test_non_dsi_target();
    puts("port_dsi_idf_disabled: ok");
#endif
    return 0;
}
