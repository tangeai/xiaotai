# 乐鑫 ESP-Mosaico（ESP32-S31）3.0 AT

[中文指南](README.md) · [English guide](README.en.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

应用运行后通过板载 USB 2.0 OTG 口提供 TinyUSB CDC-ACM 控制台（设备名 `XiaoTai Mosaico`，自定义 PID `0x4001`），
波特率 115200 8N1；早期开机引导日志另经右侧模块排针 UART0（GPIO58/59）输出。
等待控制台就绪后一行一条，先发 `AT+HELP`，不需要 `starter>` 前缀。
本文仅适用 3.0 共享工程（`espressif-esp-mosaico-v3`）。

以下按用法列出常用示例，不是固定的注册数量；以当前固件帮助为准，尖括号替换为实参。
先用首行查询。其余命令可能触发真实呼叫、传输音频、修改状态或重启，切勿整表粘贴。日志和邀请码不要公开。

After boot, the board exposes a TinyUSB CDC-ACM console on its USB 2.0 OTG port (`XiaoTai Mosaico`, custom PID `0x4001`) at 115200 8N1; early boot logs also appear on UART0 (GPIO58/59).

Wait until the console is ready, then send one line at a time starting with `AT+HELP` (no `starter>` prompt).
This reference applies only to the 3.0 shared build (`espressif-esp-mosaico-v3`).

These are usage examples, not a guaranteed command count. Check the running build and replace placeholders.
Start with the first row. Other rows can initiate real calls, stream audio, change state or reboot.
Do not paste the table or publish logs or invitation codes.

| 场景 / Task | 命令 / Commands |
| --- | --- |
| 状态与网络 / Status & network | `AT+HELP` · `AT+VERSION` · `AT+STATE` · `AT+STATUS` · `AT+MEM` · `AT+LOG` · `AT+NET` · `AT+NET DIAG` · `AT+UI` · `AT+UI ACTIONS` · `AT+UI PERF` · `AT+AI` · `AT+CALL` · `AT+BIND` · `AT+ROOM` · `AT+VIEW` |
| 界面 / Input | `AT+UI SLEEP` · `AT+UI REDRAW` · `AT+UI TAP <x> <y>` · `AT+UI SWIPE <x> <y> <x2> <y2> <ms>` · `AT+UI POINTER <x> <y> <0\|1>` |
| 绑定 / Binding | `AT+BIND CONFIRM`（仅限本机确认 / on-device only） · `AT+BIND RETRY` · `AT+BIND CANCEL` |
| 对话 / AI | `AT+AI START` · `AT+AI SUBMIT` · `AT+AI STOP` |
| 通话 / Calls | `AT+CALL WECHAT AUDIO` · `AT+CALL INDEX <n>` · `AT+CALL FIND <id>` · `AT+CALL DIAL <id>` · `AT+CALL ANSWER` · `AT+CALL REJECT` · `AT+CALL HANGUP` |
| 对讲 / Room | `AT+ROOM REFRESH` · `AT+ROOM START` · `AT+ROOM JOIN <code>,<pin>` · `AT+ROOM TALK` · `AT+ROOM LISTEN` · `AT+ROOM LEAVE` |
| 日志与重启 / Logging and restart | `AT+LOG FOLLOW 0` · `AT+LOG FOLLOW 1` · `AT+LOGLEVEL APP <0..4>` · `AT+RESTART` |

按安全策略，从外部串口执行 `AT+BIND CONFIRM` 会返回 `ERROR: NOT_ALLOWED`，请在设备屏幕上确认绑定。
本板使用 ESP32-S31 芯片原生 Wi-Fi（无外部无线协处理器），因此不注册 `AT+COMPANION`；
默认构建未开启串口配网（`CONFIG_XIAOTAI_NET_PROVISION_SERIAL` 关闭），不注册 `AT+NET WIFI` / `AT+NET STORE`。

本板没有摄像头，语音通话与 AI 语音正常可用，不提供本地摄像头推流（`AT+VIEW OPEN` 与视频呼叫无本地采集源）。
排查 480×480 方屏与 CST9217/CST9220 触摸时，发 `AT+UI` 核对分辨率与主题（`lcd480-square`），
发 `AT+UI PERF` 查刷新耗时及 `+UI-TOUCH`（含 `failed_reads`、`stack_free`）。

For security, `AT+BIND CONFIRM` over an external serial connection returns `ERROR: NOT_ALLOWED`; confirm binding on the screen.

This board uses native ESP32-S31 Wi-Fi (no wireless coprocessor), so `AT+COMPANION` is not registered.
Serial Wi-Fi provisioning (`CONFIG_XIAOTAI_NET_PROVISION_SERIAL`) is disabled by default, so `AT+NET WIFI` and `AT+NET STORE` are not registered.

This board has no camera; voice calls and AI chat work, while local video commands (`AT+VIEW OPEN` / video calls) have no local camera source.
For 480x480 display and CST9217/CST9220 touch diagnostics, run `AT+UI` (`lcd480-square`) and `AT+UI PERF`, and inspect `+UI-TOUCH` (`failed_reads`, `stack_free`).

## USB

> **安全红线：绝对禁止全片擦除（`erase-flash` / `erase_flash`）或从 `0x0` 写入！**
> `0x0`–`0x20FFFF` 为出厂系统保护区，存放引导程序（`0x2000`）、分区表（`0x8000`）、`otadata`（`0x9000`）、
> `phy_init`（`0xb000`）、`sysmeta`（`0xc000`）、`vibe_mode` 恢复系统（`0x20000`）、`coredump`（`0x1e0000`）与共享 `nvs`（`0x200000`）。
> 小钛只能写入 `main_app` 应用槽（`0x210000`）。

> **Critical safety warning: NEVER run full-chip erase (`erase-flash` / `erase_flash`) or write at `0x0`!**
> `0x0`–`0x20FFFF` is the protected factory area holding the bootloader (`0x2000`), partition table (`0x8000`),
> `otadata` (`0x9000`), `phy_init` (`0xb000`), `sysmeta` (`0xc000`), `vibe_mode` recovery (`0x20000`),
> `coredump` (`0x1e0000`), and shared `nvs` (`0x200000`). Flash XiaoTai ONLY to `main_app` at `0x210000`.

进入 ROM 下载模式的方法：按住 **BOOT** 键再上电；或在出厂系统 / 小钛运行态下经 USB CDC 发送 RTS/DTR 下载序列。
连接 ROM 下载口执行命令时必须使用 `--before no-reset` 和 `--no-stub`，避免 `default-reset` 重启回出厂系统导致串口切换。
烧录完成后用 `--after watchdog-reset` 重启启动应用。

To enter ROM download mode, hold **BOOT** while powering on, or send the RTS/DTR download sequence over the running USB CDC port.

Always pass `--before no-reset` and `--no-stub` on the ROM port so `default-reset` does not reboot back into the factory system.
Use `--after watchdog-reset` after flashing the application.

以下示例适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `read_mac`、`read_flash`、`write_flash`）。
将 `PORT` 换成核对过的下载模式串口并关闭串口监视器。备份保存到仓外私有目录，不要上传或跨板恢复。
macOS 请选用对应的 `/dev/cu.*` 设备并在终端中关闭自动切换 DTR/RTS。

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `read-mac`, `read-flash`, and `write-flash` with `read_mac`, `read_flash`, and `write_flash`).

