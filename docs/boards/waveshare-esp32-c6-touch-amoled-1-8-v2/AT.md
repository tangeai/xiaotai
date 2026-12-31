# 微雪 ESP32-C6-Touch-AMOLED-1.8 V2 3.0 AT

[中文指南](README.md) · [English guide](README.en.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md) · [Serial commands (EN)](../../development/SERIAL_COMMANDS.en.md)

连接板载原生 USB Serial/JTAG 串口，波特率 115200 8N1。等待串口日志出现控制台就绪后，一行一条发送，先发 `AT+HELP`，不需要 `starter>` 前缀。
本文仅适用 3.0 共享工程（`waveshare-esp32-c6-touch-amoled-1-8-v2`），不含 2.x 旧命令。

以下按用法列出常用示例，不是固定的注册数量；实际命令集以运行中固件 `AT+HELP` 输出为准，尖括号替换为实参。
先用首行查询。其余命令可能发起真实呼叫、修改状态或重启，切勿整表粘贴；日志、十六进制配网参数和邀请码不要公开。

Connect to the onboard ESP32-C6 native USB Serial/JTAG port at 115200 8N1. Wait until the interactive console is ready, then send one line at a time starting with `AT+HELP` (no `starter>` prompt).

This reference applies only to the 3.0 shared build (`waveshare-esp32-c6-touch-amoled-1-8-v2`) and excludes 2.x legacy commands.

These are usage examples, not a guaranteed command count. Check `AT+HELP` on the running build and replace placeholders.
Start with the first row. Other rows can initiate real calls, change state, or reboot. Do not paste the whole table or publish logs, hex Wi-Fi credentials, or invitation codes.

| 场景 / Task | 命令 / Commands |
| --- | --- |
| 状态与内存 / Status & memory | `AT+HELP` · `AT+CLI` · `AT+VERSION` · `AT+STATE` · `AT+STATUS` · `AT+MEM` · `AT+LOG` · `AT+LOG TOPICS` · `AT+LOG STATS` · `AT+NET` · `AT+NET DIAG` · `AT+UI` · `AT+UI ACTIONS` · `AT+UI PERF` · `AT+BIND` · `AT+AI` · `AT+CALL` · `AT+ROOM` |
| 配网与网络 / Network & provisioning | `AT+NET WIFI <ssid-hex> <password-hex\|->` · `AT+NET STORE <ssid-hex> <password-hex\|->` · `AT+NET RETRY` · `AT+NET DISCONNECT` · `AT+NET SCAN` · `AT+NET LIST` · `AT+NET PROBE` |
| 界面与输入 / UI & input | `AT+UI SLEEP` · `AT+UI REDRAW` · `AT+UI TAP <x> <y>` · `AT+UI SWIPE <x> <y> <x2> <y2> <ms>` · `AT+UI POINTER <x> <y> <0\|1>` |
| 绑定 / Binding | `AT+BIND`（外部串口仅支持查询 / query-only over external serial）；`AT+BIND CONFIRM` · `AT+BIND RETRY` · `AT+BIND CANCEL`（三条均仅限本机触发 / all three on-device only） |
| 对话 / AI | `AT+AI START` · `AT+AI SUBMIT` · `AT+AI STOP` |
| 通话 / Calls | `AT+CALL WECHAT AUDIO` · `AT+CALL INDEX <n>` · `AT+CALL FIND <id>` · `AT+CALL DIAL <id>` · `AT+CALL ANSWER` · `AT+CALL REJECT` · `AT+CALL HANGUP` |
| 对讲 / Room | `AT+ROOM REFRESH` · `AT+ROOM START` · `AT+ROOM JOIN <code>,<pin>` · `AT+ROOM TALK` · `AT+ROOM LISTEN` · `AT+ROOM LEAVE` |
| 日志与重启 / Logging & restart | `AT+LOG FOLLOW 0` · `AT+LOG FOLLOW 1` · `AT+LOGLEVEL` · `AT+LOGLEVEL APP <0..4>` · `AT+RESTART` |

- 按安全策略，`AT+BIND` 仅支持外部串口查询；`AT+BIND CONFIRM`、`AT+BIND RETRY`、`AT+BIND CANCEL` 三条均仅限本机触发，经外部串口执行一律返回 `ERROR: NOT_ALLOWED`，请在设备上操作。
- 本板使用独立 ESP32-C6 主控、无协处理器、无摄像头，因此不注册 AT+COMPANION，也不存在仅限桌面样例的 AT+HAL；视频通话与实时查看不适用于本板。
- 本板编入 LVGL 伴侣界面（368×448 竖屏），排查显示与触摸时，用 `AT+UI` 查当前页面与分辨率，用 `AT+UI PERF` 查刷新耗时及 `+UI-TOUCH`（含 `failed_reads`、`stack_free`）。
- 当前 3.0 候选版使用官方 TiRTC 2.6.3 Mini 库时，ESP32-C6（无 PSRAM）跳过语音测试；首次验收优先检查显示、触摸、配网、绑定与在线状态。

