# 小钛开发板适配技术方案

[中文](board-adaptation-proposal.md) · [English](board-adaptation-proposal.en.md)

**状态：技术方案（待评审）。尚未实施。** 现行目录边界、迁移期保留工程目录，以及 `tools/build.py` 作为唯一新增调度入口，仍以 [架构](../../ARCHITECTURE.md) 和 [AGENTS.md](../../AGENTS.md) 为准。本文不改这些规则。

核对基线是 `tangeai/xiaotai` 的 `main` `179ac7f`（2026-12-13）。它是提案的 Squash 提交。相对 `586f662`，这次提交只增加了提案文档，固件源码没有改。行号因此和提案一致，本轮按 `179ac7f` 重数过。

逐行清单、芯片分支归类和未参与编译的目录统计在[附录](board-adaptation-appendix.md)。

## 证据等级

| 等级 | 含义 | 本方案里用在哪里 |
| --- | --- | --- |
| 源码 | 给出仓库内文件和行号，命令可复查 | 耦合点、`CONFIG_IDF_TARGET_`、清单、`board_model` |
| 构建输出 | `compile_commands.json` 或等价编译清单 | 本轮没有。见下节 |
| 服务端源码 | `tange-ai/tirtc-server-example` 的 `3338823`（2026-12-05） | OTA 选包和能力字段 |
| 公开仓库文档 | 临时克隆后阅读，用完即删 | Xmini C3，提交 `781dcd4` |
| 未在本轮复核 | 沿用 2026-12-13 对 `78/xiaozhi-esp32` `458be77` 的清点 | 小智对比里的个数 |
| 未收到 | 服务端负责人尚未回复 | 和代码结论冲突时以负责人和代码一并写明 |
| 方案 | 还没有对应代码，是要实施的接口和顺序 | 头文件草案、统一生命周期 |

推断和事实分开写。无法核实的句子标为未核实，不写成已确认。

## 编译集合

本轮不能生成编译数据库。`tools/activate_esp_idf.sh` 在当前产品线会加载本机的 ESP-IDF 6.1.1 导出脚本，该脚本不存在，`idf.py` 也不在 `PATH`。BK7258 同样不能生成：`arm-none-eabi-gcc` 不在 `PATH`。因此下面的编译范围是 **未用构建输出复核**，只来自 CMake。

`platforms/esp-idf/waveshare_p4/component_sources.cmake` 第 15–18 行把该工程 `main/` 里实际列入源文件列表的文件限定为三份：

- `drivers/display/display_driver.c`
- `media/camera_pipeline.c`
- `media/media_governor.c`

`services` 只出现在头文件目录（第 24 行）。下列目录的 `.c` 不在该列表中。行数是 `179ac7f` 上按文件累计的物理行：

| 目录 | 文件数 | 行数 |
| --- | --- | --- |
| `application` | 12 | 8528 |
| `connectivity` | 2 | 2635 |
| `protocols` | 9 | 12957 |
| `services` | 26 | 23164 |
| `debug` | 2 | 1156 |
| 合计（不含 `ui/`） | 51 | 48440 |
| `ui/` | 11 | 267629 |

这不能证明链接器没有通过其他目标把它们拉进来。在拿到 `idf.py reconfigure` 的 `compile_commands.json` 之前，删除这些目录仍然不做。

## 结论

不照搬小智的 C++ `Board` 子类。主仓已经有 `product/`、`platforms/common`、`boards/<vendor>/<board>/board.json` 和 `tools/build.py`。

还缺一个固件内唯一的 `xiaotai_board_t`，以及与 SDK 无关的屏幕、输入、电源、指示灯和媒体预算接口。缺了它们，公共组件会调用立创的 `szpi_board_*`，CoreS3 再用宏改名。布局和能力也被写成 `CONFIG_IDF_TARGET_*`。

