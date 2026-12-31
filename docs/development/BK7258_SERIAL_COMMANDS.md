# BK7258 串口命令

[中文](BK7258_SERIAL_COMMANDS.md) · [English](BK7258_SERIAL_COMMANDS.en.md)

立创与觅感 BK7258 的 3.0 共享工程启用控制台后，用 115200 8N1 连接通信核（CP）串口。先输入 `ap_cmd xt AT+HELP`，等 `+HELP:` 和 `OK`。`ap_cmd` 转到应用核（AP），`xt` 与 `xiaotai` 是等价入口。

也可发 `ap_cmd xiaotai AT+HELP`。确认列出后再用 `ap_cmd xt AT+VERSION` 查板卡和版本，`ap_cmd xt AT+NET` 查联网。若只看到 CP 帮助，检查两层前缀和当前固件。详见[串口手册](SERIAL_COMMANDS.md)。

## OTA

3.0 没有 `ota-check` 或 `ota-status` 兼容别名。仅当 2.x 旧固件帮助明确列出时，才可用 `ap_cmd ota-status` 查询。`ap_cmd ota-check` 可能触发在线升级和重启，需先确认允许升级、设备空闲、联网且已绑定。

旧版重启会清空本次升级结果。保持供电，待重启后用旧版 `ap_cmd version` 核对运行版本和构建号。
