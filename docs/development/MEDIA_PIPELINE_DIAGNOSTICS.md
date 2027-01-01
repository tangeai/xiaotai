# 音视频链路诊断

本文记录原生工程的抓取方法。先核对目标工程是否编入对应的 `STARTER` 配置和串口命令。原 S3 工程导出音频包需要 `CONFIG_STARTER_AUDIO_PACKET_TRACE=y`，链路统计与 socket 包装另需 `CONFIG_STARTER_PIPELINE_DIAGNOSTICS=y`。

排查 3.0 共享工程时，从 [AI 会话](../../core/ai_chat/src/ai_session.c)核对协商格式，再沿 [RTC 传输](../../net/rtc/tirtc/)和[媒体管线](../../core/media/src/pipeline.c)定位收发与编解码。

默认 AI 路径使用 8 kHz G.711 A-law。双向 16 kHz Opus 要求[同时启用](../../core/live/include/xiaotai/live_provider.h) `XIAOTAI_LIVE_PACKET_AUDIO=1` 和 `XIAOTAI_LIVE_LOCAL_UI=1`。当前仅 [Linux 共享固件工程](../../firmware/linux/app/CMakeLists.txt)启用这两个选项。先确认构建选项，再选择抓取点。

## S3 AI 原始音频与包边界导出

调试固件显式启用 `CONFIG_STARTER_AUDIO_PACKET_TRACE=y`，再构建原 S3 工程。此开关默认关闭，同时控制 `audio-capture` 和
`audio-trace`；已有本地 sdkconfig 会保留曾启用的值，需要手动关闭后重新构建。
启用功能不等于开始录音，必须串口执行 arm。抓取逻辑不在 SDK 回调中直接打印日志或写文件。
普通 INFO 级别不打印正常音频逐包日志；下行格式拒绝只打印启动后前三次，
上行编码连续失败最多每 5 秒打印一次并携带累计失败数。需要逐包定位时使用显式抓取。

先关闭串口监视器以外的串口占用，只测一轮短回复：

1. 执行 `ai-stop`，再用 `status` 确认 `Media: active=no`、播放 `pending=0`。
2. 执行 `audio-trace status`、`audio-capture status`。若有旧证据，先导出；arm 会重置旧数据。
3. 执行 `audio-trace arm` 和 `audio-capture arm`，必须分别看到 `ok=1`、`rc=0`。
   会话中开启会被拒绝；不能因为命令已发送就通知测试者开始。
4. 执行 `ai-start` 或操作设备开启 AI，完成一轮短句；记录原话、缺字位置及固件身份。
5. 等待回复结束，再执行 `ai-stop`，确认媒体停止且播放排空，然后分别执行
   `audio-capture stop`、`audio-trace stop`。
6. 用串口终端保存 `audio-capture dump` 和 `audio-trace dump` 的完整输出到
   `.local/diagnostics/` 下的两个文件，包含 DATA/ROW 和 END 行。导出期间不要重新 arm。

音频缓冲上限 256 KiB，同时保存原始载荷和解码 PCM；通常只够数秒语音。
`reason=2` 表示存满，`reason=3` 表示会话代次改变，不能把这些记录当作完整回复。
追踪最多 4096 条、约 160 KiB，`lost` 必须为零。两种缓冲均在 arm 时分配，
导出后可用 `audio-capture clear` 和 `audio-trace clear` 分别清空并释放缓冲。
clear 会终止相应抓取并丢弃其数据，确认导出完成后再执行。

在仓库根目录导出；输出目录必须尚不存在，以免覆盖旧证据：

```bash
python3 tools/diagnostics/decode_ai_audio_capture.py .local/diagnostics/capture.log --output .local/diagnostics/audio-export
python3 tools/diagnostics/analyze_audio_trace.py .local/diagnostics/trace.log > .local/diagnostics/trace-result.json
```

解析器拒绝缺块、乱序或缺 END 的导出。可重新 dump，不能用补零或删掉异常行
把不完整数据包装成成功。电脑端 Opus 解码需要系统 libopus；只做离线解析，不连接服务端。
输出包括 `raw-packets/*.bin` 原始逐包载荷、`packets.json` 时间戳和 SHA-256、
`device.wav` 设备解码结果、`host-opus.wav` 独立解码结果及 `comparison.json` 比较结果。
原始 bin 是单包 Opus 载荷，不是可直接播放的 Ogg 文件。

载荷记录点在播放处理处；四阶段追踪覆盖有效当前连接的 SDK 回调、入队、出队、成功写入。
校验指纹一致只能支持这些观测点间未发现丢包或改包，不等于已抓到服务端发送数据。
解码失败或进入载荷记录点前被拒绝的包可能仅留在追踪中，两种证据必须一起核对。
WAV 连续拼接解码帧，不补时间戳空隙，也不是扬声器录音；听感比较不能单独证明播放节奏一致。
原始录音、串口日志和导出文件保留在忽略目录，不提交到仓库。


## ESP UI 回调与屏幕刷新分开观测

ESP-IDF v5.5.5 下，`UI refresh slow` 是 100 ms 产品 tick 的墙钟耗时；
它包含抢占与等待，不是 CPU 独占时间，也不包含随后执行的 LVGL 屏幕渲染。
超过 20 ms 才报告，仍最多每 5 秒一次。新增 `stages-us`：

- `queue`：tick 入口到语音意图队列/提示处理结束。
- `runtime`：轻量运行状态快照；`product`：产品快照，含获取互斥锁的等待。
- `media`：媒体状态快照。
- `expression`：原有表情绘制计时。
- `view`：其余页面、文字、时钟和缓存更新；不包含上述阶段。

这些阶段之和等于 `total`，但任一阶段变慢仍可能来自任务抢占。
不能把 `expression=0` 的慢回调解释为嘴部绘制慢。

两个 S3 工程还安装 LVGL 8 `monitor_cb`，默认 INFO 构建不输出周期汇总。诊断构建需将编译日志上限设为 DEBUG 或更高，
并为 `starter_product` 启用 DEBUG，之后每约 5 秒汇总一行
`UI render window`。`refreshes` 是有脏区的刷新次数，`pixels` 是该窗口累计刷新
像素数，`max-pixels` 是单次最大值。320×240 全屏为 76800 像素；累计值允许超过
全屏大小，不能据此判断单帧全刷。

`render-ms` / `max-render-ms` 是累计/单次最大
渲染墙钟时间。当前 S3 PSRAM→SPI 驱动在 flush 内等待 DMA，因此包含这段同步传输，
但不是独立 SPI 总线计时。无脏区不触发回调，空闲时不强制刷新或打印。
这个统计由 LVGL 任务独占，不分配内存、不新增定时器、不更改绘制区域和媒体参数。
P4 不安装该回调，避免把不同显示驱动的完成语义混为一谈。

针对 M5 唱歌场景，保持同一会话、音量和距离，记录正常动画约 30 秒及
`voice-diag 10`，然后执行 `face-animation off`，再记录约 30 秒及 `voice-diag 10`。
最后执行 `face-animation on` 恢复。该开关只关闭播放波形嘴部动画，字幕、时钟与
情绪切换仍会刷新。按时间对齐 `UI render window`、分段慢回调及音频窗口的
`wall/audio-ms`、`capture-overflow`；不能用旧版日志与新版不同歌曲直接归因。

主机回归 `test_ui_refresh_observation.py` 验证计时边界和统计口径，不证明实板
卡顿已复现或解决。没有当前固件的对照日志，不能判定刷新面积、锁等待或调度谁是根因。

### 短时任务采样

