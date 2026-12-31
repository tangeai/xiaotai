// SPDX-License-Identifier: MIT
/* Replay the board, audio, expander, touch and probe workers through the
 * shared I2C discovery table. Native fault injection lives in port tests. */
#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "xiaotai/port/i2c.h"
#include "xiaotai/port/log.h"
#include "i2c_bus_esp.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "audio_pcm.h"
#include "bus_idf.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/port/mem.h"

typedef struct fake_i2c_bus fake_i2c_bus_t;
struct xiaotai_i2c {
    fake_i2c_bus_t *bus;
    uint32_t address, hz;
};

struct fake_i2c_bus {
    int port, probe_error;
    pthread_mutex_t lock;
    xiaotai_i2c_t parent;
    bool cached[128];
    atomic_int active_calls;
    atomic_int in_flight_ops;
    atomic_int concurrent_bus_overlap;
    atomic_int wrong_status_errors;
    atomic_int total_ops;
    atomic_int fail_next_rm;
    atomic_bool force_rm_fail;
    atomic_uint add_count[128];
    atomic_uint rm_count[128];
};

static fake_i2c_bus_t *s_buses[4];
static atomic_uint s_audio_errors = 0;

bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    if (level == XIAOTAI_LOG_LEVEL_ERROR && !strcmp(tag, "audio_codec"))
        atomic_fetch_add(&s_audio_errors, 1u);
    return false;
}

static void tiny_pause_us(unsigned us)
{
    struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)us * 1000L};
    nanosleep(&ts, NULL);
}

static int fake_config(const xiaotai_i2c_config_t *cfg, xiaotai_i2c_t **out)
{
    assert(cfg && cfg->struct_size == sizeof(*cfg) && out && cfg->controller < 4 && cfg->hz);
    fake_i2c_bus_t *bus = calloc(1, sizeof(*bus));
    assert(bus);
    int rc = pthread_mutex_init(&bus->lock, NULL);
    assert(!rc);
    bus->port = cfg->controller;
    bus->parent = (xiaotai_i2c_t){bus, 0, cfg->hz};
    s_buses[bus->port] = bus;
    *out = &bus->parent;
    return 0;
}

static int i2c_fake_open(uint32_t port, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)port; (void)hz; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static void bus_enter(fake_i2c_bus_t *bus, bool transfer)
{
    int rc = pthread_mutex_lock(&bus->lock);
    assert(!rc);
    if (atomic_fetch_add(&bus->active_calls, 1)) ++bus->concurrent_bus_overlap;
    if (transfer) ++bus->in_flight_ops;
    ++bus->total_ops;
}

static void bus_leave(fake_i2c_bus_t *bus, bool transfer)
{
    if (transfer) --bus->in_flight_ops;
    --bus->active_calls;
    int rc = pthread_mutex_unlock(&bus->lock);
    assert(!rc);
}

static int fake_probe(xiaotai_i2c_t *h, uint32_t address, uint32_t ms)
{
    assert(ms == 20 && !h->address);
    fake_i2c_bus_t *bus = h->bus;
    bus_enter(bus, true);
    sched_yield();
    bus_leave(bus, true);
    if (bus->probe_error) return bus->probe_error;
    return address == 0x18 || address == 0x19 || address == 0x38 || address == 0x41
               ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
}

static int fake_device(xiaotai_i2c_t *h, uint32_t address, uint32_t hz, xiaotai_i2c_t **out)
{
    fake_i2c_bus_t *bus = h->bus;
    assert(!h->address && address < 128 && out);
    bus_enter(bus, false);
    ++bus->add_count[address];
    xiaotai_i2c_t *dev = calloc(1, sizeof(*dev));
    assert(dev);
    *dev = (xiaotai_i2c_t){bus, address, hz ? hz : h->hz};
    if (bus->port == 1 && address == 0x19) assert(dev->hz == 100000 && h->hz == 400000);
    tiny_pause_us(20);
    bus_leave(bus, false);
    *out = dev;
    return 0;
}

