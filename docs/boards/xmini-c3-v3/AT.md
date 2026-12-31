# Xmini-C3 V3 3.0 AT

[中文指南](README.md) · [English guide](README.en.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md) · [Serial commands (EN)](../../development/SERIAL_COMMANDS.en.md)

115200 8N1。等待串口日志出现控制台就绪后，一行一条发送，先发 `AT+HELP`，不需要 `starter>` 前缀。
本文仅适用 3.0 共享工程（`xmini-c3-v3`），不含 2.x 旧命令。以下按用法列出常用示例，不是固定的注册数量；实际命令集以运行中固件 `AT+HELP` 输出为准，尖括号替换为实参。
先用首行查询。其余命令可能发起真实呼叫、修改状态或重启，切勿整表粘贴；日志、十六进制配网参数和邀请码不要公开。

115200 8N1. Wait until the interactive console is ready, then send one line at a time starting with `AT+HELP` (no `starter>` prompt). This reference applies only to the 3.0 shared build (`xmini-c3-v3`) and excludes 2.x legacy commands.

These are usage examples, not a guaranteed command count. Check `AT+HELP` on the running build and replace placeholders.

Start with the first row. Other rows can initiate real calls, change state, or reboot. Do not paste the whole table or publish logs, hex Wi-Fi credentials, or invitation codes.

| 场景 / Task | 命令 / Commands |
| --- | --- |
| 状态与内存 / Status and memory | `AT+HELP` · `AT+CLI` · `AT+VERSION` · `AT+STATE` · `AT+STATUS` · `AT+MEM` · `AT+LOG` · `AT+LOG TOPICS` · `AT+LOG STATS` · `AT+NET` · `AT+BIND` · `AT+AI` · `AT+CALL` · `AT+ROOM` |
| 配网与网络 / Network and provisioning | `AT+NET WIFI <ssid-hex> <password-hex\|->` · `AT+NET STORE <ssid-hex> <password-hex\|->` · `AT+NET RETRY` · `AT+NET DISCONNECT` · `AT+NET SCAN` · `AT+NET LIST` · `AT+NET DIAG` · `AT+NET PROBE` |
| 绑定 / Binding | `AT+BIND`（外部串口仅支持查询 / query-only over external serial）；`AT+BIND CONFIRM` · `AT+BIND RETRY` · `AT+BIND CANCEL`（三条均仅限本机触发 / all three on-device only） |
| 对话 / AI | `AT+AI START` · `AT+AI SUBMIT` · `AT+AI STOP` |
| 通话 / Calls | `AT+CALL WECHAT AUDIO` · `AT+CALL INDEX <n>` · `AT+CALL FIND <id>` · `AT+CALL DIAL <id>` · `AT+CALL ANSWER` · `AT+CALL REJECT` · `AT+CALL HANGUP` |
| 对讲 / Room | `AT+ROOM REFRESH` · `AT+ROOM START` · `AT+ROOM JOIN <code>,<pin>` · `AT+ROOM TALK` · `AT+ROOM LISTEN` · `AT+ROOM LEAVE` |
| 日志与重启 / Logging and restart | `AT+LOG FOLLOW 0` · `AT+LOG FOLLOW 1` · `AT+LOGLEVEL` · `AT+LOGLEVEL APP <0..4>` · `AT+RESTART` |

- 按安全策略，`AT+BIND` 仅支持外部串口查询；`AT+BIND CONFIRM`、`AT+BIND RETRY`、`AT+BIND CANCEL` 三条均仅限本机触发，经外部串口执行一律返回 `ERROR: NOT_ALLOWED`，请在设备上操作。
- 本板为 T1 单色 OLED 状态屏（`status_panel`，未编入 LVGL `xiaotai_ui_core`）、无协处理器、无摄像头，因此不注册 AT+UI、AT+UI PERF、AT+COMPANION，也不存在仅限桌面样例的 AT+HAL；视频呼叫参数不适用于本板。
- 当前 3.0 候选版使用官方 TiRTC 2.6.3 Mini 库时，ESP32-C3（无 PSRAM）因内部连续堆不足会跳过语音测试，`AT+AI START` / 语音通话在当前 3.0 候选版中不可正常建立会话。

- For security, `AT+BIND` is query-only over external serial; `AT+BIND CONFIRM`, `AT+BIND RETRY`, and `AT+BIND CANCEL` are all on-device only and return `ERROR: NOT_ALLOWED` over an external serial connection.
- This board is a T1 monochrome OLED target (`status_panel`, without LVGL `xiaotai_ui_core`), with no coprocessor and no camera. It does not register AT+UI, AT+UI PERF, AT+COMPANION, or desktop-only AT+HAL, and video call options do not apply.
- On current 3.0 release candidates with official TiRTC 2.6.3 Mini, ESP32-C3 (no PSRAM) skips voice tests due to insufficient contiguous internal RAM; `AT+AI START` and voice calls cannot establish a normal session on current 3.0 candidates.

