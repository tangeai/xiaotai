# 小钛 × 百里 ACE86S（BR28）平台适配计划稿 v1.1

> 状态：**实施中**——首版全量固件已编译产出（2026-11-30，见
> [`byle-baseline.md`](byle-baseline.md)），待用户实板烧录验证。· 2026-11-28 起稿
> 前提假设已不成立：**TiRTC 的 BR28/pi32v2 库已重建并跑通 TiRtcInit/Start**
> （接口依赖见 §3，已按实测填实）。网络适配的专项调研见
> [`byle-lwip-network-port.md`](byle-lwip-network-port.md)——本文 §2.1 与 §6 阶段 3
> 的网络结论以该文为准。
> 设计原则：**依赖百里 SDK 提供的组件优先**（lwip/mbedTLS/Opus/AEC 均为 pi32v2 OnChip 优化版，
> 有硬件加速红利），小钛侧只写"接口适配"，不把第三方库搬进 BR28
> 参照范本：`platforms/beken/`（同为"非 FreeRTOS SoC + 预编译 TiRTC 库"的完整先例）

---

## 1. 目标与不做什么

**目标**：让小钛产品层（H5 对讲 / AI 语音 / 呼叫）跑在 ACE86S 模组 + 底板 V3 上，
复用小钛全部 product/ 公共逻辑与板卡接口抽象。

**明确不做**（阶段外）：
- 不移植 video/camera（BR28 无 CSI，H5 视频对讲降级为纯音频 variant）
- 不替换百里 KWS/提示音生态（与 xiaotai 唤醒流程二选一由 variant 决定）
- 不动 ESP32-S3/P4/BK7258 既有工程

**板卡事实**（ACE86S 模组 + 底板 V3，决定 variant 与适配面）：

| 项 | 事实 | 对 xiaotai 的影响 |
|---|---|---|
| 屏幕/触摸 | 无 | `headless-key` + `layout_profile: none`；UI 适配器走 `xiaotai_headless_ui.c` |
| 摄像头 | 无 | 不建 `xiaotai_video.c`；H5 只订阅音频 |
| 麦克风 | 单麦（ADC MIC_0 差分） | `XIAOTAI_CAPTURE_MONO_MIC`；AEC 参考信号只能取播放回流 |
| 扬声器 | 单喇叭（DAC H1 + PA） | 单声道播放；音量走百里数字音量 + MUTE 脚 |
| 按键 | 1 个 | 短按 primary / 双击快捷呼叫 / 长按 PTT（配网用语音指令，避免与 PTT 冲突）|
| 配网 | BLE AA55（百里既有链路） | `xiaotai_network.c` 重写；不是 xiaotai 的 AP 门户 |

## 2. 资源盘点：百里 SDK 提供的"直接可用"组件

> 原则：**能用百里预编译库就不用小钛带的**。标 ★ 的是相对 ESP32 方案的
> 硬件加速/优化红利点。

### 2.1 网络栈（TiRTC 的传输底座）

| 组件 | 百里提供物 | 形态 | 小钛对接方式 |
|---|---|---|---|
| TCP/IP | **lwip 2.1.3**（lwip_2_1_3_byle.a + lwip_port.a）| 预编译 .a | 经 BSD socket（`lwip_*`）给 TiRTC 与 xiaotai；**禁用 select/poll**（见网络调研文）|
| TLS | **mbedTLS 2.26.1**（完整源码，net_app/net/mbedtls_2_26_1）| 源码 | TiRTC 若链 mbedTLS → 换成百里版；版本对齐核查 |
| WebSocket | **websocket.a**（预编译 + websocket_api.h）| 预编译 .a | TiRTC 信令层若用 WS → 直接挂 |
| HTTP | **http_cli.a** | 预编译 .a | WHIP 建会话用 |
| 网卡驱动 | wifi_driver_bk7238（UART 2Mbps / SPI，HAL 抽象）+ lnwifi.a | 源码+库 | lwip netif 底层已由百里打通（v10 配网已验证全链路）|

⚠️ **吞吐红线**：WiFi 数据经 UART（2Mbps）透传。16kHz Opus 单向 ~32kbps，
双向对讲绰绰有余；但这是 TiRTC 库放在 **BR28 侧跑 lwip** 的前提——
若 TiRTC 需要放 WiFi 模组侧，则整个方案重写（见 §7 风险 R1）。

### 2.2 音频算法（全部 pi32v2 OnChip 优化）

