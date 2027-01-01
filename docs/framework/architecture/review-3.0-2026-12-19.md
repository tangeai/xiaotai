# 小钛（xiaotai）`3.0` 分支七层架构评审与框架设计评估报告

[目录索引](README.md) · [架构产品需求文档（PRD v2.1）](prd-framework-architecture.md) · [3.0 架构入口](../../../ARCHITECTURE.md)

> **历史基线快照（2026-12-19）**。本文记录提交 `3300fe1` 的评审结果与当时的改进建议。`live_ai.c`、`status_screen.c` 等路径和行号均对应当时的代码。当前实现与目录结构见 [ARCHITECTURE.md](../../../ARCHITECTURE.md)。

## 评审元信息

| 项目 | 内容 |
|---|---|
| **评审分支** | `3.0`（`origin/3.0`） |
| **评审提交完整哈希** | `3300fe1b13379e63ee3c2d2cf1ab472202f57809`（短哈希 `3300fe1`） |
| **提交时间** | `2026-12-19 10:24:49 +0800` |
| **提交标题** | `feat(3.0): generate Waveshare P4 board and Hosted pins for both IDF entries (#151)` |
| **分析时间** | 3.0 阶段代码评审：`2026-12-19 11:27–11:41（UTC+8）`<br>框架设计可行性评估：`2026-12-19 11:43（UTC+8）`<br>架构深度评估：`2026-12-19 12:01（UTC+8）` |
| **分析方式** | 只读代码审阅 + 实证构建（ESP-IDF 6.1.1 / Linux 样例）+ 框架设计可行性评估 + 架构深度评估 |
| **参照基线** | [小钛 AI 设备框架·七层架构（优化版，v1 基线图）](assets/seven-layer-architecture-v2.jpg)、三项核心需求及作为架构唯一基准的 [架构产品需求文档（PRD v2.1）](prd-framework-architecture.md)（含 `2026-12-19 12:28/12:30` 决定） |

---

## 一、核心结论（一句话）

**`3.0` 分支（`3300fe1`）目前不能满足三项核心需求，仅在「ESP-IDF 4 颗芯片 + 白名单外设（强制带屏、ES8311 音频、16 MiB Flash）」的窄子集内跑通了“单 `board.json` 生成并编译固件”，而“跨芯片复用外设驱动”“无屏/自由器件组合”“LVGL + Lua 双轨自定义 UI 与 `ui.bin` 热切换”均存在关键架构断层。**

本质原因在于：`3.0` 仓库目前按早期的「六层架构」演进，且把真正线上运行的 4 页交互 UI、AI/通话/对讲/实时查看业务编排和音视频循环（共 5,820 行 C）放在了 L6 目录 `firmware/esp-idf/common/xiaotai_esp_app/` 中，绕过了 L1–L3 分层门禁，导致上层 `app/`、`core/` 与真实产品运行链路脱节。

---

## 二、七层 + 公共基础 + 配置页双出口全景评估表

