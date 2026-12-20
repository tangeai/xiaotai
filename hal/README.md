# hal/ · L4 硬件外设抽象层

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本页按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

先读：[hal/AGENTS.md](AGENTS.md) · [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l4-hal](../skills/layer-l4-hal/SKILL.md)。旧 [L4 边界文档](../docs/architecture/04-L4硬件外设抽象层边界.md) 仅供历史参考。

| 项 | 内容 |
|---|---|
| 放什么 | `include/` 放零件接口（麦克风、扬声器、屏幕、触摸、摄像头、按键、灯、电源、网络模块）；`drivers/` 放可跨板复用的器件驱动。每块板的 `board.json` 与板级适配仍在 `boards/<厂商>/<板>/`。 |
| 不放什么 | 业务判断、产品选择、上层可见的原厂类型与引脚号、写死的内存分配策略。 |
| 可以依赖 | L5 移植壳、公共能力；驱动与板级适配可用原厂外设驱动。 |
| 2.x 迁移来源 | `platforms/common/include/` 中的板级音频、按键、摄像头、文字屏接口；`platforms/<平台>/` 中的按键与媒体采播适配。 |
| 修改权限 | 零件接口受保护；驱动与新板为适配层。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

## 现状

| 文件 | 内容 |
|---|---|
| `include/xiaotai/hal.h` | 零件接口（音频进出、屏、输入、输出、摄像头、网络、测量）与查询；`xiaotai_hal_require()` 在用零件前核对能力，缺件返回 `XIAOTAI_ERR_NOT_SUPPORTED` 并给出缺的位。 |
| `include/xiaotai/board_ops.h` | 板子写的唯一东西：纯 C 函数表 `xiaotai_board_ops_t`，由板包定义 `xiaotai_board_selected()`。 |
| `src/hal.c` | 纯 C11 查询层：一次性启动并记住结果、启动成功前所有查询返回 NULL、按角色查找、输出认领、按 `needs.json` 规则推导能力。 |
| `needs.json` | 能力位的唯一来源（`xiaotai/needs.h` 与构建都按它）。 |
| `drivers/` | 可复用器件驱动（ESP-IDF 组件 `xiaotai_hal_drivers`）：共享 I2C 总线 `xiaotai/drivers/i2c_bus.h`（含 `xiaotai_i2c_bus_write()`：给没有专门驱动的小器件写几个字节，例如 IO 扩展器的寄存器；`xiaotai_i2c_bus_port()` 给借用同一条总线的原厂驱动报端口号）；回声消除 `xiaotai/drivers/echo_canceller.h`（工程钉了 `espressif/esp-sr` 时是它的 AEC，单麦 + 单参考、16 kHz、按块处理；否则全部回不支持）；I2C 上的 SSD1306 单色 OLED `xiaotai/drivers/display_ssd1306.h`（对上按 RGB565 收、按亮度过半点亮，自己只留 1 KB 单色页缓冲，只用总线接口、不用原厂组件，给 T1 小屏板）；四线 SPI 彩屏 + FT5x06 系触摸 + PWM 背光的公共部分 `xiaotai/drivers/display_spi_lcd.h`（SPI 时钟模式可配），控制器各一个薄驱动：ST7796 `xiaotai/drivers/display_st7796.h`、ST7789 `xiaotai/drivers/display_st7789.h`（ESP-IDF 自带控制器驱动，总是编入）；ES8311 编解码器 + I2S 全双工（麦克风 + 回采、扬声器 + 功放使能）`xiaotai/drivers/audio_es8311.h`，填 `adc_address` 时改为 ES8311 只放音、ES7210 经 I2S TDM 4 槽采集（两路麦克风 + 回采参考），功放可走 GPIO 或板表回调（例如 IO 扩展器上的功放脚）；GPIO 按键（去抖、按下/松开事件）`xiaotai/drivers/button_gpio.h`；四线 QSPI 的 CO5300 AMOLED + CST9217/CST9220 触摸（亮度寄存器当背光，区域须偶数起止）`xiaotai/drivers/display_co5300.h`；电源轨与芯片供电脚（可选 PWM 软启动）`xiaotai/drivers/power_gpio.h`；芯片自带 Wi-Fi 的网络零件（可选只读引导系统所存的网络）`xiaotai/drivers/network_wifi.h`，实现在 `esp-idf/`；ST7796 和 CO5300 两块屏的驱动只在工程钉了对应原厂控制器组件（`espressif/esp_lcd_st7796`、`espressif/esp_lcd_co5300`）时编入，原厂组件不必每颗芯片都有版本。`drivers/hosted/` 是单独的组件 `xiaotai_hal_hosted`：经 ESP-Hosted 连的 Wi-Fi 协处理器的网络零件 `xiaotai/drivers/coprocessor_hosted.h`（链路建立和协处理器身份），只有带这种协处理器的板才引入 ESP-Hosted。`drivers/camera/` 是组件 `xiaotai_hal_camera`：MIPI CSI 摄像头零件 `xiaotai/drivers/camera_csi.h`（经 `esp_video`），以及芯片的硬件 H.264 编码器 `xiaotai/drivers/h264_encoder.h`（ESP32-P4 经 `esp_h264`，直接吃摄像头给的 YUV420 成对行帧，每帧出一个 Annex-B 访问单元，关键帧带 SPS、PPS、IDR；`xiaotai_h264_scan()` 是纯 C 的 NAL 计数；其他芯片报不支持），DVP 摄像头零件 `xiaotai/drivers/camera_dvp.h`（ESP32-S3 经 `esp32-camera`，QVGA YUV422，帧缓冲在 PSRAM，SCCB 借用板上 I2C 总线，供电走板表回调；工程须关 `CAMERA_PSRAM_DMA` 并把 DMA 单块封顶），以及软件 JPEG 编码 `xiaotai/drivers/jpeg_encoder.h`（ESP32-S3 经 `esp_new_jpeg`，YUV422 进、4:2:0 JPEG 出，供 MJPEG 视频通道用；其他芯片报不支持），只有带摄像头的板才引入。头文件只有纯 C 配置，原厂类型不出驱动。 |
| `tests/` | 用桩板测启动成功与失败两种情况。 |

AT 指令组件暂不迁：它要读板子身份与诊断（`xiaotai/hal.h`），放进 `common/` 会违反“公共能力只依赖移植层”，需要先定一个由上层注册的板信息回调。

ESP-IDF 组件：同一份 `src/hal.c`，固件工程通过 `firmware/esp-idf/xiaotai_components.cmake` 以 `xiaotai_hal` 登记。


**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