当前 TiRTC 预编译 SDK 的 ABI 合同要求 `CONFIG_FREERTOS_USE_TRACE_FACILITY=n`，
不能直接启用 FreeRTOS 标准任务运行计数器。S3 的 `task-diag` 改用 ESP-IDF v5.5.5
官方 `esp_register_freertos_tick_hook_for_cpu`，在每核 tick 时观察当前任务句柄。
只在执行命令的 5 秒内注册 hook，结束或部分注册失败时注销，不更改内核配置。

输出按核列出采音/AEC、播放、上行编码、LVGL、产品 runtime、唤醒、摄像头及 idle。
这些任务从初始化后存活到复位；其他动态 SDK/网络任务统一计入 `other`。
缺失任务标为 `unavailable`。ISR 不读取 TCB 内容或任务名称，只在内部 RAM 的固定
数组中比较句柄并计数；短临界区保护启动、停止和两核采样，ISR 不打印或分配内存。

`share-permille=1000` 表示该核全部 tick 样本都观察到此任务，**不等于精确 CPU 时间**。
周期采样可能与任务周期重合，也会受关中断和中断归属影响；它不能直接量出单次 AEC
函数执行时间。每核 `total` 用于核对采样是否足够，零样本不能解释为 CPU 空闲。
采样本身有少量 ISR 开销，因此与此前日志对比时仍须保留固件版本身份。

命令只阻塞控制台任务 5 秒，音视频继续运行。空闲和持续播放时各采至少两次，结合
`voice-diag` 的墙钟时间与溢出判断任务分布。它用于选择下一处测量边界，不以一次
采样宣称某个库或任务是根因。P4/BK 未接入这个探针。

build.74 起，ESP-IDF 公共 TiRTC 适配层提供固定容量、无媒体内容的统计。
该功能用于开发阶段定位等待发生在哪个边界；不改变音视频参数、重试策略、
socket 选项、任务优先级或队列容量。默认开机不采集，重启后需重新开启。

## 双机采集步骤

两台设备均烧录待比较固件，保留完整串口日志和 `status` 中的版本及 ELF 身份。
通话建立后，在两端执行：

```text
media-diag on
```

每隔约 10 秒，在两端执行以下命令，至少保留三个窗口：

```text
media-diag show
status
```

`show` 输出当前窗口并清零，下一窗口从本次输出开始；跨窗口仍未完成的调用
不会计入新窗口。`reset` 清空统计且保持开关状态；`on` 和 `off` 都清空统计。
结束后执行 `media-diag off`。仅命令输出汇总，不逐包打印。
每次新通话或切换单向/双向实验后执行 `reset`，避免混合不同实验。

构建选项 `CONFIG_STARTER_PIPELINE_DIAGNOSTICS` 默认关闭，可去掉统计与 socket 包装。
调试时显式启用；已有 sdkconfig 会保留旧值，切回普通固件前须显式关闭。
当前 P4 及两个 S3 项目均接入该选项；本轮实 SDK 编译验证为 P4。
运行时关闭时不读取计时器、不更新统计、不获取统计锁；编译开启仍有包装调用成本。

## 统计口径

| 行 | 耗时范围 | 间隔范围 |
| --- | --- | --- |
| `sdk-audio-submit` / `sdk-video-submit` | 调用 TiRTC 发送接口至返回 | 成功提交的调用开始时间 |
| `audio-callback` / `video-callback` | SDK 回调内执行应用媒体处理函数 | 应用处理函数入口时间 |
| `socket-send` / `socket-sendto` / `socket-sendmsg` | lwIP 调用至返回 | 成功调用完成时间 |
| `socket-recv` / `socket-recvfrom` | lwIP 调用至返回，包含阻塞等待 | 成功调用完成时间 |

`call-us` 和 `gap-us` 均为微秒的平均值/最大值；`n` 包括失败调用，
`bytes` 仅累计成功字节，`fail` 为负 SDK 返回值或负 socket 返回值的次数。SDK 正数返回值表示成功发送字节数；
SDK 行的 `bytes` 累计成功提交的媒体载荷长度，可能不等于包含帧头的 SDK 返回字节数。
`last-error` 保留窗口内最后一次错误，socket 使用 errno；超时轮询错误不重置
成功事件间隔。socket 的成功零字节返回也计入事件。

socket 统计覆盖经这五个 lwIP 符号的所有业务，包含 MQTT/HTTP；未按 fd、
协议或 TiRTC 会话分流。它既不是 C6 无线收发统计，也不代表对端已经收到。
`recv` 的长耗时包含等待，不能直接解释为 CPU 占用。
回调统计从 SDK 交付到应用开始，不能拆出闭源 SDK 内部的组帧、重传与调度耗时。

`sdk-buffer` 来自既有发送缓存查询：`first/last/peak` 为采样缓存字节数，
`net-bytes-per-sec` 是首末采样之间的缓存净增长速率，正数为增长、负数为下降。
它不是网络吞吐量；采样峰值不代表未采样时刻的绝对峰值。

## 与既有日志结合判断

采集/转换/编码使用 `CAM`；下行解码、转换、显示使用 `VRX`；音频解码、
播放、接收间隔和溢出使用 `status`；P4 Hosted 接收交栈、发送入队与总线写入
使用 `[DEBUG-link71]`。这些已有统计各自保留原有窗口，需按串口时间对齐，
不要把不同窗口的计数直接相减。

- 摄像头稳定出帧而 SDK 提交耗时或缓存持续增长：继续检查发送排出边界。
- socket 有数据但媒体回调长时间不交付：进一步区分其他业务流量、SDK 组帧及调度。
- 回调持续交付而解码/转换/显示积压：检查设备处理阶段和内存争用。
- 音视频回调同时断续：结合两端 socket/Hosted 日志及抓包定位共同收发边界。

上述是排查方向，单个计数不能独立证明服务器、Wi-Fi、C6 或 P4 是根因。
本轮保留设备对讲上下行 640×480，需通过双机实测判断主要瓶颈。

## 回归验证

`tools/tests/test_pipeline_diag.py` 经生产发送入口及实际统计实现，检查默认关闭、
失败提交、跨 reset 的陈旧调用、并发累计、socket 返回值/errno/参数保留，以及
编译关闭路径。已经注册至 `bash tools/check.sh`。诊断使用固定存储，不记录
地址、凭据或媒体载荷；新处理阶段应接入公共统计接口并补实际入口回归测试。

## build.78 统计修正与调度复测

build.77 会将 SDK 正数成功返回误计为失败，且未观测 SDK 媒体发送使用的
`lwip_sendmsg`。旧日志中的“全部提交失败”和 sendto 零计数不能用于归责。
`recvfrom` 的 errno=11 通常表示非阻塞轮询暂无数据，不能直接作为丢包率。

P4 视频解码和转换在持续有帧时也执行至少一个 tick 的休眠，另按 500 ms
墙钟周期安排 5 ms 休眠；不再依赖每 30 帧一次的窗口。5 fps 下原周期约 6 秒，
已超过 5 秒看门狗间隔。保留看门狗、优先级、640×480、帧率和码率策略。
这是让出 CPU 的修复，不保证两个核的 IDLE 已实际运行，也不证明所有断流均来自调度。

实板需双向连续运动和语音至少 10 分钟，确认不再出现 IDLE1 看门狗，比较两端
音频溢出增量、视频回调间隔、转换耗时和输出帧率。采集每 10 秒一个诊断窗口；
仍有秒级回调缺口时结合新 `socket-sendmsg` 和双端收包观测继续区分 SDK/网络。

## build.79 单次通话对照：编码继续，只暂停提交

两端更新到同一 build.79，保持设备视频通话上下行 640×480，持续移动画面并说话。
测试期间不要使用界面关闭摄像头。`video-submit` 仅用于开发期 P4 设备呼叫，
由编码后的回调控制是否进入 SDK；不停止相机、编码器、音频或下行解码。
缺省 submitting，挂断或新连接时复位。运行时不要求 `media-diag` 已开启，
但编译必须包含 `CONFIG_STARTER_PIPELINE_DIAGNOSTICS`。