static int i2c_fake_close(xiaotai_i2c_t *dev)
{
    fake_i2c_bus_t *bus = dev->bus;
    assert(dev->address);
    bus_enter(bus, false);
    tiny_pause_us(20);
    if (bus->in_flight_ops) ++bus->wrong_status_errors;
    int err = bus->force_rm_fail || atomic_exchange(&bus->fail_next_rm, 0) ? XIAOTAI_FAIL : 0;
    if (!err) ++bus->rm_count[dev->address];
    bus_leave(bus, false);
    if (!err) free(dev);
    return err;
}

static int fake_release(xiaotai_i2c_t *h)
{
    fake_i2c_bus_t *bus = h->bus;
    if (atomic_exchange(&bus->fail_next_rm, 0)) return XIAOTAI_FAIL;
    for (unsigned i = 0; i < 128; ++i) {
        if (bus->cached[i]) ++bus->rm_count[i];
        bus->cached[i] = false;
    }
    return 0;
}

static int fake_transfer(xiaotai_i2c_t *dev, uint32_t address, const uint8_t *tx, uint32_t tx_size,
                         uint8_t *rx, uint32_t rx_size, uint32_t ms)
{
    fake_i2c_bus_t *bus = dev->bus;
    assert(!dev->address || dev->address == address);
    assert(tx && tx_size && ms && address < 128);
    bus_enter(bus, true);
    sched_yield();
    if (!dev->address && !bus->cached[address]) {
        unsigned used = 0;
        for (unsigned i = 0; i < 128; ++i) used += bus->cached[i];
        if (bus->force_rm_fail && used == 8) {
            bus_leave(bus, true);
            return XIAOTAI_ERR_BUSY;
        }
        bus->cached[address] = true;
        ++bus->add_count[address];
    }
    if (rx_size) memset(rx, 0, rx_size);
    if (tx_size == 1 && rx_size == 1) {
        if (address == 0x41) *rx = *tx == 0x3d ? 0x72 : *tx == 0x3e ? 0x10 : 0;
        if (address == 0x18 || address == 0x19)
            *rx = *tx == 0xfd ? 0x83 : *tx == 0xfe ? 0x11 : 0;
    }
    bus_leave(bus, true);
    return 0;
}

static int fake_recover(xiaotai_i2c_t *h, uint32_t ms) { (void)h; (void)ms; return 0; }

const xiaotai_chip_cap_t *board_i2c_query(void)
{
    static const xiaotai_i2c_shared_ops_t ops = {
        {i2c_fake_open, fake_transfer, i2c_fake_close}, fake_config, fake_probe, fake_device, fake_release, fake_recover
    };
    static const xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_I2C, 1, 1, 0, XIAOTAI_I2C_SHARED,
                                           4092, sizeof(ops), &ops};
    return &cap;
}

/* ---------------- minimal board / peripheral stubs ---------------- */

typedef xiaotai_err_t (*board_power_fn_t)(void *ctx, bool on);
static board_power_fn_t s_cam_power_fn;
static void *s_cam_power_ctx;
static xiaotai_i2c_bus_t *s_board_i2c;

#include "panel_fake.h"
const xiaotai_chip_cap_t *board_panel_query(uint32_t id);
const xiaotai_chip_cap_t *board_panel_query(uint32_t id) { return panel_query(id); }

int bus_register_backlight_shutdown(int pin, bool active_low)
{
    assert(pin == 42 && active_low);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *c, const xiaotai_input_t **o)
{
    static const xiaotai_input_t s = {0};
    (void)c; *o = &s; return XIAOTAI_OK;
}
void xiaotai_button_gpio_report(const xiaotai_input_t *i, xiaotai_hal_write_fn_t w, void *c)
{
    (void)i; (void)w; (void)c;
}
xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *c, const xiaotai_camera_t **o)
{
    static const xiaotai_camera_t s = {0};
    s_board_i2c = c->sccb;
    s_cam_power_fn = c->power;
    s_cam_power_ctx = c->power_ctx;
    *o = &s;
    return XIAOTAI_OK;
}
void xiaotai_camera_dvp_report(const xiaotai_camera_t *c, xiaotai_hal_write_fn_t w, void *x)
{
    (void)c; (void)w; (void)x;
}
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *c, const xiaotai_network_t **o)
{
    static const xiaotai_network_t s = {0};
    (void)c; *o = &s; return XIAOTAI_OK;
}
void xiaotai_network_wifi_report(const xiaotai_network_t *n, xiaotai_hal_write_fn_t w, void *x)
{
    (void)n; (void)w; (void)x;
}

