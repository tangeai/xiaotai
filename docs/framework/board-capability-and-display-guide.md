# 开发板能力声明与显示/交互对接指南

接入新板时，先从原理图和探测记录确定板上有哪些外设，再选产品和画面。以两块 160×160 圆屏为例，板卡负责描述两块屏如何组成 320×160 画布。陪伴产品可以在左右两侧各画一只眼睛，也可以换成自定义画面，无需改板卡清单。

**当前 3.0 填法**以 [板卡 Schema](../../boards/schema/board.schema.json)、[交互登记表](../../product/interaction/profiles.json)和[产品校验与解析代码](../../tools/firmware/product_registry.py)为准。交互登记表只保留 `touch-full`、`display-key` 和 `headless-key` 三档。下文的 JSON 片段均使用现行字段。**演进字段预告**供设计和评审使用，不能直接写入当前清单。

## 先分清硬件与画面

按 **4 + 1 个独立维度**核对设计。前四项归 `board.json` 与 ⑤ HAL 能力表，硬件层只报客观能力，绝不指定屏上画什么。第五项由产品清单选择，① `app/` 负责呈现。

| 维度 | 当前 3.0 填法（版本 2） | 演进字段预告（尚未启用） |
|---|---|---|
| 1. 屏幕数量与几何 | 有屏时在 `capabilities` 加 `display`，用 `peripherals.display` 的 `kind`、`width`、`height`、`color_bits` 和可选的 `count` 描述。无屏去掉该能力，省略外设或仅写 `{"presence":"absent"}` | `display_count` 表示屏数这个维度（0、1 或 N），结构化示例用 `display.count` 和 `panels` 区分各屏几何。最终字段路径以合入的 Schema 为准 |
| 2. 能否容纳标准交互界面 | 暂无独立字段。不要从分辨率、屏数、布局档或触摸能力推断 | 独立声明 `full_ui_capable: true` 或 `false`，区分可承载完整交互 UI 的屏和只适合表情、状态或短文字的屏 |
| 3. 能否触摸 | 有触摸时同时声明 `touch` 能力和 `peripherals.touch` 对象。无触摸时去掉该能力，外设可标为缺席 | 单独声明 `touch: true` 或 `false`，与能否承载完整 UI 分开 |
| 4. 有哪些实体键 | 用 `buttons` 能力和 `peripherals.buttons.count` 记录可用按键，接线按平台填写。无键去掉该能力，省略外设或标为缺席 | `keys` 逐键声明标准键名和软件可读性。未定义的键无响应 |
| 5. 显示什么 | `product.json` 的 `interaction` 只接受 `profile`、`layout` 和可选布尔值 `voice_control` | `display_content` 可选择完整交互 UI（`full`）、状态字幕（`status`）、玩偶眼睛动画（`eyes`）、无显示（`none`）或自定义画面。手势覆写与语音意图白名单另配 |

现行 `count` 必须为正整数，不能用 0 表示缺席。版本 1 的旧板表在变体中填写 `interaction_profile` 和 `layout_profile`，版本 2 禁止这两个变体字段。新板使用版本 2，禁止按屏幕外形新造产品名或交互档名。

## 六类板卡怎么选

表中的 `screens` 是物理屏数的简写。前三个能力值用于对照设计，**不是现行 JSON 键**。最后一列给出复用 [companion](../../products/companion/product.json) 时的交互档与布局解析结果，画面列为产品设计选择。

