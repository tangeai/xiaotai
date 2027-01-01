// SPDX-License-Identifier: MIT
/* ESP-IDF MIPI-DSI control bus (XIAOTAI_CHIP_DSI) and DPI scanout display
 * stream (XIAOTAI_CHIP_DISPLAY), with paired on-chip LDO PHY power management
 * (e.g. ESP32-P4 LDO3 @ 2500 mV) and zero heap allocations. */
#include "sdkconfig.h"
#include "bus_internal.h"
#include "bus_idf.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"

#include <limits.h>
#include <string.h>

#if defined(CONFIG_SOC_MIPI_DSI_SUPPORTED) && CONFIG_SOC_MIPI_DSI_SUPPORTED

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *const DSI_TAG = "xiaotai_dsi";

enum {
    DSI_ENDPOINTS = 1,
    DSI_MAX_PARAMS = 64,
    DSI_DISPLAY_MAX_BYTES = 1280u * 800u * 2u,
    DSI_ROW_WAIT_MS = 1000,
    DSI_SLOW_MS = 40,
    DSI_OPEN_MS = 2000,
    DSI_OPEN_HELPER_STACK_BYTES = 4096,
    DSI_OPEN_HELPER_PRIORITY = 5,
};

struct xiaotai_dsi {
    uint32_t endpoint;
};

struct xiaotai_job {
    uint32_t endpoint;
    xiaotai_err_t draw_err;
    bool dma_pending; /* true while hardware DMA may still read caller pixels */
    bool active;
    bool inline_done; /* task-only, set during synchronous draw_bitmap */
    int64_t start_us;
    int64_t submitted_us;
};

struct xiaotai_stream {
    uint32_t endpoint;
    uint32_t mode;
    uint32_t width;
    uint32_t height;
    bool closing;
};

typedef struct {
    bool routed;
    bool claimed;
    bool open;
    bool disp_open;
    bool disp_published;
    bool disp_tearing_down;
    bool job_submitting;
    bool job_collecting;
    bool dma2d_enabled;
    bus_dsi_route_t route;

    xiaotai_mutex_t lock;
    atomic_bool lock_ready;

    esp_ldo_channel_handle_t ldo;
    esp_lcd_dsi_bus_handle_t dsi_bus;
    esp_lcd_panel_io_handle_t dbi_io;
    esp_lcd_panel_handle_t dpi_panel;

    StaticSemaphore_t done_sem_buf;
    SemaphoreHandle_t done_sem;
    int64_t done_us; /* read only after consuming the completion */
    const xiaotai_cache_ops_t *cache;
    uint8_t *fb;
    size_t line, dma_begin, dma_end;
    unsigned timeouts, slow, failures;

    struct xiaotai_dsi dsi_handle;
    struct xiaotai_stream stream_handle;
    struct xiaotai_job job_slot;
} dsi_slot_t;

static dsi_slot_t s_slots[DSI_ENDPOINTS];

static xiaotai_err_t map_esp_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_INVALID_SIZE: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NOT_SUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_ERR_INVALID_RESPONSE: return XIAOTAI_ERR_INVALID_RESPONSE;
    default: return XIAOTAI_FAIL;
    }
}

static TickType_t ms_to_ticks(uint32_t ms)
{
    /* Only an explicit caller request may wait forever (stream v1).
     * Internal waits and the display adapter always use finite budgets. */
    if (ms == UINT32_MAX) return portMAX_DELAY;
    if (ms == 0) return 0;
    TickType_t t = pdMS_TO_TICKS(ms);
    return t ? t : 1;
}

static bool valid_route(const bus_dsi_route_t *r)
{
    if (!r) return false;
    if (r->lanes != 1u && r->lanes != 2u) return false;
    if (r->lane_mbps == 0u || r->lane_mbps > 1500u) return false;
    if (r->ldo_channel > 4u) return false;
    if (r->ldo_channel > 0u && (r->ldo_mv < 500u || r->ldo_mv > 3300u)) return false;
    if (r->ldo_channel == 0u && r->ldo_mv != 0u) return false;
    if (r->pixel_clock_hz == 0u || r->h_size == 0u || r->v_size == 0u) return false;
    if ((uint64_t)r->h_size * (uint64_t)r->v_size * 2ULL > DSI_DISPLAY_MAX_BYTES) return false;
    if (!r->hsync || !r->hbp || !r->hfp || !r->vsync || !r->vbp || !r->vfp) return false;
    if (r->buffers != 1u && r->buffers != 2u) return false;
    return true;
}

