# Luckfox Pico Ultra W · RV1106

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/luckfox-pico-ultra-w/README.md)。按 `luckfox-pico-ultra-w` 选包，重启后核对 `3.0.0`（build 1000）。USB ZIP 仅供 Windows 首装，先运行 `.\install.cmd check`。

[中文详页](../../../docs/boards/luckfox-pico-ultra-w/README.md) · [English guide](../../../docs/boards/luckfox-pico-ultra-w/README.en.md) · 固件版本与验证范围以详页为准。

<img src="../../../docs/images/boards/luckfox-pico-ultra-w.webp" alt="幸狐 Pico Ultra W 与触摸屏、摄像头和天线" width="240">

[官方系统底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [从源码编译](../../../docs/boards/luckfox-pico-ultra-w/README.md#从源码生成安装包) · [烧录与安装](flash.md) · [Flashing guide](flash.en.md)

[制作整机固件](../../../docs/boards/luckfox-pico-ultra-w/README.md#制作整机固件) · [实物与使用指南](../../../docs/boards/luckfox-pico-ultra-w/README.md) · [文件校验](download/README.md) · [更新应用](../../../docs/boards/luckfox-pico-ultra-w/README.md#烧录与应用安装) · [English guide](../../../docs/boards/luckfox-pico-ultra-w/README.en.md)

[硬件清单](board.json) · [探针记录](probe-report.hardware.json) · [嵌入式 Linux 工程](../../../firmware/linux/README.md)

在 [companion 产品配置](../../../products/companion/product.json) 下，这块板可以用作触屏音视频终端，提供 AI 语音对话、设备间语音通话、微信音视频通话、多人对讲和网页实时查看。

平台为 Buildroot Linux 5.10.160、ARMv7 hard-float、uClibc 1.0.31。幸狐 SDK 固定在
[824b817f889c2cbff1d48fcdb18ab494a68f69d1](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1)。
SDK 工具链为 arm-rockchip830-linux-uclibcgnueabihf。TiRTC 官方包为 rockchip-rv1103 standard 2.3.0。

720×720 LCD 与触摸为单独设备。摄像头为 MIS5001，清单尺寸指默认视频编码输出，传感器分辨率由 BSP 决定。
eMMC 取自 15,269,888 个 512 字节扇区，DDR 容量待复核。T3 为带硬件 H.264 编码的候选档。
设备侧视频上行用 H.264，手机视频下行使用 MJPEG。首板沿用厂商驱动，不直接控制摄像头总线。

本板状态为 bring-up。探针中的旧应用记录只作为硬件基线，本次迁移的实板验收需单独记录。
