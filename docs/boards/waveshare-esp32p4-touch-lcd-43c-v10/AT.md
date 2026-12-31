# 微雪 P4 4.3 寸 3.0 AT 串口速查 / Serial quick reference

[中文指南](README.md) · [English guide](README.en.md)

使用 USB TO UART，115200 8N1。等 `xiaotai_app` 控制台就绪后，一行一条，先发 `AT+HELP`。
下表只列查询命令。可用命令以当前固件帮助为准；分享日志前请隐去网络和设备信息。

Use USB TO UART at 115200 8N1. Wait for the `xiaotai_app` console, then send one command
per line. Start with `AT+HELP` to check availability. Redact network and device details before sharing logs.

| 命令 / Command | 核对内容 / What to check |
| --- | --- |
| `AT+HELP` | 当前固件支持的命令 / Available commands |
| `AT+VERSION` | 板卡 ID、版本与构建信息 / Board ID, version and build |
| `AT+STATE` | 当前应用与活动 / Current app and activity |
| `AT+STATUS` | 模块状态 / Module status |
| `AT+MEM` | 可用内存与历史最低余量 / Free memory and low-water marks |
| `AT+NET` | 当前联网状态 / Network state |
| `AT+COMPANION` | 缓存的 C6 信息 / Cached C6 information |
| `AT+COMPANION LIVE` | 实时读取 C6，核对 `project=xiaotai_c6_cp` / Query the running C6 project |
| `AT+NET DIAG` | 连接、地址获取和断线统计 / Connection, address and loss counters |
