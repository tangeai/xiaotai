// SPDX-License-Identifier: MIT
/* Standalone bring-up: start the selected framework modules and show the home application. */
#include <stdio.h>
#include "xiaotai_product_config.h"
#include "xiaotai/framework.h"
#ifdef ESP_PLATFORM
#include "xiaotai/hal.h"
#endif
#if XIAOTAI_ENABLE_CALL || XIAOTAI_ENABLE_WECHAT || XIAOTAI_ENABLE_VIDEO_CALL
#include "xiaotai/call.h"
#endif
#if XIAOTAI_ENABLE_WECHAT
#include "xiaotai/contacts.h"
#endif
#if XIAOTAI_ENABLE_AI_TALK
#include "xiaotai/ai_chat.h"
#endif
#if XIAOTAI_ENABLE_ROOM
#include "xiaotai/intercom.h"
#endif

#if XIAOTAI_ENABLE_DISPLAY
#include "status_panel_font.h"
#include "xiaotai/status_panel.h"
#if XIAOTAI_ENABLE_COLOR
#include "xiaotai/touch_ui.h"
#endif

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
#ifdef ESP_PLATFORM
    const xiaotai_display_t *display = ctx;
    const xiaotai_rect_t rect = {area->x, area->y, area->width, area->height};
    return display->present(display->self, &rect, pixels);
#else
    (void)ctx;
    (void)area;
    (void)pixels;
    return XIAOTAI_OK;
#endif
}

static xiaotai_err_t show_home(void)
{
    void *ctx = NULL;
    unsigned width = XIAOTAI_SCREEN_WIDTH, height = XIAOTAI_SCREEN_HEIGHT;
#ifdef ESP_PLATFORM
    const xiaotai_display_t *display = xiaotai_hal_display(0);
    if (!display || display->open(display->self, NULL) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    ctx = (void *)display;
    width = display->desc.width;
    height = display->desc.height;
#endif
    static uint16_t row[XIAOTAI_SCREEN_WIDTH + XIAOTAI_SCREEN_HEIGHT];
    if (width > sizeof(row) / sizeof(row[0])) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_ENABLE_COLOR
    static xiaotai_ui_t ui;
    static xiaotai_ui_view_t view;
    const xiaotai_status_panel_config_t config = {
        .width = width, .height = height, .strip = row, .strip_rows = 1,
        .swap_bytes = true, .present = present, .ctx = ctx,
    };
    xiaotai_err_t err = xiaotai_ui_init(&ui, &config);
    if (err != XIAOTAI_OK) return err;
    snprintf(view.title, sizeof(view.title), "%s", xiaotai_app_home());
    snprintf(view.lines[0].text, sizeof(view.lines[0].text), "%s", XIAOTAI_PRODUCT_FEATURES);
    err = xiaotai_ui_draw(&ui, &view, NULL);
    if (err != XIAOTAI_OK) return err;
#else
    const char *title = xiaotai_app_home();
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) row[x] = 0;
        for (unsigned i = 0; y < STATUS_PANEL_GLYPH_ROWS && title[i] && i * 6 + 5 <= width; ++i) {
            unsigned c = (unsigned char)title[i];
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (c < STATUS_PANEL_FIRST_CHAR || c >= STATUS_PANEL_FIRST_CHAR + STATUS_PANEL_GLYPHS) continue;
            unsigned bits = status_panel_font[c - STATUS_PANEL_FIRST_CHAR][y];
            for (unsigned x = 0; x < 5; ++x) row[i * 6 + x] = bits & (16u >> x) ? 0xffff : 0;
        }
        const xiaotai_status_panel_area_t area = {0, y, width, 1};
        xiaotai_err_t err = present(&area, row, ctx);
        if (err != XIAOTAI_OK) return err;
    }
#endif
#ifdef ESP_PLATFORM
    if (display->set_backlight) return display->set_backlight(display->self, 100);
#endif
    return XIAOTAI_OK;
}
#endif

static xiaotai_err_t start_product(void)
{
    uint32_t available = XIAOTAI_PRODUCT_NEEDS_MASK;
#ifdef ESP_PLATFORM
    xiaotai_err_t hal = xiaotai_hal_init();
    if (hal != XIAOTAI_OK) return hal;
    available = xiaotai_hal_needs();
    if ((available & XIAOTAI_PRODUCT_NEEDS_MASK) != XIAOTAI_PRODUCT_NEEDS_MASK)
        return XIAOTAI_ERR_INVALID_STATE;
#endif
    static const xiaotai_module_t *modules[3];
    size_t count = 0;
#if XIAOTAI_ENABLE_CALL || XIAOTAI_ENABLE_WECHAT || XIAOTAI_ENABLE_VIDEO_CALL
    modules[count++] = xiaotai_call_module();
#endif
#if XIAOTAI_ENABLE_WECHAT
    static xiaotai_contacts_t book;
    static xiaotai_contact_t storage[8];
    if (xiaotai_contacts_init(&book, storage, 8) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
#endif
#if XIAOTAI_ENABLE_AI_TALK
    modules[count++] = xiaotai_ai_chat_module();
#endif
#if XIAOTAI_ENABLE_ROOM
    modules[count++] = xiaotai_intercom_module();
#endif
    static const xiaotai_application_t apps[] = {XIAOTAI_PRODUCT_APPS};
    static const xiaotai_application_t *entries[sizeof(apps) / sizeof(apps[0])];
    const size_t length = sizeof(entries) / sizeof(entries[0]);
    for (size_t i = 0; i < length; ++i) entries[i] = &apps[i];
    const xiaotai_framework_config_t config = {
        .modules = modules, .module_count = count, .applications = entries, .application_count = length,
        .home = XIAOTAI_PRODUCT_HOME, .available_needs = available, .reserve_owner_terminal = true,
    };
    xiaotai_err_t err = xiaotai_framework_start(&config);
    if (err != XIAOTAI_OK) return err;
    printf("home=%s profile=%s features=%s\n", xiaotai_app_home(), XIAOTAI_PRODUCT_INTERACTION,
           XIAOTAI_PRODUCT_FEATURES);
#if XIAOTAI_ENABLE_DISPLAY
    return show_home();
#else
    return XIAOTAI_OK;
#endif
}

#ifdef ESP_PLATFORM
void app_main(void)
{
    printf("product start: %d\n", (int)start_product());
}
#else
int main(void)
{
    xiaotai_err_t err = start_product();
    if (err != XIAOTAI_OK) fprintf(stderr, "product start failed: %d\n", (int)err);
    xiaotai_framework_reset();
    return err == XIAOTAI_OK ? 0 : 1;
}
#endif
