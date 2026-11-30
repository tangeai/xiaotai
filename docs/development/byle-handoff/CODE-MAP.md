# 代码地图

## 1. 启动与主数据流

```
Byle 系统初始化
  └─ late_initcall → app/boot.c: xiaotai_boot_task
        ├─ 等 wifi_is_on()（有界）+ 1 s 稳定
        ├─ xiaotai_ui_init()        无屏呈现
        ├─ xiaotai_metrics_start()  指标（部分桩）
        ├─ xiaotai_console_start()  命令（当前桩）
        ├─ xiaotai_wake_start()     注册 KWS 唤醒
        └─ xiaotai_app_start()
              ├─ control 任务（12 KB）：按键/信号/UI/超时/房间 tick
              ├─ xiaotai_button_start() → key_input 任务
              ├─ xiaotai_network_start()
              │     ├─ 有凭证：STA ×5 → 等 netif IP
              │     └─ 无凭证：BLE 配网 → 等 IP → 保存 → 重启
              └─ supervisor 任务（32 KB）
                    ├─ 等 xiaotai_network_ready()
                    ├─ 无 device 凭证 → xiaotai_platform_bind()
                    ├─ xiaotai_platform_report_capabilities()
                    ├─ xiaotai_tirtc_start()
                    └─ xiaotai_platform_run()  永久 MQTT 循环
```

## 2. 音频链路

```
ADC MIC_0（差分，8k/16k）
  └─ xiaotai_onboard_audio.c: audio_capture_handler → 环形缓冲
        └─ read_pcm()（xiaotai_audio.c 采集线程）
              ├─ AEC（xiaotai_aec_byle.c，当前直通）
              ├─ NS/AGC（当前直通/统计）
              ├─ A-law 8k 或 Opus 16k
              └─ 上行回调 → TiRTC
DAC H1
  └─ xiaotai_audio.c 播放线程
        ├─ A-law/Opus 解码
        ├─ 软件音量/静音
        ├─ write_pcm() → audio_way_output_write
        └─ 播放后 PCM 推入 AEC 参考环
```

## 3. 唤醒链路

```
百里 KWS 引擎（byle_kws_app）
  └─ kws_event_handler_register(xiaotai_wake.c)
        ├─ 非唤醒索引 → 丢弃
        ├─ 会话忙 → 忽略并记日志
        ├─ byle_kws_user_stop(KWS_WORK_IDLE)
        └─ xiaotai_app_request_ai_start()
会话 owner 回到 NONE
  └─ xiaotai_wake.c 轮询任务 → byle_kws_user_start(WAKEUP)
```

## 4. 文件职责

### platforms/byle/runtime/src

| 文件 | 职责 | 备注 |
|---|---|---|
| `xiaotai_app.c` | 会话编排、控制/监督任务、房间 port、信号分发 | 从 Beken 复制，删触摸/视频分支 |
| `xiaotai_tirtc.c` | TiRTC 生命周期、回调、媒体 worker、fanout | 接口与 Beken 一致 |
| `xiaotai_tirtc_recovery.c` | TiRTC Stop/Restart 恢复状态机 | 纯状态机 |
| `xiaotai_platform_client.c` | 服务发现、HTTP、MQTT、NTP、绑定/重绑 | HTTP 走自研 `xiaotai_http.c` |
| `xiaotai_http.c` | 自研 HTTP/1.1（GET/POST/chunked/TTS 流） | Beken `webclient` 兼容 API |
| `xiaotai_network.c` | BLE 配网、STA、重连、DNS 就绪 | 不抢 SDK 的 Wi-Fi 回调 |
| `xiaotai_audio.c` | 采集/播放线程、AEC 调度、A-law/Opus、提示音 | 从 Beken 复制，后端换 byle |
| `xiaotai_onboard_audio.c`（在 `src/`） | ADC/DAC adapter、提示音输出 | 引脚/增益待实板 |
| `xiaotai_aec_byle.c` | Beken AEC API → 当前直通桥 | TODO 接百里 AEC |
| `xiaotai_g711.c` | A-law 编解码 | 已对拍 audioop |
| `xiaotai_audio_ns.c` / `agc.c` | NS/AGC 桩 | TODO 接百里 ANS/AGC |
| `xiaotai_wake.c` | KWS 唤醒桥 | 见上 |
| `xiaotai_storage.c` | syscfg 持久化（Wi-Fi/设备/设置/endpoint） | VM 41..44 |
| `xiaotai_time.c` | RTC ↔ Unix epoch | `read_sys_time/write_sys_time` |
| `xiaotai_log.c` | 分级日志、`bk_printf_raw_nonblock` | PA6 @1M |
| `xiaotai_metrics.c` | 指标快照 | heap/RSSI 桩 |
| `xiaotai_console.c` | 命令入口 | 当前只打日志 |
| `xiaotai_ui_hit_test.c` | 几何命中测试 | 无屏也用其 action API |
| `xiaotai_newlib_shim.c` | `_malloc_r` 等重入分配 | TiRTC `strndup` 需要 |