- For security, `AT+BIND` is query-only over external serial; `AT+BIND CONFIRM`, `AT+BIND RETRY`, and `AT+BIND CANCEL` are all on-device only and return `ERROR: NOT_ALLOWED` over an external serial connection.
- This board uses a standalone ESP32-C6 with no coprocessor and no camera. It does not register AT+COMPANION or desktop-only AT+HAL, and video call or live-view options do not apply.
- This target includes the LVGL companion UI (368x448 portrait). For display and touch diagnostics, run `AT+UI` and `AT+UI PERF` and inspect `+UI-TOUCH` (`failed_reads`, `stack_free`).
- On current 3.0 release candidates with official TiRTC 2.6.3 Mini, ESP32-C6 (no PSRAM) skips voice tests; prioritize display, touch, provisioning, binding, and online status checks.

## USB

本板经 ESP32-C6 原生 USB Serial/JTAG 接口通信，该 USB 标识不是唯一板号。多板同连时先插拔确认串口，并用 `esptool flash-id` / `esptool read-mac` 核对芯片为 **ESP32-C6、16 MB Flash** 与芯片 MAC。

请先人工核对实物为 **硬件 V2（CO5300 屏 + CST820 触摸）**。严禁混刷 V1、V3（PCB 丝印 V1.2）、ESP32-P4 板载 C6 协处理器固件或其他 ESP32-C3/S3 镜像。

This board communicates over ESP32-C6 native USB Serial/JTAG, which is not a unique board ID. When multiple boards are connected, unplug/replug to identify the port and verify **ESP32-C6, 16 MB Flash**, and chip MAC with `esptool flash-id` and `read-mac`.

Verify the physical board is **hardware V2 (CO5300 display + CST820 touch)**. Never cross-flash V1, V3 (PCB silkscreen V1.2), ESP32-P4 onboard C6 coprocessor firmware, or ESP32-C3/S3 images.

以下示例适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `flash-id`、`read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `flash_id`、`read_mac`、`read_flash`、`write_flash`）。
将 `PORT` 换成核对过的串口并关闭所有串口监视器。

先读回并核对**原机**分区表；仅当原布局与 [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv) 的默认单槽布局一致（`nvs` `0x9000`/`0x6000`、`phy_init` `0xf000`/`0x1000`、`factory` `0x10000`/`0xff0000`，**无 `otadata`**）时才使用下列偏移；其他布局请按读回分区表调整。

在仓外私有目录使用新文件名，确认分区表（`0x8000`，4 KiB / 4096 字节）、NVS（`0x9000`，24 KiB / 24576 字节）与 `phy_init`（`0xf000`，4 KiB / 4096 字节）备份成功后再写入。备份可能含 Wi-Fi 与绑定凭据，不上传、不跨板恢复。

macOS 请使用 `/dev/cu.*` 并在串口工具中关闭自动切换 DTR/RTS，避免打开串口时触发复位。

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `flash-id`, `read-mac`, `read-flash`, and `write-flash` with `flash_id`, `read_mac`, `read_flash`, and `write_flash`). Replace `PORT` with the verified serial port and close all serial monitors.

Read back and check the **installed** partition table first. Use the offsets below **only** when the board matches [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv).

That layout puts `nvs` at `0x9000` (`0x6000`), `phy_init` at `0xf000` (`0x1000`), and `factory` at `0x10000` (`0xff0000`), with **no `otadata`**. Adjust offsets if the readback table differs.

Save fresh private backup files outside the repository and verify each size before flashing: partition table (`0x8000`, 4 KiB / 4096 bytes), NVS (`0x9000`, 24 KiB / 24576 bytes), and `phy_init` (`0xf000`, 4 KiB / 4096 bytes). Backups may contain credentials; never share or transplant them.

On macOS, select the matching `/dev/cu.*` device and disable automatic DTR/RTS toggling in your serial monitor to avoid unintended resets.

```sh
python3 -m esptool --chip esp32c6 -p PORT flash-id
python3 -m esptool --chip esp32c6 -p PORT read-mac
python3 -m esptool --chip esp32c6 -p PORT --after no-reset read-flash 0x8000 0x1000 c6-18-pt.bin
python3 -m esptool --chip esp32c6 -p PORT --after no-reset read-flash 0x9000 0x6000 c6-18-nvs.bin
python3 -m esptool --chip esp32c6 -p PORT --after no-reset read-flash 0xf000 0x1000 c6-18-phy.bin
```

核对发布页 SHA-256、板型与备份后再执行整片写入，将 `<version>` 换成所下载版本（例如 `v3.0.0-rc.6`）。
整片写入会覆盖 NVS，完成后需重新配网与绑定；本板为单槽 `factory` 布局，没有 OTA 双槽自动回退，回退需从上述备份或历史镜像恢复。

Verify the release SHA-256, board model, and backups first, replacing `<version>` with the downloaded tag (for example `v3.0.0-rc.6`). Full-chip flashing overwrites NVS; provision Wi-Fi and bind again.

Because this board uses a single `factory` app slot without dual-slot OTA rollback, restoring a previous build requires flashing your backup or prior image.

```sh
python3 -m esptool --chip esp32c6 -p PORT write-flash --verify 0x0 <version>_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin
```

上述连字符子命令适用于 esptool 5.x；esptool 4.x 请改用 `flash_id` / `read_mac` / `read_flash` / `write_flash`，并先运行 `python3 -m esptool --help` 核对本机帮助。
Hyphenated subcommands require esptool 5.x; on 4.x use `flash_id` / `read_mac` / `read_flash` / `write_flash`, and check local help with `python3 -m esptool --help`.
