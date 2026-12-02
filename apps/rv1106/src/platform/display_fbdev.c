#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static uint32_t pack_channel(uint8_t value, struct fb_bitfield bit)
{
    if (!bit.length) return 0;
    uint32_t maximum = (1u << bit.length) - 1u;
    uint32_t scaled = ((uint32_t)value * maximum + 127u) / 255u;
    if (bit.msb_right) {
        uint32_t reversed = 0;
        for (uint32_t i = 0; i < bit.length; ++i) reversed = (reversed << 1) | ((scaled >> i) & 1u);
        scaled = reversed;
    }
    return scaled << bit.offset;
}

static int valid_layout(const struct fb_fix_screeninfo *fix, const struct fb_var_screeninfo *var)
{
    if (!var->xres || !var->yres || var->xres > 2048 || var->yres > 2048 ||
        (var->bits_per_pixel != 16 && var->bits_per_pixel != 32) ||
        fix->type != FB_TYPE_PACKED_PIXELS || fix->visual != FB_VISUAL_TRUECOLOR ||
        var->grayscale || var->nonstd || !var->red.length || !var->green.length || !var->blue.length)
        return 0;
    uint32_t used = 0;
    const struct fb_bitfield fields[] = {var->red, var->green, var->blue, var->transp};
    for (unsigned i = 0; i < 4; ++i) {
        struct fb_bitfield field = fields[i];
        if (!field.length) continue;
        if (field.length > 16 || field.offset >= var->bits_per_pixel ||
            field.length > var->bits_per_pixel - field.offset) return 0;
        uint32_t mask = ((1u << field.length) - 1u) << field.offset;
        if (used & mask) return 0;
        used |= mask;
    }
    uint64_t xend = (uint64_t)var->xoffset + var->xres;
    uint64_t yend = (uint64_t)var->yoffset + var->yres;
    unsigned bytes = var->bits_per_pixel / 8u;
    if (xend > var->xres_virtual || yend > var->yres_virtual || xend * bytes > fix->line_length) return 0;
    return (yend - 1u) * fix->line_length + xend * bytes <= fix->smem_len;
}

static void write_pixel(uint8_t *memory, const struct fb_fix_screeninfo *fix,
                       const struct fb_var_screeninfo *var, unsigned x, unsigned y,
                       uint8_t red, uint8_t green, uint8_t blue)
{
    unsigned bytes = var->bits_per_pixel / 8u;
    uint32_t packed = pack_channel(red, var->red) | pack_channel(green, var->green) |
                      pack_channel(blue, var->blue) | pack_channel(255, var->transp);
    size_t offset = ((size_t)y + var->yoffset) * fix->line_length + ((size_t)x + var->xoffset) * bytes;
    if (bytes == 2) { uint16_t value = (uint16_t)packed; memcpy(memory + offset, &value, sizeof(value)); }
    else memcpy(memory + offset, &packed, sizeof(packed));
}

/* Little-endian LVGL pixels share the RGB byte positions with XRGB8888.
 * The high byte is unused by this framebuffer format. Keep the generic
 * conversion for layouts that give it an alpha meaning. */
static int native_xrgb32_layout(const struct fb_var_screeninfo *var)
{
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
    (void)var;
    return 0;
#else
    return var->bits_per_pixel==32 && !var->transp.length &&
        var->red.offset==16 && var->red.length==8 && !var->red.msb_right &&
        var->green.offset==8 && var->green.length==8 && !var->green.msb_right &&
        var->blue.offset==0 && var->blue.length==8 && !var->blue.msb_right;
#endif
}

static int map_axis(int value, int minimum, int maximum, unsigned extent, int invert)
{
    if (extent < 2 || maximum <= minimum) return 0;
    int64_t raw = value;
    if (raw < minimum) raw = minimum;
    if (raw > maximum) raw = maximum;
    int64_t range = (int64_t)maximum - minimum;
    int result = (int)(((raw - minimum) * (extent - 1u) + range / 2) / range);
    return invert ? (int)extent - 1 - result : result;
}

