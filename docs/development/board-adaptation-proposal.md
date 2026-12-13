# 小钛开发板适配架构提案

[中文](board-adaptation-proposal.md) · [English](board-adaptation-proposal.en.md)

**状态：提案。尚未实施。** 现行目录边界、迁移期保留工程目录，以及 `tools/build.py` 作为唯一新增调度入口，仍以 [架构](../../ARCHITECTURE.md) 和 [AGENTS.md](../../AGENTS.md) 为准。本文不改这些规则。

核对基线是 `tangeai/xiaotai` 的 `main` `586f662`（2026-12-12）。小智指公开仓库 `78/xiaozhi-esp32` 的 `main` `458be77`（2026-12-13）。C3 的对照来自公开仓库 `tangeai/xiaotai-esp32` 的 `main` `781dcd4`（2026-12-11）。证据是源码、CMake 和清单。P4 是否真有这些编译单元，没有用编译数据库再核。本文也没有做完整构建或实板验证。

## 结论

小钛不照搬小智「`Board` 基类 + 每块板一个 C++ 子类」。主仓已经有 `product/`、`platforms/common`、`boards/<vendor>/<board>/board.json` 和 `tools/build.py`。

还缺两样东西：一个统一的板卡对象，以及屏幕、输入、电源和指示灯的公共接口。缺了它们，公共组件会直接调用立创板的 `szpi_board_*`，CoreS3 再用宏冒充这些符号。布局和能力差异也被写成芯片判断，所以外设一变就要改公共代码。

原则是：业务只认能力，板卡只负责把外设组装成能力。外设变化时只改 `boards/`，必要时补器件驱动，不改 `product/` 和 `platforms/`。

## 现状与证据

### 已经对齐的骨架

- `product/` 持有会话、意图和界面状态，用 C 写成，可以在主机上测试。
- `platforms/common/include` 里已有音频、摄像头、按键和四行文字屏接口。音频和摄像头适配器提供 `is_valid`。抽查这些头文件，没有引用 SDK 头。
- 五份 `board.json` 声明变体、交互形态、布局和外设。`boards/schema/board.schema.json` 的 `target` 枚举是 `esp32s3`、`esp32p4`、`bk7258`、`bk7259`，没有 `esp32c3`。
- `product/interaction/profiles.json` 定义四种交互形态：`touch-full`、`display-key`、`headless-key`、`eyes-key`。已登记的五块板只用 `touch-full` 或 `eyes-key`。
- 三块 ESP 板的 `main/CMakeLists.txt` 都引入 `platforms/esp-idf/main/CMakeLists.txt`，后者编译共享的 `app_main.c`，并依赖 `starter_*` 组件。
- 仓库根目录没有 `drivers/`。[架构](../../ARCHITECTURE.md) 把该目录写成可复用驱动的位置，目录本身还不存在。P4 工程 `main/drivers/` 是工程内目录，不是这个根目录。

### 清单阶段和硬件证据

| 板卡 | `migration.stage` | `hardware-ir.json` |
| --- | --- | --- |
| `m5stack-cores3-lite` | `board-adapter` | `boards/m5stack/cores3-lite/hardware-ir.json` |
| `mgkfb-bk7258` | `board-adapter` | `docs/boards/mgkfb-bk7258/hardware-ir.json` |
| `lckfb-esp32s3` | `platform-project` | `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/hardware-ir.json` |
| `waveshare-esp32p4-touch-lcd-43c-v10` | `platform-project` | `firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/hardware-ir.json` |
| `lckfb-bk7258` | `platform-project` | 清单没有 `evidence.hardware_ir` |

立创 S3 的板级代码已经在 `boards/lckfb/esp32s3/`（`board_adapter.c`、`board_display.c`、`board_button.c`）。它的硬件证据文件仍留在固件工程目录。

### 公共代码仍按立创符号访问硬件

`platforms/esp-idf/components/starter_product/src/starter_product.c` 有 5 处 `szpi_board_*`：`szpi_board_display_t`、`szpi_board_display_init`、`szpi_board_display_set_awake`、`szpi_board_display_release_touch`、`szpi_board_display_deinit`。