只在 A 端操作暂停；B 端保持正常发送。两端同时记录三个阶段，每阶段约 30 秒：

1. 正常双向：两端 `media-diag on`，30 秒后执行 `media-diag show`、`status`。
2. A 端 `video-submit pause`。等待 A 的 SDK 发送缓存接近零后，两端
   `media-diag reset`，再观察 30 秒；各执行 `media-diag show`、`status`，
   A 再执行 `video-submit show`。暂停不清空已有 SDK 缓存，旧包仍可能发送。
3. A 端 `video-submit resume`，等 `video-submit show` 变为 submitting，
   两端 `media-diag reset`，再观察 30 秒并输出相同统计。恢复等待自然关键帧，
   保证跳过的视频参考帧不会使接收端从非关键帧继续解码。GOP=10、5 fps 时
   通常等待不超过一个 GOP，但调度或编码异常时不能保证。

暂停阶段验收：A 的 CAM 帧率、编码耗时仍持续输出；skipped 递增；
SDK video-submit 计数不再增长，p4_video tx 不增加、tx-fail 不增加。
B 不再接收 A 新视频是预期现象；重点观察 A 接收 B 的音视频及双向声音。
恢复后对比第三阶段是否再次恶化；码率反馈仍按原策略工作，注意实际码率差异。

若暂停提交后改善，说明减少提交后的 SDK 工作/拷贝与链路流量有效，
不能单独证明无线丢包；若暂停提交仍卡而真正关闭相机才改善，
优先进一步检查采集、编码与资源竞争。单次对照不构成硬件能力或 SDK 根因证明。

### build.80：SDIO 双向总线等待优化

只改变 P4 SDIO TX 缓冲轮询时的锁范围：C6 暂无接收额度时，原有后半轮询的
1 ms 休眠释放总线锁，醒来重新取得锁后查询寄存器。实际 CMD53 写入、额度
缓存/消耗及原有重试、失败处理保持不变。只有一个 TX 消费线程，RX 不消费
TX 缓存额度。原先一次额度耗尽最多有 25 次持锁休眠，可能推迟下行数据及
确认包的读取；消除此阻塞并不证明无线空口或 SDK 重传已正常。

本轮不使用暂停命令：两端刷 build.80，正常开启双方摄像头通话约两分钟，
观察是否仍有数秒冻结。若卡顿，保留发生前后的 `p4_video`、`VRX` 和一次
`status`；与 build.79 同网络、同场景比较。上下行仍为 640×480，其他媒体
及 Wi-Fi 配置保持原值。主机回归与编译通过不替代此次实板比较。

### build.82：板卡与实际传输探针

先联网、保持空闲，在控制台输入一次 `board-probe`，再正常发起视频通话。
保存 `BOARD-PROBE` 和 `TP init` 开头的行即可。未接串口时不能由编译结果
确认硬件身份。此版不更新 C6、不改板级引脚、不切换 Hosted 或 TiRTC 库，
不照搬参照项目的 rev3.2/400 MHz/16 MB/3.5 寸配置。

探针通过芯片 API 和 Flash 查询读取 P4 修订及 Flash 容量；PSRAM 显示的是
分配器管理的总容量。SDIO 引脚/时钟和 CPU 频率明确标为编译配置，不能据此
推断载板型号或接线。旧 Hosted API 只能查询 C6 Hosted 三段版本，不能读取
完整 APP descriptor；错误或全零版本均显示 unknown，不能作为更新白名单。
Wi-Fi 输出信号强度、信道和启用协议 bitmap，不输出 SSID、BSSID、MAC 或凭据；
启用协议 bitmap 不是实际协商的 PHY。通话已连接时拒绝查询，以免 RPC 干扰。

P4 开发诊断构建参照外部工程接入公开 `tgtrp_set_log_callback`，只接受
TGMP 初始化成功、初始化失败、KCP 初始化三个完整格式。未知格式在格式化和
读取变参前丢弃，不输出源路径、opaque handle 或 SDK 原文。不启用 STAT。
当前以 NOTICE 级别维持白名单钩子，便于重连自动观测；仍可能有 SDK 端日志
分支开销，不能把该诊断版与关闭探针版当作严格同开销性能对照。

`poll_segments` 是每次 poll 的最大发送分段数；`interval_ms` 是 KCP 更新
间隔；`sndcap` 是缓存容量。没有 TP 日志表示未确认，不能从 SDK 版本或
业务 mode=4 推定传输协议。SDK 升级后需重新核对日志模板。

身份探针结果回来后再决定 Hosted/C6 迁移；上下行 640×480 保持用户基线。

### build.83：固定 150 kbps 设备通话对照

设备通话编码器从第一帧起采用 150000 bps 目标，保持 640×480、5 fps、
GOP10 和原 QP 范围。本轮固定目标，设备通话不启用 SDK 码率范围反馈，
本地码率保护/恢复也不改变该目标；H5 与微信继续使用原来的码率控制。
这不是硬性线速上限：关键帧、场景变化和编码器率控仍可造成瞬时超出。

两台设备都刷 build.83，正常开启双向视频通话两分钟，不需要暂停/恢复。
开场应有 `fixed bitrate probe`、`target=150000 bps`，相机第一帧日志应为
`bitrate=150000`。观察是否还有数秒冻结；结束前输出一次 `status`，保留
`VRX` 和 `video stall`。本轮用于区分启动积压与持续双向负载，不宣称修复。

### build.84：只替换 TiRTC SDK 的对照

build.83 源码回退提交为 `c4eedec`，原 BIN/ELF 与身份记录保留在工程
`artifacts/1.0.0+build.83/`，ELF 前缀 `31fb5079f`。用户日志确认约一分钟
视频接收稳定在 4.8～5 fps；音频后段停止接收的原因仍未确认，不能验收全通话。

build.84 换入参照项目 TiRTC 2.5.0 本地修复批次 `20260922-p4-fixes2`，
库 SHA-256 为 `6c5c1543f4a099c2f8fdfdff5b50ef728cf181ce09931c2798d34e84d22473b1`。
头文件逐文件比对相同，保留当前 rtc_thread 最小 24 KiB 的包装策略。
该库包含反馈/TURN 栈缩减、失败连接回收及 HTTPS，不是原厂新版本，
不宣称解决当前卡顿。来源与补丁记录随库保留在 `third_party/tirtc/`。

固定 150 kbps、VGA/5 fps/GOP10、C6/Hosted、引脚和时钟均沿用 build.83。
两端刷 build.84，正常双向视频通话两分钟，对比画面冻结及双向声音；
结束前一次 `status`。若无改善或出现退化，直接重刷保留的 build.83。
源码回退应逐项恢复本轮 SDK/构建契约改动，避免覆盖用户后续其他修改。

### build.85：VGA 8 fps 对照

在 build.84 SDK、固定 150000 bps 和 640×480 基础上，将设备通话目标
由 5 fps 提高到 8 fps。采集间隔由 200 ms 改为 125 ms；GOP 时长保持
2 秒，帧数随之由 10 改为 16。其余场景、C6/Hosted 和硬件配置不变。
这是目标帧率，实际接收/显示帧率及双向音频稳定性尚需实板验证。

两端刷 build.85，开启麦克风和摄像头，正常通话两分钟，结束前输出一次
`status`，保留 CAM、VRX 和 video stall 日志。无需执行暂停命令。
若出现冻结或声音退化，两端重刷保留的 build.84，回到 5 fps 对照。

### build.86：设备通话与 VoIP 两档上行