| 能力 | 百里提供物 | 用途 |
|---|---|---|
| ★ Opus 编解码 | lib_opus.a / opus_enc_lib.a / opus_dec_lib.a | 对讲主 codec（TiRTC 内建 codec 时改用它，省 CPU）|
| ★ FFT | libFFT_pi32v2_OnChip.a | 谱分析/降噪内核 |
| ★ AEC/降噪 | libEchoSuppress / libNoiseSuppress / libDualMicSystem_*（OnChip）+ `CONFIG_AEC_M=256` 硬件辅助 | 对讲回声消除——**优先用百里的，TiRTC 内建 AEC 关掉** |
| ★ 重采样 | lib_resample_fast_cal.a | 48k(设备)/16k(对讲) 采样率桥接 |
| LC3 | lc3_codec_lib.a | 备选低码率 codec |
| 加密 | crypto_toolbox_Osize.a | 备用（mbedTLS 为主）|

### 2.3 音频通路与 OS

| 层 | 百里提供物 |
|---|---|
| 采集 | 片上 ADC，MIC_0 差分（AUDIO_MIC_CAP_DIFF_MODE，已验证）|
| 播放 | DAC H1 单端 + PA 控制脚（MUTE/UNMUTE 机制已验证）|
| 音频框架 | audio_way（通路）+ audio_dec/audio_enc（调度）+ 数字音量 |
| OS | **uC/OS-II**（os_task_create / os_sem_post / os_time…）——非 FreeRTOS，见 §5 OSAL |

### 2.4 百里侧已验证的现成能力

- BLE 配网（v10：AA55 协议直解析）→ 直接作为 xiaotai 的配网入口之一
- USB CDC 日志（1Mbps）→ 调试通道
- KWS + 提示音生态（保留，作为"小钛未启动时"的待机交互）

## 3. TiRTC BR28 库依赖清单（已按实测填实，2026-11-29）

| # | 待确认项 | 结论 | 证据 |
|---|---|---|---|
| D1 | 库大小 | `libTiRTC_comb.a` 974 KB + `libwebrtc_nosctp.a` 3431 KB（归档）；当前全量固件 2,660,256 B，双 bank 代码窗口 2712 KB，余量 ≈114 KB | `apps/bylesdk/xiaotai_tirtc/lib/*.a`、`output/*.fw` |
| D2 | 工具链 | pi32v2 clang 4.0.1 + LTO（`-flto -Oz`） | lwip IR 元数据、`Rules/byle.mak` |
| D3 | RTOS 依赖 | 自带 OSAL → uC/OS-II（`os_task_create/os_sem/os_mutex`） | `TgSysAdpt/src/plat_byle.c`、库导入表 |
| D4 | 网络接口 | BSD socket（`lwip_*`），经 `-Dlwip_select=byle_select_shim` 全树改道 | 两库导入表含 `byle_select_shim`、无 `lwip_select` |
| D5 | TLS 依赖 | 仅算法原语（AES/DES/SHA/MD5/HMAC），由百里 mbedtls 2.26.1 提供；**无 HTTPS/DTLS**（KCP 明文） | 库导入表、`SMALL_MEM_NO_DTLS` |
| D6 | codec | 外部：TiRTC 只管按 `TIRTCFRAMEINFO` 收发，Opus/A-law 由调用方编码 | `tiRTC.h` 媒体枚举 |
| D7 | AEC | 外部：用百里 AEC/ANS 链，TiRTC 内建能力关闭 | 计划决策 §8 |
| D8 | 线程模型 | SDK 内部建线程：`rtc_thread` 32 KB/个（最多 2 个）+ `tg_taskq` 8 KB + TiStore 4 线程 | `tirtc-nano/TiRTC/tiRTC_thread_cfg.h`、`tgtrp.c` |

## 4. 目录结构（新增，不动既有平台）