#include "ui_platform.h"
#include "lvgl.h"
#include <glob.h>
#include <pthread.h>
#include <stdarg.h>
#include <strings.h>
#include <sys/stat.h>

#if LV_COLOR_DEPTH != 32
#error "This platform port requires LV_COLOR_DEPTH=32"
#endif

#define TOUCH_SLOTS 16
#define DRAW_ROWS 40
typedef struct { int active, x, y, have_x, have_y; } TouchSlot;
typedef struct {
    int opened, fb, input, owner_valid;
    pthread_t owner;
    unsigned width, height;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    uint8_t *mapped;
    int native_xrgb;
    lv_color_t *draw_a, *draw_b;
    lv_disp_draw_buf_t draw;
    lv_disp_drv_t display_driver;
    lv_indev_drv_t touch_driver;
    lv_disp_t *display;
    lv_indev_t *touch;
    struct input_absinfo abs_x, abs_y;
    int multi, slot_count, slot_min, current_slot, selected_slot;
    int pressed, point_x, point_y, sync_dropped, swap_xy, invert_x, invert_y;
    TouchSlot slots[TOUCH_SLOTS];
    uint64_t retry_touch;
    char backlight[PATH_MAX];
    char error[256];
} Platform;
static Platform platform = {.fb = -1, .input = -1, .selected_slot = -1};

static int fail(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(platform.error, sizeof(platform.error), format, args);
    va_end(args);
    return -1;
}

static int owned(void)
{
    return !platform.owner_valid || pthread_equal(platform.owner, pthread_self());
}

uint64_t ui_platform_millis(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}


const char *ui_platform_error(void) { return platform.error; }

static int option_bool(const char *name, int *out)
{
    const char *value = getenv(name);
    if (!value || !*value || !strcmp(value, "0")) { *out = 0; return 0; }
    if (!strcmp(value, "1")) { *out = 1; return 0; }
    return fail("%s must be 0 or 1", name);
}

static void flush_display(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *colors)
{
    if (!owned() || !platform.opened || area->x2 < area->x1 || area->y2 < area->y1) {
        lv_disp_flush_ready(driver); return;
    }
    int left = area->x1 < 0 ? 0 : area->x1;
    int top = area->y1 < 0 ? 0 : area->y1;
    int right = area->x2 >= (int)platform.width ? (int)platform.width - 1 : area->x2;
    int bottom = area->y2 >= (int)platform.height ? (int)platform.height - 1 : area->y2;
    if(left>right || top>bottom){lv_disp_flush_ready(driver);return;}
    size_t source_width = (size_t)((int32_t)area->x2 - area->x1 + 1);
    size_t copy_width = (size_t)(right-left+1);
    const lv_color_t *src = colors + (size_t)(top-area->y1)*source_width + (size_t)(left-area->x1);
    if (platform.native_xrgb) {
        size_t stride = platform.fix.line_length;
        size_t row_bytes = copy_width * sizeof(*src);
        uint8_t *dst = platform.mapped + ((size_t)top+platform.var.yoffset)*stride +
                       ((size_t)left+platform.var.xoffset)*sizeof(*src);
        if (row_bytes == stride && copy_width == source_width) {
            memcpy(dst, src, row_bytes * (size_t)(bottom-top+1));
        } else {
            for (size_t row = 0; row < (size_t)(bottom-top+1); ++row)
                memcpy(dst + row*stride, src + row*source_width, row_bytes);
        }
    } else {
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                lv_color_t pixel = src[(size_t)(y-top)*source_width + (size_t)(x-left)];
                write_pixel(platform.mapped, &platform.fix, &platform.var, (unsigned)x, (unsigned)y,
                            pixel.ch.red, pixel.ch.green, pixel.ch.blue);
            }
        }
    }
    lv_disp_flush_ready(driver);
}

static void clear_touch(void)
{
    memset(platform.slots, 0, sizeof(platform.slots));
    platform.pressed = 0;
    platform.current_slot = 0;
    platform.selected_slot = -1;
    platform.sync_dropped = 0;
}

