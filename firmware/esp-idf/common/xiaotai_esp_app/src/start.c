// SPDX-License-Identifier: MIT
/* Install only the adapters selected by board capabilities. */
#include <stdio.h>
#include "xiaotai/esp_app.h"
#include "xiaotai/net.h"
#ifdef XIAOTAI_APP_USB_CDC
#include "usb_console.h"
#endif

#ifdef XIAOTAI_APP_HOSTED
/* What the network engine read of the Wi-Fi coprocessor once it came up. */
static unsigned coprocessor_info(void)
{
    xiaotai_coprocessor_info_t info;
    const xiaotai_err_t err = xiaotai_net_coprocessor_info(false, &info);
    if (err == XIAOTAI_OK) {
        printf("coprocessor info (net engine): project %s, version %s, sdk %s, protocol %s, elf sha256 %.16s\n",
               info.project, info.version, info.platform, info.protocol, info.elf_sha256);
        return 0;
    }
    printf("coprocessor info (net engine) 0x%x\n", (unsigned)err);
    return 1;
}
#endif

#ifdef XIAOTAI_APP_VIDEO
void xiaotai_esp_app_video_install(xiaotai_esp_app_board_t *board);
#endif

void xiaotai_esp_app_start(const char *discovery_url, void (*boot)(void))
{
    static xiaotai_esp_app_board_t board;
#ifdef XIAOTAI_APP_USB_CDC
    const xiaotai_err_t usb = usb_console_start();
    if (usb != XIAOTAI_OK) printf("usb console: start 0x%x\n", (unsigned)usb);
#endif
    board.discovery_url = discovery_url;
    board.boot = boot;
#ifdef XIAOTAI_APP_HOSTED
    board.net_up = coprocessor_info;
#endif
#ifdef XIAOTAI_APP_VIDEO
    xiaotai_esp_app_video_install(&board);
#endif
    xiaotai_esp_app_run(&board);
}
