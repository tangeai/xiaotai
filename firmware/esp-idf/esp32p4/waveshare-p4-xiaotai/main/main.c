// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4 3.5" board (chip revision 3.x), 3.0 basic build: brings
 * up the board table through the hardware abstraction, checks it against the
 * product's needs, starts the framework with the desk sample and runs its
 * fixed self-test (the same script as the Windows sample and the ESP32-S31
 * build), and checks the display: a test picture, the backlight and one touch
 * poll. Everything goes to the console on UART0. */
#include <inttypes.h>
#include <stdio.h>

#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

/* products/waveshare-p4-basic: ai_talk on a touch screen with voice. */
#define PRODUCT_NEEDS (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH)

static void line(const char *text, void *ctx)
{
    (void)ctx;
    printf("%s\n", text);
}

static void report_line(void *ctx, const char *text) { line(text, ctx); }

static uint16_t rgb565_wire(uint8_t r, uint8_t g, uint8_t b)
{
    const uint16_t v = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
    return (uint16_t)((v >> 8) | (v << 8)); /* XIAOTAI_DISPLAY_SWAP_BYTES: high byte first */
}

/* Bring-up picture: eight colour bars, a white 40-pixel grid and a frame. */
static uint16_t test_pixel(unsigned x, unsigned y, unsigned width, unsigned height)
{
    static const uint8_t bars[8][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
                                       {255, 0, 255}, {255, 0, 0}, {0, 0, 255}, {0, 0, 0}};
    if (x < 2 || y < 2 || x >= width - 2 || y >= height - 2) return rgb565_wire(255, 128, 0);
    if (x % 40 == 0 || y % 40 == 0) return rgb565_wire(255, 255, 255);
    const uint8_t *c = bars[x * 8 / width];
    return rgb565_wire(c[0], c[1], c[2]);
}

/* Opens display 0, draws the picture strip by strip, turns the backlight on
 * and polls the touch once. Returns the number of failed steps. */
static unsigned display_check(void)
{
    const xiaotai_display_t *display = xiaotai_hal_display(0);
    if (!display) {
        printf("display: none\n");
        return 1;
    }
    unsigned failures = 0;
    const xiaotai_display_desc_t *desc = &display->desc;
    int64_t began = xiaotai_time_us();
    xiaotai_err_t err = display->open(display->self, NULL);
    printf("display open 0x%x in %u ms: %ux%u rgb565, touch %s\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)desc->width, (unsigned)desc->height,
           desc->touch ? "yes" : "no");
    if (err != XIAOTAI_OK) return 1;
    const unsigned rows = desc->transfer_pixels / desc->width;
    uint16_t *strip = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, desc->buffer_align ? desc->buffer_align : 4,
                                          (size_t)rows * desc->width * sizeof(uint16_t));
    if (!strip) {
        printf("display strip: no memory\n");
        return 1;
    }
    unsigned strips = 0;
    began = xiaotai_time_us();
    for (unsigned y = 0; y < desc->height; y += rows) {
        const unsigned n = desc->height - y < rows ? desc->height - y : rows;
        for (unsigned r = 0; r < n; ++r)
            for (unsigned x = 0; x < desc->width; ++x)
                strip[r * desc->width + x] = test_pixel(x, y + r, desc->width, desc->height);
        const xiaotai_rect_t area = {0, (uint16_t)y, desc->width, (uint16_t)n};
        err = display->present(display->self, &area, strip);
        if (err != XIAOTAI_OK) {
            printf("display present at row %u: 0x%x\n", y, (unsigned)err);
            ++failures;
            break;
        }
        ++strips;
    }
    printf("display frame: %u strips of %u rows in %u ms\n", strips, rows,
           (unsigned)((xiaotai_time_us() - began) / 1000));
    xiaotai_mem_free(strip);
    err = display->set_backlight ? display->set_backlight(display->self, 100) : XIAOTAI_OK;
    printf("display backlight 100%%: 0x%x\n", (unsigned)err);
    if (err != XIAOTAI_OK) ++failures;
    if (display->read_touch) {
        xiaotai_touch_point_t point = {0};
        size_t count = 0;
        err = display->read_touch(display->self, &point, 1, &count);
        printf("touch poll: 0x%x, %u point(s)\n", (unsigned)err, (unsigned)count);
        if (err != XIAOTAI_OK) ++failures;
    }
    return failures;
}

static void print_memory(void)
{
    xiaotai_mem_stats_t internal, bulk;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &bulk);
    xiaotai_mem_failure_t failure;
    xiaotai_mem_failure(&failure);
    printf("memory internal free %u min %u largest %u; bulk%s free %u min %u; alloc failures %u%s\n",
           (unsigned)internal.free, (unsigned)internal.minimum_free, (unsigned)internal.largest_block,
           xiaotai_mem_has_external() ? " (PSRAM)" : "", (unsigned)bulk.free, (unsigned)bulk.minimum_free,
           (unsigned)failure.failures, failure.installed ? "" : " (hook not installed)");
}

void app_main(void)
{
    printf("xiaotai 3.0 basic: Waveshare ESP32-P4\n");
    const xiaotai_err_t hal = xiaotai_hal_init();
    xiaotai_board_identity_t identity;
    xiaotai_hal_identity(&identity);
    printf("hal init 0x%x: %s rev %s (%s, %s)\n", (unsigned)hal, identity.model, identity.revision,
           identity.profile_model, identity.profile_chip);
    xiaotai_hal_report(report_line, NULL);
    uint32_t missing = 0;
    const xiaotai_err_t need = xiaotai_hal_require(PRODUCT_NEEDS, &missing);
    printf("product needs 0x%" PRIx32 ": %s, missing 0x%" PRIx32 "\n", (uint32_t)PRODUCT_NEEDS,
           need == XIAOTAI_OK ? "met" : "not met", missing);

    const unsigned display_failures = display_check();
    printf("display check: %u failures\n", display_failures);
    xiaotai_hal_report(report_line, NULL);

    const xiaotai_module_t *modules[] = {xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    if (xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
    print_memory();
}
