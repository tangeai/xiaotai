// SPDX-License-Identifier: MIT
#include "status_screen.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk_status.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/status_panel.h"
#include "live_ai.h"
#include "live_check.h"

#define TOUCH_EVERY 3U /* polls: the touch is read every 30 ms */

static struct {
    const xiaotai_display_t *display;
    const xiaotai_input_t *key;
    xiaotai_status_panel_t panel;
    xiaotai_signal_t changed;
    xiaotai_mutex_t lock; /* guards stats */
    status_screen_stats_t stats;
    xiaotai_task_t task;
    bool touched;
} s;

static void watcher(const xiaotai_desk_status_t *status, void *ctx)
{
    (void)status;
    (void)ctx;
    xiaotai_signal_give(&s.changed);
}

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    const xiaotai_rect_t rect = {area->x, area->y, area->width, area->height};
    return s.display->present(s.display->self, &rect, pixels);
}

static void count(uint32_t *field, uint32_t add)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *field += add;
    xiaotai_mutex_unlock(&s.lock);
}

xiaotai_err_t status_screen_key(void)
{
    /* On a resident device the main key starts or ends the AI conversation. */
    if (!live_resident()) return XIAOTAI_ERR_NOT_SUPPORTED;
    live_call_status_t call;
    live_call_status(&call);
    if (call.ringing) return live_call_request(LIVE_CALL_ANSWER, NULL);
    /* In an AI conversation the key says "done": the agent answers now. */
    if (live_ai_state(NULL, NULL) == LIVE_AI_TALKING && live_session_kind() == LIVE_KIND_AI)
        return live_ai_request(LIVE_AI_SUBMIT);
    return live_ai_request(LIVE_AI_TOGGLE);
}

xiaotai_err_t status_screen_touch(uint16_t x, uint16_t y, bool *hit)
{
    *hit = s.display && xiaotai_status_panel_button_hit(&s.panel, x, y);
    if (!*hit) return XIAOTAI_OK;
    live_call_status_t call;
    live_call_status(&call);
    /* The button answers a ring, otherwise starts or ends the session. */
    return call.ringing ? live_call_request(LIVE_CALL_ANSWER, NULL) : live_ai_request(LIVE_AI_TOGGLE);
}

static void poll_inputs(unsigned tick)
{
    if (s.key) {
        const uint32_t events = s.key->poll(s.key->self);
        count(&s.stats.key_polls, 1);
        if (events & XIAOTAI_INPUT_PRESSED) {
            count(&s.stats.key_presses, 1);
            if (xiaotai_desk_report_key(s.key->desc.role) != XIAOTAI_OK) count(&s.stats.report_errors, 1);
            const xiaotai_err_t err = status_screen_key();
            if (err != XIAOTAI_ERR_NOT_SUPPORTED) printf("status screen: key -> AI 0x%x\n", (unsigned)err);
        }
    }
    if (!s.display->read_touch || tick % TOUCH_EVERY) return;
    xiaotai_touch_point_t point = {0};
    size_t points = 0;
    const xiaotai_err_t err = s.display->read_touch(s.display->self, &point, 1, &points);
    count(&s.stats.touch_polls, 1);
    if (err != XIAOTAI_OK) {
        count(&s.stats.touch_errors, 1);
        return;
    }
    /* A touch is the moment a finger lands. */
    if (points && !s.touched) {
        count(&s.stats.touches, 1);
        if (xiaotai_desk_report_touch(point.x, point.y) != XIAOTAI_OK) count(&s.stats.report_errors, 1);
        bool hit = false;
        const xiaotai_err_t err = status_screen_touch(point.x, point.y, &hit);
        if (hit) printf("status screen: button -> AI 0x%x\n", (unsigned)err);
    }
    s.touched = points != 0;
}

