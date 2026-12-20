# board.json 与 product.json 职责说明

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../framework/architecture/prd-framework-architecture.md) 为唯一基准。执行规则见 [AGENTS.md](../../AGENTS.md)、[boards/AGENTS.md](../../boards/AGENTS.md) 与 [product-ui](../../skills/product-ui/SKILL.md)。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。

[总览](00-六层架构总览与公共能力.md) · 相关层：[L4 硬件外设抽象层](04-L4硬件外设抽象层边界.md)、[L1 应用层](01-L1应用层边界.md) · 检查：[check-sdk-and-packaging](../../skills/check-sdk-and-packaging/SKILL.md)、[check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md)

## 一句话分工

- **`board.json` 说“这块板有什么”**：芯片、内存、外设及参数、硬件级别、SDK 版本、硬件证据。每块板一份，放在 `boards/<厂商>/<板>/`。
- **`product.json` 说“这个产品要开什么”**：启用哪些应用、哪些功能必需或可选、偏好什么交互和布局、通道仲裁参数。每个产品一份，放在 `products/<产品>/`。

一块板可以做成多个产品（同一块 S3 板做门铃机或 AI 伴侣），所以硬件事实和产品选择必须分开写。

## 对比表

| 项 | `board.json` | `product.json` |
|---|---|---|
| 回答的问题 | 硬件有什么、有多少、能承载到哪一级 | 需要哪些功能、优先怎样交互 |
| 谁来写 | 硬件适配方；官网 Agent 可据原理图或文字描述生成草稿 | 产品集成方；官网可提供产品模板供选择 |
| 归属层 | L4 硬件外设抽象层 | L1 应用层与 L2 核心业务层的选配 |
| 典型字段 | 板卡 ID、型号、版本、芯片与平台、SDK 版本、资源、能力标签、外设、硬件级别、证据 | 产品 ID、应用、主页、必需与可选功能、交互、仲裁参数、插件 |
| 绝不写 | 启用哪些应用、交互方式、业务参数 | 引脚、器件型号、芯片名、内存字节数、SDK 版本 |
| 谁来读 | Builder、开机核对、官网生成链路、检查 Skill | Builder、检查 Skill |
| 变更影响 | 只影响这一块板 | 只影响这一个产品 |

## 与官网生成链路的衔接

```text
上传原理图或文字描述 → 官网 Agent 生成 board.json 草稿 → 本仓格式校验与 L4 检查
                                                              ↓
                       选择产品模板（product.json） → Builder 读两份清单，选配并生成构建配置
                                                              ↓
                                         L6 原生工程编译 → 可烧录固件
```

- 官网前端、垂类 Agent 和出包服务由官网负责方维护。
- 本仓负责的是：两份清单的**格式定义、精简示例、校验规则和字段变更规则**，保证官网生成的清单能直接被本仓的 Builder 和检查 Skill 使用。

## 精简示例

> `board.json` 的格式定义和校验工具同时认 `schema_version` 1 和 2：
> - **1**：仓库现有 5 份清单的格式，交互与布局写在 `variants` 里，不能写 `tier` 和顶层 `peripherals`。
> - **2**：必须写 `tier` 和顶层 `peripherals`；`variants` 只保留同型号不同装配的硬件差异，不能再写交互与布局。每个能力标签都要有对应外设（例如 `audio` 要有麦克风和扬声器），声明了的外设也要有对应能力；标 T3 必须有 `camera-h264`。
>
> 现有清单暂不升级：交互与布局要先有 `product.json` 承接，读取 `variants` 的构建与测试也要一起改，再逐份迁移。`product.json` 的校验已经实现（见下文“校验规则”），仓库里的 [`products/doorbell/product.json`](../../products/doorbell/product.json) 是参考样例。2.x 构建仍不读取 `product.json`；3.0 的构建由下文的 Builder 读两份清单生成配置。

### `boards/lckfb/esp32s3/board.json`（T2 彩屏板）

