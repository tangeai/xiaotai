// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "panel_driver.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A private pipe exercises the real nonblocking evdev reader, including EOF.
 * No framebuffer, real touch device or elevated privileges are required. */
int __wrap_ioctl(int fd, unsigned long code, ...)
{
    assert(fd >= 0);
    va_list args;
    va_start(args, code);
    int rc = 0;
    if (code == EVIOCGNAME(255)) {
        strcpy(va_arg(args, char *), "test panel");
    } else if (code == EVIOCGABS(ABS_X) || code == EVIOCGABS(ABS_Y)) {
        *va_arg(args, struct input_absinfo *) = (struct input_absinfo){.maximum = 500};
    } else if (code == EVIOCGKEY((KEY_MAX + 8) / 8)) {
        memset(va_arg(args, unsigned char *), 0, (KEY_MAX + 8) / 8);
    } else {
        errno = ENOTTY;
        rc = -1;
    }
    va_end(args);
    return rc;
}

static void report(int fd, int down)
{
    const struct input_event events[] = {
        {.type = EV_ABS, .code = ABS_X, .value = 500},
        {.type = EV_ABS, .code = ABS_Y, .value = 250},
        {.type = EV_KEY, .code = BTN_TOUCH, .value = down},
        {.type = EV_SYN, .code = SYN_REPORT}
    };
    assert(write(fd, events, sizeof(events)) == (ssize_t)sizeof(events));
}

int main(void)
{
    assert(!setenv("LUCKFOX_UI_TOUCH_SWAP_XY", "0", 1));
    assert(!setenv("LUCKFOX_UI_TOUCH_INVERT_X", "0", 1));
    assert(!setenv("LUCKFOX_UI_TOUCH_INVERT_Y", "0", 1));
    for (int i = 0; i < 2; ++i) {
        int fds[2], x = -1, y = -1, pressed = -1, more = -1;
        assert(pipe(fds) == 0);
        char path[64];
        snprintf(path, sizeof(path), "/proc/self/fd/%d", fds[0]);
        assert(!setenv("LUCKFOX_UI_TOUCH_DEVICE", path, 1));
        assert(xt_panel_touch(&x, &y, &pressed, &more) == -EAGAIN);
        assert(x == -1 && y == -1 && pressed == -1 && more == -1);
        report(fds[1], 1);
        report(fds[1], 0);
        assert(!xt_panel_touch(&x, &y, &pressed, &more) && pressed && more);
        assert(x == XT_TOUCH_WIDTH - 1 && y == XT_TOUCH_HEIGHT / 2);
        assert(!xt_panel_touch(&x, &y, &pressed, &more) && !pressed);
        report(fds[1], 1);
        assert(!xt_panel_touch(&x, &y, &pressed, &more) && pressed);
        assert(xt_panel_touch(&x, &y, &pressed, &more) == -EAGAIN && pressed);
        assert(!close(fds[1]));
        assert(!xt_panel_touch(&x, &y, &pressed, &more) && !pressed && !more);
        assert(xt_panel_touch(&x, &y, &pressed, &more) == -EAGAIN && !pressed);
        assert(!close(fds[0]));
        xt_panel_touch_close();
        xt_panel_touch_close();
    }
    return 0;
}
