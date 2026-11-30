# 剩余工作

按优先级排列。每项给出入口文件、建议做法和验收标准。实板验证清单见
`checklists/FLASH_AND_VERIFY.md`（如已拷贝到本目录）。

## P0 烧录前/首启必须确认

| # | 事项 | 入口 | 验收 |
|---|---|---|---|
| 1 | syscfg VM 41..44 是否可写 | `xiaotai_storage.c` | 保存→重启→读回一致；否则改 VM 配置表 |
| 2 | BLE 配网凭证 | `xiaotai_network.c: save_provisioned_credentials` | SDK 的 `wifi_get_mode_stored_info/cur_info` 是空桩，主机读不到 SSID。当前策略：模块自持配置，重启后 8 s 内自动联网；读不到凭证时不重启，直接用模块的连接继续绑定。实板确认「配网→重启→自动联网」不再二次进配网 |
| 3 | 启动顺序/日志 | `app/boot.c` | 看到 boot/OSAL/sdk ready/app start 四行 |
| 4 | 栈/堆是否够 | `xiaotai_app.c` 任务栈、`xiaotai_audio.c` | 首启不复位；记录 heap 最低水位 |
| 5 | 底板 GPIO | `xiaotai_board_io.c` | 按键/LED 按原理图生效 |

## P1 音频质量

| # | 事项 | 入口 | 建议 | 验收 |
|---|---|---|---|---|
| 1 | 真 AEC | `xiaotai_aec_byle.c: xt_aec_proc` | 接 `aec_init/aec_fill_in_data/aec_fill_ref_data/aec_output_read`，保留 20 ms 帧与 211 点延迟 | 双讲不啸叫，ERLE ≥15 dB |
| 2 | NS/AGC | `xiaotai_audio_ns.c`、`agc.c` | 接百里 ANS/AGC 库；先用 16k AI 路径验证 | 近讲不削波，远场可懂 |
| 3 | Opus 互通 | `xiaotai_audio.c` | 先做 1 帧编码→TiRTC→H5 解码对拍 | 与 H5/其他设备可懂 |
| 4 | 提示音/TTS | `xiaotai_onboard_audio.c` | 8k PCM 与媒体路径互斥 | 绑定 TTS 可听，无爆音 |

## P2 产品完整性

| # | 事项 | 入口 | 验收 |
|---|---|---|---|
| 1 | 单键映射 | `xiaotai_board_io.c` + `xiaotai_key_input.c` | 短按 primary、双击快捷呼叫、长按 PTT |
| 2 | LED/提示 | `xiaotai_board_io.c` + `xiaotai_headless_ui.c` | 配网/绑定/就绪/错误可区分 |
| 3 | console 命令 | `xiaotai_console.c` | `status/wifi-set/wifi-clear/ep-set/ep-show` 可用 |
| 4 | RSSI/heap 指标 | `xiaotai_metrics.c` | RSSI 非 -128；heap 有真实值 |
| 5 | 服务端地址可配 | `xiaotai_storage_save_endpoint` + console/BLE | 可切测试环境，无需重编 |
| 6 | DNS 可配 | `xiaotai_net_port.c` | 可改 DNS 或使用 DHCP DNS |

## P3 稳定性

| # | 事项 | 验收 |
|---|---|---|
| 1 | 对讲 + MQTT + HTTP ≥2 h | 零复位、无 pbuf 耗尽 |
| 2 | 断网/踢线/验证码过期各 20 次 | 全恢复 |
| 3 | 内存高水位 | 栈余量 ≥25%，heap 最低水位有记录 |
| 4 | 双 bank 余量 | 加功能前量 .fw，保持 <2712 K |

## P4 可选

| # | 事项 | 说明 |
|---|---|---|
| 1 | 唤醒预录 | 1 s 环形 PCM，唤醒时回放，避免首字丢失 |
| 2 | AP 门户 | 仅在拿到 BK7238 模组 AP/扫描协议后 |
| 3 | OTA/发布 | 接 Byle OTA、扩展 `tools/package_validation_firmware.py` |
| 4 | 唤醒词调优 | KWS 阈值/模型按实场噪声调整 |

## 不建议现在做

- 重写 HTTP 为异步 worker：当前按用户选择保留同步模型，先实测影响。
- 引入第二套音频框架：先完成 AEC/NS 接入再评估。
- 改 `product/` 层接口：平台差异应留在 `platforms/byle`。