```json
{
  "schema_version": 2,
  "id": "lckfb-esp32s3",
  "vendor": "LCKFB",
  "model": "立创·实战派 ESP32-S3",
  "revision": "V1.0.1",
  "platform": "esp-idf",
  "target": "esp32s3",
  "sdk": {"name": "ESP-IDF", "version": "6.1.1"},
  "project_dir": "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai",
  "tier": "T2",
  "resources": {"flash_bytes": 16777216, "psram_bytes": 8388608},
  "capabilities": ["aec", "audio", "buttons", "camera-mjpeg", "display", "touch", "wifi"],
  "peripherals": {
    "display": {"presence": "required", "kind": "color-lcd", "part": "ST7789", "width": 320, "height": 240},
    "touch": {"presence": "required"},
    "camera": {"presence": "optional", "codec": "mjpeg", "width": 320, "height": 240},
    "microphone": {"presence": "required", "part": "ES7210", "sample_rate_hz": 16000},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000},
    "buttons": {"presence": "required", "count": 1}
  },
  "evidence": {"hardware_ir": "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/hardware-ir.json"},
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "board-adapter"}
}
```

### `products/doorbell/product.json`

```json
{
  "schema_version": 2,
  "id": "doorbell",
  "applications": ["doorbell", "companion"],
  "home": "doorbell",
  "required_features": ["call"],
  "optional_features": ["wechat", "ai_talk", "room", "live_view", "video_call"],
  "interaction": {"profile": "touch-full", "layout": "compact", "voice_control": true},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

### 一份产品，多种装配

同一个 [伴侣产品](../../products/companion/product.json) 在有触摸的彩屏板上优先使用触摸交互；没有触摸时退到按键，无屏则使用无屏交互。没有摄像头时舍弃可选视频通话，不能舍弃必需的语音能力。产品不保存降级结果。

## 字段说明

| 字段 | 所在清单 | 含义 |
|---|---|---|
| `id` | 两者 | 小写连字符；板卡 ID 是构建与发布包的永久身份，登记后不改名 |
| `platform`、`target`、`sdk` | board | 芯片平台、目标芯片、锁定的原厂 SDK 版本 |
| `tier` | board | 构建级别取自给定板清单，不从产品指定 |
| `resources` | board | 闪存、外部内存大小；没有就写 `null` |
| `capabilities` | board | 能力标签，例如有无回声消除、摄像头编码格式、H.264 硬件编解码 |
| `peripherals` | board | 每种外设的装配情况：`required` 设计预期装配、`optional` 可选装配、`absent` 无此设备 |
| `evidence` | board | 硬件结论的证据文件：硬件中间表示或探测报告 |
| `status` | board | 可选，缺省为 `released`；`bring-up` 的板可以编译、可以与产品组合，但不进下载页、发布资产和版本源，等实板验证后再改成 `released` |
| `applications`、`home` | product | 启用的应用与开机主页 |
| `required_features`、`optional_features` | product | 先解析必需项，再按声明顺序加入可满足的可选项，两组不能重复 |
| `interaction` | product | 交互配置档（沿用仓库现有的 `touch-full`、`display-key`、`headless-key`、`eyes-key`）、布局档（`none`、`compact`、`large`）、是否启用语音控制 |
| `arbitration` | product | 通道仲裁策略与参数；缺省为手机式 |
| `plugins` | product | 可选插件，例如 `lua`；不写即不编 |

## 校验规则

**`board.json`**

1. **B1 格式**：符合清单格式定义；必填字段齐全；ID 合法且唯一。
2. **B2 只写硬件**：出现 `applications`、`required_features`、`optional_features`、`interaction`、`arbitration` 等产品字段即打回。
3. **B3 级别相符**：标 T3 必须声明 H.264 硬件编解码能力；标 T2 必须有外部内存或同等可用内存，具体门槛以实测为准；其余为 T1。
4. **B4 声明与实物一致**：每个 `required` 外设在板级适配里有对应零件，开机核对通过。
5. **B5 有证据**：外设型号与参数能追溯到原理图、硬件中间表示或探测报告；未实测项写“待实板验证”。
6. **B6 版本锁定**：SDK 版本明确，不写“最新”。

**`product.json`**

1. **P1 格式**：产品 schema 2，产品 ID 与目录名一致，应用、首页、必需与可选功能列表及交互偏好齐全。
2. **P2 硬件隔离**：禁止 `board`、`tier`、器件、厂商、芯片和板名，产品 ID 不例外。
3. **P3 级别来源**：仅从构建时给定的板清单取得 T1、T2 或 T3。
4. **P4 能力闭环**：必需能力不满足时报错，可选能力不足时只裁剪对应功能。拼错或未登记的功能一律拒绝。
5. **P5 交互降级**：有屏无触摸时 `touch-full` 降为 `display-key`，无屏用 `headless-key` 与 `none`。单色小屏或短边不足 400 像素时将 `large` 降到 `compact`。无触摸无按键必须开语音控制，语音控制需要音频。
6. **P6 插件**：插件为可选项，T1 一律裁掉；`lua` 要求有屏且级别不低于 T2。
7. **P7 仲裁策略**：缺省为手机式；改用其他策略需在 PR 里说明理由并经评审，见 [通道占用指南](../../skills/guide-call-arbitration/SKILL.md)。

**两份清单之间**

- 板子是硬约束，产品只能在板子的能力范围内选。给定板不支持必需项时，该组合不能生成。
- Builder 只读这两份清单生成构建配置；任何一份校验不过，就不出包。

## Builder：`tools/generate_3_0_config.py`

3.0 的构建配置由这个脚本从一份 `board.json` 和一份 `product.json` 生成，不手写宏开关。只用 Python 标准库，Windows PowerShell 和 Linux/WSL 都能直接跑：

```
python tools/generate_3_0_config.py --board boards/waveshare/p4-rev3-v3/board.json \
    --product products/companion/product.json \
    --out firmware/esp-idf/esp32p4/waveshare-p4-xiaotai/generated
