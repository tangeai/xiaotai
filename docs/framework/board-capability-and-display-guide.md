# 开发板能力声明与显示/交互对接指南

接入新板时，先在 `board.json` 描述屏幕、触摸和按键，再在 `product.json` 选择画面。比如两块 160×160 的圆屏拼成一张 320×160 画布，产品可以让左右两侧各显示一只眼睛，也可以在同一块板上改画字幕。换画面只改产品和界面代码。

## 先分清硬件与画面

[板卡 Schema](../../boards/schema/board.schema.json) 版本 2 与[产品交互规范](../product/PRODUCT_INTERACTION_PROFILES.md)将 **4 + 1 个维度**分开处理。

| 在哪里填 | 怎么填 |
|---|---|
| 板卡的屏数与几何 | 有屏时在 `capabilities` 加 `display`。`peripherals.display.count` 是物理屏数，范围 1 到 65536，省略为 1。`width`、`height` 是整张逻辑画布的像素尺寸。无屏去掉能力，省略外设或只写 `{"presence":"absent"}`，屏数解析为 0，不能填 `count: 0`。 |
| 板卡的完整界面能力 | `peripherals.display.full_ui_capable` 取布尔值。能容纳完整交互界面填 `true`，只能显示表情、状态或短文字填 `false`。省略表示未知。不能从屏数、尺寸、触摸或布局档推断。 |
| 板卡的触摸 | 有触摸时同时声明 `touch` 能力与 `peripherals.touch` 外设，并按控制器填写接线。无触摸时去掉该能力和相关接线，触摸外设可标为缺席。 |
| 板卡的实体键 | 顶层 `keys` 逐键描述物理名称、角色与软件可读性。可读键需要 `buttons` 能力、在场的 `peripherals.buttons` 和物理输入数量。 |
| 产品的画面 | 在 `interaction.display_content` 选择 `full`（完整触摸菜单）、`status`（极简状态字幕）、`eyes`（玩偶眼睛）、`custom`（自定义画面）或 `none`（无显示）。此字段只选内容，界面代码负责绘制。 |

### 按键与输入

- 用户键的 `role` 填 `user`，`software_readable` 必须为 `true`。可用名称为 `main`、`vol_up`、`vol_down`、`ptt`、`call`、`aux1`、`aux2`。
- 系统键 `boot`、`power`、`reset` 的 `role` 填 `system`。只有软件可读的 `boot` 或 `power` 可加 `"as": "main"`。主键来源最多一个，物理键名不能重复。`reset` 只复位，必须填 `"software_readable": false`。
- 每个可读键占用一路输入，兼任主键只计一次，不可读键不占用。可读键数不能超过 `peripherals.buttons.count` 或实际接线数。检查 ESP 的 `wiring.devices.buttons.pin` 或 SDK 托管的 `sdk_managed.buttons`。标准键名独立于接线角色，保留原有的 `volume_up`、`volume_down` 等角色字符串。
- 未声明的标准键无响应，界面与 Web 不应提示用户使用。旧清单省略 `keys` 时沿用原有输入能力判定。如果写了 `keys: []` 或只列不可读键，且产品没有保留触摸输入，就必须启用语音控制并提供音频输入输出。即使装有触摸屏，`display-key` 和 `headless-key` 也会裁掉触摸输入。实机另需确认语音唤醒入口。

### 怎样选交互档和布局

只使用[登记表](../../product/interaction/profiles.json)里的三档。产品的 `interaction` 必填 `profile` 和 `layout`，可选布尔值 `voice_control` 与字符串 `display_content`。

| 形态 | 完整界面能力 | 触摸 | 交互档 | 推荐画面 |
|---|---|---|---|---|
| 单大彩屏触屏 | 支持 | 有 | `touch-full` | `full`、`eyes`、`status` 或 `custom` |
| 单大彩屏无触摸 | 支持 | 无 | `display-key` | `status` 或 `custom`，不绘制触摸菜单 |
| 双小屏 | 受限 | 无 | `display-key` | `eyes`、`status` 或 `custom` |
| 单色小屏 | 受限 | 无 | `display-key` | `status` |
| 无屏有键 | 无屏 | 无 | `headless-key` | `none`，按键与语音操作 |
| 无屏纯语音 | 无屏 | 无 | `headless-key` | `none`，开启语音控制 |

