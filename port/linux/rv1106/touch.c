// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "panel_driver.h"
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* The board supplies the coordinate range at build time. Touch discovery,
 * loss and reconnection never need to open or acquire the framebuffer. */
_Static_assert(XT_TOUCH_WIDTH > 0 && XT_TOUCH_WIDTH <= UINT16_MAX &&
               XT_TOUCH_HEIGHT > 0 && XT_TOUCH_HEIGHT <= UINT16_MAX, "touch bounds");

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

#define TOUCH_SLOTS 16
typedef struct { int active, x, y, have_x, have_y; } TouchSlot;
typedef struct {
    int input, configured;
    struct input_absinfo abs_x, abs_y;
    int multi, slot_count, slot_min, current_slot, selected_slot;
    int pressed, point_x, point_y, sync_dropped, swap_xy, invert_x, invert_y;
    TouchSlot slots[TOUCH_SLOTS];
    uint64_t retry_touch;
} Touch;
static Touch touch = {.input = -1, .selected_slot = -1};

static uint64_t touch_millis(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}


static int option_bool(const char *name, int *out)
{
    const char *value = getenv(name);
    if (!value || !*value || !strcmp(value, "0")) { *out = 0; return 0; }
    if (!strcmp(value, "1")) { *out = 1; return 0; }
    return -1;
}


static void clear_touch(void)
{
    memset(touch.slots, 0, sizeof(touch.slots));
    touch.pressed = 0;
    touch.current_slot = 0;
    touch.selected_slot = -1;
    touch.sync_dropped = 0;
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
    touch.slot_min = 0;
    touch.slot_count = 1;
    if (multi && ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0) {
        if (slot.minimum < 0 || slot.maximum < slot.minimum || slot.maximum - slot.minimum >= TOUCH_SLOTS) { close(fd); return -1; }
        touch.slot_min = slot.minimum;
        touch.slot_count = slot.maximum - slot.minimum + 1;
    }
    clear_touch();
    touch.multi = multi;
    touch.abs_x = x; touch.abs_y = y;
    touch.input = fd;
    resync_touch();
    fprintf(stderr, "ui: touch %s name=%s axes=%d..%d,%d..%d slots=%d\n", path, name, x.minimum, x.maximum, y.minimum, y.maximum, touch.slot_count);
    return 0;
}

static void discover_touch(void)
{
    if (touch.input >= 0 || touch_millis() < touch.retry_touch) return;
    touch.retry_touch = touch_millis() + 2000;
    const char *explicit_path = getenv("LUCKFOX_UI_TOUCH_DEVICE");
    if (explicit_path && *explicit_path) { (void)try_touch(explicit_path, 1); return; }
    glob_t found = {0};
    if (glob("/dev/input/event*", 0, NULL, &found) == 0) {
        for (size_t i = 0; i < found.gl_pathc && touch.input < 0; ++i) (void)try_touch(found.gl_pathv[i], 0);
    }
    globfree(&found);
}

static void sync_touch_point(void)
{
    int chosen = touch.selected_slot;
    if (chosen < 0 || chosen >= touch.slot_count || !touch.slots[chosen].active)
        for (chosen = 0; chosen < touch.slot_count && !touch.slots[chosen].active; ++chosen) {}
    if (chosen >= touch.slot_count) { touch.selected_slot = -1; touch.pressed = 0; return; }
    TouchSlot *slot = &touch.slots[chosen];
    if (!slot->have_x || !slot->have_y) { touch.pressed = 0; return; }
    touch.selected_slot = chosen;
    int x = touch.swap_xy ? slot->y : slot->x;
    int y = touch.swap_xy ? slot->x : slot->y;
    struct input_absinfo ax = touch.swap_xy ? touch.abs_y : touch.abs_x;
    struct input_absinfo ay = touch.swap_xy ? touch.abs_x : touch.abs_y;
    touch.point_x = map_axis(x, ax.minimum, ax.maximum, XT_TOUCH_WIDTH, touch.invert_x);
    touch.point_y = map_axis(y, ay.minimum, ay.maximum, XT_TOUCH_HEIGHT, touch.invert_y);
    touch.pressed = 1;
}