```
xiaotai/
├── platforms/byle/                      # 新平台（完全对照 beken/ 结构）
│   ├── README.md                        # 平台职责：uC/OS OSAL、pi32v2 工具链、TiRTC 生命周期
│   ├── runtime/                         # 两块百里板共用的会话/配网/平台协议/TiRTC 封装
│   │   ├── include/
│   │   │   ├── xiaotai_tirtc.h          # 对照 beken 版接口（生命周期/状态/回调表）
│   │   │   ├── byle_osal.h              # uC/OS ↔ 小钛线程原语映射
│   │   │   └── xiaotai_network.h        # 联网/配网接口（BLE AA55，非 AP 门户）
│   │   │   └── xiaotai_net_port.h       # socket 语义收口（int-ms 超时/连接超时/DNS）
│   │   └── src/
│   │       ├── byle_osal.c              # FreeRTOS 语义 → uC/OS 映射（§5）
│   │       ├── xiaotai_tirtc.c          # TiRTC 生命周期（对照 starter_tirtc.c 裁剪）
│   │       ├── xiaotai_audio.c          # PCM 流转发 + 重采样 + AEC 链调度
│   │       ├── xiaotai_network.c        # sock_api/lwip 启动与 netif 管理
│   │       └── xiaotai_platform_client.c# 平台协议（对照 beken 版）
│   ├── src/                             # 板级接口适配（公共）
│   │   ├── xiaotai_onboard_audio.c      # 实现 xiaotai_board_audio_adapter_t：
│   │   │                                #   read_pcm → ADC MIC_0 差分
│   │   │                                #   write_pcm → DAC H1 + 音量
│   │   │                                #   set_muted → PA MUTE 脚
│   │   ├── xiaotai_headless_ui.c        # 无屏呈现（对齐 mgkfb 模式）
│   │   └── xiaotai_key_input.c          # 底板按键（IO/AD key）
│   ├── third_party/tirtc/               # ★ 占位：等 BR28 版库
│   │   ├── include/tirtc/tiRTC.h
│   │   ├── lib/libTiRTC.a               # pi32v2 版
│   │   └── manifest/build-contract.env  # 工具链/依赖契约（对照 beken/esp32 清单格式）
│   └── tools/                           # 构建：转调百里 make 体系 + 版本身份
├── boards/byle/ace86s-baseboard-v3/
│   ├── board.json                       # 按 schema 登记（platform/target 枚举需扩）
│   ├── board_config.c                   # 百里板级宏（ACE86SV02 路径复用）
│   └── key_table/                       # 按键映射
└── firmware/byle/br28/ace86s-xiaotai/   # 组合入口（百里 Makefile 工程 + genFileList 登记）
```

**schema 扩展**（`boards/schema/board.schema.json`）：
`platform` 枚举 + `"byle"`；`target` 枚举 + `"br28"`；capabilities 用
`audio / buttons / wifi / aec / kws`（无 display/camera/touch）。

**variant 定义**：
`{name: "audio-only", interaction_profile: "voice-ai", layout_profile: "none"}`
——BR28 无屏，H5 交互全部走语音 + 手机端。

## 5. OSAL 映射表（byle_osal.c 的全部内容预算）

小钛 runtime 用到的 FreeRTOS 原语 → uC/OS-II 对应：

| FreeRTOS 语义 | uC/OS-II 映射 | 备注 |
|---|---|---|
| xTaskCreate / vTaskDelete | os_task_create / del（堆栈单位：word，注意 ×4）| 百里 SDK 已大量使用 |
| xQueueSend/Receive | os_q（或 msg_post 复用百里 app_task_msg 机制）| 优先复用百里消息池 |
| xSemaphoreTake/Give | os_sem_pend/post | 已有 os_sem_post 先例 |
| vTaskDelay | os_time_dly（tick 换算）| |
| xTimerCreate | sys_timeout_add（百里定时器池，TIMER_POOL_NUM=15）| 池子要扩容 |
| 原子操作 | uC/OS 关调度区（OS_CRITICAL）| starter_tirtc 的 atomic 语义在单核 uC/OS 下用临界区实现 |
| 事件组 | os_flag | 尽量不用，改为回调 |

预计 OSAL 总量 ≤400 行。**注意池子容量**：EVENT_POOL=2、TIMER_POOL=15 是百里
为 KWS 产品调的，跑 xiaotai 会话状态机需要扩大（Makefile DEFINES 改）。

## 6. 实施阶段（每阶段有明确退出标准）

### 阶段 0：TiRTC BR28 库确认（占位解锁，一切前提）——✅ 已完成 2026-11-29
- 已拿到并链接 `libTiRTC_comb.a` + `libwebrtc_nosctp.a`（`apps/bylesdk/xiaotai_tirtc/lib`）
- §3 的 D1-D8 已按实测填实
- **剩余动作**：设备回归（烧新库后过 `TiRtcStart` / P2P 会话 / 双向音频）

### 阶段 1：目录骨架 + 构建打通（不写功能）
- schema 枚举扩展、boards/byle 登记、platforms/byle 骨架
- firmware/byle/br28/ace86s-xiaotai 把新目录挂进 genFileList.c（走百里生成器流程）
- **退出标准**：空 runtime 编译链接通过，产出可烧 .fw，日志走 USB CDC

