#pragma once

#include <stdbool.h>

/* 在板载 SSD1306 OLED(128x32, I2C 0x3C)上显示小钛设备状态:
 * WiFi 配网(AP 名/配置地址) → 绑定码(大字号) → 就绪。
 * 幂等:重复调用只创建一次任务。OLED 不在线时记日志后静默退出。 */
void szpi_board_oled_start(void);