static int goodix_name(const char *name)
{
    char lower[256];
    size_t i;
    for (i = 0; i < sizeof(lower) - 1 && name[i]; ++i) {
        char c = name[i]; lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 'a' - 'A') : c;
    }
    lower[i] = 0;
    return strstr(lower, "goodix") != NULL || strstr(lower, "gt911") != NULL;
}

static void resync_touch(void);

static int try_touch(const char *path, int explicit_device)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    char name[256] = {0};
    if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0 || (!explicit_device && !goodix_name(name))) {
        close(fd); return -1;
    }
    struct input_absinfo x, y, slot;
    int multi = ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &x) == 0 &&
                ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &y) == 0;
    if (!multi && (ioctl(fd, EVIOCGABS(ABS_X), &x) || ioctl(fd, EVIOCGABS(ABS_Y), &y))) { close(fd); return -1; }
    if (x.maximum <= x.minimum || y.maximum <= y.minimum) { close(fd); return -1; }
    platform.slot_min = 0;
    platform.slot_count = 1;
    if (multi && ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0) {
        if (slot.minimum < 0 || slot.maximum < slot.minimum || slot.maximum - slot.minimum >= TOUCH_SLOTS) { close(fd); return -1; }
        platform.slot_min = slot.minimum;
        platform.slot_count = slot.maximum - slot.minimum + 1;
    }
    clear_touch();
    platform.multi = multi;
    platform.abs_x = x; platform.abs_y = y;
    platform.input = fd;
    resync_touch();
    fprintf(stderr, "ui: touch %s name=%s axes=%d..%d,%d..%d slots=%d\n", path, name, x.minimum, x.maximum, y.minimum, y.maximum, platform.slot_count);
    return 0;
}

static void discover_touch(void)
{
    if (platform.input >= 0 || ui_platform_millis() < platform.retry_touch) return;
    platform.retry_touch = ui_platform_millis() + 2000;
    const char *explicit_path = getenv("LUCKFOX_UI_TOUCH_DEVICE");
    if (explicit_path && *explicit_path) { (void)try_touch(explicit_path, 1); return; }
    glob_t found = {0};
    if (glob("/dev/input/event*", 0, NULL, &found) == 0) {
        for (size_t i = 0; i < found.gl_pathc && platform.input < 0; ++i) (void)try_touch(found.gl_pathv[i], 0);
    }
    globfree(&found);
}

static void sync_touch_point(void)
{
    int chosen = platform.selected_slot;
    if (chosen < 0 || chosen >= platform.slot_count || !platform.slots[chosen].active)
        for (chosen = 0; chosen < platform.slot_count && !platform.slots[chosen].active; ++chosen) {}
    if (chosen >= platform.slot_count) { platform.selected_slot = -1; platform.pressed = 0; return; }
    TouchSlot *slot = &platform.slots[chosen];
    if (!slot->have_x || !slot->have_y) { platform.pressed = 0; return; }
    platform.selected_slot = chosen;
    int x = platform.swap_xy ? slot->y : slot->x;
    int y = platform.swap_xy ? slot->x : slot->y;
    struct input_absinfo ax = platform.swap_xy ? platform.abs_y : platform.abs_x;
    struct input_absinfo ay = platform.swap_xy ? platform.abs_x : platform.abs_y;
    platform.point_x = map_axis(x, ax.minimum, ax.maximum, platform.width, platform.invert_x);
    platform.point_y = map_axis(y, ay.minimum, ay.maximum, platform.height, platform.invert_y);
    platform.pressed = 1;
}