static void redraw(void)
{
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    if (s.panel.drawn && status.revision == s.stats.drawn_revision && !strcmp(s.panel.button, s.panel.shown_button))
        return;
    /* A Wi-Fi redraw is one that changed what the screen already showed. */
    const bool was_drawn = s.panel.drawn;
    char wifi_before[XIAOTAI_DESK_STATUS_LINE_MAX];
    snprintf(wifi_before, sizeof wifi_before, "%s", s.panel.shown[1].text);
    const int64_t began = xiaotai_time_us();
    unsigned painted = 0;
    const xiaotai_err_t err = xiaotai_status_panel_draw(&s.panel, &status, &painted);
    const uint32_t ms = (uint32_t)((xiaotai_time_us() - began) / 1000);
    const bool network = err == XIAOTAI_OK && was_drawn && strcmp(wifi_before, s.panel.shown[1].text) != 0;
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    if (err == XIAOTAI_OK) {
        s.stats.drawn_revision = status.revision;
        ++s.stats.draws;
        s.stats.bands += painted;
        if (network) ++s.stats.network_redraws;
        if (ms > s.stats.max_draw_ms) s.stats.max_draw_ms = ms;
        if (ms > STATUS_SCREEN_SLOW_MS) ++s.stats.slow_draws;
    } else {
        ++s.stats.draw_errors;
    }
    xiaotai_mutex_unlock(&s.lock);
    if (err != XIAOTAI_OK) {
        printf("status screen: draw 0x%x\n", (unsigned)err);
    } else {
        /* The Wi-Fi line carries the address generation only, never an address. */
        printf("status screen: update %" PRIu32 ", %u band(s) in %" PRIu32 " ms; %s\n", status.revision, painted, ms,
               s.panel.shown[1].text);
    }
}

static void screen_task(void *arg)
{
    (void)arg;
    for (unsigned tick = 0;; ++tick) {
        /* Wakes early on a change; otherwise once per key poll. */
        (void)xiaotai_signal_take(&s.changed, XIAOTAI_INPUT_POLL_MS);
        poll_inputs(tick);
        /* The title's button follows the AI conversation of a resident device. */
        const live_ai_state_t ai = live_ai_state(NULL, NULL);
        live_call_status_t call;
        live_call_status(&call);
        xiaotai_status_panel_set_button(&s.panel, ai == LIVE_AI_OFF    ? ""
                                                  : call.ringing       ? "ANSWER"
                                                  : ai == LIVE_AI_IDLE ? "AI TALK"
                                                                       : "HANG UP");
        redraw();
    }
}

xiaotai_err_t status_screen_prepare(void)
{
    xiaotai_err_t err = xiaotai_signal_init(&s.changed);
    if (err == XIAOTAI_OK) err = xiaotai_mutex_init(&s.lock);
    if (err == XIAOTAI_OK) xiaotai_desk_status_watch(watcher, NULL);
    return err;
}

xiaotai_err_t status_screen_start(void)
{
    s.display = xiaotai_hal_display(0);
    s.key = xiaotai_hal_input(0);
    if (!s.display || !s.display->present) return XIAOTAI_ERR_NOT_FOUND;
    const xiaotai_display_desc_t *desc = &s.display->desc;
    /* One text band (24 rows at this size) per present: a band redraw is one
     * transfer, and the strip costs 24 rows of DMA memory instead of the
     * display's whole transfer size. */
    uint16_t rows = (uint16_t)(desc->transfer_pixels / desc->width);
    if (rows > STATUS_SCREEN_STRIP_ROWS) rows = STATUS_SCREEN_STRIP_ROWS;
    uint16_t *strip = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, desc->buffer_align ? desc->buffer_align : 4,
                                          (size_t)rows * desc->width * sizeof(uint16_t));
    if (!strip) return XIAOTAI_ERR_NO_MEM;
    const xiaotai_status_panel_config_t config = {
        .width = desc->width, .height = desc->height, .strip = strip, .strip_rows = rows,
        .swap_bytes = (desc->flags & XIAOTAI_DISPLAY_SWAP_BYTES) != 0, .present = present};
    xiaotai_err_t err = xiaotai_status_panel_init(&s.panel, &config);
    if (err == XIAOTAI_OK) {
        const xiaotai_task_config_t task = {.name = "status_screen", .entry = screen_task, .stack_bytes = 4096,
                                            .stack = XIAOTAI_MEM_INTERNAL, .priority = 3, .core = XIAOTAI_CORE_ANY};
        err = xiaotai_task_create(&task, &s.task);
    }
    if (err != XIAOTAI_OK) xiaotai_mem_free(strip);
    else xiaotai_signal_give(&s.changed);
    return err;
}

void status_screen_stats(status_screen_stats_t *out)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *out = s.stats;
    xiaotai_mutex_unlock(&s.lock);
}