int bus_route_dsi(uint32_t endpoint, const bus_dsi_route_t *route)
{
    if (endpoint >= DSI_ENDPOINTS || !valid_route(route))
        return XIAOTAI_ERR_INVALID_ARG;
    int lock_err = bus_registry_lock();
    if (lock_err) return lock_err;
    if (s_slots[endpoint].claimed || s_slots[endpoint].open) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }
    s_slots[endpoint].route = *route;
    s_slots[endpoint].routed = true;
    bus_registry_unlock();
    return XIAOTAI_OK;
}

/* ----------------------------------------------------- DSI control ops */

static xiaotai_err_t dsi_open(uint32_t endpoint, xiaotai_dsi_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_NOT_FOUND;

    int lock_err = bus_registry_lock();
    if (lock_err) return lock_err;
    dsi_slot_t *slot = &s_slots[endpoint];
    if (!slot->routed) {
        bus_registry_unlock();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (slot->claimed || slot->open) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (!atomic_load_explicit(&slot->lock_ready, memory_order_acquire)) {
        int err = xiaotai_mutex_init(&slot->lock);
        if (err != XIAOTAI_OK) {
            bus_registry_unlock();
            return err;
        }
        atomic_store_explicit(&slot->lock_ready, true, memory_order_release);
    }
    bus_dsi_route_t route = slot->route;
    slot->claimed = true;
    bus_registry_unlock();

    esp_ldo_channel_handle_t ldo = NULL;
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_panel_io_handle_t dbi_io = NULL;
    esp_err_t err = ESP_OK;

    if (route.ldo_channel > 0u) {
        const esp_ldo_channel_config_t ldo_cfg = {
            .chan_id = (int)route.ldo_channel,
            .voltage_mv = (int)route.ldo_mv,
        };
        err = esp_ldo_acquire_channel(&ldo_cfg, &ldo);
    }
    if (err == ESP_OK) {
        const esp_lcd_dsi_bus_config_t bus_cfg = {
            .bus_id = (int)route.bus_id,
            .num_data_lanes = route.lanes,
            .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
            .lane_bit_rate_mbps = (float)route.lane_mbps,
        };
        err = esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus);
    }
    if (err == ESP_OK) {
        const esp_lcd_dbi_io_config_t dbi_cfg = {
            .virtual_channel = 0,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
        };
        err = esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_cfg, &dbi_io);
    }

    if (err != ESP_OK) {
        /* Strictly paired rollback in reverse acquisition order: zero leaks. */
        if (dbi_io) (void)esp_lcd_panel_io_del(dbi_io);
        if (dsi_bus) (void)esp_lcd_del_dsi_bus(dsi_bus);
        if (ldo) (void)esp_ldo_release_channel(ldo);
        if (bus_registry_lock() == XIAOTAI_OK) {
            slot->claimed = false;
            bus_registry_unlock();
        }
        return map_esp_err(err);
    }

    lock_err = bus_registry_lock();
    if (lock_err) {
        (void)esp_lcd_panel_io_del(dbi_io);
        (void)esp_lcd_del_dsi_bus(dsi_bus);
        if (ldo) (void)esp_ldo_release_channel(ldo);
        slot->claimed = false;
        return lock_err;
    }
    slot->ldo = ldo;
    slot->dsi_bus = dsi_bus;
    slot->dbi_io = dbi_io;
    slot->dsi_handle.endpoint = endpoint;
    slot->open = true;
    bus_registry_unlock();

    *out = &slot->dsi_handle;
    return XIAOTAI_OK;
}