static void resync_touch(void)
{
    clear_touch();
    if (platform.multi) {
        int tracking[TOUCH_SLOTS + 1] = {ABS_MT_TRACKING_ID};
        int xs[TOUCH_SLOTS + 1] = {ABS_MT_POSITION_X};
        int ys[TOUCH_SLOTS + 1] = {ABS_MT_POSITION_Y};
        size_t length = sizeof(int) * (size_t)(platform.slot_count + 1);
        if (ioctl(platform.input, EVIOCGMTSLOTS(length), tracking) ||
            ioctl(platform.input, EVIOCGMTSLOTS(length), xs) || ioctl(platform.input, EVIOCGMTSLOTS(length), ys)) return;
        for (int i = 0; i < platform.slot_count; ++i) {
            platform.slots[i] = (TouchSlot){tracking[i + 1] >= 0, xs[i + 1], ys[i + 1], 1, 1};
        }
        struct input_absinfo slot;
        if (!ioctl(platform.input, EVIOCGABS(ABS_MT_SLOT), &slot)) platform.current_slot = slot.value - platform.slot_min;
    } else {
        struct input_absinfo x, y;
        unsigned char keys[(KEY_MAX + 8) / 8] = {0};
        if (ioctl(platform.input, EVIOCGABS(ABS_X), &x) || ioctl(platform.input, EVIOCGABS(ABS_Y), &y) ||
            ioctl(platform.input, EVIOCGKEY(sizeof(keys)), keys) < 0) return;
        platform.slots[0] = (TouchSlot){!!(keys[BTN_TOUCH / 8] & (1u << (BTN_TOUCH % 8))), x.value, y.value, 1, 1};
    }
    sync_touch_point();
}

static void touch_event(const struct input_event *event)
{
    if (event->type == EV_SYN && event->code == SYN_DROPPED) { platform.sync_dropped = 1; platform.pressed = 0; return; }
    if (platform.sync_dropped) {
        if (event->type == EV_SYN && event->code == SYN_REPORT) resync_touch();
        return;
    }
    if (event->type == EV_SYN && event->code == SYN_REPORT) { sync_touch_point(); return; }
    if (event->type == EV_ABS && event->code == ABS_MT_SLOT && platform.multi) {
        platform.current_slot = event->value - platform.slot_min; return;
    }
    int index = platform.multi ? platform.current_slot : 0;
    if (index < 0 || index >= platform.slot_count) return;
    TouchSlot *slot = &platform.slots[index];
    if (event->type == EV_ABS) {
        if (platform.multi && event->code == ABS_MT_TRACKING_ID) {
            slot->active = event->value >= 0;
            /* Coordinates may be omitted when the new contact starts at the
             * previous position, so retain the last valid coordinate values. */
        } else if (event->code == (platform.multi ? ABS_MT_POSITION_X : ABS_X)) {
            slot->x = event->value; slot->have_x = 1;
        } else if (event->code == (platform.multi ? ABS_MT_POSITION_Y : ABS_Y)) {
            slot->y = event->value; slot->have_y = 1;
        }
    } else if (!platform.multi && event->type == EV_KEY && event->code == BTN_TOUCH) slot->active = event->value != 0;
}

static void read_touch(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    discover_touch();
    int report_seen = 0;
    /* Return each complete report separately so a quick press and release do
     * not collapse into a release before LVGL has observed the press. */
    for (unsigned batch = 0; platform.input >= 0 && batch < 64; ++batch) {
        struct input_event event;
        ssize_t count = read(platform.input, &event, sizeof(event));
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (count < 0 && errno == EINTR) continue;
        if (count != (ssize_t)sizeof(event)) {
            close(platform.input); platform.input = -1; clear_touch(); break;
        }
        touch_event(&event);
        if (event.type == EV_SYN && event.code == SYN_REPORT) { report_seen = 1; break; }
    }
    data->point.x = (lv_coord_t)platform.point_x;
    data->point.y = (lv_coord_t)platform.point_y;
    data->state = platform.pressed ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
    data->continue_reading = report_seen != 0;
}