原则不变：业务只认能力，板卡只把外设组装成能力。外设变化时只改 `boards/`。真实的芯片差异留在平台层。队列溢出策略不放进板卡预算，这是[跨板策略](../product/MEDIA_CONTRACT.md#跨板策略一致性)已经规定的。

## 现状里已经核对的事实

- `product/` 下没有 `szpi_board_`、`cores3_`、`p4_video_` 或 `xiaotai_board_` 命中。板级符号的调用在 `platforms/`。
- `platforms/esp-idf` 自有源码里，`CONFIG_IDF_TARGET_` 共 128 处。第三方目录 `espressif__*` 不计入。四个点名文件是 `starter_product.c` 66、`starter_runtime.c` 28、`starter_tirtc.c` 21、`starter_console.c` 4。其余 9 处在头文件、`starter_media`、`starter_script_profile.c`、`starter_aquarium.inc` 和 `app_main.c`。归类表与这个计数一致。
- 立创工程里的 `components/starter_media/src/starter_media.c` 与 `platforms/esp-idf/components/starter_media_s3/starter_media.c` 逐字节相同。附录只列 `platforms/` 那一份。
- 仓库根目录没有 `drivers/`。`boards/schema/board.schema.json` 的 `target` 枚举是 `esp32s3`、`esp32p4`、`bk7258`、`bk7259`，没有 `esp32c3`。
- 五块板的 `migration.stage`、硬件证据路径、`board_model` 和交互形态见附录。觅感是 `eyes-key`，其余已登记板是 `touch-full`。
- 中文字库仍是 `ui_font_cn_16.c` 220677 行、`ui_font_cn_24.c` 361065 行。`starter_product` 按字号只链接其中一套。

## 接口

下面的头文件还不存在。名字和字段是本方案，不是现有声明。注释风格对齐 `xiaotai_board_audio.h`：函数指针、`is_valid`、所有权和线程。公共头不包含任何 SDK 头。现有音频、摄像头、按键和四行文字接口保持不动。第一步只增加还没有的头，不改 `starter_*.c`。

### 调用顺序

事实：S3 媒体在 `starter_media.c` 先 `szpi_board_init`（1625 行），再取音频适配器（1626）、摄像头适配器（1749）、I2C（1800）和 LCD 片选（1811）。功放在播放路径 `szpi_board_power_amplifier`（635）。

S3 界面在 `display_hardware_init` 里调用 `szpi_board_display_init`（4966），休眠走 `szpi_board_display_set_awake`（506），退出前 `release_touch`（5158）和 `deinit`（5177）。P4 不走这些符号，而走 `display_driver_init`（4962）和 `bsp_display_brightness_set`（503）。

方案：每个固件只有一个 `xiaotai_board()`。顺序如下。今天没有统一的 `suspend`，所以 4 和 5 是方案，不是现状。

1. `init`：电源、总线、IO 扩展。失败则不得调用其他操作。
2. 只探测 `board.json` 里 `presence` 为 `optional` 的外设。结果分成已装、未装、总线错误。探测不改变 `interaction_profile`。
3. 在界面任务上绑定屏幕、输入和指示灯。
4. 媒体任务在 `init` 成功之后启动音频，并在摄像头能力仍在时启动摄像头。
5. `suspend`：先停摄像头，再按音频头文件的约定 `request_stop` 然后 `stop`，然后屏幕休眠并关闭功放。`resume` 按相反顺序。`suspend` 与 `resume` 必须成对，且只在界面任务上调用。
6. `deinit`：确认没有在途的读、写或帧指针，再释放总线。音频适配器里已有的所有权注释继续有效。

### 头文件草案

`platforms/common/include/xiaotai_board_media_budget.h` 只放资源数字。溢出时丢新还是丢旧由 `xiaotai_media_policy.h` 按业务决定，不放进这个结构体。现有档位是 BK `XIAOTAI_MEDIA_PROFILE 1`（`platforms/beken/runtime/src/xiaotai_audio.c` 第 20 行）、S3 档位 2（`starter_media_s3/starter_media.c` 第 54 行）、P4 档位 3（P4 工程 `starter_media.c` 第 55 行）。

```c
typedef struct {
    uint32_t live_rx_ms;          /* 必须是 20 的倍数，对应 XIAOTAI_LIVE_RX_MS */
    uint32_t uplink_max_age_ms;   /* XIAOTAI_UPLINK_MAX_AGE_MS */
    uint8_t ai_packet_capacity;   /* XIAOTAI_AI_PACKET_CAPACITY，不超过 255 */
    uint8_t uplink_slots;         /* XIAOTAI_UPLINK_SLOTS；BK 没有这条队列时为 0 */
    uint8_t media_profile;        /* 1 BK，2 S3，3 P4。只标识资源档，不选择业务策略 */
} xiaotai_board_media_budget_t;
```

`xiaotai_board_budget_is_valid` 复述 `xiaotai_media_policy.h` 第 25–29 行的约束：`live_rx_ms` 非 0 且能被 20 整除，实时槽数不超过 AI 容量。`uplink_slots == 0` 只允许出现在 BK 档。

屏幕用种类区分，避免把 BK 的 `frame_buffer_t` 或 ESP 的 `esp_lcd_*` 放进公共头。不透明指针由板卡持有到 `deinit`，调用方不得释放。只有界面任务可以解引用。

```c
typedef enum {
    XIAOTAI_DISPLAY_LVGL = 1,
    XIAOTAI_DISPLAY_TEXT = 2,
    XIAOTAI_DISPLAY_EYES = 3,
} xiaotai_display_kind_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t physical_width;   /* 0 表示与 width 相同 */
    uint16_t physical_height;
    void *lv_display;
    void *lv_touch;            /* 没有触摸则为 NULL */
} xiaotai_lvgl_binding_t;

typedef struct {
    void *context;
    xiaotai_display_kind_t kind;
    int (*bind_lvgl)(void *context, xiaotai_lvgl_binding_t *out);
    const xiaotai_board_text_display_t *text;
    int (*eyes_present)(void *context, uint16_t *left, uint16_t *right);
    int (*set_backlight)(void *context, bool on); /* 双眼屏可以是 NULL */
    int (*set_awake)(void *context, bool awake);
} xiaotai_board_display_t;
```

`is_valid`：LVGL 必须有 `bind_lvgl`，且宽高非 0。文字屏必须带已有四行接口的 `start`、`render`、`stop`。双眼屏必须有 `eyes_present`。背光对 LVGL 必选，对双眼屏可选。

输入只采样，不修改产品状态。按键沿用已有的按下电平约定。触摸点只在下一次 `read_touch` 之前有效。五块板的代码里没有旋钮，草案不设旋钮字段。

```c
typedef enum {
    XIAOTAI_INPUT_BUTTON = 1,
    XIAOTAI_INPUT_TOUCH = 2,
} xiaotai_input_kind_t;

typedef struct {
    void *context;
    const char *name;
    xiaotai_input_kind_t kind;
    int (*open)(void *context);
    void (*close)(void *context);
    bool (*read_pressed)(void *context);
    int (*read_touch)(void *context, uint16_t *x, uint16_t *y, bool *pressed);
} xiaotai_board_input_t;
```

按钮种类要求 `read_pressed`，触摸种类要求 `read_touch`。另一侧指针必须是 NULL。

电源只覆盖已经存在的可控轨。五块板的 `boards/` 里没有电量或充电百分比接口，草案不设电量字段。

```c
typedef struct {
    void *context;
    int (*set_amplifier)(void *context, bool enabled);
    int (*set_camera_power)(void *context, bool enabled);
} xiaotai_board_power_t;
```

`is_valid` 要求至少有一个函数非 NULL。整个指针为 NULL 表示没有可开关的轨。

指示灯对齐觅感现有的双色开关。没有 PWM 或多色灯的现有函数，所以不设亮度通道。

```c
typedef struct {
    void *context;
    int (*set)(void *context, bool red, bool green);
} xiaotai_board_indicator_t;
```

H.264 摄像头不能塞进现有的 `xiaotai_board_camera_adapter_t`。那个适配器的 `is_valid` 要求 `acquire` 和 `release`，帧格式只有 JPEG 和 RGB565。BK 的 `board_camera.h` 使用 `bk_dvp_callback_t`，不能出现在公共头里。板级 `.c` 把 SDK 类型留在板内，只向外提供生命周期。

```c
typedef struct {
    void *context;
    int (*start)(void *context);
    void (*stop)(void *context);
    int (*request_keyframe)(void *context);
} xiaotai_board_encoded_camera_t;
```

`start` 和 `stop` 必选。`request_keyframe` 可选。JPEG 摄像头继续用现有适配器，二者可同时为 NULL，不得用一个非 NULL 指针冒充另一种。

探测结果：

```c
typedef enum {
    XIAOTAI_PROBE_PRESENT = 1,
    XIAOTAI_PROBE_ABSENT = 2,
    XIAOTAI_PROBE_BUS_ERROR = 3,
    XIAOTAI_PROBE_NOT_APPLICABLE = 4,
} xiaotai_probe_status_t;

typedef struct {
    xiaotai_probe_status_t camera;
} xiaotai_board_probe_t;
```

必选外设失败时让 `init` 失败，而不是报 `ABSENT`。`optional` 且未装报 `ABSENT`。总线有应答错误报 `BUS_ERROR`。

板卡对象把以上指针组装起来。`audio` 非 NULL 时必须通过现有的 `xiaotai_board_audio_adapter_is_valid`。`camera` 同理。

```c
typedef struct {
    const char *id; /* 等于 board.json 的 id，不是 board_model */
    int (*init)(void);
    int (*suspend)(void);          /* 与 resume 同为 NULL，或同时非 NULL */
    int (*resume)(void);
    void (*deinit)(void);
    const xiaotai_board_audio_adapter_t *audio;
    const xiaotai_board_camera_adapter_t *camera;
    const xiaotai_board_encoded_camera_t *encoded_camera;
    const xiaotai_board_display_t *display;
    const xiaotai_board_input_t *const *inputs;
    size_t input_count;
    const xiaotai_board_indicator_t *indicator;
    const xiaotai_board_power_t *power;
    const xiaotai_board_media_budget_t *budget;
    int (*probe)(xiaotai_board_probe_t *out); /* 没有可选外设时为 NULL */
} xiaotai_board_t;

const xiaotai_board_t *xiaotai_board(void);
```

`xiaotai_board_is_valid` 要求 `id`、`init`、`deinit`、`budget` 有效。`inputs` 在 `input_count > 0` 时非 NULL，每一项都通过输入校验。

### 五块板能否套上这些字段

| 字段 | 立创 S3 | CoreS3 | P4 | 立创 BK7258 | 觅感 BK7258 |
| --- | --- | --- | --- | --- | --- |
| `audio` | 已有适配器，`board_adapter.c` | 已有，宏改名 | 工程内静态 `s_p4_audio_adapter`，没有板级 getter | 适配器做在 `platforms/beken`，板级只做功放 GPIO | 与立创 BK 相同的分工 |
| `camera` | JPEG/RGB 适配器 | 同左 | 不适用 | 不适用 | 不适用 |
| `encoded_camera` | 不适用 | 不适用 | H.264 管线在工程 `main/media` | `board_camera.h` 的 DVP 生命周期 | 同左，摄像头为 optional |
| `display` | LVGL，经 `esp_lcd` 句柄 | 同左 | `display_driver_init`，800×480 | `flush` 使用 BK 帧类型 | 双眼 `eyes_present`，160×160×2 |
| `inputs` | 触摸在显示结构里；按键另有适配器 | 同左，清单无 `buttons` 能力 | 触摸加 `board_button` | `xiaotai_board_touch_*` 与按键 | 无触摸；按键加双眼 |
| `indicator` | 无现有函数，指针为 NULL | 同左 | 同左 | 同左 | `board_indicator_set(red, green)` |
| `power` | 功放和摄像头电源在 `board_bus.h` | `cores3_board_camera_power` 与功放宏 | 背光在 BSP，不在该结构 | 功放 GPIO | 需对照觅感功放实现后再填 |
| `budget` | 档位 2 | 档位 2 | 档位 3 | 档位 1，`uplink_slots` 为 0 | 档位 1 |

缺口，实施时不能假装已经覆盖：

- P4 和两块 BK 的编码摄像头今天带 SDK 类型。公共结构只收生命周期，帧回调仍留在平台。
- BK 彩屏的 `flush`/`generation` 是平台内部的像素提交，不升到 `xiaotai_board_t`。产品只拿 LVGL 绑定。若某条 BK 界面不经过 LVGL，这就是缺口，本轮看到 `xiaotai_ui.c` 直接 `flush`，所以第二步必须先把 LVGL 绑定做出来，不能只删 `flush`。
- 觅感功放是否和立创 BK 共用 `board_audio.c` 的同一组 GPIO 函数，本轮没有逐行对照两个 `board_audio.c`。标为未核实，第二步之前要补上。
- 没有电量计、旋钮和 PWM 灯。不要为了对称先加空字段。
- `board.json` 的 `id` 与上报的 `board_model` 不是同一字符串。对象里的 `id` 用清单 id。上报字符串仍来自各工程的 `XIAOTAI_BOARD_MODEL`。

## 服务端

设备端字符串定义：

| 板 | 清单 `id` | `XIAOTAI_BOARD_MODEL` | 定义位置 |
| --- | --- | --- | --- |
| 立创 S3 | `lckfb-esp32s3` | `lckfb-esp32s3` | `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/components/starter_runtime/CMakeLists.txt` 第 3 行 |
| CoreS3 | `m5stack-cores3-lite` | `m5stack-esp32s3-cores3-lite` | CoreS3 工程同名文件第 3 行 |
| P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `waveshare-p4-4.3` | P4 工程同名文件第 3 行 |
| 立创 BK | `lckfb-bk7258` | `lckfb-bk7258` | `firmware/beken/bk7258/lckfb-bk7258-xiaotai/ap/CMakeLists.txt` 第 4 行 |
| 觅感 | `mgkfb-bk7258` | `mgkfb-bk7258` | 觅感工程同名文件第 4 行 |

ESP 把该宏放进能力 JSON 和 OTA 请求。OTA 请求在 `starter_runtime.c` 第 1589–1598 行，带 `board_model`、`firmware_family`、`chip_model` 和版本。P4 的 `chip_model` 是 `ESP32-P4`，其他 ESP 目标是 `ESP32-S3`。这段请求没有 `hw_rev`。BK 客户端在 `platforms/beken/runtime/src/xiaotai_platform_client.c` 第 1293 行写死 `chip_model` 为 `BK7258`。

服务端证据来自 `tange-ai/tirtc-server-example` 提交 `3338823`，不是本仓库。

- 选包在 `thing-connect/internal/ota/ota.go` 的 `selectRelease`（第 197–236 行）。候选必须 `board_model`、`chip_model`、`firmware_family` 全等。发布记录的 `hw_rev` 非空时还必须等于请求。比较的是版本和构建号，不读能力位。
- 查询在同文件 `Check`（第 247–255 行）把选中的发布变成下载地址。
- 能力快照在 `thing-connect/internal/deviceprofile/profile.go` 的 `withoutNoVideo`（第 105–114 行）会删掉 `no_video` 再存储。
- `thing-connect/voip-server/tirtcapi/voip_media.go` 第 36 行允许 `up_video_mt` 取 `h264`、`h265`、`mjpeg` 或 `none`。

因此：OTA 用 `board_model` 加芯片和固件族区分包，不用能力位。同一板型把视频编解码报成 `none`，允许列表里有这个值。服务端是否把这视为稳定策略，负责人尚未回复，标为未收到。代码和负责人说法不一致时，两处都保留。

S3 已在摄像头不可用时改发不含视频的 profile（`starter_runtime.c` 第 1517–1542 行）。P4 的 profile 是编译期常量（第 1461–1489 行），没有这条探测。这是能力分支，不是 OTA 键。

## Xmini C3

证据是公开仓库 `tangeai/xiaotai-esp32` 的 `main` `781dcd4`（2026-12-11，`release: v0.5.5`）。本轮克隆后阅读，没有编译该仓库。

- 板路径 `boards/xmini/c3-v3`。`sdkconfig.board` 第 1–3 行：目标 `esp32c3`，16 MB Flash。该文件没有打开 SPIRAM。板说明写明没有 PSRAM，SSD1306 为 128×64 单色、无触摸，只启用 ES8311。分区没有 OTA 槽。
- 编译文档要求 ESP-IDF 6.0.2，提交 `7101770dc6db2667b3c477cc31365dd1acd6db4e`。没有 5.5 和 6.1 线。
- TiRTC 契约 `components/tirtc_sdk/variants/xmini/lib/contract.json`：`idf_version` 为 `6.0.2`，`sdk_version` 为 `2.5.0-mini-idf6-validation`，`static_task` 为 96。`production_ready` 和 `hardware_tested` 都是 false。主仓 S3 断言要求 `StaticTask_t` 为 100，P4 为 340（`starter_tirtc.c` 第 38–43 行）。这份预编译库按契约不能链进主仓的 6.1.1。本轮没有做链接实验。
- `tests/test_native_build_entry.py` 断言 `mz28-ai-ppd` 已退役。不能把 MZ28 写成第二块现行 C3。
- 该仓库还有其他产品目录。本方案只评估 Xmini，不把那些目录当成主仓缺失的板。是否与主仓同源，未核实。

接入判断：`product/` 的会话逻辑可以复用，因为它是可在主机上测试的 C，界面在平台的 `starter_product`。C3 不能编译 `starter_product` 和两套中文字库。屏幕应对单色整屏刷新，现有四行文字接口覆盖不了 128×64 帧缓冲，这是缺口。音频可用单声道适配器。摄像头指针为 NULL。平台层保持独立的 6.0.2 工程，直到有按 C3 ABI 重新编译、且 `production_ready` 为真的 TiRTC。在那之前不把 C3 写进主仓 schema。

## 小智对比

对照仓库是 `78/xiaozhi-esp32`，提交 `458be77`。52 个厂商目录、168 份 `config.json`、182 个 `BOARD_TYPE_*`、189 行 CMake 板型分支，以及 `ToggleChatState`、`EnterWifiConfigMode`、`AddTool` 的文件个数，是 2026-12-13 的清点。本轮没有重新克隆，这些个数未在本轮复核。

值得保留的结论不依赖那些个数：加板入口集中，器件驱动不含引脚，板型标识稳定，用配置叠加 sdkconfig。不照搬的是 Kconfig 选板、板卡直接调用业务，以及没有单独的能力声明。

## 迁移

每一步单独开 PR。本文件描述步骤，不在本 PR 里改代码。回退都是还原该 PR。没有行为变化的步骤不烧录。

### 第一步：只增加公共头和主机契约

这一步可以直接交给实现者。不改 `firmware/`、`boards/*/board.json`、`starter_*.c` 和构建脚本。

改这些文件：

- 新增 `platforms/common/include/xiaotai_board.h`
- 新增 `xiaotai_board_display.h`、`xiaotai_board_input.h`、`xiaotai_board_power.h`、`xiaotai_board_indicator.h`、`xiaotai_board_media_budget.h`
- 编码摄像头类型放在 `xiaotai_board.h` 或单独的 `xiaotai_board_encoded_camera.h`，二选一，不要两处各写一份
- 扩展 `tests/driver/test_board_driver_contracts.c`
- 在 `tools/check.sh` 登记已有的 `tools/tests/test_board_driver_contracts.py`。该脚本今天会编译并运行上面的 C 文件，但 `check.sh` 还没有调用它

红绿顺序按 [测试说明](../../tests/README.md)：

1. 先在 C 契约里调用尚不存在的 `xiaotai_board_is_valid`、显示、输入、电源、指示灯和预算校验。主机编译必须失败。
2. 再按本节草案补头文件，直到 `python3 tools/tests/test_board_driver_contracts.py` 通过。
3. 断言覆盖：NULL、种类和函数指针不匹配、`suspend` 与 `resume` 只实现一个、预算违反 20 ms 对齐、编码摄像头和 JPEG 摄像头可以同为 NULL。
4. 另加一条测试，对新增头做文本扫描，拒绝 `esp_`、`freertos`、`driver/`、`components/` 和 `bk_`。
5. 把该 Python 测试写进 `tools/check.sh`，再跑 `bash tools/check.sh`。第一步不要求固件构建。实板项无。

验收：契约测试通过；新增头不被现有 `.c` 包含；`git diff` 不碰到 `firmware/` 和清单。PR 规模大约 8 个文件。

回退：删掉新头并还原测试登记。没有设备侧行为，不必烧录上一版固件。

### 后续步骤

2. 立创 S3 和 CoreS3 提供 `xiaotai_board()`。`starter_media_s3/starter_media.c` 和 `starter_product.c` 改为只调用它。删除 CoreS3 的 21 条 `szpi_board_*` 宏。把立创 S3 的 `hardware-ir.json` 移到 `boards/lckfb/esp32s3/` 并改清单路径。验收：附录里的 11 处 `szpi_board_` 调用消失，两板仍输出原有适配器。主机测试沿用 `test_cores3_board.py`、`test_s3_display_geometry.py`、`test_s3_optional_peripherals.py`。构建这两块 ESP 板。实板：显示、触摸、喇叭、麦克风；立创摄像头可选，CoreS3 摄像头必选。PR 中等，限于 `boards/lckfb/esp32s3`、`boards/m5stack/cores3-lite` 和这两个组件。

3. 按附录把归类为布局、能力、资源的 `CONFIG_IDF_TARGET_` 改掉。归类为芯片的行留在平台层，PR 说明里点名保留原因。建议拆成三次：先 `starter_product.c` 的几何，再 `starter_runtime.c` 的能力上报，再 `starter_tirtc.c` 里不属于 ABI 断言的视频准入。验收：被改行不再读取 `CONFIG_IDF_TARGET_`，行为由 `layout_profile`、摄像头是否为 NULL、以及 `budget` 决定。加强 `test_ui_alignment.py`、`test_camera_rotation_report.py` 和 `test_s3_display_geometry.py`。三块 ESP 板都要构建。实板：P4 通话页摄像头按钮和旋转，S3 的 320×240 页面。每次 PR 只含一个组件，避免把 66 处界面分支和 TiRTC 混在一起。

4. 先补上本轮缺少的 P4 `compile_commands.json`，再处理 `main/` 下未列入源文件列表的目录。验收：重新配置后的编译清单不再包含这些 `.c`，P4 工程仍能链接。构建 P4。实板：开机、显示、摄像头。在编译清单出来之前不删除文件。PR 可以很大，但是删除未链接文件，不改产品行为。

5. 两块 BK7258 实现同一个 `xiaotai_board_t`。先核实觅感功放与立创 BK 的差异。验收：`platforms/beken` 不再直接调用板级 GPIO 符号，改为读 `xiaotai_board()`。构建两块 BK。实板：立创是彩屏触摸，觅感是双眼和按键，摄像头按各自 `presence`。PR 中等。

6. Xmini C3 不进入主仓，直到有 6.1.1 可用的 TiRTC，且单色屏接口已经补上。那次 PR 再改 schema 的 `target` 枚举。当前没有这一步的实现 PR。

7. 增加主机检查：只改 `boards/` 的 PR 若同时改 `product/` 或 `platforms/`，测试失败，除非说明文件里写了原因。登记到 `tools/check.sh`。不需要实板。PR 小。

8. 不在上述步骤里合并工程目录。只有另一次决定把同一芯片收成一个工程时，才修改 AGENTS 里「迁移期保留工程目录」的句子。

## 约束

1. 工程先保持薄壳。版本、分区、sdkconfig 和发布路径仍在各工程。板级引脚进 `boards/`。
2. 探测不改变交互形态。`touch-full` 缺触摸时不得自动变成 `display-key`。
3. 能力上报继续走现有 profile。可选摄像头缺失时只把视频编解码报成空或 `none`，不新造一套媒体合同。
4. 屏幕接口交出 LVGL 绑定、四行文字或双眼帧，不提供通用绘图 API。
5. 根目录 `drivers/` 仍不存在。官方组件不够时才用 C 新增。不移植小智的 C++。
6. C3 不链接现在的 `starter_product`。见上节契约。
7. ESP 和 BK 使用同一个 `xiaotai_board_t`。BK 的 SDK 类型留在 `boards/` 的 `.c` 里。
8. 生命周期包含 `suspend` 和 `resume`，否则背光和功放还会留在公共代码。
9. `capabilities` 不能从 `peripherals` 推导完整。`aec`、`buttons`、`wifi-hosted` 只出现在能力数组。两套字段都保留，并在清单校验里要求能力与外设不矛盾。

## 待确认

- 负责人是否同意：OTA 只按 `board_model`、`chip_model`、`firmware_family` 和可选 `hw_rev` 选包，能力位不参与。代码已经如此。未收到答复。
- 同一 `board_model` 把 `up_video_mt` 报成 `none`，通话路径是否始终接受。允许列表里有 `none`。产品侧是否依赖被删除的 `no_video`，未收到答复。
- Xmini 是否迁入主仓。在 TiRTC 仍绑定 6.0.2 且 `production_ready` 为 false 时，本方案的答案是不迁。
- 是否修改「迁移期保留工程目录」。本方案的答案是现在不改。
- P4 `main/` 未列入 CMake 的源文件是否仍被某个未读到的目标编译。未用构建输出复核。
- 觅感与立创 BK 的功放实现是否相同。未核实。