static xiaotai_err_t dsi_write_dcs(xiaotai_dsi_t *dsi, uint8_t command, const uint8_t *params,
                                   uint32_t bytes, uint32_t timeout_ms)
{
    if (!dsi || (bytes > 0u && !params)) return XIAOTAI_ERR_INVALID_ARG;
    if (bytes > DSI_MAX_PARAMS) return XIAOTAI_ERR_INVALID_SIZE;
    if (dsi->endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_INVALID_ARG;

    dsi_slot_t *slot = &s_slots[dsi->endpoint];
    if (!atomic_load_explicit(&slot->lock_ready, memory_order_acquire) ||
        !slot->open || dsi != &slot->dsi_handle || !slot->dbi_io)
        return XIAOTAI_ERR_INVALID_STATE;

    bus_budget b = budget_start(timeout_ms);
    if (!xiaotai_mutex_lock(&slot->lock, remaining(b)))
        return XIAOTAI_ERR_TIMEOUT;
    if (expired(b)) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (!slot->open || !slot->dbi_io) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_lcd_panel_io_tx_param(slot->dbi_io, (int)command, bytes ? params : NULL, bytes);
    xiaotai_mutex_unlock(&slot->lock);
    if (err == ESP_OK && expired(b)) return XIAOTAI_ERR_TIMEOUT;
    return map_esp_err(err);
}

static xiaotai_err_t dsi_close(xiaotai_dsi_t *dsi)
{
    if (!dsi || dsi->endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_INVALID_ARG;
    dsi_slot_t *slot = &s_slots[dsi->endpoint];

    int lock_err = bus_registry_lock();
    if (lock_err) return lock_err;
    if (!slot->open || dsi != &slot->dsi_handle) {
        bus_registry_unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (slot->disp_open) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (!xiaotai_mutex_lock(&slot->lock, 0)) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }

    xiaotai_err_t first_err = XIAOTAI_OK;
    if (slot->dbi_io) {
        esp_err_t e = esp_lcd_panel_io_del(slot->dbi_io);
        if (e == ESP_OK) slot->dbi_io = NULL;
        else if (first_err == XIAOTAI_OK) first_err = map_esp_err(e);
    }
    if (!slot->dbi_io && slot->dsi_bus) {
        esp_err_t e = esp_lcd_del_dsi_bus(slot->dsi_bus);
        if (e == ESP_OK) slot->dsi_bus = NULL;
        else if (first_err == XIAOTAI_OK) first_err = map_esp_err(e);
    }
    if (!slot->dsi_bus && slot->ldo) {
        esp_err_t e = esp_ldo_release_channel(slot->ldo);
        if (e == ESP_OK) slot->ldo = NULL;
        else if (first_err == XIAOTAI_OK) first_err = map_esp_err(e);
    }

    if (first_err == XIAOTAI_OK) {
        slot->open = false;
        slot->claimed = false;
    }
    xiaotai_mutex_unlock(&slot->lock);
    bus_registry_unlock();
    return first_err;
}

const xiaotai_dsi_ops_t bus_dsi = {
    .open = dsi_open,
    .write_dcs = dsi_write_dcs,
    .close = dsi_close,
};

/* ----------------------------------------------------- DPI display stream */

static bool IRAM_ATTR on_dpi_color_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata,
                                        void *user_ctx)
{
    (void)panel;
    (void)edata;
    dsi_slot_t *slot = (dsi_slot_t *)user_ctx;
    BaseType_t woken = pdFALSE;
    /* DMA2D calls from ISR. The CPU-copy fallback calls synchronously
     * inside draw_bitmap. Neither is the continuous scanout IRQ. */
    if (!slot || !slot->done_sem) return false;
    /* Same time base as the task, without its flash-resident wrapper. */
#if defined(CONFIG_ESP_TIMER_IN_IRAM) && CONFIG_ESP_TIMER_IN_IRAM
    slot->done_us = esp_timer_get_time();
#else
    slot->done_us = 0; /* still notify the task without a timestamp */
#endif
    if (xPortInIsrContext()) {
        xSemaphoreGiveFromISR(slot->done_sem, &woken);
    } else {
        /* IDF's CPU fallback completes on the submitting task itself.
         * No waiter exists yet, and the task semaphore API is in flash. */
        slot->job_slot.inline_done = true;
    }
    return woken == pdTRUE;
}

/* Only a synchronous callback sets inline_done. Asynchronous completion
 * always uses the semaphore, even if the ISR beats draw_bitmap's return. */
static bool take_color_done(dsi_slot_t *slot, TickType_t ticks)
{
    if (!slot->job_slot.inline_done) return xSemaphoreTake(slot->done_sem, ticks) == pdTRUE;
    slot->job_slot.inline_done = false;
    return true;
}

typedef struct {
    dsi_slot_t *slot;
    esp_lcd_dpi_panel_config_t cfg;
    esp_lcd_panel_handle_t panel;
    esp_err_t err;
    atomic_uint state;
} dpi_open_ctx_t;

enum { DPI_OPENING, DPI_READY, DPI_ABANDONED };

static void dpi_open_core0_worker(void *arg)
{
    dpi_open_ctx_t *ctx = (dpi_open_ctx_t *)arg;
    dsi_slot_t *slot = ctx->slot;
    ctx->err = esp_lcd_new_panel_dpi(slot->dsi_bus, &ctx->cfg, &ctx->panel);
    unsigned expected = DPI_OPENING;
    if (!atomic_compare_exchange_strong(&ctx->state, &expected, DPI_READY)) {
        /* The caller timed out. Retain the bus reservation until the
         * helper has finished touching it and any late panel is gone. */
        const esp_err_t rollback = ctx->panel ? esp_lcd_panel_del(ctx->panel) : ESP_OK;
        if (rollback != ESP_OK) {
            slot->dpi_panel = ctx->panel;
            ESP_LOGE(DSI_TAG, "late panel rollback failed (err=%d)", (int)rollback);
        } else if (bus_registry_lock() == XIAOTAI_OK) {
            slot->disp_open = false;
            bus_registry_unlock();
        }
    }
    xiaotai_task_exit();
}

/* Guarantee esp_lcd_new_panel_dpi() binds ESP-IDF's private shared "dw_gdma0"
 * interrupt group on Core 0 so concurrent MIPI-CSI camera_csi.c streams can
 * deterministically attach to the same core without ESP_ERR_INVALID_STATE. */
static esp_err_t new_panel_dpi_on_core0(dsi_slot_t *slot,
                                        const esp_lcd_dpi_panel_config_t *dpi_cfg,
                                        esp_lcd_panel_handle_t *panel, bool *abandoned)
{
    if (xPortGetCoreID() == 0) {
        return esp_lcd_new_panel_dpi(slot->dsi_bus, dpi_cfg, panel);
    }
    /* One endpoint, serialized by disp_open. No worker references the
     * caller's stack after a timeout. */
    static dpi_open_ctx_t ctx;
    ctx.slot = slot;
    ctx.cfg = *dpi_cfg;
    ctx.panel = NULL;
    atomic_store(&ctx.state, DPI_OPENING);
    xiaotai_task_t worker = {0};
    const xiaotai_task_config_t cfg = {
        .name = "dsi_dpi_open",
        .entry = dpi_open_core0_worker,
        .arg = &ctx,
        .stack_bytes = DSI_OPEN_HELPER_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = DSI_OPEN_HELPER_PRIORITY,
        .core = 0,
    };
    if (xiaotai_task_create(&cfg, &worker) != XIAOTAI_OK) {
        return ESP_ERR_NO_MEM;
    }
    const bus_budget budget = budget_start(DSI_OPEN_MS);
    while (atomic_load(&ctx.state) == DPI_OPENING && !expired(budget)) xiaotai_delay_ms(1);
    unsigned expected = DPI_OPENING;
    if (atomic_compare_exchange_strong(&ctx.state, &expected, DPI_ABANDONED)) {
        *abandoned = true;
        ESP_LOGW(DSI_TAG, "stage=open timeout_ms=%u", (unsigned)DSI_OPEN_MS);
        return ESP_ERR_TIMEOUT;
    }
    *panel = ctx.panel;
    return ctx.err;
}

/* IDF initializes scanout to FB0. Only passing a panel-owned buffer
 * to draw_bitmap switches it. This stream never exports one and only
 * submits external strips, even on routes with two framebuffers. */
static void bind_scanout(dsi_slot_t *slot)
{
    slot->fb = NULL;
    slot->dma_end = 0;
    if (!slot->dma2d_enabled) return;
    const size_t bytes = slot->stream_handle.width * slot->stream_handle.height * 2U;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CACHE);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_CACHE ||
        cap->major != XIAOTAI_CACHE_API_VERSION_MAJOR || !(cap->features & XIAOTAI_CACHE_BULK) ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_cache_ops_t)) return;
    const xiaotai_cache_ops_t *cache = cap->ops;
    const size_t line = cap->limit;
    void *fb = NULL;
    if (!cache->clean || !cache->invalidate || !line || (line & (line - 1)) || bytes % line ||
        esp_lcd_dpi_panel_get_frame_buffer(slot->dpi_panel, 1, &fb) != ESP_OK || !fb || (uintptr_t)fb % line) return;
    slot->cache = cache;
    slot->fb = fb;
    slot->line = line;
}