/* ---------------- worker threads for stress tests ---------------- */

typedef struct {
    const xiaotai_display_t *display;
    const xiaotai_audio_input_t *mic;
    const xiaotai_audio_output_t *speaker;
    xiaotai_i2c_bus_t *bus;
    atomic_bool stop;
    atomic_bool display_busy;
    atomic_uint touch_iters;
    atomic_uint pca_iters;
    atomic_uint audio_iters;
    atomic_uint probe_iters;
    atomic_uint failures;
} stress_ctx_t;

static void *touch_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    while (!atomic_load(&ctx->stop)) {
        if (!atomic_exchange(&ctx->display_busy, true)) {
            xiaotai_touch_point_t pt = {0};
            size_t count = 0;
            if (ctx->display->read_touch(ctx->display->self, &pt, 1, &count) != XIAOTAI_OK) {
                atomic_fetch_add(&ctx->failures, 1u);
            }
            atomic_store(&ctx->display_busy, false);
            atomic_fetch_add(&ctx->touch_iters, 1u);
        }
        sched_yield();
    }
    return NULL;
}

static void *pca_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    bool on = false;
    while (!atomic_load(&ctx->stop)) {
        on = !on;
        if (s_cam_power_fn(s_cam_power_ctx, on) != XIAOTAI_OK) {
            atomic_fetch_add(&ctx->failures, 1u);
        }
        atomic_fetch_add(&ctx->pca_iters, 1u);
        sched_yield();
    }
    return NULL;
}

static void *probe_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    while (!atomic_load(&ctx->stop)) {
        if (xiaotai_i2c_bus_probe(ctx->bus, 0x38) != XIAOTAI_OK) {
            atomic_fetch_add(&ctx->failures, 1u);
        }
        atomic_fetch_add(&ctx->probe_iters, 1u);
        sched_yield();
    }
    return NULL;
}