S3 媒体实现 `platforms/esp-idf/components/starter_media_s3/starter_media.c` 有 6 处：`szpi_board_init`、`szpi_board_audio_adapter`、`szpi_board_camera_adapter`、`szpi_board_i2c_bus`、`szpi_board_select_lcd`、`szpi_board_power_amplifier`。

立创工程 `components/starter_media/src/starter_media.c` 与这份文件内容相同，并且由该工程的 CMake 编进固件。CoreS3 直接编译 `platforms/` 下的那一份。

CoreS3 用宏把这些符号指到自己的函数。`boards/m5stack/cores3-lite/board_adapter.h` 有 11 条，`board_bus.h` 有 5 条，`board_display.h` 有 5 条。其中包括 `#define szpi_board_audio_adapter cores3_audio_adapter` 和 `#define szpi_board_display_t cores3_display_t`。

### 布局和能力被写成芯片判断

下面的行数是包含 `CONFIG_IDF_TARGET_` 的源码行，同一行只计一次。

| 文件 | 行数 |
| --- | --- |
| `platforms/esp-idf/components/starter_product/src/starter_product.c` | 66 |
| `platforms/esp-idf/components/starter_runtime/src/starter_runtime.c` | 28 |
| `platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c` | 21 |

抽查 `starter_product.c` 能看到两类分支。一类是布局和能力：320×240 的设计坐标只在 P4 上按屏幕高度放大；通话页的摄像头开关和旋转提示也只包在 `CONFIG_IDF_TARGET_ESP32P4` 里。另一类留在平台层是合理的，例如 P4 的 BSP 显示、托管 Wi-Fi 和 H.264 硬件编码。`starter_tirtc.c` 里还有按芯片核对 TiRTC ABI 的静态断言，这属于平台契约，不应挪到产品决策里。

### P4 工程 `main/` 里大量代码不在源文件列表中

`platforms/esp-idf/waveshare_p4/component_sources.cmake` 的 `XIAOTAI_P4_PROJECT_MEDIA_SRCS` 只列入该工程 `main/` 下的三份文件：

- `drivers/display/display_driver.c`
- `media/camera_pipeline.c`
- `media/media_governor.c`

`services` 只出现在头文件目录里。`application`、`connectivity`、`protocols`、`services`、`debug` 五个目录的 `.c` 文件合计 48,440 行，不在上述源文件列表中。`ui/` 也不在该列表中。这个判断来自 CMake，没有用编译数据库复核。

### 工程包装和能力字段

立创 S3 的 `components/` 在乐鑫托管组件之外有 10 个目录。它们用 CMake `include` 指向 `platforms/` 或 `boards/`，不是符号链接。

只有 `CMakeLists.txt` 的是 `platform_client`、`runtime_config`、`starter_button`、`starter_console`、`starter_runtime`、`wifi_manager`。`starter_media`、`starter_product`、`starter_voice`、`starter_tirtc` 还带本工程源码、资源或 Kconfig。P4 工程另外还有 `p4_hardware`、`tirtc_sdk` 和屏幕 BSP。

`board.json` 的 `capabilities` 不能从 `peripherals` 推导完整。外设字段只有显示、触摸、摄像头、麦克风和喇叭。`aec`、`buttons`、`wifi-hosted` 出现在能力数组里，不在外设字段里。

### 客户端怎样上报板型

能力上报和 OTA 检查都带 `board_model`，值来自各工程的 `XIAOTAI_BOARD_MODEL`。它和清单 `id` 不是同一套字符串：P4 上报 `waveshare-p4-4.3`，清单 id 是 `waveshare-esp32p4-touch-lcd-43c-v10`；CoreS3 上报 `m5stack-esp32s3-cores3-lite`，清单 id 是 `m5stack-cores3-lite`。立创 S3、立创 BK7258 和觅感 BK7258 这两边相同。服务端用哪个字段选固件，本仓库没有证据，标为未核实。

### C3 不在主仓

