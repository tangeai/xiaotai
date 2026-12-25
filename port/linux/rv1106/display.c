// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "panel_driver.h"
#include <glob.h>
#include <pthread.h>
#include <stdarg.h>
#include <strings.h>
#include <sys/stat.h>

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

/* Little-endian the renderer pixels share the RGB byte positions with XRGB8888.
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

typedef struct {
    int opened, fb, owner_valid;
    pthread_t owner;
    unsigned width, height;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    uint8_t *mapped;
    int native_xrgb;
    char backlight[PATH_MAX];
    char error[256];
} Platform;
static Platform platform = {.fb = -1};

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

const char *xt_panel_error(void) { return platform.error; }

int xt_panel_present(unsigned x0, unsigned y0, unsigned width, unsigned height,
                     const void *colors)
{
    if (!owned() || !platform.opened || !colors || !width || !height ||
        x0 >= platform.width || y0 >= platform.height ||
        width > platform.width - x0 || height > platform.height - y0) return -1;
    const int left = (int)x0, top = (int)y0;
    const int right = left + (int)width - 1, bottom = top + (int)height - 1;
    const size_t copy_width = width, source_width = width;
    const uint8_t *src = colors;
    if (platform.native_xrgb) {
        size_t stride = platform.fix.line_length;
        size_t row_bytes = copy_width * 4u;
        uint8_t *dst = platform.mapped + ((size_t)top+platform.var.yoffset)*stride +
                       ((size_t)left+platform.var.xoffset)*4u;
        if (row_bytes == stride && copy_width == source_width) {
            memcpy(dst, src, row_bytes * (size_t)(bottom-top+1));
        } else {
            for (size_t row = 0; row < (size_t)(bottom-top+1); ++row)
                memcpy(dst + row*stride, src + row*source_width*4u, row_bytes);
        }
    } else {
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {

                uint32_t pixel;
                memcpy(&pixel, src + ((size_t)(y-top)*source_width + (size_t)(x-left))*4u, 4);
                write_pixel(platform.mapped, &platform.fix, &platform.var, (unsigned)x, (unsigned)y,
                            (uint8_t)(pixel>>16), (uint8_t)(pixel>>8), (uint8_t)pixel);
            }
        }
    }
    return 0;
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

void xt_panel_close(void)
{
    if (!owned()) return;
    if (platform.mapped) munmap(platform.mapped, platform.fix.smem_len);
    if (platform.fb >= 0) close(platform.fb);
    char error[sizeof(platform.error)];
    memcpy(error, platform.error, sizeof(error));
    memset(&platform, 0, sizeof(platform));
    memcpy(platform.error, error, sizeof(error));
    platform.fb = -1;
}

int xt_panel_open(unsigned width, unsigned height)
{
    if (!owned()) return -1;
    if (platform.opened) return (platform.width == width && platform.height == height) ? 0 : -1;
    platform.error[0] = 0;
    platform.owner = pthread_self(); platform.owner_valid = 1;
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

    if (platform.width != width || platform.height != height) {
        fail("panel does not match board geometry");
        goto failure;
    }
    platform.opened = 1;
    return 0;
failure:
    xt_panel_close();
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

int xt_panel_brightness(int percent)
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