用户 build.85（ELF a510e2805）实板日志显示 VGA/8 fps 固定 150 kbps
仍积压约 197～217 KB，画面明显卡顿。build.86 回到 5 fps，并对设备通话
及 VoIP 上行采用两档：高档 640×480/150000 bps，低档 320×240/96000 bps。
VoIP 原来的 VGA/8 fps/500 kbps 同时改为这个高档。SDK、Hosted/C6、引脚
和时钟沿用 build.84；H5 保持原控制器。手机发来的 VoIP 下行不受此控制。

媒体 owner 每 500 ms 观察一次：发送积压至少 64 KiB，或 SDK 反馈低于
120 kbps，持续 1.5 秒降档；发送失败立即保护降档。积压不超过 8 KiB，
且有效 SDK 反馈不低于 135 kbps，连续稳定 30 秒后恢复高档。SDK 反馈
5 秒后过期；不支持码率范围 API 的传输只使用本地积压/失败判断。
SDK 范围为 96～150 kbps，初始建议 149999 bps，编码器高档目标仍为
150000 bps，不跟随每次反馈反复改码率。摄像头隐私关闭时停止计时；
重开重新累计稳定时间；新连接从高档开始。

摄像头传感器持续 VGA，低档通过现有 PPA 缩放；编码器尺寸变化时重建，
请求新的起始关键帧。取消上一编码尺寸作为永久上限的限制，以便恢复 VGA；
明确的内存资源 fallback 仍保留。接收画布保持 640×480，不改变旋转策略。
主机测试不能证明硬件编码器实际输出了完整 SPS/PPS 或微信接受动态尺寸。

两端刷 build.86，开麦克风和摄像头，正常通话两分钟；观察
`video quality tier=high/low` 和 CAM 尺寸。正常网络应高档稳定；出现拥塞
应降为 320×240@5，恢复后等待 30 秒。分别测试设备通话和微信通话，
关注切换后是否黑屏、花屏、音频断续。结束前一次 status，保留切档前后日志。
若退化，两端重刷保留的 build.84；不再使用已明显卡顿的 build.85 作为基线。

### build.87：保留两档，取消 CALL/VoIP 的 SDK 码率范围调用

用户 build.86 日志身份为 ff53c1630，与保留 ELF 一致：32.909 秒降档，
33.057 秒编码器重建为 320×240/5 fps/96 kbps；47.377 秒接收了新
SPS/PPS/IDR，随后 VRX 为 320×240。证明这次降档与动态接收已工作，
不能证明恢复高档或 VoIP 兼容性。降档后仍有 10.808 秒输入间隔；该帧
解码耗时仅 36 ms、队列等待约 71 us。发送积压采样约 89 KB，之后缓慢
下降，73.637 秒仍约 23 KB。不能将这次结果验收为卡顿修复。

build.86 相比 build.84 重新调用了 TiRtcConnSetVideoBitrateParams，
SDK 很快将建议码率降到 96 kbps。接口配置传输控制，并非纯观测；
它与新一轮卡顿相关，但网络条件/对端差异尚未排除，不能据此定根因。
build.87 只去掉 CALL/VoIP 两档控制器中的该调用和 SDK 建议消费，
恢复 build.84 的这项传输设置；H5 原控制器保持原样。两档配置、
64 KiB 持续 1.5 秒降档、发送失败保护、8 KiB 以下稳定 30 秒恢复、
隐私计时复位、缩放及关键帧策略都沿用 build.86。

两端刷 build.87，开麦、开摄像头正常通话两分钟；开场应看到
`video quality ... sdk-feedback=0 control=local`，不用输入探针命令。
保留 CAM、VRX、切档日志，结束前一次 status。重点对比秒级输入断流
及发送积压。即使主机测试/编译通过，也不能确认实板已恢复 build.84
的稳定性；若仍明显卡顿，回退保留 build.84，不继续降低帧率或分辨率。

### 保留的对照基线：build.87（2026-10-11 用户要求保留）

后续调优以此版本为对照；改动前保留原参数与固件，不能将候选版本
的主机测试通过当作实板稳定性证明。

- 固件：`1.0.0+build.87`，构建时间 `Oct 11 2026 22:52:30`。
- ELF SHA-256：`2a5e9c790c0f75fa8c58e84adc4bdae1b7addfaf47bd0dc8fcb815b2c7cd22ef`。
- BIN SHA-256：`86006f55debf08232eb3d3e2e976e00a805ac84aeeb4b3c447dc91e6b184ea4f`。
- 原 BIN/ELF、构建/检查日志、身份记录：
  `firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/artifacts/1.0.0+build.87/`。
- TiRTC 沿用 build.84 的 `20260922-p4-fixes2` 本地修复批次；
  库 SHA-256：`6c5c1543f4a099c2f8fdfdff5b50ef728cf181ce09931c2798d34e84d22473b1`。

| 场景 | 输出尺寸 | 目标帧率 | 编码目标码率 | GOP | QP |
|---|---|---|---|---|---|
| 设备通话/VoIP 高档 | 640×480 | 5 fps | 150000 bps | 10 帧/约 2 秒 | 30–46 |
| 设备通话/VoIP 低档 | 320×240 | 5 fps | 96000 bps | 10 帧/约 2 秒 | 30–46 |
| H5 查看 | 1280×960 | 20 fps | 3000000 bps | 40 帧/约 2 秒 | 30–45 |

设备通话/VoIP 从高档开始，每 500 ms 检查本地发送状态：积压至少
64 KiB 持续 1.5 秒降档，视频发送失败立即降档；积压不超过 8 KiB 且
没有发送失败，连续稳定 30 秒恢复高档。关闭摄像头清除累计计时。
不调用 SDK 码率范围接口，不消费 SDK 建议切档；H5 继续使用原控制器。

这些码率不是硬性线速上限。传感器在两档都采集 640×480，低档通过
PPA 缩放，显示画布保持 640×480。VoIP 两档只控制设备上行，手机
下行不受此策略控制。实测连接日志：TGMP/tgtrp、MTU1200、
poll_segments16、发送缓冲2097152字节；传输 poll timeout 配置20 ms。

用户提供的同身份实测日志（不是完整双机原始采集）：

- 媒体开始时间 1636528 ms，远端关闭错误时间 1681507 ms，约 45 秒。
- 接收约 4.8～5 fps，显示约 4.0～4.7 fps；发送积压采样 0～4940 字节。
- 有一次约 761 ms 输入间隔，后续片段未见秒级断流；未触发降档。
- 结束后 status：音频 rx-overflow=1、音频 decode-fail=0、i2s-fail=0。
  audio-tx=839，不能据此宣称全程满负载双向音频已验收。
- `-40008` 在 SDK 头文件定义为 `TIRTC_E_CONN_REMOTECLOSE`，即远端
  主动关闭；本端日志不能确定是人为挂断还是对端其他原因。
- 相比 build.86 明显改善，支持进一步排查 SDK 码率范围配置的影响，
  尚不能排除网络/对端等差异或认定整个 SDK 是根因。

已完成：编译、统一主机检查、ASan/UBSan；覆盖率记录行93.57%、
分支64.49%。待验证：持续两分钟以上双向通话、实际低档恢复高档、
VoIP 动态尺寸兼容性及连续声音。build.84 保留为固定 VGA/5 fps 回退点。

### build.87 VoIP 已知问题与提交状态

用户随后提供同身份 build.87 的 mode=3 日志，并明确反馈 VoIP 通话质量
不行。此次下行是 480×352 MJPEG，旋转 cw90；上行已从 VGA/5 fps/
150 kbps 降到 QVGA/5 fps/96 kbps。降档后发送积压采样仍约 45～84 KB。

1814175～1844232 ms 的约 30 秒内，rx 从 18 增至 71，presented 从
15 增至 37，即接收约 1.76 fps、显示约 0.73 fps；decode-fail=0。
同期相机保持约 5 fps，低档稳定窗口实际码率约 92～104 kbps。
status 中音频 rx-overflow=35，记录到 209 ms 接收间隔。

