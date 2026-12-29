// SPDX-License-Identifier: MIT
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 16
#define LV_DRAW_BUF_STRIDE_ALIGN 1
#define LV_USE_QRCODE 1
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_ERROR

/* The AP linker maps .psram.bss* to the 128 KiB NOLOAD PSRAM section.
 * Reserve the TLSF arena there, separately from the BULK draw buffers. */
#define LV_MEM_SIZE (96U * 1024U)
#define LV_ATTRIBUTE_LARGE_RAM_ARRAY __attribute__((section(".psram.bss.lvgl"), aligned(8)))

#endif
