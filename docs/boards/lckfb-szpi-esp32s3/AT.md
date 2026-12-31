# 立创·实战派 ESP32-S3 3.0 AT

[中文指南](README.md) · [English guide](README.en.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

115200 8N1。等待控制台就绪，一行一条，先发 `AT+HELP`，不需要 `starter>` 前缀。
本文仅适用 3.0 共享工程（`lckfb-szpi-esp32s3`），不含 2.x 旧命令。
以下按用法列出 49 个示例，不是固定的注册数量；以当前固件帮助为准，尖括号替换为实参。
先用首行查询。其余命令可能触发真实呼叫、传输音视频、修改状态或重启，切勿整表粘贴。日志和邀请码不要公开。

115200 8N1. Wait until the console is ready, then send one line at a time starting with `AT+HELP` (no `starter>` prompt).
This reference applies only to the 3.0 shared build (`lckfb-szpi-esp32s3`) and excludes 2.x legacy commands.

These are 49 usage examples, not a guaranteed command count. Check the running build and replace placeholders.

Start with the first row. Other rows can initiate real calls, stream media, change state or reboot.
Do not paste the table or publish logs or invitation codes.

| 场景 / Task | 命令 / Commands |
| --- | --- |
| 状态 / Status | `AT+HELP` · `AT+VERSION` · `AT+STATE` · `AT+STATUS` · `AT+MEM` · `AT+LOG` · `AT+NET` · `AT+UI` · `AT+UI ACTIONS` · `AT+UI PERF` · `AT+AI` · `AT+CALL` · `AT+BIND` · `AT+ROOM` · `AT+VIEW` |
| 界面 / Input | `AT+UI SLEEP` · `AT+UI REDRAW` · `AT+UI TAP <x> <y>` · `AT+UI SWIPE <x> <y> <x2> <y2> <ms>` · `AT+UI POINTER <x> <y> <0\|1>` |
| 绑定 / Binding | `AT+BIND CONFIRM`（仅限本机确认 / on-device only） · `AT+BIND RETRY` · `AT+BIND CANCEL` |
| 对话与查看 / AI and viewing | `AT+AI START` · `AT+AI SUBMIT` · `AT+AI STOP` · `AT+VIEW OPEN` · `AT+VIEW CLOSE` |
| 通话 / Calls | `AT+CALL WECHAT AUDIO` · `AT+CALL WECHAT VIDEO` · `AT+CALL INDEX <n>` · `AT+CALL FIND <id>` · `AT+CALL DIAL <id>` · `AT+CALL VIDEO <id>` · `AT+CALL SENDONLY <id>` · `AT+CALL SENDRECV <id>` · `AT+CALL ANSWER` · `AT+CALL REJECT` · `AT+CALL HANGUP` |
| 对讲 / Room | `AT+ROOM REFRESH` · `AT+ROOM START` · `AT+ROOM JOIN <code>,<pin>` · `AT+ROOM TALK` · `AT+ROOM LISTEN` · `AT+ROOM LEAVE` |
| 日志与重启 / Logging and restart | `AT+LOG FOLLOW 0` · `AT+LOG FOLLOW 1` · `AT+LOGLEVEL APP <0..4>` · `AT+RESTART` |

按安全策略，从外部串口执行 `AT+BIND CONFIRM` 会返回 `ERROR: NOT_ALLOWED`。请在设备上确认绑定。
排查显示与触摸时，用 `AT+UI` 查当前页面与分辨率，用 `AT+UI PERF` 查刷新耗时及 `+UI-TOUCH`（含 `failed_reads`、`stack_free`）。

For security, `AT+BIND CONFIRM` over an external serial connection returns `ERROR: NOT_ALLOWED`. Confirm binding on the device.
For display/touch diagnostics, run `AT+UI` and `AT+UI PERF`, and inspect `+UI-TOUCH` (`failed_reads`, `stack_free`).

## USB

USB `0x303a:0x1001` 为 ESP32-S3 原生 USB Serial/JTAG，不是唯一板号。多板同连时先拔插确认端口并用
`esptool read-mac` 核对芯片 MAC。本板为 **Octal PSRAM + PCA9557**，切勿混刷 M5Stack CoreS3-Lite
（Quad PSRAM + AW9523）镜像。

USB `0x303a:0x1001` is ESP32-S3 native USB Serial/JTAG and is not a unique board ID. Unplug/replug to identify the port
and verify the chip MAC with `esptool read-mac`. This board uses **Octal PSRAM + PCA9557**; never cross-flash
M5Stack CoreS3-Lite (Quad PSRAM + AW9523) images.

以下示例适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `read_mac`、`read_flash`、`write_flash`）。
将 `PORT` 换成核对过的串口并关闭串口监视器。仅在确认原机为 `legacy-dual-ota` 布局且偏移与大小一致时使用下列备份参数；其他布局请按读回的分区表调整。

在仓外私有目录使用新文件名，确认分区表（`0x8000`，4 KiB / 4096 字节）、NVS（`0x9000`，24 KiB / 24576 字节）与
`otadata`（`0x10000`，8 KiB / 8192 字节）备份成功后再写入。备份可能含凭据，不上传、不跨板恢复。
macOS 请使用 `/dev/cu.*` 并在终端工具中关闭自动切换 DTR/RTS，避免打开串口时触发复位。

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `read-mac`, `read-flash`, and `write-flash` with `read_mac`, `read_flash`, and `write_flash`).
Replace `PORT` with the verified serial port and close all serial monitors.

Check the **installed** partition table first and use the offsets below **only** when the board matches the `legacy-dual-ota` layout; otherwise adjust to the readback table.

Save fresh private backup files outside the repository and verify each size before flashing:
partition table (`0x8000`, 4 KiB / 4096 bytes), NVS (`0x9000`, 24 KiB / 24576 bytes), and
`otadata` (`0x10000`, 8 KiB / 8192 bytes). Never share or transplant backups.

On macOS select the matching `/dev/cu.*` device and disable automatic DTR/RTS toggling in your serial monitor to avoid resets.

```sh
python3 -m esptool --chip esp32s3 -p PORT read-mac
python3 -m esptool --chip esp32s3 -p PORT --after no-reset read-flash 0x8000 0x1000 szpi-pt.bin
python3 -m esptool --chip esp32s3 -p PORT --after no-reset read-flash 0x9000 0x6000 szpi-nvs.bin
python3 -m esptool --chip esp32s3 -p PORT --after no-reset read-flash 0x10000 0x2000 szpi-otadata.bin
```

核对发布页 SHA-256、板型与备份后再执行整片写入，将 `<version>` 换成所下载版本（例如 `v3.0.0-rc.6`）。
整片写入会覆盖 NVS，完成后需重新配网与绑定。

Verify the release SHA-256, board model and backups first, replacing `<version>` with the downloaded tag
(for example `v3.0.0-rc.6`). Full-chip flashing overwrites NVS; provision Wi-Fi and bind again.

```sh
python3 -m esptool --chip esp32s3 -p PORT write-flash --verify 0x0 <version>_lckfb-szpi-esp32s3_merged.bin
```

上述连字符子命令适用于 esptool 5.x；esptool 4.x 请改用 `read_mac` / `read_flash` / `write_flash`，并先运行 `python3 -m esptool --help` 核对本机帮助。
Hyphenated subcommands require esptool 5.x; on 4.x use `read_mac` / `read_flash` / `write_flash`, and check local help with `python3 -m esptool --help`.