主仓没有 C3 板，schema 也没有 `esp32c3`。`tangeai/xiaotai-esp32` 的 `boards/xmini/c3-v3` 是现行的 Xmini C3。该仓库 `docs/开发板/Xmini-C3.md` 写明：ESP32-C3，没有 PSRAM；这块板只用 ESP-IDF 6.0.2，没有 5.5 和 6.1 线；TiRTC 使用仓库内的 2.5.0 Mini。主仓 ESP 工程使用 ESP-IDF 6.1.1。

同一仓库的 `boards/` 下没有 `mz28` 目录。`tests/test_native_build_entry.py` 断言 `mz28-ai-ppd` 不在板卡列表中，且 dry-run 不成功。因此不能把 MZ28 写成仍可构建的第二块 C3 板。

`starter_product` 按布局只链接一套中文字库。`ui_font_cn_16.c` 有 220,677 行，`ui_font_cn_24.c` 有 361,065 行。

## 约束与风险

1. **先把工程收成薄壳，不在本提案里合并工程。** [AGENTS.md](../../AGENTS.md) 要求迁移期间保留现有工程目录，并把 `tools/build.py` 作为唯一新增的调度入口。每块板还有自己的版本号、分区表、sdkconfig、构建后检查和发布路径。修正：板级代码放到 `boards/`，工程先留下 CMake、sdkconfig、分区表和版本号。是否改成每种芯片一个工程，以后单独决定。只有那时才需要改「迁移期保留工程目录」。
2. **运行期探测不能改交互形态。** `touch-full` 要求有触摸。探测不到触摸时，不能自动降成 `display-key`，否则界面状态会和清单不一致。只探测 `board.json` 里标为 `optional` 的外设，并区分「没有装」和总线错误。探测顺序遵守电源时序，例如摄像头先上电。仓库已有 `tools/check_esp_idf_i2c_driver_family.sh`，用来防止同一固件链进两套 I2C 驱动。
3. **能力上报仍按媒体合同，不在运行时现算一套新合同。** 媒体参数以 [媒体合同](../product/MEDIA_CONTRACT.md#跨板策略一致性) 为准。修正：上报继续按合同，并加主机测试，核对合同和板卡适配器一致。可选外设缺失时只关掉对应能力位，例如视频。服务端是否接受同一板型的能力位变化，尚未核实。
4. **屏幕接口不要做成通用绘图 API。** 产品界面用 LVGL。接口交出 LVGL 显示对象、触摸输入设备、背光和休眠控制。大小屏的差异交给 `layout_profile`。已有的四行文字屏接口继续服务无 LVGL 的文字屏。
5. **`drivers/` 不移植小智的 C++ 驱动。** 小钛是 C 项目，P4 已经在用乐鑫组件。优先用 `esp_codec_dev`、`esp_lcd_*`、`esp_lcd_touch_*`、`esp_io_expander`、`esp32-camera`、`esp_video`。小智只作引脚和初始化顺序的参考。官方组件没有覆盖的器件，才在根目录 `drivers/` 里用 C 写。
6. **C3 不能直接链接现在的 `starter_product`。** Xmini C3 没有 PSRAM，而 `starter_product` 依赖 LVGL 和上面的中文字库。它在旧仓库使用 ESP-IDF 6.0.2 和自带的 TiRTC 2.5.0 Mini，主仓是 6.1.1。这份库能否链进 6.1.1，尚未核实。修正：C3 复用 `product/` 和板卡接口，平台层用精简实现。迁入前先确认 IDF 6.1.1 和可用的 TiRTC C3 库。
7. **板卡接口要覆盖 Beken。** `platforms/common` 继续与 SDK 无关。立创和觅感两块 BK7258 已有 `board_audio.c`、`board_camera.c` 等，也要实现同一个 `xiaotai_board_t`。否则又会变成 ESP 和 BK 两套接口。
8. **板卡对象要有完整生命周期。** 只有 `init` 不够，还要有 `suspend`、`resume` 和 `deinit`，覆盖休眠、背光、功放和摄像头断电。否则电源逻辑还会留在公共代码里。
9. **`capabilities` 和 `peripherals` 都保留，并加校验。** `aec`、`wifi-hosted`、`buttons` 不在外设字段里，不能只从外设推导能力。

## 小智的做法

对照仓库是 `78/xiaozhi-esp32`，提交 `458be77`。下面的数字都从该提交清点，不引用本机目录。

它是一个仓库、一个工程。板卡放在 `main/boards/<vendor>/<board>/`。以立创 S3 为例，目录里是 `config.h`、`config.json` 和 `lichuang_dev_board.cc`。`config.json` 有板型 `type`、芯片 `target`，以及 `sdkconfig_append`。板卡类继承网络基类并用 `DECLARE_BOARD` 注册。在厂商板卡的 `.cc` 里，公开继承 `WifiBoard` 的类有 151 个，`DualNetworkBoard` 有 13 个，`Ml307Board` 有 4 个。个别板使用其他网络基类。

业务通过 `Board::GetInstance()` 访问硬件。`Board` 声明了 `GetAudioCodec`、`GetDisplay`、`GetCamera`、`GetLed`、`GetBacklight`，网络板再提供 `GetNetwork`。器件驱动放在共享目录，例如 `main/audio/codecs`、`main/display`、`main/led` 和 `main/boards/common`。板子特有的功能通过 MCP 工具暴露。

`main/boards` 下有 52 个厂商目录（不含 `common`），共 168 份 `config.json`。`main/Kconfig.projbuild` 有 182 个 `BOARD_TYPE_*` 选项。`main/CMakeLists.txt` 有 189 行 `if`/`elseif(CONFIG_BOARD_TYPE_*)`。

149 个厂商板卡文件调用 `ToggleChatState`。`EnterWifiConfigMode` 在 `main/boards` 下有 161 个文件，其中 159 个在厂商目录，2 个是 `boards/common` 的声明和实现。`AddTool` 有 55 个文件，其中 53 个在厂商目录。

值得借鉴的是：加一块板的入口集中；器件驱动不含引脚，可以在板间复用；板型标识发布后保持稳定；用 `config.json` 叠加 sdkconfig，而不是为每块板复制一整套业务。

不照搬的是：选板堆在 Kconfig 和那 189 行 CMake 分支里；按键逻辑写在板卡里并直接调用应用层，业务规则被复制；`Board` 接口很胖，没有单独的能力声明，也没有硬件证据记录。

小钛有多种业务抢占媒体，包括 H5 查看、AI、设备呼叫、微信通话和多人对讲，还有四种交互形态。同一业务在各板上的队列语义要一致，板卡只覆盖资源预算。这是 [跨板策略](../product/MEDIA_CONTRACT.md#跨板策略一致性) 已经要求的。

## 方案

### 分层

```mermaid
flowchart TB
    P["product/ 业务运行时<br/>会话仲裁、意图、界面状态模型"]
    H["platforms/common 能力接口<br/>音频、摄像头、屏幕、输入、指示灯、电源"]
    S["platforms/sdk 平台实现<br/>媒体管线、TiRTC、Wi-Fi、OTA；可以按芯片分支"]
    D["器件驱动<br/>优先用乐鑫组件，不足时在 drivers/ 补充"]
    B["boards/vendor/board/<br/>board.json + hardware-ir.json + board.c"]
    F["firmware 工程薄壳<br/>sdkconfig、分区表、版本号"]
    P --> H
    S --> H
    B --> H
    B --> D
    F --> S
    F --> B
```

### 板卡对象草案

下面的结构体还没有落地。名字和字段是提案，不是现有头文件。

```c
typedef struct {
    const char *id;                                  /* 与 board.json 的 id 一致 */
    int  (*init)(void);                              /* 电源时序、总线、IO 扩展 */
    int  (*suspend)(void);                           /* 休眠：背光、功放、摄像头断电 */
    int  (*resume)(void);
    void (*deinit)(void);
    const xiaotai_board_audio_adapter_t  *audio;
    const xiaotai_board_camera_adapter_t *camera;    /* NULL 表示没有 */
    const xiaotai_board_display_t        *display;   /* LVGL 显示、背光、休眠；或文字屏、双眼屏 */
    const xiaotai_board_input_t *const   *inputs;    /* 按键、旋钮、触摸；只产生意图 */
    size_t input_count;
    const xiaotai_board_indicator_t      *indicator; /* LED、RGB */
    const xiaotai_board_power_t          *power;     /* 电量、充电、功放 */
    const xiaotai_board_media_budget_t   *budget;    /* 缓冲、帧率上限、内存预算 */
} xiaotai_board_t;

const xiaotai_board_t *xiaotai_board(void);          /* 每个固件只有一个实现 */
```

平台层和产品层只通过 `xiaotai_board()` 访问硬件。可选项为 NULL 就表示没有这个能力。ESP 和 BK 实现同一个结构体。

### 规则

- 产品决策和界面不按芯片分支。布局看 `layout_profile`，功能看能力，例如 `camera != NULL` 和摄像头编码，资源看 `budget`。这与跨板策略一致：业务决定策略，板卡只覆盖资源预算。
- 按键和触摸只产生意图。业务状态留在产品运行时。板卡代码不直接切换会话或页面。
- 只对 `board.json` 里标为 `optional` 的外设做运行期探测。探测结果不改变交互形态，并区分「没有装」和总线错误。探测顺序遵守电源时序。
- 同一块 PCB 只是选配不同时，用 variant 区分。硬件本身不同时，用新的板卡 id。
- 能力上报以媒体合同为准。主机测试核对合同和适配器一致。

## 新增一块板的目标形态

1. 新建 `boards/<vendor>/<board>/`，放入 `board.json`、带来源和证据等级的 `hardware-ir.json`，以及 `board.c`。`board.c` 把引脚表组装成驱动配置，再组装成 `xiaotai_board_t`。
2. 器件没有现成驱动时，先用乐鑫组件补齐，否则在根目录 `drivers/` 新增 C 驱动。
3. 新建工程薄壳，包含 sdkconfig、分区表和版本号，并在 `tools/build.py` 里登记。
4. 依次通过清单校验、主机测试、完整构建和实板验证。
5. 验收标准是：为这块板改动时，`product/` 和 `platforms/` 零改动。真实的新芯片差异仍放在平台层，那是另一类变更。

## 迁移步骤

每一步单独开 PR，并完成受影响板卡的构建和实板验证。

1. 在 `platforms/common` 定义 `xiaotai_board_t`，以及还没有的屏幕、输入、电源、指示灯接口。头文件保持与 SDK 无关。
2. 立创 S3 和 CoreS3 实现这个对象。`starter_media` 和 `starter_product` 改为通过 `xiaotai_board()` 访问硬件，删除 `szpi_board_*` 调用和 CoreS3 的宏别名。把立创 S3 的 `hardware-ir.json` 移到 `boards/`，并改清单里的路径。
3. 把 `starter_*` 里属于布局和能力的芯片判断，改成按 `layout_profile` 和能力判断。真实的芯片差异留在平台层。三块 ESP 板都要编译并做实板验证。
4. 处理 P4 `main/` 下未进入源文件列表的代码：先用编译数据库确认，再删除或归档，并清理头文件依赖。
5. 两块 BK7258 板接入同一个板卡对象。
6. Xmini C3：先评估 ESP-IDF 6.1.1 和 TiRTC C3 库，再决定是否迁入主仓。
7. 增加检查：修改 `boards/` 的 PR 如果同时改了 `product/` 或 `platforms/`，需要单独说明原因。这和「外设变化不改产品和平台」的验收标准配套。
8. 以后单独决定是否把工程合并成每种芯片一个。决定合并之前，不改迁移期保留工程目录的约定。

## 待确认

- 服务端的 OTA 怎样区分板型？客户端已经上报 `board_model`，而且它不一定等于清单 `id`。服务端选包规则本仓库没有证据。
- 服务端是否接受同一板型的可选能力位变化？例如同一 id 在未装摄像头时去掉视频能力。
- Xmini C3 是否迁入 `tangeai/xiaotai`？迁入前要确认 ESP-IDF 6.1.1 和 TiRTC C3 库。
- 是否调整 [AGENTS.md](../../AGENTS.md) 里「迁移期保留工程目录」的约定？只有决定把工程合并成每种芯片一个时才需要调整。