static void *audio_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    for (unsigned i = 0; i < 40; ++i) {
        if (ctx->mic->open(ctx->mic->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->open(ctx->speaker->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_enabled(ctx->speaker->self, true) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_volume(ctx->speaker->self, 70) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_muted(ctx->speaker->self, false) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->mic->set_gain_db(ctx->mic->self, 24) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->close(ctx->speaker->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->mic->close(ctx->mic->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        atomic_fetch_add(&ctx->audio_iters, 1u);
    }
    return NULL;
}

static void capture_report(void *ctx, const char *line)
{
    char *dst = ctx;
    snprintf(dst, 256, "%s", line);
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(cap && (cap->features & XIAOTAI_I2C_SHARED));
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    assert(board);
    int rc = board->init(NULL);
    assert(rc == XIAOTAI_OK);
    fake_i2c_bus_t *bus0 = s_buses[0];
    assert(bus0 && s_board_i2c && s_cam_power_fn);

    /* A wiring probe may select the other bus only on a definite NACK. */
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x55);
    assert(rc == XIAOTAI_ERR_NOT_FOUND);
    bus0->probe_error = XIAOTAI_ERR_TIMEOUT;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    bus0->probe_error = XIAOTAI_ERR_INVALID_ARG;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    bus0->probe_error = XIAOTAI_ERR_INVALID_STATE;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    bus0->probe_error = XIAOTAI_ERR_NO_MEM;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_ERR_NO_MEM);
    bus0->probe_error = XIAOTAI_FAIL;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_FAIL);
    bus0->probe_error = XIAOTAI_OK;
    rc = xiaotai_i2c_bus_probe(s_board_i2c, 0x38);
    assert(rc == XIAOTAI_OK);

    const xiaotai_display_t *disp = board->display(NULL, 0);
    const xiaotai_audio_input_t *mic = board->audio_input(NULL, 0);
    const xiaotai_audio_output_t *spk = board->audio_output(NULL, 0);
    assert(disp && mic && spk);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);

    /* 1) PCA9557 persistent handle reuse: 20 extra toggles must not add/rm device again. */
    for (unsigned i = 0; i < 20; ++i) {
        rc = s_cam_power_fn(s_cam_power_ctx, (i & 1u) != 0u);
        assert(rc == XIAOTAI_OK);
    }
    const unsigned pca_adds_phase1 = atomic_load(&bus0->add_count[0x19]);
    const unsigned pca_rms_phase1 = atomic_load(&bus0->rm_count[0x19]);

    /* 2) Concurrent I2C0 stress: touch + PCA9557 + ES8311/ES7210 open/close(rm_device) + probe. */
    stress_ctx_t ctx = {
        .display = disp,
        .mic = mic,
        .speaker = spk,
        .bus = s_board_i2c,
    };
    pthread_t t_touch, t_pca, t_probe, t_audio;
    rc = pthread_create(&t_touch, NULL, touch_worker, &ctx);
    assert(rc == 0);
    rc = pthread_create(&t_pca, NULL, pca_worker, &ctx);
    assert(rc == 0);
    rc = pthread_create(&t_probe, NULL, probe_worker, &ctx);
    assert(rc == 0);
    rc = pthread_create(&t_audio, NULL, audio_worker, &ctx);
    assert(rc == 0);

    rc = pthread_join(t_audio, NULL);
    assert(rc == 0);
    atomic_store(&ctx.stop, true);
    rc = pthread_join(t_touch, NULL);
    assert(rc == 0);
    rc = pthread_join(t_pca, NULL);
    assert(rc == 0);
    rc = pthread_join(t_probe, NULL);
    assert(rc == 0);

    fprintf(stderr,
            "i2c0 stats: pca_phase1(add=%u rm=%u) stress(audio=%u touch=%u pca=%u probe=%u) "
            "wrong_status=%d overlap=%d failures=%u\n",
            pca_adds_phase1, pca_rms_phase1,
            atomic_load(&ctx.audio_iters), atomic_load(&ctx.touch_iters),
            atomic_load(&ctx.pca_iters), atomic_load(&ctx.probe_iters),
            atomic_load(&bus0->wrong_status_errors), atomic_load(&bus0->concurrent_bus_overlap),
            atomic_load(&ctx.failures));

    assert(pca_adds_phase1 == 1u);
    assert(pca_rms_phase1 == 0u);
    assert(atomic_load(&ctx.audio_iters) == 40u);
    assert(atomic_load(&ctx.touch_iters) > 0u);
    assert(atomic_load(&ctx.pca_iters) > 0u);
    assert(atomic_load(&ctx.probe_iters) > 0u);
    assert(atomic_load(&ctx.failures) == 0u);
    assert(atomic_load(&bus0->wrong_status_errors) == 0);
    assert(atomic_load(&bus0->concurrent_bus_overlap) == 0);
    /* PCA9557 stayed persistent across the entire stress run. */
    assert(atomic_load(&bus0->add_count[0x19]) == 1u);
    assert(atomic_load(&bus0->rm_count[0x19]) == 0u);
    /* Every ES8311 (0x18) and ES7210 (0x41) handle opened was cleanly removed. */
    assert(atomic_load(&bus0->add_count[0x18]) == 40u);
    assert(atomic_load(&bus0->rm_count[0x18]) == 40u);
    assert(atomic_load(&bus0->add_count[0x41]) == 40u);
    assert(atomic_load(&bus0->rm_count[0x41]) == 40u);

    /* 3) Second independent I2C bus (e.g. Mosaico V1.2 / Waveshare P4) with ES8311-only PCM path. */
    xiaotai_i2c_bus_t *bus1_obj = NULL;
    const xiaotai_i2c_bus_config_t bus1_cfg = {.port = 1, .sda_pin = 7, .scl_pin = 8, .hz = 400000, .pullup = true};
    rc = xiaotai_i2c_bus_open(&bus1_cfg, &bus1_obj);
    assert(rc == XIAOTAI_OK);
    fake_i2c_bus_t *bus1 = s_buses[1];
    assert(bus1);

    const xiaotai_audio_es8311_config_t audio1_cfg = {
        .bus = bus1_obj, .address = 0x19, .i2c_hz = 100000,
        .mclk_pin = 0, .ws_pin = 1, .bclk_pin = 2, .din_pin = 3, .dout_pin = 4,
        .i2s_port = 1, .rate_hz = 16000, .mclk_multiple = 256,
        .amp_pin = -1, .mic_gain_db = 24, .group = 1,
    };
    const xiaotai_audio_input_t *mic1 = NULL;
    const xiaotai_audio_output_t *spk1 = NULL;
    rc = xiaotai_audio_es8311_create(&audio1_cfg, &mic1, &spk1);
    assert(rc == XIAOTAI_OK);
    rc = xiaotai_audio_bind_pcm(mic1, (audio_pcm_binding_t){xiaotai_chip_query});
    assert(!rc);

    for (unsigned i = 0; i < 10; ++i) {
        const uint8_t oled_cmd[2] = {0x00, 0xaf};
        rc = xiaotai_i2c_bus_write(bus1_obj, 0x3c, oled_cmd, sizeof(oled_cmd));
        assert(rc == XIAOTAI_OK);
    }
    assert(atomic_load(&bus1->add_count[0x3c]) == 1u);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 0u);

    stress_ctx_t ctx1 = {.mic = mic1, .speaker = spk1, .bus = bus1_obj};
    pthread_t t_audio1, t_probe1;
    rc = pthread_create(&t_probe1, NULL, probe_worker, &ctx1);
    assert(rc == 0);
    rc = pthread_create(&t_audio1, NULL, audio_worker, &ctx1);
    assert(rc == 0);
    rc = pthread_join(t_audio1, NULL);
    assert(rc == 0);
    atomic_store(&ctx1.stop, true);
    rc = pthread_join(t_probe1, NULL);
    assert(rc == 0);

    assert(atomic_load(&ctx1.failures) == 0u);
    assert(atomic_load(&bus1->wrong_status_errors) == 0);
    assert(atomic_load(&bus1->concurrent_bus_overlap) == 0);
    assert(atomic_load(&bus1->add_count[0x19]) == 40u);
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);

    /* 4) rm_device failure must NOT be silently ignored or leak the handle:
     * error is logged/recorded, and the handle is retained & reclaimed on retry. */
    rc = mic1->open(mic1->self);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x19]) == 41u);
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);
    const unsigned logs_before = atomic_load(&s_audio_errors);
    atomic_store(&bus1->fail_next_rm, 1);
    rc = mic1->close(mic1->self);
    assert(rc == XIAOTAI_OK);
    char report_line[256] = {0};
    xiaotai_audio_es8311_report(mic1, capture_report, report_line);
    assert(strstr(report_line, "last 0x0)") == NULL);
    assert(atomic_load(&s_audio_errors) > logs_before);
    /* Failed rm_device did not delete the device yet; next bus op retries and reclaims it. */
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);
    rc = xiaotai_i2c_bus_probe(bus1_obj, 0x38);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x19]) == 41u);

    /* 5) Cached device release failure retains the cached slot (no leak, no duplicate add)
     * and succeeds on retry. */
    atomic_store(&bus1->fail_next_rm, 1);
    rc = xiaotai_i2c_bus_esp_release_cached(bus1_obj);
    assert(rc == XIAOTAI_FAIL);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 0u);
    const uint8_t oled_cmd2[2] = {0x00, 0xae};
    rc = xiaotai_i2c_bus_write(bus1_obj, 0x3c, oled_cmd2, sizeof(oled_cmd2));
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x3c]) == 1u);
    rc = xiaotai_i2c_bus_esp_release_cached(bus1_obj);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 1u);

    /* 6) Sustained rm_device failures beyond retired capacity (16):
     * once full, new unmanaged add_device must be rejected with XIAOTAI_ERR_BUSY
     * so no handle is ever dropped; once recovered, all pending handles drain
     * and total_add == total_rm with zero LSan leaks. */
    atomic_store(&bus1->force_rm_fail, true);
    unsigned added_under_fault = 0;
    unsigned rejected_busy = 0;
    for (unsigned i = 0; i < 20; ++i) {
        void *dev = NULL;
        const xiaotai_err_t add_err = xiaotai_i2c_bus_esp_add_device(bus1_obj, 0x20, 100000, &dev);
        if (add_err == XIAOTAI_OK) {
            assert(dev != NULL);
            ++added_under_fault;
            rc = xiaotai_i2c_bus_esp_rm_device(bus1_obj, dev);
            assert(rc == XIAOTAI_FAIL);
        } else {
            assert(add_err == XIAOTAI_ERR_BUSY);
            assert(dev == NULL);
            ++rejected_busy;
        }
    }
    assert(added_under_fault == 16u);
    assert(rejected_busy == 4u);
    assert(atomic_load(&bus1->add_count[0x20]) == 16u);
    assert(atomic_load(&bus1->rm_count[0x20]) == 0u);

    /* Fill all 8 persistent cache slots while retired[16] is full, then verify
     * a 9th address (ephemeral write) is also rejected with XIAOTAI_ERR_BUSY. */
    const uint8_t byte_cmd = 0x55;
    for (uint8_t addr = 0x50; addr < 0x58; ++addr) {
        rc = xiaotai_i2c_bus_write(bus1_obj, addr, &byte_cmd, 1);
        assert(rc == XIAOTAI_OK);
    }
    rc = xiaotai_i2c_bus_write(bus1_obj, 0x58, &byte_cmd, 1);
    assert(rc == XIAOTAI_ERR_BUSY);
    assert(atomic_load(&bus1->add_count[0x58]) == 0u);

    /* Recover: subsequent bus op drains all 16 retired handles and unblocks new adds. */
    atomic_store(&bus1->force_rm_fail, false);
    rc = xiaotai_i2c_bus_probe(bus1_obj, 0x38);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x20]) == 16u);

    void *dev_after = NULL;
    rc = xiaotai_i2c_bus_esp_add_device(bus1_obj, 0x20, 100000, &dev_after);
    assert(rc == XIAOTAI_OK);
    assert(dev_after != NULL);
    rc = xiaotai_i2c_bus_esp_rm_device(bus1_obj, dev_after);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x20]) == 17u);
    assert(atomic_load(&bus1->rm_count[0x20]) == 17u);

    /* Release the 8 cached test slots and verify total_add == total_rm across bus1. */
    rc = xiaotai_i2c_bus_esp_release_cached(bus1_obj);
    assert(rc == XIAOTAI_OK);
    unsigned total_add = 0, total_rm = 0;
    for (unsigned addr = 0; addr < 128; ++addr) {
        total_add += atomic_load(&bus1->add_count[addr]);
        total_rm += atomic_load(&bus1->rm_count[addr]);
    }
    assert(total_add == total_rm);

    /* The expander holds its handle for good, so releasing the cached ones leaves it on the bus. */
    rc = xiaotai_i2c_bus_esp_release_cached(s_board_i2c);
    assert(rc == XIAOTAI_OK);
    assert(atomic_load(&bus0->rm_count[0x19]) == 0u);
    rc = s_cam_power_fn(s_cam_power_ctx, false);
    assert(rc == XIAOTAI_OK);
    xiaotai_mem_free(mic1->self);
    xiaotai_mem_free(bus1_obj);
    rc = pthread_mutex_destroy(&s_buses[1]->lock);
    assert(!rc);
    free(s_buses[1]);
    s_buses[1] = NULL;

    return 0;
}