Replace `PORT` with the verified ROM download port and close all serial monitors. Save backups outside the repository and never share or transplant them.
On macOS, select `/dev/cu.*` and disable automatic DTR/RTS toggling in your terminal tool.

```sh
# 1. 核对芯片 MAC，读回分区表（0x8000，0xc00）并备份共享 NVS（0x200000，64 KiB）
python3 -m esptool --chip esp32s31 -p PORT --before no-reset --after no-reset --no-stub read-mac
python3 -m esptool --chip esp32s31 -p PORT --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 mosaico-pt.bin
python3 -m esptool --chip esp32s31 -p PORT --before no-reset --after no-reset --no-stub read-flash 0x200000 0x10000 mosaico-nvs.bin
```

确认板上分区表中 `main_app`（`ota_0`）位于 `0x210000` 且容量足以容纳镜像、不与后续 `assets` 重叠后，
校验发布页 SHA-256，仅写入 `0x210000`（将 `<version>` 换为下载版本，例如 `v3.0.0-rc.6`）：

After verifying that `main_app` (`ota_0`) starts at `0x210000` with enough capacity before any following `assets` partition,
verify the release SHA-256 and write ONLY at `0x210000` (replace `<version>`, e.g. `v3.0.0-rc.6`):

```sh
# 2. 仅写入 main_app（0x210000），严禁写入 0x0
python3 -m esptool --chip esp32s31 -p PORT --before no-reset --after watchdog-reset --no-stub write-flash --verify 0x210000 <version>_espressif-esp-mosaico-v3_app.bin
```

上述连字符子命令适用于 esptool 5.x；esptool 4.x 请改用 `read_mac` / `read_flash` / `write_flash`，并先运行 `python3 -m esptool --help` 核对本机帮助。
Hyphenated subcommands require esptool 5.x; on 4.x use `read_mac` / `read_flash` / `write_flash`, and check local help with `python3 -m esptool --help`.
