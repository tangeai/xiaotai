# 实现计划（已执行版）

目标：把 xiaotai 的完整产品逻辑落到百里 ACE86S（BR28 / pi32v2 / uC-OS-II），
复用百里只作为 SoC 平台（驱动、audio_way、Opus/AEC/重采样、Wi-Fi 模组 + 杰理
lwIP、OTA、构建系统），不启用它的云端 AI、TTS、UI、手机 App。

## 一、固定决策

| 决策 | 选择 | 原因 |
|---|---|---|
| 配网 | BLE（`lnWIFI_ble_net_mode`） | SDK 的 `wifi_enter_ap_mode`/`wifi_scan_req` 是空桩，AP 门户不可用 |
| 唤醒 | 复用 ACE86S KWS | 产物保留 SDK 唤醒引擎；xiaotai 只接管唤醒后的 AI 会话 |
| HTTP | 保持同步模型 | 与 BK7258 行为一致；控制任务慢请求最多阻塞 10 s（已加日志） |
| 网络栈 | 杰理 lwIP + BSD socket | TiRTC 和自研 MQTT/NTP 都基于 fd；禁止 select/poll |
| 音频 codec | A-law 软件表 + 标准 Opus（`lib_opus_byle.a`） | 避免文件 IO 版 Opus 与标准 API 冲突 |
| 视频/屏幕/触摸 | 不做 | 硬件不存在 |
| 服务端/绑定页 | 不改 | 沿用 `/services`、`/v1/device/*` 协议 |

## 二、分层与目录

```
product/                       纯业务：会话仲裁、联系人、房间、协议
platforms/common/              板级音频契约、重采样、h5 fanout
platforms/byle/                本平台适配（见 CODE-MAP）
boards/byle/ace86s-baseboard-v3/  板卡清单与引脚（引脚待补）
firmware/byle/br28/ace86s-xiaotai/ 构建入口、app/*.inc、build.sh
```

依赖方向只能是：`product → platforms/common → platforms/byle → boards → firmware`。
`product/` 不允许出现 SoC、RTOS、socket、TiRTC 调用。

## 三、阶段与状态

| 阶段 | 内容 | 状态 | 退出标准 |
|---|---|---|---|
| P-1 环境 | ASCII 路径别名、SDK 基线、构建复现 | 完成 | 一条命令出 .fw |
| P0 裁剪 | 关云端 AI/TTS/App，保留 KWS | 完成 | 无 JoyInside/AI 任务，KWS 可唤醒 |
| P1 接入 | schema、board.json、build.sh、测试 | 完成 | `--dry-run`/布局测试通过 |
| P2 基础 | OSAL、storage、time、log、metrics、console | 完成（部分桩） | 自检任务、凭证读写 |
| P3 网络 | net_port、BLE 配网、断线重连、DNS | 完成 | 配网→IP→DNS→TCP |
| P4 客户端 | HTTP、MQTT、NTP、绑定/重绑 | 完成 | 真实绑定、MQTT 常驻 |
| P5 音频 | ADC/DAC、AEC、G711、Opus、提示音 | 完成（AEC 直通） | 回环、对讲可听 |
| P6 TiRTC | 生命周期、媒体 worker、恢复、fanout | 完成 | 与既有设备双向对讲 |
| P7 产品 | 编排、按键、无屏 UI、KWS 闭环 | 完成（GPIO 桩） | 完整旅程 |
| P8 稳定 | 并发、内存、恢复、长跑 | 待实板 | 2 h 零复位、指标达标 |

## 四、接口冻结

以下头文件签名从 Beken 平台复制后未改，byle 只做实现：

- `xiaotai_network.h`
- `xiaotai_platform_client.h`
- `xiaotai_audio.h`
- `xiaotai_ui.h`
- `xiaotai_board_audio.h`
- `xiaotai_storage.h`
- `xiaotai_time.h`
- `xiaotai_button.h`
- `xiaotai_metrics.h`
- `xiaotai_console.h`
- `xiaotai_tirtc.h`
- `xiaotai_tirtc_recovery.h`

新增的 byle 专用头：

- `xiaotai_net_port.h`：lwIP 语义收口（int-ms 超时、连接超时、单 fd 探测）。
- `byle_osal.h`：Beken `rtos_*` 同名实现。
- `byle_compat.h`：类型/错误码/内存/随机数别名。
- `xiaotai_wake.h`：KWS 唤醒桥。

改接口必须先同步 Beken/ESP 并补主机测试，禁止只改 byle。

## 五、网络硬约束

1. 禁止 `select/poll/lwip_select/lwip_poll`；等待只用阻塞 `recv` 或
   `xiaotai_net_wait_readable`。
2. `SO_RCVTIMEO/SO_SNDTIMEO` 只传 `int` 毫秒，禁止 `struct timeval`。
3. 一条 socket 一个任务一个阻塞点；fd 上限 55。
4. DNS 由平台 `dns_setserver`；`getaddrinfo` 失败要重试。
5. `SO_KEEPALIVE` 无效；用 MQTT PINGREQ、`TCP_KEEPALIVE`、GWKA 三件套。

## 六、预算

| 资源 | 值 | 备注 |
|---|---|---|
| 双 bank 代码 | 2696 K / 2712 K | 余量约 108 KB，加功能前先量 .fw |
| lwIP pbuf 池 | 约 147 KB 静态 | 120 × 约 1.25 KB |
| TiRTC 线程 | 2 × 32 KB + taskq 8 KB | 连接线程已共享 |
| 音频线程 | Opus 采集/播放各 40 KB | 沿用 Beken 预算，实板可下调 |
| 控制/监督 | 12 KB / 32 KB | 沿用 Beken |
| TTS 缓冲 | 96 KB（已从 320 KB 下调） | 无 PSRAM |
| TiRTC 发送缓冲 | 32 KB（已从 128 KB 下调） | `max_connections=2` |

## 七、风险

| 风险 | 缓解 |
|---|---|
| 无 PSRAM，栈/缓冲挤压 | 已下调大缓冲；P8 实测 heap 高水位 |
| BLE 凭证读取失败 | 实板确认 `wifi_get_mode_stored_info/cur_info`；失败改私有帧 |
| syscfg VM ID 未声明 | 确认 41..44 可用，必要时改 VM 配置表 |
| AEC 直通导致啸叫 | P5 接百里 AEC 库 |
| 按键/LED 引脚未知 | 补原理图后改 `xiaotai_board_io.c` |
| 双 bank 余量小 | 裁资源或评估分区 |
