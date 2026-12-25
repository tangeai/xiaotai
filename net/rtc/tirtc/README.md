# net/rtc/tirtc/ · TiRTC 后端

`xiaotai/rtc_backend.h` 契约的 TiRTC 实现，组件 `xiaotai_rtc_tirtc`。全仓只有这个目录的源文件引用 TiRTC 头文件（边界检查强制）；对外头文件 `xiaotai/rtc_tirtc.h` 不含任何 TiRTC 类型，上层只看后端契约和会话核心。

| 文件 | 作用 |
|---|---|
| `include/xiaotai/rtc_tirtc.h` | 取后端、在会话拥有者任务上投递回调（`xiaotai_rtc_tirtc_poll`）、计数、只初始化不启动的探针、TiRTC 错误码到契约的映射 |
| `src/rtc_tirtc.c` | 唯一调用 TiRTC 的文件 |
| `esp/tirtc_abi.c` | ESP-IDF 构建时核对 FreeRTOS、C 库的结构尺寸与官方库一致，不一致编译失败 |
| `tests/fake/` | 主机用的薄假 TiRTC：只有后端用到的名字，取官方数值；记录调用顺序和参数，按测试脚本返回，替 SDK 线程触发回调 |
| `tests/rtc_tirtc_test.c` | 假包上跑真会话核心，编两份：假包带 JitterBuffer 调用的一份，不带的一份（官方 2.6.3 就不带） |

## 行为

- 启动顺序：设服务入口、设备密钥、最大连接数 → `TiRtcInit()` → `TiRtcEnableAudioJitterBuffer(1)` → `TiRtcStart()`。任何一步失败都退回未启动，已初始化的会 `TiRtcUninit()`。
- JitterBuffer：官方 2.6.3 的头文件和库都没有 `TiRtcEnableAudioJitterBuffer`，所以按弱引用调用：链接的包有就在启动前调用，没有就记为“包里没有”照常启动；配置 `require_jitter_buffer` 时没有就拒绝启动（`XIAOTAI_ERR_NOT_SUPPORTED`）。调用存在但返回错误一律不启动。
- 网络音频：收发统一 G.711 A-law（PCMA）、8 kHz、单声道。发出的音频帧都按这个格式标注；收到其他格式的音频帧丢弃并计数。
- 线程：TiRTC 在自己的线程回调。后端把回调复制进固定大小的无锁环（多生产者、单消费者，不分配、不加锁、生产者不等待），只在 `xiaotai_rtc_tirtc_poll()` 里、会话拥有者任务上交给会话核心。环满或帧超过 320 字节就丢弃计数。可选的 `wake` 回调在 TiRTC 线程上通知拥有者来取。
- 连接：只能主动呼出。对方主动建立的连接在拥有者任务上释放并计数，它后续的错误和关闭不交给核心。TiRTC 没有撤回进行中呼叫的接口，`cancel_pending` 为假，挂断中的呼叫等结果到了再释放。
- 停止与释放：`stop`、`uninit` 都只做一次，重复调用不会再调 TiRTC；`uninit` 之后迟到的回调不会交给任何人。后端不分配内存，没有要释放两次的东西。
- 视频：能力表 `video` 为真，`video_codecs` 是 H.264 与 MJPEG。发出的视频帧按编码标成 `TIRTC_VIDEO_H264` 或 `TIRTC_VIDEO_JPEG`、保留关键帧标志，经 `TiRtcSendVideoStream()` 发出（包要求每路视频第一帧是关键帧，`core/call` 保证）；没有编码或不认识的编码返回 `XIAOTAI_ERR_NOT_SUPPORTED`。收到的 H.264、JPEG 画面在 320 字节以内才进环交给核心，更大的丢弃计数（环按音频定尺寸）；其他视频类型丢弃计数。统计多了视频发、收、拒。主机假包测试覆盖两种编码的发送、关键帧标志、收小帧、丢大帧与未知类型。
- 关键帧请求：能力表 `key_requests` 为真。本机请求经 `TiRtcRequestKeyFrame()` 发给对端；对端的请求（`on_request_key_frame` 回调，TiRTC 线程）进环，在 `poll` 时交给核心成 `KEY_REQUEST` 事件，被拒的入站连接的请求不交。统计多了关键帧请求收、发。假包测试覆盖请求发出与失败映射、对端请求只在 poll 时到、非本通话的请求不算。

## 构建

ESP-IDF 构建默认不带 TiRTC。产品要带时，先把 `../sources.json` 里一个条目的官方文件取到 git 忽略的 `tirtc-sdk/`，再把目录交给构建：

```bash
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1        # 官方组件仓固定提交里的库和头文件，逐个核对 SHA-256
XIAOTAI_TIRTC_DIR="$PWD/tirtc-sdk/esp32p4-idf6.1" \
    python3 tools/build.py --board waveshare-esp32-p4-wifi6-touch-lcd-3-5 --out <构建输出目录>
```

ESP32-S31 用 `esp32s31-idf6.1`，它还有自己的工程：`idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai -B <构建目录> -DXIAOTAI_TIRTC_DIR=<仓库>/tirtc-sdk/esp32s31-idf6.1 build`。ESP32-S3 用 `esp32s3-idf6.1`（编译命令见[板卡使用说明](../../../docs/boards/lckfb-szpi-esp32s3/README.md)；库按 picolibc、1000 Hz、PSRAM 上原子操作走软件实现编，`firmware/esp-idf/common/chips/esp32s3/sdkconfig.tirtc` 对齐这三项）。

ESP32-C3 用 `esp32c3-idf6.1`，ESP32-C6 用 `esp32c6-idf6.1`，编译命令见 [Xmini-C3 V3](../../../docs/boards/xmini-c3-v3/README.md) 和[微雪 C6](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) 的使用说明。这两颗芯片没有外部内存，后端的命令缓冲、会话任务栈和 SDK 的发送缓冲都从内部内存出，资源预算按这个口径算（`tools/firmware/product_build.py`）。

配置阶段按清单再核一遍：每个文件的 SHA-256、芯片、ESP-IDF 版本、节拍和 C 库（newlib 或 picolibc，来自官方契约），编译期核对 ABI 尺寸；任何一项不符都停止构建。仓库里不放任何 TiRTC 库文件。