| 形态与参考 | screens | full_ui_capable | touch | 画面及操作入口 | 交互档 / 布局 |
|---|---:|---|---|---|---|
| 1. 单大彩屏、触摸、实体键，如立创实战派 S3、立创 BK7258、微雪 P4 | 1 | true | true | 完整交互界面，触摸和实体键可同时使用，也可叠加 AI 语音与 Web | `touch-full` / 按尺寸选 `compact` 或 `large` |
| 2. 单大彩屏、无触摸、实体键 | 1 | true | false | 可显示完整的信息界面，用实体键与 AI 语音导航，Web 辅助。展示状态、字幕、二维码或自定义页面，不画不可操作的触摸菜单 | `display-key` / 示例为 `large` |
| 3. 觅感 BK7258 双 160×160 小圆屏、实体键 | 2 | false | false | **不显示标准交互 UI**。由界面层选择玩偶眼睛或自定义画面，操作全部走实体键、AI 语音与 Web | `display-key` / `compact` |
| 4. Xmini-C3 单色 128×64 OLED、实体键 | 1 | false | false | 极简状态和短文字，实体键、AI 语音与 Web 操作 | `display-key` / `compact` |
| 5. 无屏、有实体键，如百里 JL701N 语音玩具或对讲模组 | 0 | false | false | 实体键、AI 语音与 Web 操作，提示音、语音播报和可选 LED 反馈 | `headless-key` / `none` |
| 6. 无屏、无可用用户键（`keys: []`） | 0 | false | false | 强制开启语音唤醒与 AI 语音控制，保留 Web 管理入口，反馈同上 | `headless-key` / `none` |

完整触摸菜单 `full` 同时要求 `full_ui_capable: true` 和 `touch: true`。满足两项的产品仍可只显示表情或字幕。无触摸的大屏可以铺满内容，仍按非触摸方式操作。只有触摸屏设备可在本机创建房间，也可通过 Web 创建。

## 当前 3.0 填法

### 板卡清单的六个片段

以下对象可按编号复制到版本 2 的 `board.json`，合并同名字段，保留实物对应的其他能力、外设和接线。它们只覆盖 `capabilities` 和 `peripherals`，不能单独作为完整清单。示例 2、6 说明通用写法，实际接线和平台支持需另行核对。

