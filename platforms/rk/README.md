# Rockchip Linux 平台适配

本目录提供供 RK 应用调用的 Linux 显示与触摸适配。平台实现使用 framebuffer、evdev 和 LVGL，显示尺寸从 framebuffer 读取。

板卡硬件登记见 `boards/luckfox/pico-ultra-w/`，工程入口见[幸狐 Pico Ultra W](../../firmware/rk/rv1106/luckfox-pico-ultra-w/README.md)。