## USB

本板通过 ESP32-C3 原生 USB Serial/JTAG 接口通信，该 USB 标识不是唯一板号。多板同连时请先插拔确认端口，并用 `esptool` 核对芯片 MAC。请确认主板为 **Xmini-C3 V3 接线**（SSD1306 + ES8311 + 功放 GPIO10），切勿与早期接线或其他 ESP32-C3/C6/S3 镜像混刷。

This board uses ESP32-C3 native USB Serial/JTAG, which is not a unique board ID. When multiple boards are connected, unplug/replug to confirm the port and verify the chip MAC with `esptool`.

Confirm the hardware is **Xmini-C3 V3 wiring** (SSD1306 + ES8311 + PA on GPIO10); never cross-flash early wiring or other ESP32-C3/C6/S3 images.

以下示例适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `read_mac`、`read_flash`、`write_flash`）。将 `PORT` 换成核对过的串口并关闭串口监视器。

先读回并核对**原机**分区表；只有原布局与 [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c3/partitions.csv) 的单槽布局一致（`nvs` `0x9000`/`0x4000`、`phy_init` `0xf000`/`0x1000`、`factory` `0x10000`/`0xff0000`，**无 `otadata`**）时才使用下列偏移；其他布局请按读回分区表调整。

在仓外私有目录使用新文件名，确认分区表（`0x8000`，4 KiB / 4096 字节）、NVS（`0x9000`，16 KiB / 16384 字节）与 `phy_init`（`0xf000`，4 KiB / 4096 字节）备份成功后再写入。备份可能含 Wi-Fi 与绑定凭据，不上传、不跨板恢复。

macOS 请使用 `/dev/cu.*` 并在串口工具中关闭自动切换 DTR/RTS，避免打开串口时触发复位。

The commands below target **esptool 5.x** (on **esptool 4.x**, use `read_mac`, `read_flash`, and `write_flash`). Replace `PORT` with the verified serial port and close all serial monitors.

Read back and check the **installed** partition table first. Use the offsets below **only** when the board matches [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c3/partitions.csv).

That layout puts `nvs` at `0x9000` (`0x4000`), `phy_init` at `0xf000` (`0x1000`), and `factory` at `0x10000` (`0xff0000`), with **no `otadata`**. Adjust offsets if the readback table differs.

Save fresh private backup files outside the repository and verify each size before flashing: partition table (`0x8000`, 4 KiB), NVS (`0x9000`, 16 KiB), and `phy_init` (`0xf000`, 4 KiB). Backups may contain credentials; never share or transplant them.

On macOS, select `/dev/cu.*` and disable automatic DTR/RTS toggling in your serial monitor to avoid unintended resets.

```sh
python3 -m esptool --chip esp32c3 -p PORT read-mac
python3 -m esptool --chip esp32c3 -p PORT --after no-reset read-flash 0x8000 0x1000 xmini-c3-pt.bin
python3 -m esptool --chip esp32c3 -p PORT --after no-reset read-flash 0x9000 0x4000 xmini-c3-nvs.bin
python3 -m esptool --chip esp32c3 -p PORT --after no-reset read-flash 0xf000 0x1000 xmini-c3-phy.bin
```

核对发布页 SHA-256、板型与备份后再执行整片写入，将 `<version>` 换成所下载版本（例如 `v3.0.0-rc.6`）。
整片写入会覆盖 NVS，完成后需重新配网与绑定；本板为单槽 `factory` 布局，没有 OTA 双槽自动回退，回退需从上述备份或历史镜像恢复。

Verify the release SHA-256, board model, and backups first, replacing `<version>` with the downloaded tag (for example `v3.0.0-rc.6`). Full-chip flashing overwrites NVS; provision Wi-Fi and bind again.

Because this board uses a single `factory` app slot without dual-slot OTA rollback, restoring a previous build requires flashing your backup or prior image.

```sh
python3 -m esptool --chip esp32c3 -p PORT write-flash --verify 0x0 <version>_xmini-c3-v3_merged.bin
```

上述连字符子命令适用于 esptool 5.x；esptool 4.x 请改用 `read_mac` / `read_flash` / `write_flash`，并先运行 `python3 -m esptool --help` 核对本机帮助。
Hyphenated subcommands require esptool 5.x; on 4.x use `read_mac` / `read_flash` / `write_flash`, and check local help with `python3 -m esptool --help`.