static void find_backlight(void)
{
    const char *explicit_path = getenv("LUCKFOX_UI_BACKLIGHT");
    if (explicit_path && *explicit_path) {
        if (strlen(explicit_path) < sizeof(platform.backlight)) strcpy(platform.backlight, explicit_path);
        return;
    }
    glob_t found = {0};
    if (glob("/sys/class/backlight/*", 0, NULL, &found) == 0 && found.gl_pathc && strlen(found.gl_pathv[0]) < sizeof(platform.backlight))
        strcpy(platform.backlight, found.gl_pathv[0]);
    globfree(&found);
}

void ui_platform_close(void)
{
    if (!owned()) return;
    if (platform.touch) lv_indev_delete(platform.touch);
    if (platform.display) lv_disp_remove(platform.display);
    /* LVGL 8.3 removes screens/timers but leaves the driver-owned draw context
     * allocated. Release it after the display no longer refers to the driver. */
    if (platform.display_driver.draw_ctx) {
        if (platform.display_driver.draw_ctx_deinit)
            platform.display_driver.draw_ctx_deinit(&platform.display_driver, platform.display_driver.draw_ctx);
        lv_mem_free(platform.display_driver.draw_ctx);
        platform.display_driver.draw_ctx = NULL;
    }
    if (platform.input >= 0) close(platform.input);
    if (platform.mapped) munmap(platform.mapped, platform.fix.smem_len);
    if (platform.fb >= 0) close(platform.fb);
    free(platform.draw_a); free(platform.draw_b);
    char error[sizeof(platform.error)];
    memcpy(error, platform.error, sizeof(error));
    memset(&platform, 0, sizeof(platform));
    memcpy(platform.error, error, sizeof(error));
    platform.fb = platform.input = platform.selected_slot = -1;
}

int ui_platform_open(void)
{
    if (!owned()) return -1;
    if (platform.opened) return fail("display is already open");
    platform.error[0] = 0;
    platform.owner = pthread_self(); platform.owner_valid = 1;
    platform.width = platform.height = 720;
    if (option_bool("LUCKFOX_UI_TOUCH_SWAP_XY", &platform.swap_xy) ||
        option_bool("LUCKFOX_UI_TOUCH_INVERT_X", &platform.invert_x) ||
        option_bool("LUCKFOX_UI_TOUCH_INVERT_Y", &platform.invert_y)) goto failure;
    {
        const char *path = getenv("LUCKFOX_UI_FBDEV");
        if (!path || !*path) path = "/dev/fb0";
        platform.fb = open(path, O_RDWR | O_CLOEXEC);
        if (platform.fb < 0) { fail("open %s: %s", path, strerror(errno)); goto failure; }
        if (ioctl(platform.fb, FBIOGET_FSCREENINFO, &platform.fix) || ioctl(platform.fb, FBIOGET_VSCREENINFO, &platform.var)) {
            fail("framebuffer ioctl: %s", strerror(errno)); goto failure;
        }
        if (!valid_layout(&platform.fix, &platform.var)) { fail("unsupported framebuffer geometry/bitfields: %ux%u bpp=%u stride=%u", platform.var.xres, platform.var.yres, platform.var.bits_per_pixel, platform.fix.line_length); goto failure; }
        platform.width = platform.var.xres; platform.height = platform.var.yres;
        platform.native_xrgb = native_xrgb32_layout(&platform.var);
        void *mapped = mmap(NULL, platform.fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, platform.fb, 0);
        if (mapped == MAP_FAILED) { fail("framebuffer mmap: %s", strerror(errno)); goto failure; }
        platform.mapped = mapped;
        if (ioctl(platform.fb, FBIOBLANK, FB_BLANK_UNBLANK) < 0 && errno != EINVAL && errno != ENOTTY)
            fprintf(stderr, "ui: framebuffer unblank: %s\n", strerror(errno));
        find_backlight();
        fprintf(stderr, "ui: framebuffer %s %ux%u bpp=%u stride=%u offset=%u,%u\n", path, platform.width, platform.height, platform.var.bits_per_pixel, platform.fix.line_length, platform.var.xoffset, platform.var.yoffset);
    }
    size_t draw_count = (size_t)platform.width * (platform.height < DRAW_ROWS ? platform.height : DRAW_ROWS);
    platform.draw_a = calloc(draw_count, sizeof(*platform.draw_a));
    platform.draw_b = calloc(draw_count, sizeof(*platform.draw_b));
    if (!platform.draw_a || !platform.draw_b) { fail("display buffer allocation failed"); goto failure; }
    lv_disp_draw_buf_init(&platform.draw, platform.draw_a, platform.draw_b, (uint32_t)draw_count);
    lv_disp_drv_init(&platform.display_driver);
    platform.display_driver.hor_res = (lv_coord_t)platform.width;
    platform.display_driver.ver_res = (lv_coord_t)platform.height;
    platform.display_driver.draw_buf = &platform.draw;
    platform.display_driver.flush_cb = flush_display;
    platform.display = lv_disp_drv_register(&platform.display_driver);
    if (!platform.display) { fail("LVGL display registration failed"); goto failure; }
    {
        discover_touch();
        lv_indev_drv_init(&platform.touch_driver);
        platform.touch_driver.type = LV_INDEV_TYPE_POINTER;
        platform.touch_driver.read_cb = read_touch;
        platform.touch_driver.disp = platform.display;
        platform.touch = lv_indev_drv_register(&platform.touch_driver);
        if (!platform.touch) { fail("LVGL input registration failed"); goto failure; }
    }
    platform.opened = 1;
    return 0;
failure:
    ui_platform_close();
    return -1;
}