这些证据说明 VoIP 尚未达到可用质量，不能因为设备通话改善而验收 VoIP，
也不能仅凭发送积压认定 SDK 或 Wi-Fi 为根因。尚需分别定位 VoIP 传输、
MJPEG 接收/显示及音频连续性；本轮未实施新的 VoIP 修复。
用户决定暂缓排查并提交现有代码，保留 build.87 参数和上述问题。

### 两档通话试验（2026-10-12）

构建版本、哈希与验证范围见[试验交付记录](P4_TIERS_IDF_555_TRIAL.md)。

用户要求三个 ESP-IDF 工程统一升级到 5.5.5，并将 P4 设备互呼和微信 VoIP
上行改为以下两档；历史 build.87 继续保留作对照。此版本是试验，尚无硬件通过结论。

| 档位 | 编码尺寸 | 目标帧率 | 编码目标码率 | GOP | QP |
|---|---|---|---|---|---|
| 高档 | 640×480 H.264 | 12 fps | 512000 bps | 24 帧 / 2 秒 | 30–46 |
| 低档 | 640×480 H.264 | 8 fps | 256000 bps | 16 帧 / 2 秒 | 30–46 |

两档都保持原生 VGA 采集和完整画面，帧间隔分别向上取整为 84 ms / 125 ms。
声音仍为 A-law/8 kHz/单声道/20 ms，流号、SDK 库、下行订阅与旋转规则沿用原合同。
CALL/VoIP 不启用 SDK 码率范围或建议消费。

保护由本机媒体 owner 执行，每 500 ms 检查一次：

1. 高档积压 ≥64 KiB 持续 1.5 秒，或发送失败，转低档。
2. 低档积压 ≥64 KiB 持续 3 秒，或发生新的发送失败，锁定停止本端视频上行。
   停止采集/编码与视频提交，保留同一通话的音频、下行订阅与远端画面。
3. 未进入停发锁定时，积压 ≤8 KiB 且无发送失败，健康持续 30 秒恢复高档。
4. 停发锁定不因积压清空自动解除；本次通话手动关闭再开启摄像头可在低档重试，
   新通话重置为高档。摄像头隐私开关不会被拥塞策略自动改写。

原有严重拥塞保护保留：发送失败或积压达到 SDK 容量 50% 时暂停采集，
至少等待 2 秒且积压降到容量 10% 以下才允许恢复；停发锁定优先于此恢复。
它用于及时止住提交，不能强行清空 SDK 已积压的数据，也不保证底层断链时音频仍可送达。

两档与阈值均为本轮试验值。发送成功不证明接收/显示流畅；仅发送侧积压无法识别
对端解码过载，收到日志后需分别判断传输、解码及呈现瓶颈。

采集步骤：

- 设备互呼两端使用同版候选固件，各记录 `status` 身份、网络条件与完整串口日志；
  微信场景同时记录手机侧网络及可见卡顿时间，不将手机下行尺寸当成设备上行目标。
- 双方开麦、开摄像头，轮流持续说话和移动画面，每种通话至少两分钟，记录卡顿时间、
  方向及实际流畅度；随后挂断重拨。首次试验保持相同 AP、场景和音量。
- 重点比对 `video quality tier=`、`video uplink stopped:`、相机 CAM、周期
  `p4_video downlink`、`video stall` 与音频统计。分别计算每个稳定档位的发送、
  接收、解码、显示速率及溢出增量，不只看通话末尾累计值。
- 验证低档恢复、停发后声音/远端画面、摄像头关闭再开启重试，以及新通话复位。
  未实际触发的分支记为待验，不从正常通话推断拥塞保护有效。
- 用现有 `media-diag` / `video-submit pause` 区分发送负载影响，必要时保留同条件
  build.87 对照。只记录实测值，不预设达到 12 fps；若 VGA 解码无法持续跟上，
  再独立比较降低分辨率或显示负载，避免同时调整更多变量。

回归入口：`test_p4_fixed_call_bitrate.py`、`test_p4_video_quality.py`、
工程 `test_p4_video.py`、`test_full_frame_uplink.py`，均由统一检查执行。
升级 IDF 的实际组件配置由 `test_p4_sdk_link.py` 验证；信号量 ABI、SDK 哈希、
FreeRTOS 配置及线程栈检查继续保留。5.5.4 历史 SDK 构建资料不改写为 5.5.5 的编译证据。


### build.93 原采集模式画质对照（2026-10-12）

build.92 双端设备通话日志确认 640×480、8 fps、256 kbps、GOP16 生效；
上行约 7.1～7.9 fps，下行显示约 3.6～4.0 fps，转换平均约 181～232 ms。
约 30 秒时的两端音频接收溢出计数分别为 5 和 0；采样时刻及场景不同，
不能将它们与此前较长通话的 142 次直接计算改善比例。
用户提供的 VoIP 手机截图有明显彩色横纹和边缘错色，同场景 H5 截图较少，
两者都有高光发白。这支持采集路径对照，尚未证明原生 VGA 的具体故障点。

build.93 将 `APP_MEDIA_CALL_NATIVE_VGA_CAPTURE_ENABLE` 设为 0，设备/微信
视频选择现有 1280×960 传感器模式，经完整画面缩放输出 VGA，
编码继续使用 8 fps、256 kbps、GOP16；H5 和音频参数沿用 build.92。
它是诊断对照固件，尚未证明画质修复或性能改善。

build.92 原始 BIN/ELF 已保存在工程 `artifacts/1.0.0+build.92/`。
应用 BIN SHA-256：`a8bf00cfe4ab3dea4fb9f1bd858b3b980746e1be2603546bb0a21b0292fae528`；
ELF SHA-256：`da1b1f6d3236df568a31f8ff06333db56a696a892e04f094a9a553cd8df45357`。

验收时固定机位、物体和光照，对比 build.92/93 的 VoIP 与 H5 截图。
build.93 启动应出现采集 `1280x960`、编码首帧 `source=1280x960`、
`input=yuv420-ppa-scale`、`output=640x480@8`，并确认 `gop=16 bitrate=256000`；
通话应不再选择 `640x480_subsample_45fps`。

每轮持续说话并记录音频
溢出增量、发送积压、CAM/VRX 帧率、上行 convert 和下行 cvt 耗时。
如彩纹消失，只能先缩小到原生 VGA 采样/ISP 或两条输入处理路径的差异，
仍需进一步分离传感器设置、像素布局与转换，不能直接宣称 Bayer 相位已证实。


build.93 开发构建：应用 BIN 为 `build/xiaotai_esp32p4.bin`，5,814,976 字节；
BIN SHA-256：`c4ed3c4092190bc0073e26a85acc24900e3e5f2dd613fce4fb2eefa308438c01`。

匹配 ELF 为 `build/xiaotai_esp32p4.elf`，38,069,072 字节；
ELF SHA-256：`35ce82faab7d32c2dfd8c7e798be35ab1aa75e7644cd31ae7e2c84f7adc5360e`。

ESP-IDF 5.5.5 环境检查、编译及 BIN/ELF 身份核对通过；本机无串口设备，
烧录、画质对照和通话性能验证均为 SKIP。`build/` 身份记录仅在文件未被覆盖时有效。


### build.94 上行半尺寸 CPU 缩放对照（2026-10-12）

用户回传 build.93、ELF 前缀 `35ce82faa` 的 VoIP 日志确认原 1280×960
采集模式和完整 VGA 缩放生效；新截图已看不到此前明显彩色横纹，仍偏软且
有高光发白。场景不同，不能定量比较清晰度，也尚未证明具体 Bayer/ISP 根因。