static void resync_touch(void)
{
    clear_touch();
    if (touch.multi) {
        int tracking[TOUCH_SLOTS + 1] = {ABS_MT_TRACKING_ID};
        int xs[TOUCH_SLOTS + 1] = {ABS_MT_POSITION_X};
        int ys[TOUCH_SLOTS + 1] = {ABS_MT_POSITION_Y};
        size_t length = sizeof(int) * (size_t)(touch.slot_count + 1);
        if (ioctl(touch.input, EVIOCGMTSLOTS(length), tracking) ||
            ioctl(touch.input, EVIOCGMTSLOTS(length), xs) || ioctl(touch.input, EVIOCGMTSLOTS(length), ys)) return;
        for (int i = 0; i < touch.slot_count; ++i) {
            touch.slots[i] = (TouchSlot){tracking[i + 1] >= 0, xs[i + 1], ys[i + 1], 1, 1};
        }
        struct input_absinfo slot;
        if (!ioctl(touch.input, EVIOCGABS(ABS_MT_SLOT), &slot)) touch.current_slot = slot.value - touch.slot_min;
    } else {
        struct input_absinfo x, y;
        unsigned char keys[(KEY_MAX + 8) / 8] = {0};
        if (ioctl(touch.input, EVIOCGABS(ABS_X), &x) || ioctl(touch.input, EVIOCGABS(ABS_Y), &y) ||
            ioctl(touch.input, EVIOCGKEY(sizeof(keys)), keys) < 0) return;
        touch.slots[0] = (TouchSlot){!!(keys[BTN_TOUCH / 8] & (1u << (BTN_TOUCH % 8))), x.value, y.value, 1, 1};
    }
    sync_touch_point();
}

static void touch_event(const struct input_event *event)
{
    if (event->type == EV_SYN && event->code == SYN_DROPPED) { touch.sync_dropped = 1; touch.pressed = 0; return; }
    if (touch.sync_dropped) {
        if (event->type == EV_SYN && event->code == SYN_REPORT) resync_touch();
        return;
    }
    if (event->type == EV_SYN && event->code == SYN_REPORT) { sync_touch_point(); return; }
    if (event->type == EV_ABS && event->code == ABS_MT_SLOT && touch.multi) {
        touch.current_slot = event->value - touch.slot_min; return;
    }
    int index = touch.multi ? touch.current_slot : 0;
    if (index < 0 || index >= touch.slot_count) return;
    TouchSlot *slot = &touch.slots[index];
    if (event->type == EV_ABS) {
        if (touch.multi && event->code == ABS_MT_TRACKING_ID) {
            slot->active = event->value >= 0;
            /* Coordinates may be omitted when the new contact starts at the
             * previous position, so retain the last valid coordinate values. */
        } else if (event->code == (touch.multi ? ABS_MT_POSITION_X : ABS_X)) {
            slot->x = event->value; slot->have_x = 1;
        } else if (event->code == (touch.multi ? ABS_MT_POSITION_Y : ABS_Y)) {
            slot->y = event->value; slot->have_y = 1;
        }
    } else if (!touch.multi && event->type == EV_KEY && event->code == BTN_TOUCH) slot->active = event->value != 0;
}


int xt_panel_touch(int *x, int *y, int *pressed, int *more)
{
    if (!x || !y || !pressed || !more) return -1;
    if (!touch.configured) {
        if (option_bool("LUCKFOX_UI_TOUCH_SWAP_XY", &touch.swap_xy) ||
            option_bool("LUCKFOX_UI_TOUCH_INVERT_X", &touch.invert_x) ||
            option_bool("LUCKFOX_UI_TOUCH_INVERT_Y", &touch.invert_y)) return -1;
        touch.configured = 1;
    }
    int was_pressed = touch.pressed;
    discover_touch();
    int report_seen = 0;
    /* Return each complete report separately so a quick press and release do
     * not collapse into a release before the renderer has observed the press. */
    for (unsigned batch = 0; touch.input >= 0 && batch < 64; ++batch) {
        struct input_event event;
        ssize_t count = read(touch.input, &event, sizeof(event));
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (count < 0 && errno == EINTR) continue;
        if (count != (ssize_t)sizeof(event)) {
            close(touch.input); touch.input = -1; clear_touch(); break;
        }
        touch_event(&event);
        if (event.type == EV_SYN && event.code == SYN_REPORT) { report_seen = 1; break; }
    }

    /* A hot-unplug is also a release. Keep a held press across idle polls. */
    if (!report_seen && was_pressed == touch.pressed) return -EAGAIN;
    *x = touch.point_x;
    *y = touch.point_y;
    *pressed = touch.pressed;
    *more = report_seen;
    return 0;
}

/* Called only after the single input consumer has stopped. */
void xt_panel_touch_close(void)
{
    if (touch.input >= 0) close(touch.input);
    touch = (Touch){.input = -1, .selected_slot = -1};
}