static int write_backlight_attribute(const char *attribute, int value)
{
    char path[PATH_MAX], text[32];
    int size = snprintf(path, sizeof(path), "%s/%s", platform.backlight, attribute);
    if (size < 0 || (size_t)size >= sizeof(path)) return fail("backlight path too long");
    /* Sysfs attributes must already exist: never create a lookalike file if a
     * driver/device disappears or an explicit backlight path is incorrect. */
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return fail("open backlight %s: %s", attribute, strerror(errno));
    int length = snprintf(text, sizeof(text), "%d\n", value);
    ssize_t written;
    do { written = write(fd, text, (size_t)length); } while (written < 0 && errno == EINTR);
    int error = written == length ? 0 : written < 0 ? errno : EIO;
    if (close(fd) && !error) error = errno;
    if (error) return fail("write backlight %s: %s", attribute, strerror(error));
    return 0;
}

int ui_platform_brightness(int percent)
{
    if (!owned() || !platform.opened) return -1;
    if (percent < 0 || percent > 100) return fail("brightness must be 0..100");
    if (!platform.backlight[0]) find_backlight();
    int wrote_backlight = 0;
    if (platform.backlight[0]) {
        char path[PATH_MAX];
        int size = snprintf(path, sizeof(path), "%s/max_brightness", platform.backlight);
        if (size < 0 || (size_t)size >= sizeof(path)) return fail("backlight path too long");
        FILE *input = fopen(path, "r");
        int maximum = 0;
        int read_ok = input && fscanf(input, "%d", &maximum) == 1;
        if (input) fclose(input);
        if (!read_ok || maximum <= 0) return fail("cannot read backlight maximum");
        int value = (int)(((int64_t)maximum * percent + 50) / 100);
        if (write_backlight_attribute("brightness", value)) return -1;
        wrote_backlight = 1;
    }
    if (ioctl(platform.fb, FBIOBLANK, percent ? FB_BLANK_UNBLANK : FB_BLANK_NORMAL) < 0 && !wrote_backlight)
        return fail("framebuffer blank/unblank: %s", strerror(errno));
    /* rockchipdrmfb may leave the backlight power state at POWERDOWN after
     * boot even when FBIOBLANK succeeds and brightness is nonzero. Apply the
     * class-device power state last, independently of the framebuffer ioctl. */
    if (wrote_backlight && write_backlight_attribute("bl_power",
            percent ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN)) return -1;
    if (!wrote_backlight && percent != 0 && percent != 100)
        return fail("display supports blanking only; no backlight control found");
    return 0;
}