### 阶段 2：音频环（不碰 TiRTC）
- xiaotai_onboard_audio.c 实现完整 adapter（ADC→重采样→DAC）
- 用小钛主机测试框架跑回环：录音→播放延迟 <150ms
- **退出标准**：xiaotai_board_audio 契约测试全绿 + 实板回环验证

### 阶段 3：TiRTC 音频对讲（核心里程碑）
- xiaotai_tirtc.c 生命周期 + 回调表接通
- 音频链：ADC → 百里 AEC/ANS → Opus(百里) → TiRTC → lwip → WiFi 模组 → 云
- 先禁用 TiRTC 内建 AEC/codec（若 D6/D7 允许），全走百里加速库
- **退出标准**：与既有 ESP32/BK7258 设备完成一次真实双向对讲，MOS 主观 ≥ ESP32 方案

### 阶段 4：产品层全功能
- product/ 会话仲裁 + h5_fanout + 配网（复用 v10 AA55 流程）+ 联系人/呼叫
- **退出标准**：手机 H5 ↔ ACE86S 双向对讲 + AI 语音，与 BK7258 行为一致

### 阶段 5：量产整备
- Flash 裁剪定案（裁百里冗余 AI 客户端 ~300KB / 评估关双 bank）
- 百里 KWS 与 xiaotai 唤醒的共存策略（建议：KWS 管待机，xiaotai 管会话中）
- OTA 策略（xiaotai 固件变大后双 bank 分区重算）

## 7. 风险登记（计划稿阶段就要盯的）

| # | 风险 | 概率 | 缓解 |
|---|---|---|---|
| R1 | TiRTC 只支持跑在带原生 WiFi 的 SoC（BR28 需经模组透传，lwip 透明性存疑）| ~~中~~ 已排除 | byle 固件实测 TiRtcInit/Start PASS；BSD socket 语义完整（20 TCP/16 UDP/55 netconn）；**唯一禁用项是 select/poll**，已由 shim 改道 |
| R2 | TiRTC 库 >400KB，双 bank 装不下 | 中高 | 方案 a) 裁百里 AI 客户端；b) 关双 bank（OTA 险）；c) 上 byleF5(8MB) 模组 |
| R3 | uC/OS 池容量（事件池=2、定时器=15）不够会话状态机 | 高（必然）| Makefile DEFINES 扩容；BR28 RAM0 区约 650 KB（链接脚本 `RAM0 = UPDATA_BEG-0x100000`），无 PSRAM，按内部堆统一预算 |
| R4 | 百里 Opus/AEC 库 API 与 TiRTC 期望的帧格式不匹配（帧长/采样点）| 中 | 阶段 3 前先做格式对齐测试（lib_resample 桥接）|
| R5 | RAM：TiRTC 会话缓冲 + xiaotai 状态机挤占 KWS 常驻 30KB | 低 | KWS 可在会话中卸载（byle_kws_stop 已验证）|
| R6 | WiFi 模组 UART 2Mbps 在对讲+信令并发时拥塞 | 低 | 音频 32kbps 占用 1.6%，余量大；但 H5 视频明确不做 |

## 8. 决策记录（防反复）

| 日期 | 决策 | 理由 |
|---|---|---|
| 2026-11-28 | TiRTC 库用百里工具链编译的 BR28 版，不自移植 | 工具链闭源，自编译不可行 |
| 2026-11-28 | codec/AEC/FFT 全部用百里 pi32v2 OnChip 库 | 硬件加速红利 + 省 Flash（不双带 codec）|
| 2026-11-28 | mbedTLS 用百里 2.26.1（TiRTC 若内嵌版本则对齐 API 注入）| 已在 v10 固件验证过 TLS 链路（JoyInside WSS）|
| 2026-11-28 | 先音频对讲，video/camera 不做 | BR28 无 CSI 接口，硬件不可能 |
| 2026-11-28 | OSAL 方案：薄映射层而非改小钛 runtime | 保证 product/ 与其他平台行为一致 |
| 2026-11-28 | 配网复用 v10 BLE AA55 直解析链路 | 已实板验证，无需重写 |

---

*本文档为计划稿；阶段 0 的 D1-D8 确认后升级为 v2（附实测数据）。
参照文档：platforms/beken/README.md（平台范本）、ARCHITECTURE.md（分层规则）、
F:\探鸽\ACE86S-从开箱到AI对话-全流程记录.md（百里侧已验证能力）。*