VoIP 上行多数窗口为 3.4～3.7 fps，一段达 6.2 fps；缩放平均 81～149 ms、
编码调用平均 27～112 ms、处理循环平均 114～282 ms，发送缓冲大多接近零。
上行和微信 MJPEG 下行都使用阻塞 PPA，CPU 调度和内存带宽也可能参与；
这支持绕开一路 PPA 的对照，尚不能直接断定是 PPA 排队造成。随后 H5 的
`-40008` 在锁定 SDK 头文件中为远端主动关闭，设备日志未说明远端关闭原因。

build.94 对精确无旋转、无裁剪、完整画面的 2:1 缩小使用 CPU box 平均：
亮度平均 2×2 像素，U/V 分别平均 2×2 色度样本，保留 OUYY/EVYY 行相位。
它使用原输出缓冲，不增加逐帧分配；CPU 读前失效 DMA 输入缓存，写后回写
输出供硬件编码器使用，错误时不发布输出。旋转、裁剪和其他倍率仍走原 PPA。

采集仍为 1280×960，设备/微信编码仍为 640×480、8 fps、256 kbps、GOP16。
缩放滤波与 PPA 可能不同，需要实拍比较清晰度和色彩；CPU 是否更快、是否影响
音频与双向显示，均待实板验证。build.93 原始 BIN/ELF 已保留在工程
`artifacts/1.0.0+build.93/`，身份与上一节一致。

启动应看到 `YUV420 scaler ready` 的 `engine=cpu-half-box`，编码首帧为
`source=1280x960 input=yuv420-scale output=640x480@8`。每 10 秒 `CAM` 的
`s` 为缩放总耗时；新增 `enc-us=in/process/out` 分别为编码输入缓存同步、
编码库调用（含等待/调度）及输出缓存同步耗时，不能将 process 当纯硬件时间。
固定场景和双向视频状态，对比 build.93/94 的实际帧率、缩放/编码耗时、
音频溢出增量与听感；通话中采集 `status`，挂断后计数可能属于后续会话。


build.94 开发构建及 BIN/ELF 身份核对通过，`bash tools/check.sh` 全部通过。
应用 BIN 为 `build/xiaotai_esp32p4.bin`，5,816,304 字节；
BIN SHA-256：`b2ab9512586ede661fd4eb6adf110b2716824cb80dc6ca7aaf64e190fda21145`。

匹配 ELF 为 `build/xiaotai_esp32p4.elf`，38,080,120 字节；
ELF SHA-256：`f08b5bf52c4191d73269dab87d174d77dddb24bf594e1734e3272508b2d2d7e0`。

后续在 `/dev/ttyACM0` 读取到此确切 ELF 的启动日志：CPU 缩放器预热时，
ESP-IDF 5.5.5 拒绝 `DIR_M2C | UNALIGNED`，媒体初始化返回
`ESP_ERR_INVALID_ARG`，应用随即 abort。此前只读串口命令无响应是此启动
故障所致，不能归因于串口连接或摄像头。build.94 的匹配产物已保留在
`artifacts/1.0.0+build.94/`。CPU 缩放画质及双向性能仍未验证。

### build.95 修复 CPU 缩放缓存同步启动故障（2026-10-12）

只将 DMA 输入缓存同步改为 IDF 支持的 `DIR_M2C`；摄像头的用户缓冲按
64 字节对齐分配，完整 1280×960 YUV420 长度也能被 64 整除。
输出仍使用 `DIR_C2M | UNALIGNED`，像素缩放与码率、帧率保持不变。
`test_p4_uplink_half_scale.py` 对旧入口的非法标志先失败，修改后通过；
`bash tools/check.sh` 和 ESP-IDF 构建通过。应用 BIN/ELF 身份已核对：

- BIN 5,816,304 字节，SHA-256：
  `a51e4d49986bbcea28766f0fa842c8beb1350eb3f7c3f9fd0ae769acd7c2c962`。
- ELF 38,080,120 字节，SHA-256：
  `617132389ec3a5efaca5490efa016aea91e468ca536b2db2ad80556918d3c6c5`。

build.95 已经写入 `/dev/ttyACM0` 的 ESP32-P4，`app-flash` 对 5,816,304
字节应用完成 Flash 哈希校验。复位后应用身份为 `1.0.0+build.95`、
ELF 前缀 `617132389`；1280×960→640×480 的 CPU 缩放器预热在约 23.8 ms
内返回 `ESP_OK`。Wi-Fi、TiRTC、MQTT 和控制台均启动，`status` 显示空闲会话。
匹配固件保存在 `artifacts/1.0.0+build.95/`。双向通话画质、实际帧率和
音频仍待同场景实板验证；预热耗时不能直接当成通话期耗时。

### build.98 原生 VGA 与全幅缩小的实板原始帧对照（2026-10-12）

build.96/97 增加空闲时的 `camera-snapshot` 命令及显式
`capture-native`/`capture-full`，以同一固件直接取得编码前 YUV420 帧。
最初的两张第 0 帧几乎全黑；build.98 先丢弃间隔 250 ms 的四帧，约一秒后
保留第五帧，避免把曝光尚未稳定的启动帧当成画质结论。抓帧回归测试先在单帧
实现上失败，修改后验证两种模式各抓五帧、每帧归还、忙时拒绝；完整
`bash tools/check.sh` 通过。

在 `/dev/ttyACM0` 的同一固定场景，预热后导出 640×480、460800 字节
原始帧；串口数据按长度与 FNV32 校验后才转成 PNG。原生 VGA 两次采样的
校验值分别为 `7cf626ba`、`383f64f2`，两张都出现明显红蓝错边、彩色条纹和
高光假色。1280×960 采集、CPU box 2:1 缩小的两张校验值分别为
`db8614fc`、`8671197a`；同场景轮廓正常，均未见对应的彩边。原始图像仅存放在本机
`/tmp/xiaotai-{native,full}98*.png`，不提交仓库。

故障已在编码前的原生 VGA 采集链复现，因此单独调整 H.264 码率不能修复
这些彩边。对照尚不能区分传感器抽样寄存器、Bayer 相位与 ISP 去马赛克配置，
也不能据此推断 VoIP 实际发送帧率。当前通话默认继续选择完整 1280×960
传感器模式和 CPU 2:1 缩小，输出 640×480、8 fps、256 kbps、GOP16；
双向通话帧率和音频仍需要通话期日志验收。

最终 build.98 已通过 ESP-IDF 编译及完整仓库检查，并经 `/dev/ttyACM0`
`app-flash` 写入，Flash 数据哈希验证通过。复位后的 `status` 报告固件
`1.0.0+build.98`、ELF 前缀 `fb72645d6`、Wi-Fi 已连接、平台 API 就绪、
MQTT 已连接、TiRTC 已启动、会话空闲且 `last-error=0`。

匹配产物保存在 `artifacts/1.0.0+build.98/`：BIN SHA-256 为
`49bff5f007d0bf298d990bcb29cc17b22009ce4c6210374422949a915e9812ca`，
ELF SHA-256 为
`fb72645d6eeb32a84273e09452462eb1121d77fbf46643b84c3d4ab2105ecb44`。

用户随后提供同一 build.98 的设备通话日志：上行 `CAM` 实测 7.0～7.7 fps，
CPU 缩放平均 80.5～80.8 ms/帧，编码平均 10.6～12.4 ms/帧，循环平均
95.6～97.0 ms/帧；上行没有报告丢帧或发送失败，TiRTC 发送缓冲接近零。
启动期 23.8 ms 的缩放预热明显低估了通话期争用，不能代替实测值。