显式选择 `full` 必须同时具备屏幕、`full_ui_capable: true`、触摸和 `touch-full` 交互档，布局须选 `large` 或 `compact`。明确受限的屏幕不能直接选用默认完整菜单。若有触摸，可在 `touch-full` 下显式选择 `status`、`eyes` 或 `custom`。这些画面均需要屏幕。无屏时选择 `headless-key`、布局 `none` 和内容 `none`。

旧产品省略显示内容时，交互档沿用偏好解析。无屏自动选 `headless-key` 和 `none` 布局。有屏、未声明完整界面能力且无触摸时，`touch-full` 回退到 `display-key`。单色 OLED、宽高任一小于 400 像素或尺寸不全时，`large` 布局回退到 `compact`，只调整控件与字体大小。

## 六种可运行的清单组合

展开任一示例，把两个 JSON 对象分别保存为工作目录下的 `board.json` 和 `product.json`。每组都能单独校验和生成。示例基于[大屏板表](../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json)、[双屏接线样本](../../boards/schema/fixtures/mgkfb-bk7258-v3.json)、[单色屏板表](../../boards/xmini/c3-v3/board.json)和[陪伴产品](../../products/companion/product.json)，用于演示不同装配方式。请在仓库的 `.local/` 下试用，避免用示例覆盖已登记的同名板卡。接入实物前按原理图和探测记录核实型号、引脚、屏幕能力与可读键。

<details>
<summary>1. 单大彩屏触屏</summary>

同一块触屏可把产品的 `display_content` 换成 `eyes` 或 `custom`，保留触摸和主键。

`board.json`