static xiaotai_err_t disp_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                               uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_NOT_FOUND;
    if (cfg->mode != XIAOTAI_DISPLAY_FULL && cfg->mode != XIAOTAI_DISPLAY_REGION)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->format != XIAOTAI_FORMAT_RGB565LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->width == 0u || cfg->height == 0u || cfg->rate_hz != 0u || cfg->channels != 0u)
        return XIAOTAI_ERR_INVALID_ARG;

    int lock_err = bus_registry_lock();
    if (lock_err) return lock_err;
    dsi_slot_t *slot = &s_slots[cfg->endpoint];
    if (!slot->routed) {
        bus_registry_unlock();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (!slot->open || !slot->dsi_bus) {
        bus_registry_unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (slot->disp_open) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (cfg->width != slot->route.h_size || cfg->height != slot->route.v_size) {
        bus_registry_unlock();
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const bus_dsi_route_t route = slot->route;
    slot->disp_open = true;
    bus_registry_unlock();

    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = (float)route.pixel_clock_hz / 1000000.0f,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = route.buffers,
        .video_timing = {
            .h_size = route.h_size,
            .v_size = route.v_size,
            .hsync_back_porch = route.hbp,
            .hsync_pulse_width = route.hsync,
            .hsync_front_porch = route.hfp,
            .vsync_back_porch = route.vbp,
            .vsync_pulse_width = route.vsync,
            .vsync_front_porch = route.vfp,
        },
    };
    esp_lcd_panel_handle_t panel = NULL;
    bool dma2d_enabled = false;
    bool abandoned = false;
    esp_err_t err = new_panel_dpi_on_core0(slot, &dpi_cfg, &panel, &abandoned);
    if (abandoned) return XIAOTAI_ERR_TIMEOUT;
    if (err == ESP_OK) {
        slot->done_sem = xSemaphoreCreateBinaryStatic(&slot->done_sem_buf);
        if (!slot->done_sem) err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        const esp_lcd_dpi_panel_event_callbacks_t cbs = {
            .on_color_trans_done = on_dpi_color_done,
        };
        err = esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, slot);
    }
    if (err == ESP_OK) {
        esp_err_t dma2d_err = esp_lcd_dpi_panel_enable_dma2d(panel);
        if (dma2d_err == ESP_OK) {
            dma2d_enabled = true;
        } else if (dma2d_err != ESP_ERR_NOT_SUPPORTED) {
            err = dma2d_err;
        }
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_init(panel);
    }
    if (err != ESP_OK) {
        /* ESP-IDF v6.1.1 esp_lcd_panel_dpi.c refuses esp_lcd_panel_del() while
         * DMA2D is still enabled; disable DMA2D before deleting the panel. If
         * either teardown step fails, log the error and retain the live panel
         * and slot state instead of blindly clearing them so hardware is never
         * reopened or its DSI bus closed beneath an un-released panel. */
        bool rollback_ok = true;
        if (panel && dma2d_enabled) {
            esp_err_t de = esp_lcd_dpi_panel_disable_dma2d(panel);
            if (de == ESP_OK) {
                dma2d_enabled = false;
            } else {
                ESP_LOGE(DSI_TAG, "disp_open rollback: disable_dma2d failed (err=%d)", (int)de);
                rollback_ok = false;
            }
        }
        if (panel && rollback_ok) {
            esp_err_t pe = esp_lcd_panel_del(panel);
            if (pe == ESP_OK) {
                panel = NULL;
            } else {
                ESP_LOGE(DSI_TAG, "disp_open rollback: panel_del failed (err=%d)", (int)pe);
                rollback_ok = false;
            }
        }
        if (rollback_ok) {
            if (slot->done_sem) {
                vSemaphoreDelete(slot->done_sem);
                slot->done_sem = NULL;
            }
            if (bus_registry_lock() == XIAOTAI_OK) {
                slot->disp_open = false;
                bus_registry_unlock();
            }
        } else {
            (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
            slot->dpi_panel = panel;
            slot->dma2d_enabled = dma2d_enabled;
            slot->disp_published = false;
            xiaotai_mutex_unlock(&slot->lock);
        }
        return map_esp_err(err);
    }

    (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
    slot->dpi_panel = panel;
    slot->dma2d_enabled = dma2d_enabled;
    slot->stream_handle = (struct xiaotai_stream){
        .endpoint = cfg->endpoint,
        .mode = cfg->mode,
        .width = cfg->width,
        .height = cfg->height,
        .closing = false,
    };
    slot->job_slot = (struct xiaotai_job){
        .endpoint = cfg->endpoint,
        .draw_err = XIAOTAI_OK,
        .dma_pending = false,
        .active = false,
    };
    slot->job_submitting = false;
    slot->job_collecting = false;
    slot->disp_tearing_down = false;
    bind_scanout(slot);
    slot->disp_published = true;
    xiaotai_mutex_unlock(&slot->lock);

    *alignment = 4u;
    *out = &slot->stream_handle;
    return XIAOTAI_OK;
}

static void report_draw(dsi_slot_t *slot, const char *stage, xiaotai_err_t err, bool completed,
                        int64_t resumed_us)
{
    const xiaotai_job_t *job = &slot->job_slot;
    if (err == XIAOTAI_OK && resumed_us - job->start_us < DSI_SLOW_MS * 1000) return;
    const unsigned count = err == XIAOTAI_ERR_TIMEOUT ? ++slot->timeouts :
                           err == XIAOTAI_OK ? ++slot->slow : ++slot->failures;
    if (count != 1 && count % 64 != 0) return;
    ESP_LOGW(DSI_TAG, "stage=%s dsi_submit_ms=%u dsi_done_ms=%d wait_ms=%u err=%d timeouts=%u slow=%u failures=%u",
             stage, (unsigned)((job->submitted_us - job->start_us) / 1000),
             completed && slot->done_us ? (int)((slot->done_us - job->start_us) / 1000) : -1,
             (unsigned)((resumed_us - job->submitted_us) / 1000),
             (int)err, slot->timeouts, slot->slow, slot->failures);
}

/* IDF DMA2D synchronizes a contiguous span including the gaps between
 * rows. For tall narrow bands copy synchronously into the same scanout,
 * writing back only touched lines. No borrowed source survives this call.
 * The single active job excludes any competing DMA writer or teardown. */
static xiaotai_err_t copy_band(dsi_slot_t *slot, const uint8_t *src, const xiaotai_buffer_t *b,
                               bus_budget budget)
{
    const size_t mask = slot->line - 1;
    const size_t pitch = slot->stream_handle.width * 2U;
    /* The previous DMA may have left speculative clean reads. Invalidate
     * their union once before the first CPU read/modify/write. */
    if (slot->dma_end) {
        xiaotai_err_t err = slot->cache->invalidate(slot->fb + slot->dma_begin, slot->dma_end - slot->dma_begin);
        slot->dma_end = 0;
        if (err != XIAOTAI_OK) {
            slot->fb = NULL; /* keep subsequent draws on the IDF path */
            return err;
        }
    }
    for (uint32_t y = 0; y < b->height; ++y) {
        if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
        const size_t off = (b->y + y) * pitch + b->x * 2U;
        const size_t begin = off & ~mask;
        const size_t end = (off + b->width * 2U + mask) & ~mask;
        memcpy(slot->fb + off, src + y * b->stride, b->width * 2U);
        xiaotai_err_t err = slot->cache->clean(slot->fb + begin, end - begin);
        if (err != XIAOTAI_OK) {
            slot->fb = NULL; /* leave recovery to the IDF writeback path */
            return err;
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                 const xiaotai_buffer_t *info, const uint8_t *reference,
                                 uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (!stream || !input || !info || !job || reference != NULL || output != NULL || capacity != 0u)
        return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_INVALID_ARG;

    dsi_slot_t *slot = &s_slots[stream->endpoint];
    if (stream != &slot->stream_handle ||
        !atomic_load_explicit(&slot->lock_ready, memory_order_acquire))
        return XIAOTAI_ERR_INVALID_STATE;

    if (!xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER))
        return XIAOTAI_ERR_BUSY;
    if (!slot->disp_open || !slot->disp_published || !slot->dpi_panel || !slot->done_sem ||
        stream->closing || slot->disp_tearing_down) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (slot->job_slot.active || slot->job_submitting) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_BUSY;
    }

    const uint32_t stream_mode = stream->mode;
    const uint32_t stream_w = stream->width;
    const uint32_t stream_h = stream->height;
    if (info->width == 0u || info->height == 0u ||
        (uint64_t)info->x + (uint64_t)info->width > (uint64_t)stream_w ||
        (uint64_t)info->y + (uint64_t)info->height > (uint64_t)stream_h) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (stream_mode == XIAOTAI_DISPLAY_FULL &&
        (info->x != 0u || info->y != 0u || info->width != stream_w || info->height != stream_h)) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_ARG;
    }

    const uint64_t row_bytes = (uint64_t)info->width * 2ULL;
    if (info->stride == 0u || (uint64_t)info->stride < row_bytes) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint64_t stride = (uint64_t)info->stride;
    if (stride > (uint64_t)DSI_DISPLAY_MAX_BYTES / (uint64_t)info->height) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    const uint64_t expected_bytes = stride * (uint64_t)info->height;
    if (info->capacity == 0u || info->capacity > DSI_DISPLAY_MAX_BYTES ||
        info->bytes == 0u || info->bytes > info->capacity ||
        (uint64_t)info->bytes != expected_bytes) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    /* Claim the single job slot before releasing slot->lock so a concurrent
     * disp_close() sees active == true and cannot tear down dpi_panel or
     * done_sem while draw_bitmap() / strided row waits are in flight. */
    slot->job_slot = (struct xiaotai_job){
        .endpoint = stream->endpoint,
        .draw_err = XIAOTAI_OK,
        .dma_pending = false,
        .active = true,
    };
    slot->job_submitting = true;
    esp_lcd_panel_handle_t panel = slot->dpi_panel;
    SemaphoreHandle_t done_sem = slot->done_sem;
    xiaotai_mutex_unlock(&slot->lock);

    const bus_budget budget = budget_start(DSI_ROW_WAIT_MS);
    xiaotai_err_t draw_err = XIAOTAI_OK;
    bool dma_pending = false;
    /* Packed quarter-width strips are one DMA2D transfer. Keep the CPU
     * path for thinner bands and tall padded sources (one draw per row). */
    const bool band = slot->fb && info->height >= 32 &&
                      (stride != row_bytes || info->width * 4U < stream_w);
    if (slot->fb && !band) {
        const size_t mask = slot->line - 1;
        const size_t begin = ((info->y * stream_w + info->x) * 2U) & ~mask;
        const size_t end = (((info->y + info->height - 1) * stream_w + info->x + info->width) * 2U + mask) & ~mask;
        if (!slot->dma_end || begin < slot->dma_begin) slot->dma_begin = begin;
        if (end > slot->dma_end) slot->dma_end = end;
    }
    if (band) {
        draw_err = copy_band(slot, input, info, budget);
    } else if (stride == row_bytes) {
        (void)xSemaphoreTake(done_sem, 0);
        esp_err_t e = esp_lcd_panel_draw_bitmap(panel,
                                                (int)info->x, (int)info->y,
                                                (int)(info->x + info->width),
                                                (int)(info->y + info->height),
                                                input);
        if (e == ESP_OK) {
            dma_pending = true;
        } else {
            draw_err = map_esp_err(e);
        }
    } else {
        /* Zero-allocation row-by-row copy when caller provides a padded stride.
         * If an intermediate row times out before on_color_trans_done fires,
         * keep dma_pending = true so wait()/cancel() MUST still drain the
         * in-flight DMA before the caller's pixel buffer is released. */
        for (uint32_t row = 0u; row < info->height; ++row) {
            if (expired(budget)) {
                draw_err = XIAOTAI_ERR_TIMEOUT;
                break;
            }
            (void)xSemaphoreTake(done_sem, 0);
            esp_err_t e = esp_lcd_panel_draw_bitmap(panel,
                                                    (int)info->x, (int)(info->y + row),
                                                    (int)(info->x + info->width),
                                                    (int)(info->y + row + 1u),
                                                    input + (size_t)row * (size_t)stride);
            if (e != ESP_OK) {
                draw_err = map_esp_err(e);
                break;
            }
            dma_pending = true;
            if (row + 1u < info->height) {
                if (!take_color_done(slot, ms_to_ticks(remaining(budget)))) {
                    draw_err = XIAOTAI_ERR_TIMEOUT;
                    break;
                }
                dma_pending = false;
            }
        }
    }

    (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
    slot->job_slot.draw_err = draw_err;
    slot->job_slot.dma_pending = dma_pending;
    slot->job_slot.start_us = budget.start;
    slot->job_slot.submitted_us = xiaotai_time_us();
    if (band || draw_err != XIAOTAI_OK)
        report_draw(slot, band ? "copy" : "submit", draw_err, false, slot->job_slot.submitted_us);
    slot->job_submitting = false;
    xiaotai_mutex_unlock(&slot->lock);
    *job = &slot->job_slot;
    return XIAOTAI_OK;
}

/* No manual FB rotation. Only IDF draws borrow the external strip.
 * Exactly one color-done per accepted draw, including synchronous CPU copy.
 * A timeout leaves that signal and the sole job reserved for the same loan. */
static xiaotai_err_t finish_job(xiaotai_job_t *job, uint32_t timeout_ms, const char *stage,
                                xiaotai_err_t *result)
{
    if (!job || job->endpoint >= DSI_ENDPOINTS)
        return XIAOTAI_ERR_INVALID_ARG;
    dsi_slot_t *slot = &s_slots[job->endpoint];
    if (job != &slot->job_slot ||
        !atomic_load_explicit(&slot->lock_ready, memory_order_acquire))
        return XIAOTAI_ERR_INVALID_STATE;

    if (!xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER))
        return XIAOTAI_ERR_BUSY;
    if (!job->active || slot->job_submitting) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (slot->job_collecting) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_BUSY;
    }
    if (job->dma_pending) {
        slot->job_collecting = true;
        xiaotai_mutex_unlock(&slot->lock);

        const bool taken = take_color_done(slot, ms_to_ticks(timeout_ms));
        const int64_t resumed_us = xiaotai_time_us();

        (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
        slot->job_collecting = false;
        if (!taken) {
            if (timeout_ms) report_draw(slot, stage, XIAOTAI_ERR_TIMEOUT, false, resumed_us);
            xiaotai_mutex_unlock(&slot->lock);
            return XIAOTAI_ERR_TIMEOUT;
        }
        job->dma_pending = false;
        report_draw(slot, "done", XIAOTAI_OK, true, resumed_us);
    }
    const xiaotai_err_t draw_err = job->draw_err;
    job->active = false;
    xiaotai_mutex_unlock(&slot->lock);

    if (result) *result = draw_err;

    return XIAOTAI_OK;
}

static xiaotai_err_t disp_wait(xiaotai_job_t *job, uint32_t timeout_ms,
                               xiaotai_err_t *result, uint32_t *produced)
{
    if (!result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = finish_job(job, timeout_ms, "wait", result);
    if (err == XIAOTAI_OK) *produced = 0u;
    return err;
}

static xiaotai_err_t disp_cancel(xiaotai_job_t *job, uint32_t timeout_ms)
{
    return finish_job(job, timeout_ms, "cancel", NULL);
}

static xiaotai_err_t disp_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!stream || stream->endpoint >= DSI_ENDPOINTS) return XIAOTAI_ERR_INVALID_ARG;
    dsi_slot_t *slot = &s_slots[stream->endpoint];
    if (stream != &slot->stream_handle ||
        !atomic_load_explicit(&slot->lock_ready, memory_order_acquire))
        return XIAOTAI_ERR_INVALID_STATE;

    if (!xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER))
        return XIAOTAI_ERR_BUSY;
    if (!slot->disp_open || !slot->disp_published) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    /* Stream contract (docs/framework/chip-interface.md): close stops further
     * admission immediately, even when an outstanding job returns BUSY. */
    stream->closing = true;
    if (slot->job_slot.active || slot->job_submitting || slot->job_collecting ||
        slot->disp_tearing_down) {
        xiaotai_mutex_unlock(&slot->lock);
        return XIAOTAI_ERR_BUSY;
    }
    slot->disp_tearing_down = true;
    esp_lcd_panel_handle_t panel = slot->dpi_panel;
    const bool dma2d_enabled = slot->dma2d_enabled;
    xiaotai_mutex_unlock(&slot->lock);

    if (panel && dma2d_enabled) {
        esp_err_t de = esp_lcd_dpi_panel_disable_dma2d(panel);
        if (de != ESP_OK) {
            (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
            slot->disp_tearing_down = false;
            xiaotai_mutex_unlock(&slot->lock);
            return map_esp_err(de);
        }
        (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
        slot->dma2d_enabled = false;
        xiaotai_mutex_unlock(&slot->lock);
    }
    if (panel) {
        esp_err_t e = esp_lcd_panel_del(panel);
        if (e != ESP_OK) {
            (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
            slot->disp_tearing_down = false;
            xiaotai_mutex_unlock(&slot->lock);
            return map_esp_err(e);
        }
        (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
        slot->dpi_panel = NULL;
        xiaotai_mutex_unlock(&slot->lock);
    }

    (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
    SemaphoreHandle_t sem = slot->done_sem;
    slot->done_sem = NULL;
    xiaotai_mutex_unlock(&slot->lock);
    if (sem) {
        vSemaphoreDelete(sem);
    }

    /* Acquire bus_registry_lock() before slot->lock to match dsi_close() lock order. */
    int lock_err = bus_registry_lock();
    if (lock_err) {
        (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
        slot->disp_tearing_down = false;
        xiaotai_mutex_unlock(&slot->lock);
        return lock_err;
    }
    (void)xiaotai_mutex_lock(&slot->lock, XIAOTAI_WAIT_FOREVER);
    slot->disp_published = false;
    slot->disp_tearing_down = false;
    slot->disp_open = false;
    xiaotai_mutex_unlock(&slot->lock);
    bus_registry_unlock();
    return XIAOTAI_OK;
}

const xiaotai_display_ops_t bus_display = {
    .open = disp_open,
    .acquire = NULL,
    .release = NULL,
    .submit = disp_submit,
    .wait = disp_wait,
    .cancel = disp_cancel,
    .close = disp_close,
};

#else /* !CONFIG_SOC_MIPI_DSI_SUPPORTED */

int bus_route_dsi(uint32_t endpoint, const bus_dsi_route_t *route)
{
    (void)endpoint;
    (void)route;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

#endif