同期下行输入约 7.9～8.0 fps、解码约 7.2～8.1 fps，但转换及呈现仅
1.4～1.6 fps，转换平均 481～530 ms/帧，最大 871 ms。接收端播放队列
出现转换丢帧和一次重置/不连续；主要可见卡顿在设备端下行显示转换，
不在上行发送队列。音频解码 1868、播放 1867、RX 溢出 0，但记录到
一次 179 ms 接收间隔，不能宣称完整通话全程无声学间断。

### build.101 统一设备互呼与微信 VoIP 上行（2026-10-13）

build.99 的原生 VGA 寄存器试验仍有彩边；后续选择已验证原始画面较干净的
1280×960 传感器模式。build.101 将设备互呼和微信 VoIP 上行都设为
320×240、15 fps、200 kbps、GOP30，完整画幅经 PPA 1/4 倍缩小。
H5 仍为 1280×960、20 fps、3 Mbps；两种通话的下行媒体类型和音频参数
没有调整。双机接收端显示目标仍是 640×480，输入 QVGA 会按既有
contain/upscale 路径呈现。

公开配置、67 ms 采集节拍、固定码率、两档/会话切换及 PPA 缩放几何
回归先在旧微信参数下失败，修改后通过；`bash tools/check.sh` 和
ESP-IDF 5.5.5 编译通过。匹配固件保存在
`artifacts/1.0.0+build.101/`，BIN SHA-256 为
`54bed2a424ef15609081db6cfa82e607a6ccc626e8e53fb1a094532dcbd9fe5d`，
ELF SHA-256 为
`7383f54fcf562d6aba00e2ff942b9b58915ed792e292945e69660325d404613c`。

build.101 已进行一次设备互呼实板试验。上行编码器确认为 320×240、15 fps、
200 kbps、GOP30；相机取 1280×960，全幅缩至 320×240，首帧缩放 52.7 ms。
连续两次 `CAM` 窗口分别为 14.5/14.9 fps、153/112 kbps，缩放平均
62.2/58.1 ms，编码平均 2.8/2.3 ms，均无报告丢帧或发送失败。

下行同为 320×240，前一窗口输入 14.1 fps、解码 14.1 fps，但转换/呈现
仅 4.1/4.0 fps，转换平均 219 ms，其中 PPA 等待 154 ms；下一窗口
输入 7.8 fps、呈现 2.4 fps，转换平均 229 ms，其中 PPA 等待 190 ms。
这次试验的明显卡顿在本机下行转换与呈现，不能用上行接近 15 fps 代表
双向画面达到 15 fps。

代码路径显示，上行全幅缩小与下行放大/色彩转换都注册为 PPA SRM 客户端，
ESP-IDF 5.5.5 将它们排入同一 SRM 引擎队列并等待事务完成。下行 `cvt`
除 PPA 调用外还含 I420→PPA 输入格式打包和 RGB565 字节交换：两个窗口的
`pack/swap` 分别约 39/18 ms 和 20/18 ms；PPA 调用等待占 `cvt` 的约
70% 和 83%。

首帧上行缩小 52.7 ms、下行 PPA 调用 31.9 ms，两个调用的
观测墙钟时间合计已超过 15 fps 的 66.7 ms 帧周期。共享 SRM 及 PSRAM
访问压力足以解释双向呈现跟不上目标帧率；现有计时尚不能把 PPA 调用等待
进一步拆成排队、DMA 实际执行、缓存同步和任务唤醒。要确认各项贡献，
可在同一通话中分别关、开本机摄像头，对比两段 `VRX cvt/ppa` 与 `CAM`
统计，并保留对端同步日志。

接收累计帧数在 44.691 秒至 49.694 秒保持 221，发送累计数从 296 增至
370；约 53.807 秒 TiRTC 报 `-40007` 并结束通话。发送缓冲仅数十 KiB，
Wi-Fi/SDIO 主机统计不能证明远端收包，也没有对端同步日志，因此无法把
接收停顿和断线归因于无线链路、对端发送或 TiRTC。微信 VoIP 尚无 build.101
实板日志，音频连续性及双向长期稳定性也未验收。两类通话维持共同的
320×240、15 fps、200 kbps 配置，下一轮应两端同录日志并观察下行转换与
接收停顿。

### build.102 设备互呼下行原尺寸居中（2026-10-13）

按用户选定的显示方式，H.264 设备互呼下行 320×240 图像在 640×480
视频画布中央以原像素尺寸显示，四周留黑。该尺寸不再走 PPA 放大；仍须
把解码后的 I420 转为屏幕所需的 RGB565。微信 VoIP 的 MJPEG 下行路径
没有改动。设备互呼和微信 VoIP 上行仍为 320×240、15 fps、200 kbps。

`test_p4_direct_i420.py` 通过公开转换接口验证 QVGA 不提交 PPA；
`test_call_video_fit.py` 调用生产像素转换函数，逐像素检查 0°/90°
的原尺寸居中和黑边。两项测试修改前失败、修改后通过，已纳入
`tools/check.sh`。

ESP-IDF 构建通过，产物位于
`artifacts/1.0.0+build.102/`，BIN SHA-256 为
`0d253b9a2c229c3629d1f9c2b64aae812689305a1807e1a5ad320cf4a80c3c73`。
主机测试不能证明实板转换耗时或接收稳定性；下一轮要记录 `VRX`
的 `cvt/ppa`、`engine`、呈现 fps，以及两端同步日志和音频溢出增量。

### build.103 QVGA 下行批量颜色转换试验（2026-10-13）

build.102 实板设备互呼已确认 `VRX engine=software`、`ppa=0`，
下行输入/解码约 13.6–14.3 fps，呈现约 5.2–5.6 fps。`cvt` 平均
161–170 ms，最大 223 ms；因此取消 PPA 放大仍未达到 15 fps。
本次样本接收持续增加、`decode-fail=0`，不能再把低呈现率解释为
接收帧不足。该段 `status` 的 `audio-tx=0`、`audio-rx=0`，
不能用于判断通话音频连续性。