### platforms/byle/net / osal / compat

| 文件 | 职责 |
|---|---|
| `net/xiaotai_net_port.c` | int-ms 超时、连接超时、单 fd 探测、DNS、IP |
| `osal/byle_osal.c` | Beken `rtos_*` → uC/OS-II（任务/队列/信号量/互斥/时间） |
| `runtime/include/byle_compat.h` | 类型、错误码、内存/随机数别名、`XIAOTAI_HEADLESS` |
| `compat_include/` | 让 Beken 源码零改名编译：`common/bk_err.h`、`os/os.h`、`modules/*.h`、`components/webclient.h`、`stdatomic.h` 等 |

### platforms/byle/src

| 文件 | 职责 |
|---|---|
| `xiaotai_onboard_audio.c` | ADC/DAC 板级 adapter + 提示音 |
| `xiaotai_headless_ui.c` | 无屏 UI（LED/日志/状态） |
| `xiaotai_key_input.c` | 单键手势任务 |
| `xiaotai_board_io.c` | 按键/LED 板级实现（当前 TODO 桩） |
| `xiaotai_video_stub.c` | 视频 API 返回 NOT_SUPPORT |

### firmware/byle/br28/ace86s-xiaotai

| 文件 | 职责 |
|---|---|
| `app/boot.c` | late_initcall、SDK 就绪等待、启动产品 |
| `app/cfg.inc` | `XIAOTAI_APP_EN`、headless、板卡/版本 |
| `app/filelist.inc` | 全部参与编译的 .c |
| `app/include_dir.inc` | 头文件路径 |
| `app/include_lib.inc` | TiRTC 两库 + `lib_opus_byle.a` |
| `tools/build.sh` | junction/SDK patch 校验、生成身份、make、拷贝 .fw、sha256 |
| `tools/sdk_patch.py` | 幂等重放 SDK 改动（见 SDK 集成约束） |

## 5. 关键接口

- 网络：`xiaotai_network_start/ready/provisioning/get_ip/enter_provisioning`。
- 平台客户端：`xiaotai_platform_bind/rebind/report_capabilities/service_request/run`。
- 音频：`xiaotai_audio_start_duplex/codec/send_alaw/send_opus/announce_verification_pcm`。
- TiRTC：`xiaotai_tirtc_start/stop/ai_connect/call_connect/voip_connect/room_connect`。
- 唤醒：`xiaotai_wake_start/stop`。
- 网络原语：`xiaotai_net_set_*_timeout/connect_timeout/wait_readable/setup_dns`。
- OSAL：`rtos_*`（同名 Beken API）。

## 6. 改哪里

| 需求 | 入口 |
|---|---|
| 换 AEC 算法 | `xiaotai_aec_byle.c` 的 `xt_aec_proc` |
| 启用百里 ANS/AGC | `xiaotai_audio_ns.c`、`xiaotai_audio_agc.c` |
| 按键/LED | `xiaotai_board_io.c` |
| 串口命令 | `xiaotai_console.c` |
| RSSI/heap 指标 | `xiaotai_metrics.c` |
| DNS/服务端地址 | `net/xiaotai_net_port.c`、`xiaotai_storage_save_endpoint` |
| Wi-Fi 配网流程 | `xiaotai_network.c` |
| 绑定时 TTS 上限 | `xiaotai_platform_client.c` 的 `TTS_PCM_MAX_BYTES` |
| TiRTC 内存/连接数 | `xiaotai_app.c` 的 `s_tirtc_config` |