```json
{
  "schema_version": 2,
  "id": "waveshare-esp32-p4-wifi6-touch-lcd-3-5",
  "vendor": "Waveshare",
  "model": "ESP32-P4-WIFI6-Touch-LCD-3.5",
  "revision": "rev3",
  "platform": "esp-idf",
  "target": "esp32p4",
  "sdk": {"name": "ESP-IDF", "version": "6.1"},
  "project_dir": "firmware/esp-idf/app",
  "capabilities": ["aec", "audio", "buttons", "camera-h264", "display", "touch", "wifi-hosted"],
  "resources": {"flash_bytes": 16777216, "psram_bytes": 33554432},
  "tier": "T3",
  "status": "bring-up",
  "peripherals": {
    "display": {
      "presence": "required",
      "kind": "color-lcd",
      "part": "ST7796",
      "width": 480,
      "height": 320,
      "color_bits": 16,
      "count": 1,
      "full_ui_capable": true
    },
    "touch": {"presence": "required", "part": "FT5x06"},
    "camera": {"presence": "required", "part": "OV5647", "codec": "h264", "width": 1280, "height": 960},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "buttons": {"presence": "required", "count": 1}
  },
  "wiring": {
    "buses": {
      "i2c": {"port": 1, "sda_pin": 7, "scl_pin": 8, "hz": 400000, "pullup": true},
      "i2s": {
        "i2s_port": 1,
        "mclk_pin": 13,
        "bclk_pin": 12,
        "ws_pin": 10,
        "din_pin": 11,
        "dout_pin": 9,
        "mclk_multiple": 256,
        "dma_descriptors": 6,
        "dma_frames": 240
      },
      "spi": {"spi_host": 1, "sclk_pin": 21, "mosi_pin": 20, "hz": 80000000},
      "sdio": {"clk_pin": 18, "cmd_pin": 19, "data_pins": [14, 15, 16, 17], "reset_pin": 54}
    },
    "devices": {
      "display": {
        "driver": "st7796",
        "cs_pin": 23,
        "dc_pin": 26,
        "reset_pin": 27,
        "transfer_pixels": 19200,
        "bgr": true,
        "invert": true,
        "swap_xy": true,
        "mirror_x": true,
        "mirror_y": true,
        "backlight_pin": 28,
        "backlight_hz": 5000,
        "backlight_timer": 1,
        "backlight_channel": 1,
        "touch_address": 56,
        "touch_reset_pin": 29,
        "touch_mirror_y": true,
        "touch_swap_xy": true
      },
      "audio": {"driver": "es8311", "i2c_hz": 100000, "amp_pin": 53, "amp_enable_ms": 120, "mic_gain_db": 30},
      "network": {"driver": "hosted", "link_timeout_ms": 10000},
      "buttons": {"driver": "button_gpio", "pin": 35, "active_low": true, "pullup": true},
      "camera": {
        "driver": "csi",
        "sccb_hz": 100000,
        "sensor_address": 54,
        "sensor_id_reg": 12298,
        "sensor_id": 22087,
        "fps": 45,
        "rotation": 3,
        "buffers": 3,
        "setup": [[14848, 32, 32], [15360, 4, 4], [15361, 128, 128]]
      }
    }
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "platform-project"},
  "keys": [{"name": "main", "role": "user", "software_readable": true}]
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "touch-full", "layout": "compact", "voice_control": true, "display_content": "full"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

<details>
<summary>2. 单大彩屏无触摸</summary>

去掉触摸能力、触摸外设规格与显示驱动中的触摸接线。保留完整画布，用主键和语音导航。

`board.json`

```json
{
  "schema_version": 2,
  "id": "waveshare-esp32-p4-wifi6-touch-lcd-3-5",
  "vendor": "Waveshare",
  "model": "ESP32-P4-WIFI6-Touch-LCD-3.5",
  "revision": "rev3",
  "platform": "esp-idf",
  "target": "esp32p4",
  "sdk": {"name": "ESP-IDF", "version": "6.1"},
  "project_dir": "firmware/esp-idf/app",
  "capabilities": ["aec", "audio", "buttons", "camera-h264", "display", "wifi-hosted"],
  "resources": {"flash_bytes": 16777216, "psram_bytes": 33554432},
  "tier": "T3",
  "status": "bring-up",
  "peripherals": {
    "display": {
      "presence": "required",
      "kind": "color-lcd",
      "part": "ST7796",
      "width": 480,
      "height": 320,
      "color_bits": 16,
      "count": 1,
      "full_ui_capable": true
    },
    "touch": {"presence": "absent"},
    "camera": {"presence": "required", "part": "OV5647", "codec": "h264", "width": 1280, "height": 960},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "buttons": {"presence": "required", "count": 1}
  },
  "wiring": {
    "buses": {
      "i2c": {"port": 1, "sda_pin": 7, "scl_pin": 8, "hz": 400000, "pullup": true},
      "i2s": {
        "i2s_port": 1,
        "mclk_pin": 13,
        "bclk_pin": 12,
        "ws_pin": 10,
        "din_pin": 11,
        "dout_pin": 9,
        "mclk_multiple": 256,
        "dma_descriptors": 6,
        "dma_frames": 240
      },
      "spi": {"spi_host": 1, "sclk_pin": 21, "mosi_pin": 20, "hz": 80000000},
      "sdio": {"clk_pin": 18, "cmd_pin": 19, "data_pins": [14, 15, 16, 17], "reset_pin": 54}
    },
    "devices": {
      "display": {
        "driver": "st7796",
        "cs_pin": 23,
        "dc_pin": 26,
        "reset_pin": 27,
        "transfer_pixels": 19200,
        "bgr": true,
        "invert": true,
        "swap_xy": true,
        "mirror_x": true,
        "mirror_y": true,
        "backlight_pin": 28,
        "backlight_hz": 5000,
        "backlight_timer": 1,
        "backlight_channel": 1
      },
      "audio": {"driver": "es8311", "i2c_hz": 100000, "amp_pin": 53, "amp_enable_ms": 120, "mic_gain_db": 30},
      "network": {"driver": "hosted", "link_timeout_ms": 10000},
      "buttons": {"driver": "button_gpio", "pin": 35, "active_low": true, "pullup": true},
      "camera": {
        "driver": "csi",
        "sccb_hz": 100000,
        "sensor_address": 54,
        "sensor_id_reg": 12298,
        "sensor_id": 22087,
        "fps": 45,
        "rotation": 3,
        "buffers": 3,
        "setup": [[14848, 32, 32], [15360, 4, 4], [15361, 128, 128]]
      }
    }
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "platform-project"},
  "keys": [{"name": "main", "role": "user", "software_readable": true}]
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "display-key", "layout": "compact", "voice_control": true, "display_content": "custom"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

<details>
<summary>3. 双小屏显示玩偶眼睛</summary>

两块屏共用一个逻辑显示。左右屏分别配置总线，画面内容由产品选择。

`board.json`

```json
{
  "schema_version": 2,
  "id": "mgkfb-bk7258-v3",
  "vendor": "mgkfb",
  "model": "觅感 AI 玩具开发板 BK7258",
  "revision": null,
  "platform": "beken",
  "target": "bk7258",
  "sdk": {"name": "bk_avdk_smp", "version": "release/v3.1.1.10"},
  "project_dir": "firmware/beken/app",
  "status": "bring-up",
  "tier": "T3",
  "capabilities": ["audio", "buttons", "camera-h264", "display", "wifi"],
  "resources": {"flash_bytes": 8388608, "psram_bytes": null},
  "peripherals": {
    "display": {
      "presence": "required",
      "kind": "color-lcd",
      "part": "GC9D01",
      "width": 320,
      "height": 160,
      "color_bits": 16,
      "count": 2,
      "full_ui_capable": false
    },
    "touch": {"presence": "absent"},
    "camera": {"presence": "optional", "codec": "h264", "part": "GC2145"},
    "microphone": {"presence": "required", "channels": 1},
    "speaker": {"presence": "required", "channels": 1},
    "buttons": {"presence": "required", "count": 3}
  },
  "sdk_managed": {
    "audio": {
      "input": "adc",
      "output": "dac",
      "aec_reference": null,
      "amp": {"kind": "enable_gpio", "enable_pin": 50, "enable_active_low": false, "shared_power_pin": 52}
    },
    "network": {"type": "wifi"},
    "display": {
      "driver": "gc9d01_dual_sdk",
      "logical_width": 320,
      "logical_height": 160,
      "panel_width": 160,
      "panel_height": 160,
      "left": {"bus": 1, "sclk_pin": 2, "cs_pin": 3, "data_pin": 4, "dc_pin": 5, "reset_pin": 45},
      "right": {"bus": 0, "sclk_pin": 22, "cs_pin": 23, "data_pin": 24, "dc_pin": 7, "reset_pin": 6},
      "backlight_pin": 25,
      "backlight_active_low": false,
      "shared_power_pin": 52
    },
    "camera": {
      "driver": "dvp_h264_sdk",
      "sensors": ["GC2145"],
      "power_pin": 49,
      "shared_power_pin": 52,
      "pwdn_pin": -1,
      "reset_pin": 28,
      "sccb_scl_pin": 42,
      "sccb_sda_pin": 43,
      "mclk_pin": 27,
      "pclk_pin": 29,
      "hsync_pin": 30,
      "vsync_pin": 31,
      "data_pins": [32, 33, 34, 35, 36, 37, 38, 39]
    },
    "buttons": [
      {"role": "main", "pin": 12, "active_low": true, "pullup": true},
      {"role": "volume_up", "pin": 13, "active_low": true, "pullup": true},
      {"role": "volume_down", "pin": 8, "active_low": true, "pullup": true}
    ],
    "indicators": {"red_pin": 40, "green_pin": 41, "active_low": false}
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "board-adapter"},
  "keys": [
    {"name": "main", "role": "user", "software_readable": true},
    {"name": "vol_up", "role": "user", "software_readable": true},
    {"name": "vol_down", "role": "user", "software_readable": true}
  ]
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "display-key", "layout": "compact", "voice_control": true, "display_content": "eyes"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

<details>
<summary>4. 单色小屏显示状态</summary>

一个可读启动键兼任主键，硬件复位键不占用按键输入。

`board.json`

```json
{
  "schema_version": 2,
  "id": "xmini-c3-v3",
  "vendor": "Xmini",
  "model": "Xmini-C3",
  "revision": "V3",
  "platform": "esp-idf",
  "target": "esp32c3",
  "sdk": {"name": "ESP-IDF", "version": "6.1"},
  "project_dir": "firmware/esp-idf/app",
  "capabilities": ["audio", "buttons", "display", "wifi"],
  "resources": {"flash_bytes": 16777216, "ram_bytes": 393216, "psram_bytes": null},
  "tier": "T1",
  "status": "bring-up",
  "peripherals": {
    "display": {
      "presence": "required",
      "kind": "text-oled",
      "part": "SSD1306",
      "width": 128,
      "height": 64,
      "color_bits": 1,
      "count": 1,
      "full_ui_capable": false
    },
    "touch": {"presence": "absent"},
    "camera": {"presence": "absent"},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "buttons": {"presence": "required", "count": 1}
  },
  "wiring": {
    "buses": {
      "i2c": {"port": 0, "sda_pin": 0, "scl_pin": 1, "hz": 400000, "pullup": true},
      "i2s": {
        "i2s_port": 0,
        "mclk_pin": 8,
        "bclk_pin": 7,
        "ws_pin": 5,
        "din_pin": 6,
        "dout_pin": 4,
        "mclk_multiple": 256,
        "dma_descriptors": 4,
        "dma_frames": 240
      }
    },
    "devices": {
      "buttons": {"driver": "button_gpio", "pin": 9, "active_low": true, "pullup": true, "debounce_ms": 80},
      "display": {"driver": "ssd1306", "address": 60, "alternate_address": 61, "mirror_x": true, "mirror_y": true},
      "audio": {
        "driver": "es8311",
        "address": 24,
        "alternate_address": 25,
        "amp_pin": 10,
        "amp_enable_ms": 120,
        "mic_gain_db": 24
      },
      "network": {"driver": "wifi"}
    }
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "platform-project"},
  "keys": [
    {"name": "boot", "role": "system", "software_readable": true, "as": "main"},
    {"name": "reset", "role": "system", "software_readable": false}
  ]
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "display-key", "layout": "compact", "voice_control": true, "display_content": "status"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

<details>
<summary>5. 无屏有键</summary>

省略显示接线，按键触发意图，提示音或语音播报结果。

`board.json`

```json
{
  "schema_version": 2,
  "id": "xmini-c3-v3",
  "vendor": "Xmini",
  "model": "Xmini-C3",
  "revision": "V3",
  "platform": "esp-idf",
  "target": "esp32c3",
  "sdk": {"name": "ESP-IDF", "version": "6.1"},
  "project_dir": "firmware/esp-idf/app",
  "capabilities": ["audio", "buttons", "wifi"],
  "resources": {"flash_bytes": 16777216, "ram_bytes": 393216, "psram_bytes": null},
  "tier": "T1",
  "status": "bring-up",
  "peripherals": {
    "display": {"presence": "absent"},
    "touch": {"presence": "absent"},
    "camera": {"presence": "absent"},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "buttons": {"presence": "required", "count": 1}
  },
  "wiring": {
    "buses": {
      "i2c": {"port": 0, "sda_pin": 0, "scl_pin": 1, "hz": 400000, "pullup": true},
      "i2s": {
        "i2s_port": 0,
        "mclk_pin": 8,
        "bclk_pin": 7,
        "ws_pin": 5,
        "din_pin": 6,
        "dout_pin": 4,
        "mclk_multiple": 256,
        "dma_descriptors": 4,
        "dma_frames": 240
      }
    },
    "devices": {
      "buttons": {"driver": "button_gpio", "pin": 9, "active_low": true, "pullup": true, "debounce_ms": 80},
      "audio": {
        "driver": "es8311",
        "address": 24,
        "alternate_address": 25,
        "amp_pin": 10,
        "amp_enable_ms": 120,
        "mic_gain_db": 24
      },
      "network": {"driver": "wifi"}
    }
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "platform-project"},
  "keys": [{"name": "main", "role": "user", "software_readable": true}]
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "headless-key", "layout": "none", "voice_control": true, "display_content": "none"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

<details>
<summary>6. 无屏纯语音</summary>

不接可读按键，保留麦克风和扬声器。配网用 Web，通话挂断与退房由 Web 或对端完成。

`board.json`

```json
{
  "schema_version": 2,
  "id": "xmini-c3-v3",
  "vendor": "Xmini",
  "model": "Xmini-C3",
  "revision": "V3",
  "platform": "esp-idf",
  "target": "esp32c3",
  "sdk": {"name": "ESP-IDF", "version": "6.1"},
  "project_dir": "firmware/esp-idf/app",
  "capabilities": ["audio", "wifi"],
  "resources": {"flash_bytes": 16777216, "ram_bytes": 393216, "psram_bytes": null},
  "tier": "T1",
  "status": "bring-up",
  "peripherals": {
    "display": {"presence": "absent"},
    "touch": {"presence": "absent"},
    "camera": {"presence": "absent"},
    "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
    "buttons": {"presence": "absent"}
  },
  "wiring": {
    "buses": {
      "i2c": {"port": 0, "sda_pin": 0, "scl_pin": 1, "hz": 400000, "pullup": true},
      "i2s": {
        "i2s_port": 0,
        "mclk_pin": 8,
        "bclk_pin": 7,
        "ws_pin": 5,
        "din_pin": 6,
        "dout_pin": 4,
        "mclk_multiple": 256,
        "dma_descriptors": 4,
        "dma_frames": 240
      }
    },
    "devices": {
      "audio": {
        "driver": "es8311",
        "address": 24,
        "alternate_address": 25,
        "amp_pin": 10,
        "amp_enable_ms": 120,
        "mic_gain_db": 24
      },
      "network": {"driver": "wifi"}
    }
  },
  "variants": [{"name": "default", "default": true}],
  "migration": {"stage": "platform-project"},
  "keys": []
}
```

`product.json`

```json
{
  "schema_version": 2,
  "id": "companion",
  "applications": ["companion"],
  "home": "companion",
  "required_features": ["ai_talk", "call"],
  "optional_features": ["video_call"],
  "interaction": {"profile": "headless-key", "layout": "none", "voice_control": true, "display_content": "none"},
  "arbitration": {"policy": "phone", "ring_timeout_s": 30},
  "plugins": []
}
```

</details>

## 校验与生成

在仓库根目录运行。严格校验需要 Python 包 `jsonschema>=4.10,<5`。下面以保存到 `.local/board-guide/` 的一组示例为输入。

```bash
board=.local/board-guide/board.json
product=.local/board-guide/product.json
out=.local/board-guide/generated
python3 tools/build.py --validate-only "$board" --format json
python3 tools/generate_3_0_config.py --board "$board" --product "$product" --out "$out"
python3 tools/generate_3_0_config.py --board "$board" --product "$product" --out "$out" --check
```

注册板卡后，在仓库根目录查看清单，将 `<id>` 替换为实际板卡 ID，再预览构建命令。

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --board <id> --dry-run
```

生成配置和预览命令只能检查配置与调度。新芯片、新板 PR 投向 `3.1`，完整编译与实板验证分别记录。

上方 `--validate-only` 校验成功时输出 `[]`。生成器会先检查板卡和产品能否组合，`--check` 会逐字节比对生成结果。变更配置后先重新生成，再比对。

单板生成默认使用板卡的默认变体。要选其他变体，请在生成和比对时都加上 `--variant <名称>`。变体中的每项外设描述会整体替换顶层的同名描述，未列出的外设沿用顶层配置。顶层 `keys` 由所有变体共用，可读键数必须符合每个变体的按键规格。

| 现象 | 处理方法 |
|---|---|
| `SCHEMA` 或 `UNKNOWN_FIELD` | 按 `path` 定位。缺席的外设只写 `presence`。检查键名、角色、布尔值和主键来源。 |
| `HARDWARE` 指向 `/keys` | 清点软件可读键，对照外设数量和物理接线。不要靠增大数量虚构输入。 |
| `P1` 或 `P2` | 核对显示内容拼写、产品目录与 ID。芯片、器件和引脚写在板卡清单。 |
| `P4` | 必需功能缺少硬件能力。允许按板卡裁剪的功能才放进 `optional_features`。 |
| `P5` | 先检查屏数、完整界面能力与触摸，再核对显示内容、交互档和语音输入。 |

登记新板时在 `boards/<vendor>/<board>/board.json` 使用独立 ID，按[板级契约](../../boards/schema/README.md)核对工程、资源、接线和唯一默认变体。产品放在 `products/<id>/product.json`，目录名与 `id` 保持一致。以下命令检查仓库内已登记的清单和模块边界，外部示例仍需单独校验。

```bash
python3 tools/build.py --validate
python3 tools/check_3_0_boundaries.py
```

## 二次开发怎么读取结果

- 生成的 `xiaotai_product_config.h` 中，`XIAOTAI_BOARD_DISPLAY_COUNT` 表示物理屏数，`XIAOTAI_BOARD_FULL_UI_CAPABLE` 为 1、0 或 -1，分别表示支持、受限或未知。保留原格式的旧目标未启用新字段时，不要假定这些宏存在。
- 显示内容和布局从 `xiaotai_product_policy_gen.h` 的类型化产品策略读取，分别对应 `XIAOTAI_DISPLAY_CONTENT_*` 和 `XIAOTAI_LAYOUT_*` 枚举。
- 板级适配可配合 [HAL 头文件](../../hal/include/xiaotai/hal.h) 使用 `XIAOTAI_BOARD_DISPLAY_FLAGS`。先判断是否有显示对象，有屏时再用 `XIAOTAI_DISPLAY_SCREEN_COUNT(desc.flags)` 解码屏数。完整界面能力通过 `XIAOTAI_DISPLAY_FULL_UI_MASK` 读取，两个能力位均未设置时表示未知。
- `XIAOTAI_BOARD_KEY_COUNT` 是物理键声明数，包含不可读键。按 `keys` 数组从 0 编号，`XIAOTAI_BOARD_KEY_0_NAME` 是首键物理名，`XIAOTAI_BOARD_KEY_0_LOGICAL` 是逻辑名。兼任主键时逻辑名为 `XIAOTAI_KEY_NAME_MAIN`，不可读时为 `XIAOTAI_KEY_NAME_NONE`。数组序号不代表 GPIO 编号。
- 界面层只通过已注册的动作提交意图，按业务状态绘制内容。选用 `eyes` 或 `custom` 后，仍需提供相应的渲染实现。双屏按逻辑画布分区绘制，在实物上核对左右顺序、镜像、色彩和刷新同步。触屏还要确认坐标，按键要确认启动时已按住的键先松开才生效，无屏设备要确认提示音与语音唤醒。

## RGB565 条带屏的可选视频加速契约

以下为[组装根](../adr/0006-composition-root.md)的接线约定。借还与绑定入口只声明接口，现有固件仍沿用原有渲染路径。只有组装根同时使用[⑤ 层显示契约](../../hal/include/xiaotai/hal_live.h)和[① 层界面契约](../../app/status_panel/include/xiaotai/ui_live.h)。显示描述符的布局、按键能力和零初始化方式保持不变。

1. 在启动任务上完成 `xiaotai_hal_live_prepare`、`xiaotai_live_ui_install` 和可选视频源安装。只有选择小钛界面、有 RGB565 输出和有效视频源时才借用加速。无视频时仍可安装小钛界面。无屏或仅状态面板产品无需链接小钛界面工厂。
2. 在组装根中为本次启动保留地址固定、全零的 `xiaotai_hal_live_accel_t`。调用 `xiaotai_hal_live_accel_borrow(&loan)` 后，只有成功才取得归还责任。`XIAOTAI_ERR_NOT_SUPPORTED` 时走软件绘制，其他错误中止本次启动。不要把栈上临时副本交给归还函数。
3. 调用 `xiaotai_live_ui_companion_bind(&loan.ops, loan.ctx, &ui)`，未借用时可传两个空指针。小钛界面工厂从公开快照复制面板与视频源，不查询外设。成功后立即保存 `ui.cleanup`，再校验 `ui.options`、构造应用并启动框架。两套界面不能同时轮询和送显。
4. 框架启动失败、重置和进程退出共用逆序清理。先停止前台刷新并确认框架已停止，再调用本次的 `ui.cleanup`，等它收回帧并停止渲染后才用原记录调用 `xiaotai_hal_live_accel_release`。最后用 `xiaotai_live_ui_reset` 清除本次安装的面板和视频源。只撤销本次成功取得的资源。框架仍活动时保留记录，待停机后再清理。归还失败时保留原记录和提供方，禁止开始下一轮借用。

绑定时先校验参数、框架和已有绑定的状态，再检查显示能力和容量。即使没有视频源，也要检查整屏大小。注册显示面时，由 `xiaotai_ui_surface_register` 判断引擎是否已初始化，再检查注册槽。

只有能力不支持（`NOT_SUPPORTED`）、整屏或视频画布的大小或对齐超出容量（`INVALID_SIZE`）、注册槽不足（`NO_MEM`）允许归还本次借用后改用状态面板。其他绑定错误均中止启动，包括引擎已初始化时的 `INVALID_STATE`。仅画布分配失败时保留小钛界面。

归还时先拒绝空指针（`INVALID_ARG`），再判断记录是否为空。空记录即使在框架活动时也返回成功，不影响其他借用。非空记录在框架活动时返回 `INVALID_STATE`，停机后仍须用原记录归还。

XRGB8888 显示面继续使用 `xiaotai_live_surface_open` 返回的 `surface.accel` 和 `surface.ctx`。退出时先停止刷新、卸载已安装的显示面，再关闭成功打开的设备，最后随框架停机清除面板绑定。显示面安装失败时只关闭已打开的设备，不归还条带屏借用。