| 模块 / 层次 | 评估 | 现状与关键证据（相对仓库根路径:行号） |
|---|---|---|
| **① 界面与交互**（LVGL + Lua 双轨、随时切换、布局/输入→动作/呈现、共用业务动作） | **缺失**（仅极简原型） | 3.0 目录内 **0 行 LVGL、0 行 Lua、0 行 `ui.bin`**。`app/` 下仅有命令行自检前端 `app/desk_console/src/desk_console.c:1-545` 和自绘 5×7 点阵/16×16 GB2312 条带渲染器 `app/status_panel/src/status_panel.c:1-236`、`app/status_panel/src/touch_ui.c:1-379`。真正的多页产品界面（AI/联系人/对讲/设置/配网引导/来电浮层）与按键触摸映射硬编码在 L6 的 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:63-131,276-530`。2.x 的 Lua 沙箱仅停留在旧目录 `product/src/xiaotai_lua_app.c:1-825`（面向 2D 小游戏 `aquarium.lua`，未接入 3.0）。无独立业务动作注册表，也无传统 UI/Lua 双向切换与长按救援机制。 |
| **② 业务**（AI 聊天、音视频通话、设备互呼与消息、远程查看、录音/配网/OTA；必需能力报错/可选能力裁剪） | **部分满足** | `core/` 已以纯 C 实现可移植状态机：`core/ai_chat/src/ai_chat.c`、`core/call/src/call.c`（含音视频通道）、`core/intercom/src/intercom.c`、`core/contacts/src/contacts.c`、`core/cloud/src/cloud.c`、`core/identity/src/identity.c`、`core/protocol/src/protocol.c`、`core/bridge/src/bridge.c`。**缺口**：① 录音识别/ASR、设备互发消息、主机固件 OTA 在 3.0 `core/` 中**缺失**（仅 `net/src/coprocessor.c` 有协处理器升级）；② 线上真实 AI/通话/对讲/远程查看逻辑写在 L6 `firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c:1-1690`，绕开了 `core/call` 和 `core/intercom`；③ 生成器在清单校验期能按必需/可选能力报错与裁剪（`tools/firmware/product_registry.py:179-185`），但 C 代码从未消费 `XIAOTAI_PRODUCT_FEATURES` / `XIAOTAI_PRODUCT_HOME`，且 `tools/generate_3_0_config.py:109-111` 无条件编入 `call/ai_chat/intercom`，构建期并未真正按产品裁剪业务模块。 |
| **③ 会话与资源仲裁**（占用方、优先级与抢占、分资源租约、先通知收尾+超时强制回收） | **部分满足** | 机制位于公共框架 `common/framework/include/xiaotai/framework.h:376-447` 与 `common/framework/src/framework.c:1313-1357`，支持活动名、优先级表、成对抢占规则、`revoked` 回调与 `quiesce` 维护态（`core/call`、`core/ai_chat`、`core/intercom` 已接入并通过主机测试）。**缺口**：① 未独立成层；② 仅支持**单一全局前台活动槽**（`s_fw->current`），结构体里的 `resources` 位图（`AUDIO_IN/AUDIO_OUT/LINK/CAMERA/SCREEN`）在 `common/framework/src/framework.c` 中**完全未被读取**（无法实现麦克风/摄像头/屏幕/扬声器分资源独立租约）；③ `revoke_current()` 是同步回调，无“先通知业务收尾 + 超时强制回收”机制；④ 线上真实 UI 抢占竟在 UI 线程里用 `for (i < 400) delay(20)` 忙等 `live_ai` 停止（`firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:451-459`）。 |
| **④ 通信与媒体**（云服务接口、媒体处理、统一传输接口；TiRTC 适配/SDK、MQTT、HTTP、WebSocket） | **部分满足** | **亮点**：TiRTC 隔离非常规范——`net/rtc/include/xiaotai/rtc_backend.h:1-202` 定义了干净的传输契约，3.0 全仓只有 `net/rtc/tirtc/src/rtc_tirtc.c:8-768` 调用 `TiRtc*` API，且 `tools/tirtc_sources.py` + `net/rtc/sources.json` 按官网 SHA-256 校验取包；HTTP/MQTT/信令在线/服务发现/配网已迁移至 `net/api/`、`net/signaling/`、`net/discovery/`、`net/src/`；G.711 A-law 重采样与 MJPEG 校验在 `core/media/src/`。**缺口**：① **WebSocket 完全缺失**（3.0 代码中无任何 WS 客户端或 AI 备选通道）；② 云服务接口覆盖不全（仅登录/档案/联系人/绑定/AI Token），通话与房间 HTTP API 未封入 `core/cloud` 或 `net/api`，而是通过逃生口 `xiaotai_api_session()`（`net/api/include/xiaotai/api.h:196-197`）在 `live_ai.c` 中硬拼路径；③ 媒体处理仅含 G.711A/8k-16k 重采样与 MJPEG 帧界检查，无抖动缓冲/混音/提示音引擎，真实音频播放 FIFO 与 AEC 写在 `live_ai.c:102-150` 与 `hal/drivers/esp-idf/echo_canceller_sr.c`。 |
| **⑤ 外设抽象**（输出能力表、统一接口） | **已满足**（小瑕疵） | `hal/include/xiaotai/hal.h:1-822`、`hal/include/xiaotai/board_ops.h:1-58` 与 `hal/src/hal.c:185-271` 设计扎实：按描述符抽象音频输入/输出、显示（含触摸）、输入（按键/编码器/刷卡/门磁等）、输出（灯/继电器等）、摄像头、网络、传感器，`xiaotai_hal_needs()` 运行时自动推导 `XIAOTAI_NEED_*` 能力位图，与 `port/include/xiaotai/needs.h:28-49` 对齐。**瑕疵**：触摸未独立成外设类型，而是挂在 `xiaotai_display_t.read_touch` 下（`hal/include/xiaotai/hal.h:354`）；`hal/include/xiaotai/hal.h:288-303` 暴露了 ESP-IDF 专用的 `XIAOTAI_SCANOUT_DPI/RGB` 与 `esp_lcd_panel_handle_t` 透传句柄。 |
| **⑥ 外设驱动**（按型号注册、跨芯片复用；BK7258 等可跳过） | **缺失**（仅 ESP-IDF 专用） | `hal/drivers/CMakeLists.txt:14-41` 仅在 `ESP_PLATFORM` 下编译。全部 15 个驱动实现文件均在 `hal/drivers/esp-idf/` 和 `hal/drivers/camera/esp-idf/` 下，**除 `hal/drivers/esp-idf/display_ssd1306.c`（基于 `i2c_bus.h`）外，其余 14 个驱动全部直接依赖 ESP-IDF SDK 与乐鑫组件库**（`esp_codec_dev`、`esp_lcd`、`driver/i2s_*`、`driver/spi_master`、`esp_camera`、`esp_video`、`esp_h264`、`esp-sr`、`nvs_flash`），**无法跨芯片复用**。无运行时或插件式“按型号注册表”，驱动列表硬编码在 `tools/firmware/board_wiring.py:11-17` 和 `tools/firmware/board_codegen.py:20-27`。BK7258 仍完全停留在 2.x（`boards/*/bk7258/board.json` 为 `schema_version: 1`），无 3.0 适配。 |
| **⑦ 芯片 SDK**（统一芯片 API：系统/网络/存储/OTA/总线/音视频硬件通道；ESP32/BK7258/桌面仿真） | **部分满足** | **亮点**：`port/include/xiaotai/port/` 提供了干净的 OS/内存/KV/日志/控制台/时钟/HTTP/MQTT/系统信息移植接口，并通过 `port/contract.json` + `tools/check_port_contract.py`（Cortex-M33 交叉编译探针）锁定契约；桌面仿真 `port/host/` + `firmware/linux/xiaotai-linux-sample/` 实测 64/64 步自检全过（亦有 `firmware/win32/`）。**缺口**：① `port/` 仅覆盖 OS/KV/Log/HTTP/MQTT，**完全缺失统一总线 API（I2C/SPI/I2S/GPIO/PWM）、OTA API、音视频硬件通道 API**——这是导致第 ⑥ 层驱动无法跨芯片复用的根因；② 实际落地的真实芯片端口只有 `port/esp-idf/`（ESP32-C3/S3/S31/P4），**没有 `port/beken/`（BK7258 未接入 3.0）**。 |
| **公共基础：事件总线** | **已满足** | `common/framework/include/xiaotai/framework.h:80-150`（含订阅、异步队列、终端保留槽、单 owner 任务串行调度）。 |
| **公共基础：能力表** | **已满足** | `port/include/xiaotai/needs.h:28-49` + `hal/needs.json` + `hal/src/hal.c:233-271`（构建期与启动期双校验）。 |
| **公共基础：配置存储** | **已满足** | `port/include/xiaotai/port/kv.h` + `port/common/kv_worker.c`（异步队列刷写）+ `common/framework/src/settings.c` + `core/identity/src/preferences.c`。 |
| **公共基础：日志诊断** | **已满足** | `port/include/xiaotai/port/log.h` + `common/eventlog/` + `common/at/`（`AT+VERSION/STATUS/MEM/HAL` 只读现场诊断）。 |
| **公共基础：电源管理** | **缺失** | `common/` 与 `port/` 均无电源管理模块（无休眠/低功耗/充放电状态机/电量事件），仅有 `hal/drivers/esp-idf/power_gpio.c`（GPIO 上电开关）和 `hal/include/xiaotai/hal.h:725` 的一个空枚举值 `XIAOTAI_MEASURE_BATTERY_CHARGE`（无驱动实现）。 |
| **配置页出口一：固件**（`board.json` + `product.json` → 校验 → 芯片 SDK 构建 → 固件） | **部分满足** | 命令行生成器与构建封装已成形：`tools/generate_3_0_config.py` + `tools/firmware/board_wiring.py` + `tools/firmware/board_codegen.py` + `tools/build_3_0.py` + `firmware/esp-idf/app/`。在 ESP-IDF 白名单范围内可一条命令生成 `xiaotai_board_gen.c` 并编出 `.bin`。**缺口**：无配置页 Web 前端；仅支持 `esp-idf` 4 颗芯片且硬编码 16 MiB Flash；不支持无屏；未按 `product.json` 裁剪业务组件；非 wiring 板（S3 实战派、S31 Mosaico）仍手写 `board.c`。 |
| **配置页出口二：界面包**（界面编辑器 → `ui.bin` 签名/版本/屏规 → 校验 → 加载运行 Lua） | **缺失** | 3.0 分支完全没有界面编辑器、`ui.bin` 格式定义、签名校验与运行时 Lua UI 加载器。2.x 的 `tools/script_package.py:13-48` 仅有 `XSA1` 4KB 脚本包（SHA-256 校验、无非对称签名、无屏幕规格校验、面向 2.x 2D 画布，未接入 3.0）。 |

---

## 三、三项核心需求逐项深度评审（含实证）

### 3.1 需求 1：芯片与外设自由组合（底层换芯片可复用已有外设驱动）

- **现状结论：不满足。**
- **无法跨芯片复用已有外设驱动的三大根因**：
  1. **缺少统一芯片总线 API**：`port/include/xiaotai/port/` 只有 `os.h`、`mem.h`、`kv.h`、`log.h`、`console.h`、`clock.h`、`sys.h`、`http.h`、`mqtt.h`、`atomic.h`、`scratch.h`、`err.h`，**没有 `i2c`、`spi`、`i2s`、`gpio`、`pwm` 等统一底层总线接口**。
  2. **几乎所有外设驱动直接绑定 ESP-IDF**：`hal/drivers/` 中 15 个驱动文件里，除了 `hal/drivers/esp-idf/display_ssd1306.c` 仅调 `xiaotai/drivers/i2c_bus.h` 和 `port/mem.h` 外，其余 14 个（`audio_es8311.c`、`display_spi_lcd.c`、`display_st7789.c`、`display_st7796.c`、`display_co5300.c`、`button_gpio.c`、`power_gpio.c`、`camera_csi.c`、`camera_dvp.c`、`h264_hw.c`、`jpeg_sw.c`、`echo_canceller_sr.c`、`i2c_bus.c`、`network_wifi.c`）**全部直接 `#include` ESP-IDF / FreeRTOS / 乐鑫组件仓头文件**（`esp_codec_dev.h`、`esp_lcd_*`、`driver/i2s_*`、`esp_camera.h` 等）。就连 `hal/drivers/esp-idf/display_ssd1306.c` 也被包在 `hal/drivers/CMakeLists.txt:14` 的 `if(ESP_PLATFORM)` 内，非 ESP 平台不会编。
  3. **同芯片家族内也存在器件与芯片硬绑定**：`tools/firmware/board_wiring.py:116-138` 强制规定：
     - `st7796` 屏只能用于 `esp32p4`，`co5300` 屏只能用于 `esp32s31`（第 116–117 行）；
     - `csi` 摄像头只能用于 `esp32p4`，`dvp` 只能用于 `esp32s3`（第 134 行）；
     - 触摸芯片绑定在屏驱动里，只认 `FT5x06` 或 `CST9217/CST9220`（第 127–128 行）；
     - 音频只认 `ES8311`（+ 可选 `ES7210`），采样率锁死 16 kHz（第 139–143 行）。
- **新增一款芯片（例如 BK7258 或 STM32/移芯）当前所需步骤**：
  1. 实现 `port/<平台>/`：按 `port/contract.json` 实现 6 组约 80 个端口函数（OS、KV、Log、Time/Sys、HTTP/MQTT/Net 平台钩子），见[新芯片移植指南](../porting-new-chip.md)。
  2. **重写全部外设驱动** `hal/drivers/<平台>/`（文档 `docs/framework/porting-new-chip.md:73` 也明确写着新芯片需自行实现屏、触摸、音频编解码器、按键、摄像头驱动——无法复用 ESP-IDF 目录下的驱动）。
  3. **重写整套应用胶水**：因为真正能跑 AI/通话/对讲/4 页触摸 UI 的代码全在 `firmware/esp-idf/common/xiaotai_esp_app/`（5,820 行，含 `esp_heap_caps.h`），新芯片不改架构只能照抄一套，否则仅能跑 `desk_console` 命令行回环。
  4. 新建 `firmware/<平台>/<芯片>/<工程>/` 与构建规则，并在 `tools/firmware/board_registry.py`、`tools/build_3_0.py` 登记平台与构建命令。
  5. 若需通话/AI，另需官方对应芯片的 TiRTC 库并在 `net/rtc/sources.json` 登记校验，或补充 WebSocket 备选通道（目前缺失）。

### 3.2 需求 2：提交一个 `board.json` 即组合开发板并直接打包编译

- **现状结论：仅极窄范围内满足，大部分常见开发板组合（尤其无屏、非 ES8311、非 16 MiB Flash、跨芯片换屏）目前会直接报错失败。**

#### 实证测试结果（未改动仓库任何代码，临时产物生成于独立临时目录并已清理）

| 假想新板测试场景（仅单份外部 `board.json`，`project_dir: "firmware/esp-idf/app"`） | 执行命令 | 实测结果 | 根因定位 |
|---|---|---|---|
| **A. ESP32-S3 + SSD1306 128×64 OLED（无触摸）+ ES8311 + 1 按键 + Wi-Fi + 16 MiB Flash** | `python3 tools/build_3_0.py --board <tmp>/s3-oled.json --product products/companion/product.json --out <tmp>/out`（激活 ESP-IDF 6.1.1） | **成功**：36 秒完成完整 ESP-IDF 6.1.1 交叉编译并生成 `xiaotai_app.bin`（`0x184110` 字节 / 1.6 MB）。生成器自动将交互配置从 `touch-full`/`large` 降级为 `display-key`/`compact`，自动生成 `xiaotai_board_gen.c`（4,259 字节）。*注：因沿用 S3 样板 `idf_component.yml`，构建仍无故拉入编译了 `esp32-camera`/`esp_jpeg` 组件。* | `wiring` 机制在该白名单组合下完全工作。 |
| **B. ESP32-S3 无屏（Headless）+ ES8311 + 1 按键 + Wi-Fi + 16 MiB Flash** | `python3 tools/build_3_0.py --generate-only` | **失败**：`板清单不合格：wiring: expected display, audio, network and optional buttons/camera` | `boards/schema/board.schema.json:140`、`tools/firmware/board_wiring.py:60-61` 强制要求 `display`；即使绕过，`tools/generate_3_0_config.py:121` 对无屏板不选 `xiaotai_esp_app`，且 `firmware/esp-idf/common/xiaotai_esp_app/src/esp_app.c:141-145` 与 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:636-638` 假设必有屏。 |
| **C1. ESP32-S3 + ST7796 彩屏（无触摸）+ ES8311 + 16 MiB Flash** | `python3 tools/build_3_0.py --generate-only` | **失败**：`板清单不合格：wiring: panel not supported by chip profile` | `tools/firmware/board_wiring.py:116-117` 将 `st7796` 锁死在 `esp32p4`、`co5300` 锁死在 `esp32s31`。 |
| **C2. ESP32-S3 + SSD1306 OLED + 8 MiB Flash** | `python3 tools/build_3_0.py --generate-only` | **失败**：`the current flash profiles require 16 MiB` | `tools/build_3_0.py:38-39` 硬编码 `flash_bytes == 16 * 1024 * 1024`。 |
| **C3. 上述 S3+OLED 搭配 `products/doorbell/product.json`** | `python3 tools/build_3_0.py --generate-only` | **生成器通过但运行无效**：`xiaotai_product_config.h` 产出了 `XIAOTAI_PRODUCT_HOME="doorbell"` 和裁剪后的 `XIAOTAI_PRODUCT_FEATURES="call,wechat,ai_talk,room"`，但 3.0 C 代码中无一处读取这两个宏，最终编译出与 `companion` 完全一致的固件。 | `tools/generate_3_0_config.py:109-111` 未按功能裁剪组件，`xiaotai_esp_app` 硬编码小钛界面。 |
| **D. 桌面仿真基线（Linux）** | `python3 tools/run_linux_sample.py` | **通过**：`PASS：64/64 步符合预期，退出码 0` | `port/host` + `core/` + `app/desk_console` 纯 C 栈在主机上完整可测。 |

#### 结论：当前新增一块板需要改动的文件范围

- **情况 1（完全落入当前白名单：ESP32-C3/S3/S31/P4 + 16 MiB Flash + 必带屏 SSD1306/ST7789 + ES8311 音频 + 最多 1 键 + 无 I/O 扩展芯片）**：
  - 只需 1 份 `board.json`，直接运行 `tools/build_3_0.py` 即可生成并编译（若需登记进仓库持续校验，另需放入 `boards/<vendor>/<board>/board.json` 并加到 `tools/generate_3_0_config.py:48` 的 `TARGETS`）。
- **情况 2（带 I/O 扩展芯片如 PCA9557/AW9523，例如实战派 S3）**：
  - 除 `board.json` 外，必须手写 C 钩子文件 `board_hooks.c`（实现 `xiaotai_board_hook_init/amp/camera_power`），或像 `boards/lckfb/szpi-esp32s3-v3/board.c` 那样手写整份 `board.c` + `CMakeLists.txt`。
- **情况 3（无屏板 / 8 MiB 或 4 MiB Flash / 多按键 / 指示灯 / 换音频如 INMP441+MAX98357A / 换屏如 ILI9341 或在 S3 上用 ST7796 / 换触摸如 GT911）**：
  - 不能只交 `board.json`，必须修改多处框架代码：
    1. `boards/schema/board.schema.json`（修改 `wiring` schema）；
    2. `tools/firmware/board_wiring.py`（放开校验白名单与芯片绑定）；
    3. `tools/firmware/board_codegen.py`（新增驱动工厂代码生成逻辑）；
    4. `tools/build_3_0.py`（放开 16 MiB Flash 限制、按外设动态生成 `idf_component.yml` 与分区表）；
    5. `hal/drivers/esp-idf/` + `hal/drivers/CMakeLists.txt`（补新器件驱动）；
    6. 若无屏，还需改 `tools/generate_3_0_config.py:121`、`firmware/esp-idf/app/main/CMakeLists.txt` 与 `firmware/esp-idf/common/xiaotai_esp_app/src/esp_app.c`、`firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c`。

### 3.3 需求 3：UI 可自定义（原生 C 界面 + Lua 界面 + 业务动作解耦）

- **现状结论：不满足（与架构图差距最大的一项）。**
- **1. 自定义原生 C 界面现状**：
  - 虽然 `common/framework/include/xiaotai/framework.h:251-272` 定义了 `xiaotai_application_t`（支持多应用、前台切换、事件认领 `handles`/`claim`），但 **3.0 全仓没有任何一个实际应用实现了 `xiaotai_application_t`**；`firmware/esp-idf/common/xiaotai_esp_app/src/esp_app.c:1190` 启动框架时 `applications` 字段未传（为 `NULL`）。
  - 真正的 UI 视图拼装与事件响应全硬编码在 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c`：页面内容写死在 `build_view()`（第 318–448 行：4 个固定 Tab `AI 对话 / 联系人 / 对讲 / 设置` + 来电浮层 + 初始配网 3 步向导）；交互动作写死在 `enum { ACT_START, ACT_DONE, ... }` 与 `act()`（第 171–172、461–530 行）；底层渲染使用自制极简 RGB565 点阵条带绘板 `app/status_panel/src/touch_ui.c`（只支持“1 行标题 + 6 行文字 + 4 个按钮 + 4 个 Tab”，无 LVGL、无图片/动画/虚拟形象能力）。
  - 开发者想做门禁机界面或虚拟形象界面，无法在 `app/` 里新建独立页面组件并在 `product.json` 选中即生效，必须直接修改 L6 的 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c`。
- **2. 自定义 Lua 界面现状**：
  - 3.0 构建链中 **未接入 Lua 虚拟机**（Lua 源码与宿主仍在 2.x 旧目录 `product/third_party/lua/`、`product/src/xiaotai_lua_app.c`）。
  - 2.x 的 `product/src/xiaotai_lua_app.c` 面向 2D 像素画布小程序沙箱（`host.rect/sprite/text`），不是目标架构要求的声明式 `ui.bin` + 业务动作绑定 + 传统 LVGL UI 双向热切换。
  - `tools/firmware/product_registry.py:51` 虽登记了 `"lua"` 插件规则（要求 `display` + `>= T2`），但 `tools/generate_3_0_config.py` 只生成了一行宏 `#define XIAOTAI_PRODUCT_PLUGINS ""`，C 代码无消费逻辑。
- **3. 界面层可调用业务动作现状**：
  - 架构层虽在 `common/framework/include/xiaotai/framework.h:278-331` 提供了按名称路由的 Intent 机制，但目前只有测试样例 `core/desk` 注册了回环演示意图（`desk.ai`、`desk.speak`、`desk.ring`、`desk.answer`、`desk.reject`、`desk.hangup`、`desk.contacts`、`desk.room` 等）。
  - 真实在线设备实际调用的是 `firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.h` 中的私有 C 函数（`live_ai_request`、`live_call_request`、`live_call_reject_now`、`live_room_request`、`live_view_request`、`live_volume_set`），既未注册成统一命名业务动作表，也未被 `app/` 封装，外部 UI 或 Lua 无法按名称调用。

---

## 四、六条铁律违反清单（精确到相对路径:行号）

> 说明：仓库自带的 `python3 tools/check_3_0_boundaries.py` 当前能通过，原因是它把 `firmware/` 设为允许依赖所有层（`tools/check_3_0_boundaries.py:58`），而 3.0 实际运行的 UI/业务/媒体编排代码恰好全部写在 `firmware/esp-idf/common/xiaotai_esp_app/`，从而**在形式上通过了门禁，但在架构实质上违背了多条铁律**。纯 3.0 顶层目录 `app/`、`core/`、`common/framework/`、`net/rtc/tirtc/` 本身边界守得较好。

| 铁律 | 判定 | 违反详情（相对仓库根路径:行号） |
|---|---|---|
| **铁律 1：依赖只能向下、向上只发事件** | **实质违反（逻辑倒置）** | 1. L6 目录 `firmware/esp-idf/common/xiaotai_esp_app/` 反向承载了 ① 界面、② 业务编排、④ 媒体流控，并直接横跨调用全栈接口：`firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:10-18` 同时 `#include` `hal.h`、`net.h`、`touch_ui.h`、`esp_heap_caps.h`；`firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c:35-48` 同时 `#include` `esp_heap_caps.h`、`ai_chat.h`、`hal.h`、`echo_canceller.h`、`rtc_tirtc.h`。<br>2. `hal/include/xiaotai/hal.h:288-303` 将 ESP-IDF 底层 `esp_lcd` / `SCANOUT_DPI` 句柄概念泄露到 ⑤ 外设抽象头文件中。 |
| **铁律 2：①②③ 不出现芯片和器件型号** | **可移植层通过；实际运行层违反** | 1. `app/`、`core/`、`common/framework/` 非测试源码中 **0 处**出现芯片/器件名（合规）。<br>2. 承担 ①② 真实产品职责的 `firmware/esp-idf/common/xiaotai_esp_app/` 大量直接调用 ESP-IDF 芯片 API：`firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:8,417-418`（`esp_heap_caps.h`、`MALLOC_CAP_INTERNAL`/`SPIRAM`）；`firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c:35,916-920,971,989,1223,1277,1309-1314`（`heap_caps_*`）；`firmware/esp-idf/common/xiaotai_esp_app/src/esp_app.c:35-36,458,468,488,583-594`；`firmware/esp-idf/common/xiaotai_esp_app/src/video_h264.c:7-8,102-103,289-325`；`firmware/esp-idf/common/xiaotai_esp_app/src/video_mjpeg.c:7-8,157-159`。 |
| **铁律 3：业务只调云服务接口，不自己拼 HTTP/MQTT** | **实质违反** | 1. `core/` 自身未直接调用 `port/http.h` 或 `port/mqtt.h`（合规）。<br>2. 真实业务执行者 `firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c` 通过通用透传口 `xiaotai_api_session()` 自行硬拼了 **11 个 HTTP URL 路径与 JSON 请求体**：第 `588` 行（`/v1/call/group/device/presence`）、`620`（`.../join`）、`624,633`（`.../assignment`）、`631`（`.../create`）、`656`（`.../connect-token`）、`669`（`/v1/call/device/info`）、`680`（`/v1/call/request`）、`686,1568`（`/v1/call/reject`）、`857`（`.../leave`）、`883`（`/v1/call/cancel` & `/v1/call/hangup`）。<br>3. `firmware/esp-idf/common/xiaotai_esp_app/src/live_check.c:264-270` 在业务上线流程中自行拼接 MQTT Topic（`device/%s/up`、`cmd`、`notify`、`ack`）。 |
| **铁律 4：只有 TiRTC 适配能调 TiRTC SDK** | **3.0 范围内完全遵守** | 3.0 全仓（含 `firmware/esp-idf/common/xiaotai_esp_app/`）**0 处违规**：所有 `TiRtc*` API 与 `#include "tirtc/tiRTC.h"` 严格收口于 `net/rtc/tirtc/src/rtc_tirtc.c:8-768` 单一文件。（注：2.x 存量目录 `platforms/` 与 `product/` 仍有 2,467 处旧引用，属待淘汰存量。） |
| **铁律 5：新板只填参数，新芯片只实现统一芯片 API** | **违反** | 1. **新板不能只填参数**：4 块 3.0 板中仍有 2 块手写整份 C 板级代码——`boards/lckfb/szpi-esp32s3-v3/board.c:1-198`、`boards/espressif/esp-mosaico-v3/board.c`；`wiring.hooks` 仍要求手写 `board_hooks.c`（`tools/firmware/board_registry.py:268-269`）；无屏板、8 MiB Flash、跨芯片换屏均被 `tools/firmware/board_wiring.py:60,116,134` 与 `tools/build_3_0.py:38` 拒绝。<br>2. **新芯片不能只实现统一芯片 API**：`port/` 缺失总线与音视频硬件通道 API，`hal/drivers/esp-idf/*.c`（14/15 个驱动）直接调用 ESP-IDF/FreeRTOS/乐鑫组件，新芯片必须重写全部外设驱动（见 `docs/framework/porting-new-chip.md:73`）。 |
| **铁律 6：界面包和 Lua 只能调已注册业务动作，不碰外设、网络和文件** | **3.0 缺失 / UI 直接碰外设与网络** | 1. 3.0 无 `ui.bin` 界面包、无 Lua 运行时、无供 UI 调用的业务动作注册表。<br>2. 3.0 实际 UI 代码 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c` 直接操作 HAL 外设与网络状态：第 `636-637` 行直接取 `xiaotai_hal_display(0)` 与 `xiaotai_hal_input(0)`，第 `53,104,116` 行直接调 `present`/`poll`/`read_touch`，第 `266` 行直接调 `xiaotai_net_provision_status()`，第 `417-418` 行直接调 `heap_caps_get_free_size()`。<br>3. （参考）2.x 旧目录的 `product/src/xiaotai_lua_app.c:525-575` 沙箱设计本身较干净（未开放 `io`/`os`/文件/网络，仅暴露受限 `host.*` 绘图与状态查询，含 64 指令钩子与内存/CPU 限额），但与 3.0 完全断联。 |

---

## 五、框架设计可行性评估

> **分析时间**：`2026-12-19 11:43（UTC+8）`（基于 `3.0@3300fe1` 代码实证与七层架构优化版方案）

### 5.1 总体结论

**七层框架能实现，演进方向正确。** 业界已有成熟先例验证了核心机制的可行性：

- **单清单生成多芯片固件**：ESPHome 已验证通过一份声明式 YAML 生成固件，且同一组件体系可跨 ESP32 与 Beken BK72xx 运行；
- **统一总线下的可移植外设驱动**：Zephyr 通过设备树（Devicetree）+ 统一总线 API 实现了外设驱动与 MCU 解耦；
- **Lua 驱动嵌入式界面**：luavgl 等项目验证了 Lua 驱动 LVGL 在带 PSRAM 的嵌入式芯片上实现动态 UI 的可行性。

同时，本仓 `3.0@3300fe1` 已在局部完成了先导验证：ESP32-S3 + SSD1306 OLED 可通过单份 `board.json` 直接生成板级代码并编译通过，TiRTC SDK 也已完整收口在单一适配文件 `net/rtc/tirtc/src/rtc_tirtc.c` 内。

### 5.2 落地前必须补齐的六项设计修正

为确保七层架构从“蓝图正确”走到“工程可落地、不返工”，以下六项修正已作为正式需求并入[七层架构 PRD](prd-framework-architecture.md)：

1. **外设驱动拆为「可复用控制面 + 芯片数据通道」两半**
   - **控制面归 ⑥ 层（跨芯片复用）**：基于统一 I2C/SPI/GPIO 总线 API 完成寄存器配置的器件逻辑（如 ES8311/ES7210、FT6336/GT911、PCA9557、AXP2101、ST7789/SSD1306 等 SPI/I2C 屏控制初始化）。
   - **数据通路归 ⑦ 层（每款芯片实现一次）**：强绑定芯片 DMA 与高速外设控制器的通道（I2S DMA、RGB/MIPI 扫描、CSI/DVP 摄像头、硬件 JPEG/H.264、芯片回声消除）。第 ⑦ 层的「音视频硬件通道」须明确为四类标准接口：**音频 PCM 流、屏帧缓冲/刷新、摄像头帧流、硬件编解码**。
   - 遵循原则：**驱动 = 可复用控制面 + 芯片数据通道**。

2. **明确 `board.json` 的能力边界与生成器硬校验**
   - `board.json` 只能组合已有注册驱动的器件；引入新型号器件时须先编写 ⑥ 层驱动并按型号注册，再供所有板卡组合复用。
   - `board.json` 需支持声明上电时序、复位延时、IO 扩展位（如 PCA9557）与电源轨依赖；声明式无法覆盖的特殊硬件提供**正式板级钩子**。
   - 生成器必须自动校验 GPIO 引脚冲突、Flash/PSRAM 容量预算，并按 Flash 规格自动选择分区表。

3. **补全界面层状态订阅、业务状态单源化与 C 界面组件路径**
   - ① 界面层除调用已注册业务动作外，还必须具备已注册的**状态/事件订阅**（如驱动虚拟形象口型的音量电平、AI 流式文字、通话阶段状态等）。
   - 全部权威业务状态须保存在 ② 业务层，界面层仅作只读投影——这是「切换界面不重置会话」能够成立的根本前提。
   - 补齐**原生 C 界面组件路径**：编译期打进固件，由 `product.json` 选择装配（门禁机、小钛、虚拟形象各自封装为独立 C 组件），既作为产品专属界面，也是 Lua 界面的默认兜底。

4. **Lua 界面按芯片档次硬分级**
   - 仅具备 PSRAM 的芯片档次（T2/T3）开放 Lua 界面；无屏、单色 OLED 或无 PSRAM 的低端芯片（T1）仅使用原生 C 界面。
   - 由生成器依据能力表自动判定；当 `product.json` 启用了 Lua 插件而目标芯片硬件档次不足时，构建期直接报错拦截。

5. **媒体处理采用端侧独立管线 + 可插拔芯片算法插件（TiRTC 纯传输）**
   - 依据项目维护者于 `2026-12-19 12:28（UTC+8）` 作出的决定：**TiRTC 只负责传输（音视频与普通数据），SDK 不做媒体处理**；编解码、回声消除/降噪、抖动缓冲、音画同步、丢包隐藏（PLC）等全部在端侧独立媒体管线（④b）完成。
   - AEC、降噪、唤醒词与硬件编解码优先以插件方式挂载芯片 SDK 自带实现（如乐鑫 `esp-sr`、硬件 H.264/JPEG、博通 Armino 音频算法），由 ④b 定义统一节点契约。

6. **资源仲裁升级为分资源独立租约 + 异步收尾状态机**
   - 按资源拆分为独立租约：**麦克风、扬声器、摄像头、屏幕、链路**五类独立管理，淘汰当前全局单槽互斥。
   - 抢占严格执行**「通知旧占用方收尾 → 等待异步归还 → 超时强制回收」**状态机，彻底消除 UI/调度线程中的忙等循环。

### 5.3 最大工程风险

**当前最大风险是“单芯片假抽象”**：`3.0@3300fe1` 仅有乐鑫 ESP-IDF 一家真实芯片落地，许多看似干净的抽象（尤其是总线、音频 DMA、屏扫描、组件装配）可能隐含仅对 ESP-IDF 成立的假设。

**应对策略（架构评审于 `2026-12-19 12:28` 确认，`OQ-08`）**：**先完成 P0**（拆分 `firmware/esp-idf/common/xiaotai_esp_app/`、冻结统一芯片接口与总线接口初版），随后立即启动 **BK7258 与 ESP32-C3 并行接入**，避免各自复制应用代码、各自演化接口，同时验证：
1. **BK7258**：验证换芯片厂、⑥ 层控制面驱动在非 ESP 芯片上的零修改复用，以及集成型芯片跳过 ⑥ 层、由 ⑤ 层直连原厂封装且对上接口一致的路径；
2. **ESP32-C3**：验证无 PSRAM 的 T1 裁剪、禁用 Lua 门禁，以及锁定 ESP-IDF 6.0.2 的多 SDK 版本共存。

---

## 六、架构深度评估

> **分析时间**：`2026-12-19 12:01（UTC+8）`

### 6.1 对三项核心需求的理解与主轴评价

三项核心需求的本质，是将嵌入式 AI 设备开发中最容易互相耦合的三类变化**正交分离**：

1. **硬件事实**收口于 `board.json`（芯片、外设型号、引脚、容量、上电时序），目标是换外设或组合新板只改硬件描述、跨芯片复用已有器件驱动；
2. **产品选择**收口于 `product.json`（必需/可选功能、业务组件、界面组件与仲裁策略），目标是同一套硬件装配出不同产品，缺必需能力构建期早报错、缺可选能力自动裁剪；
3. **呈现与交互**收口于原生 C 界面组件与声明式 `ui.bin`（含 Lua 编排脚本），目标是只改界面不重刷固件、切换界面不重置业务会话。

**总体评价**：将「硬件事实 / 产品选择 / 视觉与交互呈现」三类变化正交分离作为框架设计主轴，**方向完全正确**，抓住了多芯片多形态 AI 设备长期演进的根本矛盾。

### 6.2 设计做对的关键判断

本轮深度评估确认原方案中以下五项架构判断扎实可靠，应当坚定保留：

1. **三类变化正交分离**：`board.json`（硬件事实）、`product.json`（产品装配）、`ui.bin` / C 界面组件（呈现）职责不重叠，是从根本上避免“一板一分支、一产品一套源码”的正确解。
2. **能力表串联上下层并在构建期早报错/自动裁剪**：以统一能力表驱动必需能力编译期拦截与可选能力真实裁剪，把硬件与产品不匹配的问题消灭在编译之前而非上板崩溃之后。
3. **TiRTC 严格收口于薄适配层**：不修改原厂预编译 SDK，仅在单一适配模块隔离调用并校验官方包 SHA-256，既保证合规又为后续传输层演进留足空间。
4. **资源仲裁与业务流程状态分离**：③ 层只管多资源独立租约、优先级与异步抢占回收，各业务自身流程状态保留在 ② 层，避免出现难以维护的巨型总控状态机。
5. **无屏设备同样走 ① 界面与交互层**：把屏幕画面、提示音请求与指示灯统一纳入 ① 层呈现通道，使无屏产品与有屏产品共用同一套输入→动作→反馈模型，不会为无屏设备另开旁路。

### 6.3 九点架构问题与修订建议（按严重程度排序）

在肯定上述主轴的基础上，深度评估识别出九项影响框架工程落地与长期扩展性的关键问题，按严重程度分级并已全部回写至[架构产品需求文档（PRD v2.1）](prd-framework-architecture.md)：

#### 严重程度：高（影响架构骨架与核心扩展性）

1. **用「模块依赖矩阵」替代严格单向七层；③ 定位为业务旁侧服务；媒体从 ④ 拆出独立**
   - **问题**：真实系统中“只能调用下一层”并不严格成立（例如业务层需同时调用资源仲裁、云服务与媒体管线，本地录音/提示音/离线唤醒词也不应经过网络通信层）；若按字面执行严格七层直链，会导致 ③ 沦为无意义的透传代理、本地音频被迫耦合网络模块。
   - **建议**：以显式**模块依赖矩阵**作为 CI 静态检查依据（见 PRD `1.4` 节与 `CR-01`）；将 **③ 会话与资源仲裁**明确为 ② 业务层旁侧的横向服务（保留全部独立租约与异步抢占职责）；将**媒体管线（④b）**从 ④ 拆出独立，通信传输只是其出口/入口之一，本地录音、提示音播放与离线唤醒词均走独立媒体管线（见 `FR-MED-01`~`04`）。
2. **把「界面契约」提升为核心部件，单一事实源自动生成代码与校验清单**
   - **问题**：若 C 界面、Lua 绑定、`ui.bin` 包头校验与文档各自手写维护，极易漂移失步，且开发者难以扩展自己的业务动作。
   - **建议**：用一份类 IDL 声明式契约描述文件统一定义业务动作、只读状态、实时事件、输入映射与屏幕规格，自动生成 C 头文件、Lua 绑定、`ui.bin` 校验清单与文档；门禁机、小钛、虚拟形象只是契约的不同子集，开发者自定义 C 业务组件可向契约追加条目（见 `FR-UI-01`、`FR-BIZ-08`）。
3. **统一芯片接口按能力拆分为可选子接口，避免“全部必选的最低公共能力”陷阱**
   - **问题**：不同芯片硬件差异极大（如 C3 无屏无硬解、P4 有 MIPI 与 H.264、部分芯片无摄像头），若将 ⑦ 层设计为全量必选接口，要么拖垮低端芯片适配成本，要么被迫拉低高端芯片能力上限。
   - **建议**：按功能域拆分为独立可选子接口（系统、网络、存储、OTA、各类总线、音频 PCM 流、屏帧缓冲/刷新、摄像头帧流、硬件编解码、休眠与唤醒等），芯片实现多少就在能力表声明多少（见 `FR-CHIP-01`）。
4. **建立自由组合三层验证策略与构建期资源预算——明确「能编译不等于能用」**
   - **问题**：芯片与器件自由组合后存在组合爆炸，且嵌入式设备极易出现“代码编得过但上板 RAM/PSRAM/Flash 爆内存”的假通过固件。
   - **建议**：建立三层组合验证——⑥ 层驱动对模拟总线做契约测试（`FR-DRV-06`）、⑦ 层每款芯片总线与通道做一致性测试（`FR-CHIP-08`）、少量代表性参考板做实机回归（`NFR-11`）；同时生成器在编译前计算 RAM/PSRAM/Flash 预算（如 Lua + LVGL + TiRTC + Wi-Fi 能否放得下），超限即报错拦截（`FR-EX-01`、`NFR-10`）。

#### 严重程度：中（影响长期演进、多芯片与双轨 UI 落地）

5. **明确接口稳定与语义化版本兼容承诺**
   - **问题**：开源生态一旦形成，无版本契约的接口演进会频繁破坏外部开发者的板配置、驱动与已下发 `ui.bin`。
   - **建议**：界面契约、`board.json` Schema、外设驱动接口、统一芯片接口四类边界全部执行语义化版本号（SemVer），大版本内不破坏兼容、废弃先经过渡期；`ui.bin` 声明所依赖的契约版本，固件升级后若不兼容则拒绝加载并回退传统界面；`board.json` Schema 升级提供自动化迁移工具（见 `FR-OS-04`、`FR-CF-06`、`FR-CF-08`、`NFR-09`）。
6. **C/Lua 双轨共用 LVGL 渲染底座与同一界面契约；事件总线补齐「事件目录」**
   - **问题**：若传统 C 界面与 Lua 界面各自维护独立渲染栈，不仅内存和代码体积翻倍，切换界面也会伴随显示驱动重建闪烁；同时缺少事件目录会导致跨层事件随迭代膨胀失控。
   - **建议**：明确「传统界面」即内置原生 C 界面组件，与 Lua 共用 LVGL 渲染底座与同一界面契约；Lua 只做交互与页面编排、不做逐帧绘制，动画走 LVGL 原生动画或图片序列；切换界面即卸下一组页面、挂上另一组页面（见 `FR-UI-05`~`08`）；事件总线必须维护中心化「事件目录」（类型、发布方、数据结构、版本，见 `FR-CM-01`）。
7. **通信传输做成可插拔积木（TiRTC 为当前限制，不采用 WebSocket）**
   - **问题**：将业务或媒体管线写死在 TiRTC 上会形成长期供应商锁定；而原 v1 方案为无 TiRTC 芯片设计的 WebSocket 备选通道无法承担实时音视频连接。
   - **建议**：TiRTC 定位为当前的工程限制条件而非永久架构约束，传输层按可插拔积木设计，未来可按积木方式增加其他传输实现（不预设具体协议，但须能承担实时音视频连接）。**结合架构评审 `2026-12-19` 决策：不采用 WebSocket**（当前仅保留 HTTP、MQTT、TiRTC 三种通信）；能力表如实反映各芯片当前可用传输及业务状态——无 TiRTC 预编译库的芯片依赖 TiRTC 的业务（通话、远程查看、对讲、AI 聊天）暂不可用，HTTP/MQTT 照旧保留（见 `FR-COM-02`~`04`、`FR-HAL-04`、`OQ-05`）。
8. **正式确立单仓库多 ESP-IDF / 多芯片 SDK 版本支持**
   - **问题**：TiRTC 等预编译库在不同芯片上锁定不同 SDK 版本（如 ESP32-C3 锁定 ESP-IDF 6.0.2，S3/P4 使用各自认证版本），单版本假设与现实冲突。
   - **建议**：将单仓库同时支持多版本 ESP-IDF（及其他芯片多版本 SDK）写成正式需求，由 `board.json` 或芯片描述声明所需版本，生成器与 CI 矩阵覆盖全部受支持版本（见 `FR-CHIP-05`、`NFR-08`）。

#### 严重程度：中 / 演进预留（后期交付，前期必须预留接口）

9. **补齐电池供电低功耗专项需求（后期阶段交付，P0–P1 预留接口）**
   - **问题**：电池门铃、低功耗 AI 录音笔依赖休眠唤醒、低功耗保活与电量事件，若前期接口完全不考虑休眠与仲裁空闲联动，后期将被迫大面积破坏底层契约。
   - **建议**：新增独立「电池供电产品与低功耗专项」章节（见 PRD `5.10` 节 `FR-LP-01`~`04` 及 `AC-06`），覆盖人体感应/按键/定时唤醒、TiRTC/MQTT 保活、无资源租约才允许休眠、芯片休眠唤醒接口及电量/充电状态事件；路线图归属后期阶段，但 P0–P1 必须在 ⑦ 层预留休眠能力位、在 ③ 层提供「是否空闲」查询接口（`FR-ARB-06`）。

### 6.4 开源项目定位带来的七项调整

明确小钛为开源项目（使用者即开发者）后，框架设计同步完成以下七项调整（对应 PRD `4.1` 节 `FR-OS-01`~`07`）：

1. **开发者工程独立于框架**：`board.json`、`product.json`、自定义界面/驱动/业务组件均可放在开发者自有目录/仓库，把 `xiaotai` 当依赖引用（参照 ESP-IDF 组件、Zephyr 模块）；严禁要求把新板登记进框架仓库 `TARGETS` 才能编译；提供新建板子、新建产品、校验、编译、仿真预览 CLI。
2. **业务组件扩展接口**：开发者可用 C 编写自定义业务模块并向界面契约注册新动作与状态（如开门锁、读传感器、控继电器），供 C 界面与 Lua 界面直接调用；铁律 6 保留，前提是开发者可自主注册。
3. **签名与信任归属（谁出设备谁持有密钥）**：开发者生成自有密钥对，固件内置其公钥、`ui.bin` 用其私钥签发；官方密钥仅用于官方发布固件。Lua 沙箱首要目的重述为稳定性与可移植性，社区流通第三方界面包时再承担安全隔离作用。
4. **接口稳定与语义化版本承诺**：界面契约、`board.json` Schema、驱动接口、统一芯片接口均有语义化版本；大版本内兼容、废弃有过渡期；`ui.bin` 版本不兼容自动回退传统界面；Schema 升级提供迁移工具。
5. **默认产品即示例模板**：小钛、门铃、门禁、AI 摄像头、AI 录音笔配置与界面以示例提供，无隐藏特权，开发者复制修改即成自有产品。
6. **闭源依赖透明**：TiRTC 预编译库、`esp-sr` 等闭源或受限依赖在能力表与公开文档中明确标明属性及支持芯片范围。
7. **桌面仿真为开发者上手第一站**：写界面、调交互、验裁剪均无需硬件即可在主机仿真环境完成。

### 6.5 架构决策记录（2026-12-19）

以下关键决策由项目维护者于 `2026-12-19` 确认（含 `12:28` 与 `12:30` UTC+8 新增决策），作为 [PRD v2.1](prd-framework-architecture.md) 与后续工程落地的正式约束（同步登记于 PRD 第 12 节 `OQ-01`~`OQ-11`）：

| 决策项 | 结论与时间（UTC+8） | 关键理由与工程落点 |
|---|---|---|
| **开发者定位** | `2026-12-19`：小钛是开源项目，使用者即开发者 | 确立「不改框架源码就能扩展」为顶层原则，独立工程与业务/驱动/UI 扩展点成为 P0–P1 必选项（`FR-OS-01`~`07`、`OQ-01`）。 |
| **`board.json` 生成、提交与编译方式** | `2026-12-19`：`board.json` 为唯一板级事实来源，可由手写、AI（原理图/对话）或网页生成；先做本地 CLI + 仓库 CI，网页与 AI 前端后续共用同一引擎 | 提供公开严格 Schema、机器可读器件目录与芯片引脚能力描述、只校验不编译模式与机器可读结构化错误，支持「AI 生成 → 校验 → 修正」闭环（`FR-CF-04`~`06`、`AC-07`、`OQ-02`）；不要求登记进仓库 `TARGETS`。 |
| **通信传输与不采用 WebSocket** | `2026-12-19`：**不采用 WebSocket**（取消原 v1 架构图 WebSocket 方块）；TiRTC 为当前限制而非永久约束，传输层保持可插拔积木 | **明确理由**：当前通信只有三种——HTTP（云服务请求、文件上传下载）、MQTT（会话外呼叫信令、消息、在线状态、结果通知）、TiRTC（通话、查看、对讲、AI 的音视频与 P2P 普通数据传输）；WebSocket 在音视频连接上起不到作用，因此不采用。未来新增传输积木必须能承担实时音视频连接；无 TiRTC 芯片在能力表中标明依赖 TiRTC 的业务暂不可用，HTTP/MQTT 照旧保留（`FR-COM-02`~`04`、`OQ-05`）。 |
| **多 ESP-IDF / 多 SDK 版本** | `2026-12-19`：允许且正式支持单仓库多 ESP-IDF 版本（及其他芯片多版本 SDK） | 因 TiRTC 等预编译库锁定特定 SDK 版本（如 C3 锁定 IDF 6.0.2），由 `board.json`/芯片描述声明版本，生成器与 CI 矩阵全覆盖（`FR-CHIP-05`、`NFR-08`、`OQ-06`）。 |
| **电池供电低功耗产品阶段** | `2026-12-19`：完整实现放到后期阶段（阶段三），但正式写入 PRD 且 P0–P1 接口必须预留 | 不阻塞插电设备主线交付，同时避免后期大改接口：⑦ 层预留休眠与唤醒源能力位，③ 层提供空闲状态查询接口（`FR-LP-01`~`04`、`FR-ARB-06`、`AC-06`、`OQ-07`）。 |
| **签名信任链与界面编辑器路径** | `2026-12-19`：谁出设备谁持有密钥；先做本地 CLI 打包与桌面仿真预览，后叠加网页可视化编辑器 | 适配开源生态自主出货场景，统一 `ui.bin` 格式与校验标准（`FR-OS-03`、`FR-EX-03`、`OQ-03`~`04`）。 |
| **第二款验证芯片（BK7258 与 ESP32-C3 并行）** | **`2026-12-19 12:28`**：**BK7258 与 ESP32-C3 并行接入**；前置约束为**先完成 P0 再并行** | BK7258 验证换芯片厂与「集成芯片跳过 ⑥」；ESP32-C3 验证无 PSRAM 的 T1 裁剪与锁定 ESP-IDF 6.0.2 的多版本共存。先完成 P0（拆分 `firmware/esp-idf/common/xiaotai_esp_app/`、冻结统一芯片接口与总线接口初版）再并行，避免各自复制应用代码、各自演化接口（`OQ-08`、第 11 节路线图、`AC-03`）。 |
| **TiRTC 媒体边界** | **`2026-12-19 12:28`**：**TiRTC 只负责传输（音视频和普通数据），SDK 不做媒体处理** | 编解码、回声消除/降噪、抖动缓冲、音画同步、丢包隐藏（PLC）等全部在端侧独立媒体管线（④b）完成，彻底消除双端职责模糊（`FR-MED-01`~`04`、`OQ-09`）。 |
| **普通数据通道（TiRTC P2P / MQTT）** | **`2026-12-19 12:28`**：④a 提供统一「数据通道」接口，后端可选 **TiRTC P2P** 或 **MQTT**，P2P 不可用时可回退 MQTT | 业务只发数据消息不关心底层；由产品/开发者按消息类型配置后端；接口显式声明可靠性、顺序与大小限制；**会话外的呼叫信令仍固定走 MQTT**（`FR-COM-06`、`OQ-11`）。 |
| **六层文档迁移与架构唯一基准** | **`2026-12-19 12:30`**：**今后一律以 PRD 为小钛架构唯一基准** | 旧边界文档、相关 `skills/`、入口与索引说明立即加取代说明并指向 PRD v2.1；完整改写与 `tools/check_3_0_boundaries.py` 按模块依赖矩阵升级在 P0 拆分代码时同步完成（`OQ-10`）。 |

---

## 七、差距与改进建议（按优先级排序）

结合 `3.0@3300fe1` 代码实测差距与第五、六节架构评估及架构决策，给出分阶段改造建议（各项架构要求与验收场景的对应关系见[架构产品需求文档（PRD v2.1）](prd-framework-architecture.md)第 11 节）。

### P0（架构根基，阻断三项核心需求）

1. **拆分 `firmware/esp-idf/common/xiaotai_esp_app/`（5,820 行），将 UI、业务编排、云 API 归位到对应层**
   - **影响**：当前最核心的结构性问题。不拆解它，非 ESP 芯片无法复用真实产品功能，自定义 UI 和 `product.json` 裁剪形同虚设，且铁律 1/2/3/6 持续失守。
   - **建议**：
     - 将 `live_ai.c` 的 11 个通话/房间 HTTP 路径与 `live_check.c` 的 MQTT Topic 收口至 ④ 通信层 `net/api/` + `core/cloud/`；
     - 将 `live_ai.c` 的会话控制迁移并统一至 ② `core/ai_chat`、`core/call`、`core/intercom` 及新增 `core/live_view`，音频播放/采集与 AEC 封装成 ④ 媒体处理可插拔组件；
     - 将 `status_screen.c` 的页面逻辑与按键/触摸映射上移至 ① `app/`，移除 `esp_heap_caps.h`（改调 `port/mem.h` 的 `xiaotai_mem_stats()`）；
     - 收紧 `tools/check_3_0_boundaries.py`，**取消 `firmware/` 对全层依赖的豁免**，禁止 `firmware/` 承载产品业务与 UI 逻辑。
   - **工作量估算**：2–3 人周。

2. **补齐 ⑦ 统一芯片总线 API 与音视频硬件通道四类接口，将 ⑥ 外设驱动解耦为跨芯片可复用控制面**
   - **影响**：直接决定需求 1（芯片与外设自由组合）能否成立；目前每接入一款新芯片都要重写全部外设驱动。
   - **建议**：
     - 在 `port/include/xiaotai/port/` 新增薄总线契约（`bus_i2c.h`、`bus_spi.h`、`gpio.h`、`pwm.h`）与标准化「音视频硬件通道」四类接口（音频 PCM 流、屏帧缓冲/刷新、摄像头帧流、硬件编解码）；
     - 将 `hal/drivers/` 拆为**跨芯片纯 C 控制面驱动层**（如 `ssd1306`、`st7789`、`st7796`、`ili9342c`、`es8311`、`es7210`、`ft6336`/`gt911`、`pca9557`、`axp2101`、`button_gpio`）与**集成芯片直通封装**（允许 BK7258 跳过 ⑥ 由 ⑤ 封装）；
     - 将触摸从 `xiaotai_display_t` 拆成独立外设抽象注册，支持屏与触摸任意配对；
     - 将 PCA9557 等 IO 扩展与上电时序纳入声明式配置，消除实战派 S3 这类板卡对手写整份 `board.c` 的依赖。
   - **工作量估算**：3–4 人周（视首批迁移器件数量而定）。

3. **放开 `board.json` + 生成器 + `build_3_0.py` 的硬编码限制，真正支持无屏/多形态与产品裁剪**
   - **影响**：直接决定需求 2（任意合理板型单 `board.json` 可编可打包）。
   - **建议**：
     - `boards/schema/board.schema.json`、`tools/firmware/board_wiring.py`、`tools/firmware/board_codegen.py` 将 `display`、`buttons`、`touch`、`audio` 全部改为可选，支持无屏（Headless）、多按键、指示灯、多种音频器件及 4/8/16 MiB 多规格 Flash 自动选分区表；
     - 增加 GPIO 引脚冲突校验、上电时序/电源轨声明与正式板级钩子；解除 `st7796→P4`、`co5300→S31` 芯片-面板硬绑定；按 `board.json` 动态生成 `idf_component.yml`（避免无摄像头板拉入 `esp32-camera`）；
     - 让 `tools/generate_3_0_config.py` 按 `product.json` 的 `applications`、`required_features`、`optional_features` 与 C 界面组件配置真实裁剪编译目标（实际消费 `XIAOTAI_PRODUCT_HOME` / `XIAOTAI_PRODUCT_FEATURES`），并对无 PSRAM 板启用 Lua 插件直接构建报错。
   - **工作量估算**：1.5–2 人周。

### P1（补齐需求 3、七层关键能力与尽早跨芯片验证）

4. **在 ① `app/` 建立「业务动作注册表 + 状态订阅 + 原生 C 界面组件 + Lua `ui.bin` 双轨运行与热切换」**
   - **影响**：直接决定需求 3（门禁机/虚拟形象等自定义 C 界面与 Lua 界面热替换）。
   - **建议**：
     - 落地统一**业务动作注册表**与**状态/事件订阅表**（覆盖音量电平、AI 流式文本、通话阶段等），确保业务状态全部保留在 ② 层、界面层只做投影；
     - 在 `app/` 真正启用 `xiaotai_application_t` 并接入 LVGL 作为彩屏默认传统 UI（保留 `status_panel` 给 T1 单色 OLED 降级），门禁机、小钛、虚拟形象作为独立 C 界面组件按 `product.json` 编译期装配；
     - 复用并升级 2.x `product/src/xiaotai_lua_app.c` 的沙箱限额能力（256 KB 内存、单次 20 ms 超时、禁外设/网络/文件），定义声明式 `ui.bin` 包头（签名、版本、目标屏幕规格、引用动作与状态清单校验），实现“传统 UI ↔ Lua 界面”不重刷、不重置会话的双向切换与长按主键救援回退。
   - **工作量估算**：4–6 人周（不含云端可视化界面编辑器）。

5. **补强 ③ 会话与资源仲裁层**
   - **影响**：多业务并发时避免误互斥，并防止异常业务死锁硬件资源。
   - **建议**：
     - 让 `xiaotai_activity_begin()` 真正按五类独立资源（麦克风、扬声器、摄像头、屏幕、链路）管理租约，替代全局单槽互斥；
     - 实现异步收回与超时强制回收状态机（通知旧占用方收尾 → 等待归还或超时强收 → 再授给新占用方），替代 `firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c:455` 的 8 秒忙等循环。
   - **工作量估算**：1–1.5 人周。

6. **将媒体处理从 ④ 拆出为端侧独立可插拔媒体管线（④b），并在 ④a 落地统一普通数据通道**
   - **决策说明**：项目维护者于 `2026-12-19` 决定**不采用 WebSocket**（当前通信仅需 HTTP、MQTT、TiRTC 三种），并进一步于 `2026-12-19 12:28` 明确 **TiRTC 只负责传输（音视频和普通数据）、SDK 不做媒体处理**，同时要求 ④a 提供统一「数据通道」接口（TiRTC P2P / MQTT 按消息类型可选与回退，会话外呼叫信令仍走 MQTT）。上文第二、三节代码评审记录的“WebSocket 缺失”**不再作为差距**。
   - **影响**：编解码、抖动缓冲、音画同步、丢包隐藏（PLC）、混音、本地提示音、离线录音与唤醒词目前分散在 `live_ai.c` 或缺失，且未与网络传输解耦。
   - **建议**：
     - 将媒体处理独立为 ④b 可插拔媒体管线，使 TiRTC（及未来可承担实时音视频连接的新传输积木）仅作为管线的一个可选 Source/Sink，同时原生支撑本地提示音、离线录音与离线唤醒词；
     - 在端侧 ④b 管线完整实现编解码、回声消除/降噪（优先挂载芯片 SDK 实现如 `esp-sr`/Armino）、抖动缓冲、音画同步与丢包隐藏（`FR-MED-01`~`04`）；
     - 在 ④a 落地统一普通数据通道接口（`FR-COM-06`），显式声明可靠性、顺序与大小限制，支持 TiRTC P2P 与 MQTT 双后端及不可用回退。
   - **工作量估算**：1.5–2.5 人周。

7. **P0 完成后并行接入 BK7258 与 ESP32-C3 验证跨芯片与 T1/多 SDK 抽象（依据 `2026-12-19 12:28` 决定，`OQ-08`）**
   - **影响**：消除“单芯片假抽象”风险，并同步验证无 PSRAM 裁剪与多 ESP-IDF 版本共存。
   - **前置约束**：必须**先完成 P0**（拆分 `firmware/esp-idf/common/xiaotai_esp_app/`、冻结统一芯片接口与总线接口初版），再启动双芯片并行，避免两款芯片各自复制应用代码或各自演化接口。
   - **建议**：并行推进 **BK7258**（实现 `port/beken/` 与 ⑤ 外设抽象封装，验证换芯片厂与「集成芯片跳过 ⑥」，将 `boards/lckfb/bk7258/board.json` 升级至 `schema_version: 2`）与 **ESP32-C3**（锁定 ESP-IDF 6.0.2 多版本 CI 矩阵，验证无 PSRAM 的 T1 裁剪与禁用 Lua 门禁）。
   - **工作量估算**：3–4 人周。

### P2（补齐剩余产品业务与公共基础能力）

8. **补齐 ② 缺失业务与公共基础：主机 OTA、录音识别、电源管理**
   - **影响**：影响录音笔、电池门铃等产品形态及线上固件运维。
   - **建议**：在 `port/` 增加统一 `ota.h` 与 `power.h`，在 `common/` 增加电源管理（电量采集、充放电状态、低功耗休眠协调），在 `core/` 迁入 2.x 的 `ota_offer` 与 `recognition` 模块，并完善多 SDK 版本 CI 矩阵（如 C3 锁定 ESP-IDF 6.0.2）。
   - **工作量估算**：2–3 人周。
