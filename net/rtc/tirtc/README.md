# net/rtc/tirtc/ · TiRTC 后端

`xiaotai/rtc_backend.h` 契约的 TiRTC 实现，组件 `xiaotai_rtc_tirtc`。全仓只有这个目录的源文件引用 TiRTC 头文件（边界检查强制）；对外头文件 `xiaotai/rtc_tirtc.h` 不含任何 TiRTC 类型，上层只看后端契约和会话核心。

| 文件 | 作用 |
|---|---|
| `include/xiaotai/rtc_tirtc.h` | 取后端、在会话拥有者任务上投递回调（`xiaotai_rtc_tirtc_poll`）、计数、只初始化不启动的探针、TiRTC 错误码到契约的映射 |
| `src/rtc_tirtc.c` | 唯一调用 TiRTC 的文件 |
| `esp/tirtc_abi.c` | ESP-IDF 构建时核对 FreeRTOS、C 库的结构尺寸与官方库一致，不一致编译失败 |
| `tests/fake/` | 主机用的薄假 TiRTC：只有后端用到的名字，取官方数值；记录调用顺序和参数，按测试脚本返回，替 SDK 线程触发回调 |
| `tests/rtc_tirtc_test.c` | 使用模拟 SDK 运行真实会话核心，覆盖抖动缓冲的不同组合与双向 Opus 可选路径 |

## 行为

- 启动时先安装日志回调，设置最大连接数和发送缓存上限，再调用 `TiRtcInit()`。随后配置抖动缓冲、服务入口、设备密钥和客户端 ID，字符串长度不计末尾空字符。初始化后任一启动步骤失败都会反初始化。
- JitterBuffer：官方 2.6.3 的头文件和库都没有 `TiRtcEnableAudioJitterBuffer`，所以按弱引用调用：链接的包有就在启动前调用，没有就记为“包里没有”照常启动；配置 `require_jitter_buffer` 时没有就拒绝启动（`XIAOTAI_ERR_NOT_SUPPORTED`）。调用存在但返回错误一律不启动。
- 默认收发 G.711 A-law（PCMA）、8 kHz 单声道。启用 `XIAOTAI_RTC_EXTENDED_SDK` 的构建可在初始化前显式选择 `opus_16k`，按方向协商 16 kHz 单声道 Opus。上行每帧 20 ms，下行每包最长 120 ms。时长由媒体管线检查，后端只处理编码字节和元数据。
- 未编入可选能力时，显式请求会在启动前返回 `XIAOTAI_ERR_NOT_SUPPORTED`。启用后接收池增加 16 个 1500 字节的槽，随命令缓冲一起分配，失败时返回 `XIAOTAI_ERR_NO_MEM`，反初始化时释放。超长或元数据不符计入 `audio_rejected`，槽或队列已满计入 `dropped`。仅在启用 `opus_16k` 时，命令和事件（含音视频、数据与控制事件）跨两个队列按预留顺序交付。回调返回后释放槽位。
- 多个 SDK 回调通过短临界区预留和发布固定队列槽位。拷贝帧数据、通知和消费回调都在临界区外执行。可选的 `wake` 通知会话拥有者调用 `xiaotai_rtc_tirtc_poll()`。PCMA 可按样本边界拆成 320 字节的块，Opus 保持整包。
- 默认只主动呼出。接收入站连接需要显式启用 `accept_inbound` 并提供对应回调。TiRTC 无法撤回进行中的呼叫，`cancel_pending` 为假，挂断时等结果到达后释放。
- 停止后等待 `STOPPED` 并排空已接收的回调，再调用 `uninit`。迟到回调不再投递。反初始化完成后释放接收缓存，调用方可回收借给后端的视频池。
- H.264 和 MJPEG 沿用流号与关键帧标志。发送端为音频预留发送缓存的八分之一。接收端默认使用 320 字节的内联槽，配置独立视频池后按池内单槽上限接收。超限、无可用槽或入队失败时丢整帧并计数。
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