[ESP 接线校验](../../tools/firmware/board_wiring.py#L313-L322)还会核对器件型号和采样率。按实际接线补齐显示屏（如有）、扬声器和麦克风的 `part`，并在扬声器和麦克风各自的外设对象中填写 `"sample_rate_hz": 16000`。

**1. 单屏有触摸**，取自[立创实战派 S3 板表](../../boards/lckfb/szpi-esp32s3-v3/board.json)。触摸控制器和按键各自声明。

```json
{
  "capabilities": ["aec", "audio", "buttons", "camera-mjpeg", "display", "touch", "wifi"],
  "peripherals": {
    "display": {"presence": "required", "kind": "color-lcd", "part": "ST7789", "width": 320, "height": 240, "color_bits": 16},
    "touch": {"presence": "required", "part": "FT5x06"},
    "buttons": {"presence": "required", "count": 1},
    "camera": {"presence": "required", "part": "GC2145/GC0308", "codec": "mjpeg", "width": 320, "height": 240},
    "microphone": {"presence": "required", "part": "ES7210", "sample_rate_hz": 16000, "channels": 4},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2}
  }
}
```

**2. 单屏无触摸**，以一块 480×480 彩屏和一个可读按键为例。用于 ESP 时需补齐屏幕和音频器件的 `part` 及音频 `sample_rate_hz`。

```json
{
  "capabilities": ["audio", "buttons", "display", "wifi"],
  "peripherals": {
    "display": {"presence": "required", "kind": "color-lcd", "width": 480, "height": 480, "color_bits": 16},
    "touch": {"presence": "absent"},
    "buttons": {"presence": "required", "count": 1},
    "microphone": {"presence": "required"},
    "speaker": {"presence": "required"}
  }
}
```

**3. 双小屏无触摸**，取自[觅感 BK7258 版本 2 样本](../../boards/schema/fixtures/mgkfb-bk7258-v3.json)。这里填逻辑宽高，在 `sdk_managed.display` 用 `panel_width` 和 `panel_height` 分别填 160，并保留左右两路接线。该平台的 `sdk_managed.buttons[]` 现用 `main`、`volume_up`、`volume_down`，不要提前改成演进键名。

```json
{
  "capabilities": ["audio", "buttons", "camera-h264", "display", "wifi"],
  "peripherals": {
    "display": {"presence": "required", "kind": "color-lcd", "part": "GC9D01", "width": 320, "height": 160, "color_bits": 16, "count": 2},
    "touch": {"presence": "absent"},
    "buttons": {"presence": "required", "count": 3},
    "camera": {"presence": "optional", "codec": "h264", "part": "GC2145"},
    "microphone": {"presence": "required", "channels": 1},
    "speaker": {"presence": "required", "channels": 1}
  }
}
```

**4. 单色小屏**，取自 [Xmini-C3 板表](../../boards/xmini/c3-v3-v3/board.json)。

```json
{
  "capabilities": ["audio", "buttons", "display", "wifi"],
  "peripherals": {
    "display": {"presence": "required", "kind": "text-oled", "part": "SSD1306", "width": 128, "height": 64, "color_bits": 1},
    "touch": {"presence": "absent"},
    "buttons": {"presence": "required", "count": 1},
    "camera": {"presence": "absent"},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2}
  }
}
```

**5. 无屏有键**，取自[百里 JL701N 的 ACE86S V3 样本](../../boards/schema/fixtures/ace86s-br28.json)。该样本只用于单文件校验，板上唯一按键的接法见 `sdk_managed.buttons`。

```json
{
  "capabilities": ["aec", "audio", "buttons", "wifi"],
  "peripherals": {
    "microphone": {"presence": "required", "channels": 1},
    "speaker": {"presence": "required"},
    "buttons": {"presence": "required", "count": 1}
  }
}
```

**6. 无屏无键**，只保留语音输入输出和网络。用于 ESP 时仍需补齐麦克风和扬声器的 `part` 与 `sample_rate_hz`。此例不能直接套用在要求固定按键的板型上。

```json
{
  "capabilities": ["audio", "wifi"],
  "peripherals": {
    "microphone": {"presence": "required"},
    "speaker": {"presence": "required"}
  }
}
```

### 同一份产品清单如何适配

六例均可用以下 [`products/companion/product.json`](../../products/companion/product.json) 核对产品解析。它要求音频对话和通话，按板卡能力选配视频通话。双小屏也复用这份清单，**选择该产品不会自动生成眼睛动画**。

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "touch-full", "layout": "large", "voice_control": true},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

生成器按以下顺序解析这份偏好，不回写清单。

1. 无 `display` 时选 `headless-key` 和 `none`。有屏但无 `touch` 时将 `touch-full` 降为 `display-key`。
2. 有屏时，若为 `text-oled`，或宽高未同时达到 400 像素（含尺寸缺失），就把 `large` 降为 `compact`。这个阈值只影响布局。
3. 检查交互、布局和语音所需的能力。这里显式开启语音控制，六例都需要 `audio`，板表同时声明麦克风和扬声器。

## 演进字段预告与交互边界