Espressif 的 [ESP Image Effects 说明](https://docs.espressif.com/projects/esp-adf/en/latest/basic-components/effects/esp-image-effects.html)
支持任意分辨率的颜色转换。

其
[P4 性能表](https://github.com/espressif/esp-adf-libs/blob/master/esp_image_effects/doc/PERFORMANCE_ESP32P4.md)
显示优化的 I420→RGB565 路径快于普通 C 路径。这是独立基准，
不能外推本机双向通话帧率。

build.103 将 0° 的 QVGA 帧交给工程已使用的 `esp_image_effects`，
得到 320×240 RGB565 后按行复制到 640×480 黑色画布中央。
不缩放、不提交 PPA；转换组件不可用时回退 build.102 的软件路径，
90° 等旋转仍走已验证的软件路径。新增 150 KiB PSRAM 中间缓冲。

公开转换接口回归先失败、修改后通过，ESP-IDF 构建通过。
BIN SHA-256 为
`2d9e8e649c292a2a48f4a772aec2c563299651d885893810d532d19f29ade685`。
实际 `color/canvas` 耗时、呈现 fps 和音频计数仍待实板验证。

### build.113 设备互呼 MJPEG 首版固件（2026-10-13）

此前原生 VGA 采集的彩边出现在编码前原始帧，build.113 仍采用
OV5647 1280×960 全画幅采集，再等比半缩为 640×480 UYVY 并编码 JPEG。
设备互呼上行配置为 MJPEG 640×480、8 fps、质量 75、4 Mbit/s 发送预算；
微信 VoIP 保持 H.264 320×240、15 fps、目标 200 kbit/s，H5 保持其独立配置。

设备互呼下行显示改为 `contain`，四向几何主机测试通过，90°/270° 不再按
旧版 `cover` 策略裁切源画面。采集/缩放、JPEG 输入格式、下行显示等测试已纳入
`tools/check.sh`，ESP-IDF 5.5.5 编译通过。

对应发布固件 `1.0.0+build.113` 的应用 BIN SHA-256 为
`b46088f12733d76b202e01958392c0989448169b948a896b363a24a85008cd94`，
ELF SHA-256 为 `608710e17401bbc5a3a6dd5c4e5851a0476155cf477d047af53bd38454d08ce1`。

用户提供的设备互呼实板片段显示，10 秒窗口上行 7.9 fps、80 帧发送无丢帧；
音频接收缓冲溢出为零。同期累计下行接收 776 帧、解码 689 帧、提交显示
442 帧，显示仍明显低于 8 fps 目标。另有一次 173 ms 音频接收间隔记录。

这段日志验证了该次设备互呼运行，不代表完整场景或长时间验收，也没有证明
0°/90°/180°/270° 的实屏无裁切。后续应以两台同版设备记录通话双向日志、
实际屏幕画面、微信 VoIP、H5、弱网恢复及资源回收。

## CoreS3 持续对话采音观测

适用工具链：ESP-IDF **v5.5.5**。CoreS3 build.15 增加只读关联观测，
不调整 AEC、音量、麦克风增益、采样率、DMA 容量或任务优先级。
这是一版诊断固件，不表示重复说话或双讲问题已经修复。

进入 AI 对话后执行 `voice-diag 30`，在这 30 秒内正常提问、等待回复，
并在回复期间尝试说一句话。无需记忆秒数或刻意重复唤醒词。
命令结束后执行 `status`，保留从 Firmware 身份到两个命令结束的完整输出。
`voice-diag` 不录制 PCM，不打印识别文本或凭证。

新 `Audio window` 与紧邻的 `Voice levels` 使用同一个窗口 ID，包含 32 个
成功 AEC 块，即当前 16 kHz / 512 样本配置下的 1024 ms 音频。
相同 ID 重复打印表示尚无新完整窗口，不能重复计数。字段含义：

| 字段 | 含义 |
| --- | --- |
| `read-ms`、`wall/audio-ms` | 第一块读取开始至最后一块读取结束的墙钟区间、累计处理音频时长；不是 ADC 硬件时间戳 |
| `worker/dma-frames` | 32 块中，在读取前或后观察到播放 worker 活动、估算 DMA 尾音非零的块数；两项可能重叠 |
| `pending-peak` | 读取边界采样得到的待播数量峰值，含 worker 持有槽；排队不等于已出声 |
| `dma-tail-max-ms` | 已有播放时序模型估算的最大尾音余量；是保守边界，不是实测 DMA 填充量 |
| `clipped-mic/ref` | 该窗口接近满量程的样本数，阈值沿用 ±32700；与整机累计数分开 |
| `tx/rx/drop` | 相同读取区间内应用成功发送、下行入队、应用丢弃计数的增量；不证明服务器收到或识别 |
| `capture-overflow` | CoreS3 I2S RX 驱动队列溢出事件增量，不等于丢失 PCM 样本数 |

CoreS3 通过 IDF 的 `on_recv_q_ovf` 回调只计数，不在中断中打印或做音频处理。
依据锁定版本的 [I2S 实现](https://github.com/espressif/esp-idf/blob/b774170ff46c393eeb5e495ea37936038d3f4f4f/components/esp_driver_i2s/i2s_common.c)：
队列满时移除旧条目并触发回调。观测注册在通道初始化后、codec 启用之前。
立创 S3 复用窗口统计，但未接入该硬件回调时显示 `unknown`；P4 未提供关联窗口，
显示 `unavailable`。不能把未提供观测解释为没有溢出。

会话代次、模式、激活状态变化会丢弃未完成的观测窗口，不改变实际采音和发送。
会话计数清零与代次更新交错时，增量标记为 unknown，避免整数下溢制造巨量丢包。
这些只是读取边界采样，不能识别是谁在说话，也不能为已经积压的 PCM 还原采集时刻。

命令开始、结束会各打印已有的最多 8 条运行时事件。`ASR caption final`
表示收到服务端用户最终识别字幕；`AI caption final` 表示 AI 最终字幕。
它们是固定事件标签，没有对话原文；历史容量有限，早期事件可能被淘汰。
事件时刻和读取区间共用设备单调时钟，用于缩小排查范围，不能代替声学听音验证。


## CoreS3 build.16 上行 G.711A 对照

工具链仍为 ESP-IDF **v5.5.5**。build.15 用户日志已确认播放时 I2S RX 队列溢出：
例如窗口 147 的 wall/audio-ms=1558/1024、capture-overflow=10；多个无播放窗口
接近实时且溢出为零。这证明存在本地采集丢失，但不能单独确定 AEC 计算、抢占或
PSRAM 带宽各占多少，也不能由应用 dropped=0 否认底层采集溢出。

按用户要求，build.16 仅把 M5Stack AI 上行切为 G.711 A-law / 8 kHz / 单声道，
保留 Opus / 16 kHz 下行和原有硬件/AEC参数。会话声明、格式校验、160 字节帧、
TiRTC 标记和 8 kHz 预录音衔接同时切换；不更改唤醒模型和识别阈值。
本地开关是 `CONFIG_STARTER_AI_UPLINK_G711A=y`，其他板卡不启用。

仍执行一次 `voice-diag 30` 后接 `status`。先确认日志中的
`input=alaw/8000 output=opus/16000`（build.17 起） 及后续 AI audio admitted；
若没有准入或出现 unsupported audio profile，保留该协商错误，不能继续声学对比。
准入后比较相同音量下播放窗口的 capture-overflow、wall/audio-ms、aec-us-avg，
以及 status 的 Audio encode timing。实际能否少重复、自然插话仍需听音验证。
减少 CPU 编码开销是本次实验目的，不预先认定它一定解决采集丢失或削顶。


### CoreS3 build.17：AI A-law 协议名称修正

build.16 用户日志显示 start_session 响应被本地校验拒绝，错误 262 是
`ESP_ERR_NOT_SUPPORTED`，尚未启动 AI 媒体，不能进行 CPU/AEC 对比。
该片段未记录实际返回字段和固件身份，不据此断言服务端返回了什么。

核对[官方 AI 接入协议](https://github.com/tangeai/tirtc-server-example/blob/fd70964a5ad3d7bd100c4241babb8f07d8d0c6fd/thing-connect/device-ai.md#2-发送-start_session)。

规范名称是 `alaw`，`g711a` 为兼容别名。build.16 却只接受后者；生产响应
分支回放已证实合法 `alaw/8000/1` 会被拒绝。build.17 请求使用 `alaw`，
接收兼容两种名称，仍要求上行 8 kHz/1、下行 Opus 16 kHz/1。
本次参照的是官方协议命名规则，没有复制 Linux 媒体线程实现。

若再次拒绝，记录紧随其后的 `AI start response` 三行：result/session-id-present、
input 和 output 的 codec/rate/channels/supported。missing/invalid/unknown 表示
缺失、类型错误或非白名单名称；数值 -1 表示缺失或非数值。日志不输出原始 JSON。
错误响应仍结束会话，不自动回退格式；AEC、增益和媒体工作线程保持 build.16。

### ESP UI 周期任务的范围

产品状态仍以 100 ms 刷新，但常规 UI 和输入处理使用 `starter_runtime_status_snapshot()`，
只读原子状态，不再逐次扫描 FreeRTOS 栈水位；控制台 `status` 和诊断页仍按需测量。
P4 的 30 ms 显示 timer 初始暂停，只在通话页且视频 owner 已就绪时运行；
语音通话、AI、待机和 H5 首页不运行该显示轮询。离开视频或挂断时做一次显示清理。
这项优化去除可确认的重复工作，不代表实板 `UI refresh slow` 或 AEC 超期已经消失。