python tools/generate_3_0_config.py --all --check   # 仓库里登记的全部目标，只比对不写
```

1. **先查兼容**：板清单走 `tools/firmware/board_registry.py` 的校验（含 B3 和能力与外设对应），产品走上文 P1～P7；产品不引用板，由构建目标配对并解析。任何一条不过就报错退出，不写文件。
2. **再生成构建输入**，已登记的目标提交进仓库：
   - `xiaotai_product_config.h`：纯 C11 头文件，写产品 ID、板 ID、厂商与型号（非 ASCII 字符按 UTF-8 写成八进制转义，文件保持纯 ASCII）、屏上和开机打印用的短板名（设备板是“厂商 + 芯片短名”，如 `Waveshare P4`；主机虚拟板是型号；不超过 23 字节）、平台与目标芯片、级别、首页、功能、交互与布局、语音控制、响铃超时，以及需求位（`XIAOTAI_PRODUCT_NEEDS` 按 `xiaotai/needs.h` 的名字写，`XIAOTAI_PRODUCT_NEEDS_MASK` 写数值，固件用静态断言核对两者一致）。
   - `xiaotai_3_0.cmake`：同样的 ID、级别和需求位，加上板目录和要编进来的 3.0 组件列表 `XIAOTAI_COMPONENTS`。
   - `xiaotai_board_gen.c`：仅 schema 2 的 `wiring` 板生成，按接线创建 HAL 零件并导出 `xiaotai_board_selected()`。
3. **需求位怎么来**：板子标 `required` 的外设（麦克风、扬声器、屏、触摸、按键、摄像头）加上网络能力，再并上产品功能、交互配置档、布局档和语音控制要的位。`optional` 的外设不进需求位。
4. **组件怎么选**：按固定顺序，`port`、`framework`、`json`、`desk`、`desk_console` 总是要；设备平台再加 `hal`、`eventlog`、`at`、`identity`，有音频、屏、触摸或按键加 `hal_drivers`，有 `wifi-hosted` 加 `hal_hosted`，有摄像头能力加 `hal_camera`，有网络加 `net` 和 `discovery`，有屏加 `status_panel`。
5. **防漂移**：生成结果只取决于两份清单和 `xiaotai/needs.h`，只用 LF、不写时间和本机路径，Windows 和 Linux 生成的字节相同（`.gitattributes` 把生成文件钉成 LF）。`--check` 只比对不写：手改过生成文件、清单改了忘记重新生成、缺文件，都报不一致并以 1 退出。`tools/check.sh` 和 CI 的 `port-common-3-0`（Linux）、`win-sample-3-0`（Windows）都跑 `--all --check` 和单元测试 `tools/tests/test_generate_3_0_config.py`。

六个目标均使用 `products/companion/product.json`：微雪 P4、Mosaico S31、立创 S3、Xmini C3 以及 Windows 和 Linux 虚拟板。目标只选择板清单和生成目录，详见生成器的 `TARGETS`。虚拟板只在样例工程保留硬件清单。产物中的需求位、交互、布局和插件是解析后的结果。

## 单清单新增 ESP-IDF 板

以 `boards/xmini/c3-v3-v3/board.json` 为最小模板。新板只交一份 JSON，使用新 ID、型号与接线，`project_dir` 设为 `firmware/esp-idf/app`，保留单个 default 装配。使用已有 6.1 芯片配置（16 MiB Flash、相同 PSRAM、分区、芯片版本和传感器模式），无需改生成器的目标列表。先激活 IDF 环境，然后执行：

```sh
python tools/build_3_0.py --board path/to/board.json --product products/companion/product.json --out build/new-board
```

输出目录须为空；省略时自动创建临时目录。只生成加 `--generate-only`，启用已有官方后端加 `--tirtc-dir` 指定 SDK 目录。固定工程在输出目录内装配，不改源树、不烧录。当前通用应用要求音频、屏和网络。未声明 wiring 的原有板仍用各自板表及启动契约。

- `wiring.buses`：共享 i2c 和 i2s；ST7789/ST7796 加 spi，CO5300 加 qspi；Hosted 加 sdio（四根 data_pins、clk_pin、cmd_pin、reset_pin 进入 Kconfig）。设备地址用 7 位十进制数，未接的可选复位、背光和功放脚为 -1。
- `wiring.devices`：display 选 ssd1306、st7789、st7796 或 co5300，触摸由 touch_address 启用；audio 选 es8311，独立 ES7210 用 adc_address；network 选 wifi 或 hosted。可选 buttons 是单个 button_gpio，camera 是 dvp 或 csi。尺寸和采样率取自 peripherals。字段与范围见 `tools/firmware/board_wiring.py`，各类驱动组合样例见 `tools/tests/test_generate_3_0_config.py`。
- 特异电路才额外提供同目录 `board_hooks.c`。可选 `wiring.hooks` 只认 init、amp 和 camera_power，分别实现 `xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)`、`xiaotai_board_hook_amp(void *ctx, bool on)` 和 `xiaotai_board_hook_camera_power(void *ctx, bool on)`，均返回 `xiaotai_err_t`，ctx 为共享总线。启动契约、外设固件和新驱动不属于改引脚的范围。
- `tools/check_3_0_boundaries.py` 在临时目录合成换引脚、换屏高、去按键的新板，用共享产品走同一入口并对真实 HAL 头文件编译 C11 板表。此检查需要 C 编译器或 ziglang；它不替代 IDF 链接和真机验收。

## 字段变更规则

- 字段只增不改名、不改含义；读方对不认识的新字段给出提示，不静默丢弃。
- 新增字段先写进格式定义和本文，再使用。
- 不兼容的修改要提升 `schema_version`，并附迁移脚本和迁移说明。
- 现有 2.x 清单（`schema_version` 为 1，交互与布局写在 `variants` 里）继续可用。迁移到 3.0 时，把 `variants` 中的交互配置档和布局档移到 `product.json`；`variants` 只保留同型号不同装配这类硬件差异。
- 兼容边界由 `tools/firmware/board_registry.py`（`tools/build.py --validate`）和 `tools/check_3_0_boundaries.py` 共同执行：`schema_version` 为 1 的清单允许 `variants` 里保留交互与布局配置档；版本升到 2 以后再写就打回。任何版本的 `board.json` 出现应用、功能、交互、仲裁、插件、产品文案或功能开关，都打回。
- 目前自动执行的是 B1、B2、B3 里“T3 必须有 H.264”这一条，以及 P1 到 P7（`tools/firmware/product_registry.py`，由 `tools/check_3_0_boundaries.py` 调用）。T2 的内存门槛以实测为准；B4 到 B6 要对照实物，P5 里“无屏但有按键时关闭语音控制”要逐项核对按键覆盖，这几项仍由检查 Skill 和审核人判断。
- 产品从 schema 1 迁移到 2：去除 `board`、`tier`，按产品语义重命名目录和 `id`，把 `features` 按必要性拆成两组，交互改为优先偏好。旧产品迁移需人工判断必要性，不能仅凭旧板的能力推导。迁移后用生成器 `--all` 重建，2.x 板清单保持不变。

## 功能与能力对照

P4 按下表核对。表里只有本文写明的功能；新增功能先改表（`tools/firmware/product_registry.py`）并经评审，没登记的功能会被打回。

| 功能 | 板子需要的能力 |
|---|---|
| `call`、`wechat`、`ai_talk`、`room` | `audio` |
| `live_view` | 任一摄像头能力（`camera-mjpeg` 或 `camera-h264`） |
| `video_call` | `audio` 和任一摄像头能力 |

交互配置档和布局档需要的能力，以 `product/interaction/profiles.json` 的登记为准。插件只登记了 `lua`（要有屏、级别不低于 T2）；仲裁策略只登记了手机式。