以下按[产品交互规范](../product/PRODUCT_INTERACTION_PROFILES.md)的[演进方案](https://github.com/tangeai/xiaotai/pull/301)说明。当前校验器尚不接受通用 `keys`、`full_ui_capable`、`interaction.display_content`、`interaction.key_bindings` 或对象形式的 `voice_control`。

- **系统键**为 `power`、`reset`、`boot`。仅开机后软件可读的 `power` 或 `boot` 可显式用 `as: "main"` 兼任主键。纯硬件 `reset` 只复位。启动时已按住的键要先松开才生效。
- **用户键**为 `main`、`vol_up`、`vol_down`、`ptt`、`call`、`aux1`、`aux2`。未声明的键无响应，界面和 Web 都不得提示用户按该键。扩展键默认不绑定业务。
- **手势与语音**由产品选择。已声明按键与触摸可在各页面叠加，产品可按状态增量覆写手势。界面把输入映射到已注册的动作，按业务状态渲染画面。语音按意图白名单开放，既无触摸又无可用按键时必须启用语音唤醒与控制，并在实机确认唤醒入口。
- **通话与房间**不开放语音挂断通话或退出房间，也不通过语音创建房间或发起 PTT。无触摸、无键时由 Web 或对端结束会话。语音接听与拒接还依赖离线命令词能力。
- **绑定**默认不启用设备端确认。手机或 Web 完成授权后，设备校验并保存身份，不等待本机按键或触摸。二次开发可按需启用本机确认，须先确保有可用的确认入口。

## 新板接入速查

1. 在 [port/](../../port/) 查目标芯片和总线接口。缺少平台时先按[新芯片移植指南](porting-new-chip.md)准备 ADR 和端口。已有平台优先复用[器件目录](../../boards/schema/devices.json)中的驱动。
2. 按[板级契约](../../boards/schema/README.md)在 `boards/<vendor>/<board>/board.json` 填写版本 2 清单。核实平台、SDK、存储、`tier`、工程目录、能力和接线，保留硬件证据来源。只设一个默认变体，一次构建选择一块板和一个变体。
3. 选择已有产品，或在 `products/<id>/product.json` 配置自己的功能与交互偏好。区分必需和可选功能，目录名与 `id` 保持一致。
4. 从仓库根目录运行以下示例，再替换 `board` 和 `product`。严格单文件校验需要 Python 包 `jsonschema>=4.10,<5`。新平台仅有 Schema 样本时先做单文件校验，工程与生成器支持就绪后再做装配检查。

```bash
board=boards/xmini/c3-v3-v3/board.json
product=products/companion/product.json
out=.local/board-guide/generated
python3 tools/build.py --validate-only "$board" --format json
python3 tools/build.py --validate
python3 tools/generate_3_0_config.py --board "$board" --product "$product" --out "$out"
python3 tools/generate_3_0_config.py --board "$board" --product "$product" --out "$out" --check
python3 tools/check_3_0_boundaries.py
```

单文件校验成功输出 `[]`。本例生成的 `xiaotai_product_config.h` 中，`XIAOTAI_PRODUCT_INTERACTION` 为 `"display-key"`，`XIAOTAI_PRODUCT_LAYOUT` 为 `"compact"`，`XIAOTAI_PRODUCT_VOICE_CONTROL` 为 `1`。当前基线没有独立的 `python3 tools/check_products.py` 命令，最后一步已调用 [`check_products()`](../../tools/check_3_0_boundaries.py)。生成器另行校验所选板卡与产品的组合。

### 哪些错误会被拦截

| 组合 | 当前 3.0 的结果 | 如何处理 |
|---|---|---|
| 外设标为 `absent` 却又填尺寸，或声明 `touch` 能力却缺少对应外设 | 板卡校验失败 | 删除缺席外设的规格，逐项对齐能力、外设和接线 |
| 产品清单混入芯片、屏型号、引脚或硬件字段 | 产品校验拒绝硬件字段和已识别的型号（P2） | 把硬件事实移回板卡清单 |
| 无摄像头却把 `live_view` 列为必需功能 | 生成失败（P4）。列为可选则裁剪 | 当前基线要求 `camera-h264` 或 `camera-mjpeg`，不能靠音频能力强开 |
| 既无 `touch` 又无 `buttons` 却关闭语音控制，或启用语音但缺 `audio` | 生成失败（P5） | 确认音频链路可用并开启语音控制 |
| `full_ui_capable: false` 却要求完整触屏 UI | 现行 Schema 不接受此字段，尚无该组合检查 | 演进后应在构建期拒绝，或仅按产品显式声明的合法降级内容回退 |
| 手势覆写引用未声明的键 | 当前拒绝未知的覆写字段，尚不能逐键检查 | 演进时逐键核对并剔除无效映射，未声明的键不得触发动作 |

最后在目标板验证屏幕方向、触摸坐标、按键响应、语音唤醒和无屏反馈。双屏还要核对左右顺序、镜像、色彩与刷新同步。清单通过只说明配置满足相应检查，实板结果以对应板卡和固件的测试记录为准。
