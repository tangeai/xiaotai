#ifndef UI_PLATFORM_H
#define UI_PLATFORM_H
#include <stdint.h>
/* Call lv_init() first. All operations except millis() run on the LVGL owner
 * thread. open() registers the display and an optional touchscreen.
 * Optional environment: LUCKFOX_UI_FBDEV, LUCKFOX_UI_TOUCH_DEVICE,
 * LUCKFOX_UI_TOUCH_SWAP_XY, LUCKFOX_UI_TOUCH_INVERT_X/Y (0 or 1),
 * LUCKFOX_UI_BACKLIGHT (a /sys/class/backlight device directory). */
int ui_platform_open(void);
void ui_platform_close(void);
uint64_t ui_platform_millis(void);
int ui_platform_brightness(int percent);
const char *ui_platform_error(void);
#endif
