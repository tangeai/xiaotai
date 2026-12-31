# CoreS3-Lite 3.0 AT

115200 8N1。等待控制台就绪，一行一条，先发 `AT+HELP`，不需要 `starter>` 前缀。
以下按用法列出 49 个示例，不是固定的注册数量。以当前固件帮助为准；尖括号替换为实参。
先用首行查询。其余命令可能触发真实呼叫、传输音视频、修改状态或重启，切勿整表粘贴。日志和邀请码不要公开。

115200 8N1. Once the console is ready, send one line at a time, starting with `AT+HELP`.
These are 49 examples, not a guaranteed command count. Check the running build and replace placeholders.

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

For security, `AT+BIND CONFIRM` over an external serial connection returns `ERROR: NOT_ALLOWED`. Confirm binding on the device.

## USB

以下为 [esptool 4.8.1](https://github.com/espressif/esptool/blob/v4.8.1/esptool/__init__.py) 示例。
将 PORT 换成核对过的串口，关闭监视器。先核实**原机**分区表；只有原布局也是
`legacy-dual-ota` 且地址与大小一致时才用下列备份参数。其他布局按原表调整。

在仓外私有目录使用新文件名，确认分区表（`0x8000`，4 KiB / 4096 字节）、NVS（`0x9000`，
24 KiB / 24576 字节）与 `otadata`（`0x10000`，8 KiB / 8192 字节）备份成功后再写入。
备份可能含凭据，不上传、不跨板恢复。macOS 用 `/dev/cu.*` 并关闭终端自动切换 DTR/RTS。

Example for esptool 4.8.1. Replace PORT and close monitors. Check the **installed** partition table first.
Only use these offsets for a matching `legacy-dual-ota` layout; otherwise adjust to the original table.

Save fresh private files outside the repository and verify each backup size before writing:
partition table (`0x8000`, 4 KiB / 4096 bytes), NVS (`0x9000`, 24 KiB / 24576 bytes), and
`otadata` (`0x10000`, 8 KiB / 8192 bytes). Never share or transplant backups.

On macOS select the matching `/dev/cu.*` and disable automatic DTR/RTS toggling in the monitor to avoid resets.

```sh
python -m esptool --chip esp32s3 --port PORT read_flash 0x8000 0x1000 cores3-pt.bin
python -m esptool --chip esp32s3 --port PORT read_flash 0x9000 0x6000 cores3-nvs.bin
python -m esptool --chip esp32s3 --port PORT read_flash 0x10000 0x2000 cores3-otadata.bin
```

核对发布页 SHA-256、板型和备份后才写完整包，将 `<version>` 换成所下载版本（如 `v3.0.0-rc.4`）。会覆盖 NVS，需重新配网绑定。

Check the release SHA-256, board and backup first, replacing `<version>` with the downloaded tag (for example `v3.0.0-rc.4`). This full write overwrites NVS; provision and bind again.

```sh
python -m esptool --chip esp32s3 --port PORT write_flash --verify 0x0 <version>_m5stack-cores3-lite_merged.bin
```

不同版本参数可能不同，先查本机帮助。Check local help for other esptool versions.
