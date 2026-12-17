# 微雪 ESP32-P4 3.5 寸屏 · 3.0 基础版工程

板：[`boards/waveshare/p4-rev3-v3`](../../../../boards/waveshare/p4-rev3-v3/README.md) · 产品：[`products/waveshare-p4-basic`](../../../../products/waveshare-p4-basic/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记；这个工程编哪些组件、板包目录在哪，读 `generated/xiaotai_3_0.cmake`，由 `tools/generate_3_0_config.py` 从板清单和产品清单生成，不手写。登记的有 `port/`、`common/framework`、`common/eventlog`、`common/at`、`hal/`、`hal/drivers`、`hal/drivers/hosted`、`hal/drivers/camera`、`net`、`net/discovery`、`net/signaling`、`net/rtc`、`core/identity`、`core/call`、`core/desk`、`app/desk_console`、`app/status_panel`），板包是 `boards/waveshare/p4-rev3-v3`。和 Windows 样例、ESP32-S31 工程用同一份 L1～L5 源码。开机依次做下面几件事，全部打到 UART0（板上 USB 转串口，115200）：

1. `xiaotai_hal_init()` 启动板表，打印板子身份和板级诊断；
2. 打印清单行（产品、板、级别、需求位，来自生成的 `generated/xiaotai_product_config.h`），再用 `xiaotai_hal_require()` 对照产品需要的能力，打印缺什么（屏、触摸、音频、按键、摄像头和网络都已接入，现在报 `met, missing 0x0`）；
3. 打开屏，按条带刷一帧测试画面，打开背光，轮询一次触摸，打印每步结果；再打开麦克风，丢掉起始暂态后采 400 ms，按声道打印 RMS 和峰峰值，然后功放关着写 200 ms 静音，打印读写错误、溢出和欠载；再给摄像头上电、按 1280×960 YUV420 开流，3 s 内取 3 帧，逐帧打印尺寸、字节数和字节统计（最小、最大、均值、非零比例），然后关流下电；`h264 check` 再开一次流，用芯片的硬件 H.264 编码器（`hal/drivers/camera` 的 `xiaotai/drivers/h264_encoder.h`，经 `esp_h264`）编 5 帧（1280×960、2 Mbit/s、首帧强制关键帧），逐帧打印 Annex-B 起始码、NAL 单元（SPS 7、PPS 8、IDR 5、片 1）、字节数、相对原始帧的压缩比和编码毫秒，再借住一帧单独做一次“打开、编一帧关键帧、关闭”，核对堆回到原值（全部与内部 RAM 都是 +0 字节）；再打开主按键轮询 200 ms，没人按时应为 0 个事件；
4. 启动框架：身份引擎（`core/identity`）、网络引擎（`net/`）、通话模块（`core/call`，回环 RTC 后端，结束事件走框架的终态保留槽）和桌面样例是框架的四个模块。身份引擎只读 2.x 存的设备凭据，打印 `identity: valid, generation 1` 这样的状态，不打印设备号和密钥。跑桌面样例的 20 步自测（和 Windows 样例同一段脚本，由真实 JSON 协议帧驱动：AI 字幕帧带情绪词和整句标记，来电、拒接、接听、挂断信令帧；含 AI 播报字幕时来电转提醒、拒接 AI 照常、接听让 AI 交出音频、第二路来电回忙音、通话中 PCMA 8k 媒体回环、空闲来电未接超时、畸形帧和未知情绪词被拒、设备档案帧），打印 `xiaotai 3.0 basic self-test: n/20`；再读通话模块的计数打印 `call check`（来电、转提醒、回忙音、接通、结束、旧代次、发件箱重发与丢失），状态屏的通话行随通话状态重画；再读 AI 对话（`core/ai_chat`）的计数打印 `ai chat check`（状态、轮次、字幕句数、情绪、被来电抢占、通话中被拒、事件丢失）和状态屏最后两行（AI 状态与最新字幕）；`protocol check` 核对本构建的 `PROJECT_VER`（仓库根 `VERSION` 经生成器设成）与生成的版本一致，用它和本板的芯片、板卡 ID、硬件版本填一条设备档案帧（`core/protocol`，没有占位值）再解析回来比较，并确认与信令桥（`core/bridge`）发出的相同；开机时还打印由需求位选出的 AI 交互方式（`ai chat: touch-screen ...`）；然后媒体检查（`main/media_check.c`）：经控制台来电并接听，主任务读 ES8311 麦克风 1 s，每 20 ms 一帧（16 kHz，第一个麦克风声道）交给业务任务用 `xiaotai_call_send_audio()` 编成 PCMA 8 kHz 发出，回环收回后解码升回 16 kHz 交给桌面样例计数，不外放；打印发出、收回、拒收、丢帧、读错、溢出，输入与解码后的 RMS，挂断后桥的开关次数和内部 RAM 差；`bridge check` 再跑 11 步信令自测（进程内信令桥：联系人、上线发档案、设备联系人与微信联系人来电、服务端接听、挂断、拒接，回执帧打印为 `[发布] {...}`，AI 整句带情绪，被拒帧只计数），并核对状态屏重画到最新快照、最后一行是 `SAYS NICE TO MEET YOU.`；`room check` 跑 16 步多人对讲（`core/intercom`：AI 占着麦克风时进不了房、按住说话与抢麦、别人在说话时被拒、房间里来电转提醒、拒接留房、接听让出话筒、挂断回到收听、离房），核对房间回到空闲、终止通知未丢、状态屏重画过；`room media check` 用真麦克风走对讲媒体（`core/intercom` 经它自己的回环链路）：进房、按住说话 50 帧编成 PCMA 8k 发出并解码收回，松开后再发被拒，再按住时来电并接听，房间暂停、房间帧被拒、通话发 10 帧往返，挂断后回到在听，离房挂断链路；核对 0 丢帧、0 溢出、0 读错，全部堆与内部 RAM 差都是 +0；`video check` 接通一路通话，摄像头实时帧经硬件 H.264 编码后逐帧交给 `xiaotai_call_send_video()`，回环收回的帧按哈希与发出的逐字节一致，并核对 SPS、PPS、IDR 与结构完整；视频通路在每次发送前后读堆，差为 +0（本地可用 `-DXIAOTAI_P4_H264_DUMP=1` 把第一帧关键帧按十六进制打印出来，在电脑上还原成 .h264 用 ffprobe 核对；默认关）；
5. 网络检查：引擎在框架启动后自己经网络零件的 `prepare()` 建好到 ESP32-C6 的 SDIO 链路，读协处理器身份，然后联网，失败按自己的退避重试。它的事件经框架事件总线送到桌面样例，控制台打印“网络已连上”“网络已断开”。固件等引擎拿到 DHCP 地址，打印用时和协处理器身份；再经 `net/discovery` 和端口的 HTTP 客户端对发现地址连发五次只读 GET，间隔 100 ms（`main/Kconfig.projbuild` 的 `XIAOTAI_P4_DISCOVERY_URL`，默认是产品的官方发现地址，本地可改成别的环境，留空跳过），逐次打印状态码、响应字节数、耗时，第一次打印读到几个服务，最后一行 `http bench` 汇总 200 的次数、耗时最小/中位/最大、内部 RAM 低点和链路是否掉线，压的是 SDIO 收发队列各 10 包的设置，不打印任何地址；接着用读到的 `device` 与 `call` 服务地址和 `core/identity` 给出的本机指纹跑业务 HTTP API 回环自检（`core/cloud` 经 `net/api` 的本地回环服务：绑定码、授权、签名登录、设备档案、联系人进簿，8 种故障各打联系人与登录），打印 `API 回环：...故障 16/16 安全拒绝` 和 `api check: pass`，请求一条也不发往服务端；最后让引擎断开（不打印网络名和地址）。ESP-Hosted 的 Wi-Fi 部分（`eh_wifi`）每次配置和断开都会在 info 级打印网络名，端口的日志策略和协处理器驱动把它压在 warning 级，开机串口上 0 行网络名、0 个 IP；
6. 信令检查（`main/signaling_check.c`，不连代理、不呼叫）：信令信封分类器分两段喂 3 条消息（`unbind`、普通、非法）；在线模块经端口的标准 esp-mqtt 后端建一个客户端但不启动，核对未启动时心跳被拒，再销毁；RTC 会话核心在板上回环后端上跑一通完整呼叫（启动、拨号、回送一帧、挂断、停止），打印各事件次数；
7. 实时状态屏：框架启动后，屏幕从测试画面换成 3.0 状态面板（`main/status_screen.c`）：板名、Wi-Fi 状态和连上/断开次数、屏/音频/摄像头/按键/触摸是否就绪、按键次数、触摸次数和最后一次的位置。一个任务每 10 ms 轮询主按键、每 30 ms 读一次触摸，报成桌面事件；快照变了就只重画变了的那几条。送屏条带 24 行（一条文字一次传输）。检查时再注入一次按键和触摸，核对它们上了屏，打印画了几次、最慢多少毫秒、Wi-Fi 行重画几次和轮询错误数。每个检查阶段后打印一次内部 RAM（`memory after ...`）：当前空闲、本阶段最低、目前为止最低的阶段，以及 ESP-IDF 自己的“开机以来最低”。后者把 PSRAM 支持在开机后留出的 192 KB 内部池（`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`）一直算作 0，所以总比内存真正到过的最低点少约 192 KB；本阶段最低用 ESP-IDF 的局部最低监测，每个阶段重新起算，不受这个影响。最后打印内部 RAM 和 PSRAM 的空闲水位。哪几项零件检查要跑，按生成的产品需求位决定，产品不需要的零件跳过、屏上显示为没有。
8. 现场诊断控制台：开机检查全部跑完后，主任务留在 UART0（板上 USB 转串口）当只读诊断控制台（`common/at` 的 `xiaotai/at_diag.h`），打印 `field console 0x0: AT | AT+HELP | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL`。115200 波特率发一行 `AT+VERSION` 回版本、构建号、板、硬件版本、芯片和 ELF 摘要前 16 位；`AT+STATUS` 回网络状态与代次、占音频的活动、通话与 AI 的状态和代次、联系人数；`AT+MEM` 回当前内部 RAM、最大块、PSRAM、分配失败次数，以及上面每个开机阶段的最低内部 RAM；`AT+HAL` 回产品需求、板子具备与缺口掩码和就绪的部件。只回计数、状态和掩码，不回地址、网络名或密钥，没有写命令；不认识的命令回 `ERROR: NOT_FOUND COMMAND`，超长行回 `ERROR: INVALID_SIZE LINE_TOO_LONG`。

协处理器 SDIO 收发队列各 10 个（`sdkconfig.defaults`）：每个排队的包在内部 RAM 占一块 1536 字节的 DMA 缓冲，10 个把最坏情况压到约 30 KB（2.x 是 20 个，约 60 KB）。

默认不含 TiRTC，联网只为检查、不连任何业务服务。可选的 TiRTC 构建：`python3 tools/tirtc_sources.py fetch esp32p4-idf6.1` 取官方组件仓的 ESP-IDF 6.1 库和头文件到 git 忽略的 `tirtc-sdk/`，再 `idf.py -DXIAOTAI_TIRTC_DIR=<仓库>/tirtc-sdk/esp32p4-idf6.1 build`；配置阶段逐个核对 SHA-256、芯片、ESP-IDF 版本和 ABI 尺寸，开机在通话检查后多一行 `tirtc check`（版本、初始化结果、JitterBuffer 是否可用），只初始化再释放，不启动、不连服务器、不呼叫；不带配网（`sdkconfig.defaults` 关掉了配网页和串口配网）；协处理器升级命令开着，用端口的 HTTP 客户端。屏驱动用 Espressif 组件库的 `esp_lcd_st7796`，音频用 `esp_codec_dev`，协处理器链路用 `esp_hosted`，Wi-Fi 调用用 `esp_wifi_remote`，摄像头用 `esp_video`，MQTT 客户端用 `espressif/mqtt`（`main/idf_component.yml` 固定 1.5.0、1.6.2、3.0.7、1.6.5、2.5.0、1.1.0，`dependencies.lock` 记哈希）。ESP-Hosted 的 SDIO 总线、引脚和复位脚，以及摄像头的传感器型号和输出格式，都在 `sdkconfig.defaults`。

## 两条硬约束

1. **ESP-IDF 6.1 要带缓存仲裁修正**：6.1 把 P4 共享的 L1 数据缓存仲裁设成会活锁的模式（esp-idf issue 19369），开机可能停在访问异常。端口的 ESP-IDF 实现里 `cache_arbiter.c` 开机改回轮询，链接时用 `-u xiaotai_port_cache_arbiter_link` 保住。
2. **只写应用槽**：`partitions.csv` 与板上已有布局一字不差；`nvs`（设置、Wi-Fi、绑定）在应用槽下面，烧录不擦不写。网络引擎只读 2.x 的 `wifi_cfg`（`import_space`），自己要记的（连上过的网络）只写独立命名空间 `xiaotai_net`，2.x 的键一个字节都不动；身份引擎只读 2.x 的凭据，开机不写。**不要用 `idf.py flash`、`erase-flash` 或 `write-flash @flash_args`**。这次编出的引导程序不烧（只为装进分区表前的 0x6000，把引导程序日志调到 warning）。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> set-target esp32p4
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> build
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32p4/waveshare-p4-xiaotai \
    --port <串口> --protect-below 0x10000 --after hard-reset
```

`app_only_flash.py` 只检查、不烧录：核对编出的分区表与 `partitions.csv` 一致、应用落在 0x10000 起的 `factory` 槽且装得下，然后打印只写应用槽的 esptool 命令。板上 USB 转串口接着 EN 和 BOOT，esptool 自己能进下载模式，不用按键。

首次全量烧录（擦掉 `nvs`、绑定要用新验证码重来）和保留 `nvs` 的开发烧录（只写应用槽）的区别，以及设备指纹为什么擦除前后不变，见[板卡说明](../../../../docs/boards/waveshare-p4-rev3-v3/README.md#首次全量烧录与保留-nvs-的开发烧录)。
