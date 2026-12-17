# 微雪 ESP32-P4 3.5 寸屏（芯片 rev3）· 3.0 基础版

[返回开发板目录](../README.md)

板卡 ID：`waveshare-p4-rev3-v3`。这是 3.0 基础版第一块跑通开机自测的硬件样例，**还没有发布固件**。屏、触摸、音频（ES8311）、摄像头（OV5647）、主按键和网络（板上 ESP32-C6 协处理器的 Wi-Fi）都已接入 3.0（`hal/drivers`）。现在开机做板表、能力核对、屏幕测试画面、录放音自检、取 3 帧摄像头画面、按键空闲检查、协处理器握手、10 步桌面自测和一次 Wi-Fi 联网检查。

## 烧录

板上 USB 口接 USB 转串口芯片（CH343），它的 DTR/RTS 接着芯片的 BOOT 和 EN，esptool 自己能进下载模式、烧完复位，不用按键。小钛只写唯一的应用槽 `factory`（0x10000）；下面的 `nvs`（0x9000，设置、Wi-Fi 和绑定）、引导程序和分区表都不动。烧录命令由工具核对后给出：

```sh
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32p4/waveshare-p4-xiaotai \
    --port <串口> --protect-below 0x10000 --after hard-reset
# 打印：python -m esptool --chip esp32p4 -p <串口> --before default-reset --after hard-reset write-flash 0x10000 <构建目录>/waveshare_p4_xiaotai.bin
```

不要整片擦除，也不要用 `idf.py flash` 或 `write-flash @flash_args`：前者清掉 `nvs`，后两者还会写入这次编出的引导程序和分区表。

## 首次使用

复位后屏幕亮起，显示 3.0 测试画面：八条竖彩条，叠一层间距 40 像素的白色网格，外加一圈橙色边框。用串口终端打开板子的串口（115200）能看到开机自测（见下文“验证状态”）。基础版不带配网：板上 `nvs` 里已有 Wi-Fi 设置时，开机只读取它连一次网，拿到地址就断开；没有时只做一次被动扫描。AI 对话等接入后再补。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-P4，芯片版本 3.x，16 MB Flash，32 MB PSRAM |
| 屏幕 | 480×320 彩色 LCD（ST7796，SPI） |
| 触摸 | FT5x06 |
| 摄像头 | OV5647（MIPI CSI，1280×960），H.264 硬件编码 |
| 按键 | 一个主按键 |
| 网络 | Wi-Fi（板上 ESP32-C6 协处理器，SDIO） |
| 级别 | T3 |

## 音视频参数

ES8311 编解码器，16 kHz，I2S1（MCLK 13、BCLK 12、WS 10、DIN 11、DOUT 9，MCLK 为采样率 256 倍），配置走共享 I2C 总线（地址 0x18，100 kHz）。采集双声道：第一路麦克风（增益 30 dB），第二路回采播放声音，给回声消除用。扬声器功放使能在 GPIO53（高电平开，开后等 120 ms），开机默认关。

摄像头 OV5647 走 MIPI CSI（2 线 RAW10，1280×960 合并像素 45 帧），配置走同一条 I2C 总线（地址 0x36，100 kHz），读 0x300A/0x300B 应得 0x5647。P4 的 ISP 把它转成 YUV420 交给软件，每帧 1843200 字节，缓冲放 PSRAM。开流时写 3 个防闪烁寄存器（与 2.x 相同）。主按键在 GPIO35，低电平按下，用内部上拉，去抖 50 ms。

摄像头 OV5647 走 MIPI CSI（2 线 RAW10，1280×960 合并像素 45 帧），配置走同一条 I2C 总线（地址 0x36，100 kHz），读 0x300A/0x300B 应得 0x5647。P4 的 ISP 把它转成 YUV420 交给软件，每帧 1843200 字节，缓冲放 PSRAM。开流时写 3 个防闪烁寄存器（与 2.x 相同）。主按键在 GPIO35，低电平按下，用内部上拉，去抖 50 ms。

## 环境与依赖

ESP-IDF 6.1。端口的 ESP-IDF 实现必须带上 `cache_arbiter.c`：6.1 把 P4 共享的 L1 数据缓存仲裁设成会活锁的模式，不改回轮询，开机可能停在访问异常。基础版不含 TiRTC。

Wi-Fi 走板上 ESP32-C6 协处理器：ESP-Hosted 3.0.7 经 SDIO（4 线，40 MHz；CLK 18、CMD 19、D0～D3 14～17，协处理器复位 GPIO54 低有效），主机侧用 `esp_wifi_remote` 1.6.5 调 Wi-Fi。ESP-Hosted 在编译时打两个补丁（读协处理器真实应用描述；P4 SDIO 流式接收的缓冲），补丁打在构建目录里的副本上，组件库原样不动。协处理器上要跑与 ESP-Hosted 3.0.7 协议一致的固件；这一版只读它的身份，不写它。

摄像头用组件库的 `esp_video` 2.5.0（连带 `esp_cam_sensor` 2.6.0、`esp_ipa` 2.4.0、`esp_sccb_intf` 1.1.0），传感器型号和输出格式在 `sdkconfig.defaults`。

## 原理图与硬件资料

硬件事实见 [`boards/waveshare/p4-rev3-v3/board.json`](../../../boards/waveshare/p4-rev3-v3/board.json) 与板级说明；原理图以微雪官方发布的资料为准。

## 开发

产品选择在 [`products/waveshare-p4-basic/product.json`](../../../products/waveshare-p4-basic/product.json)；工程在 [`firmware/esp-idf/esp32p4/waveshare-p4-xiaotai/`](../../../firmware/esp-idf/esp32p4/waveshare-p4-xiaotai/README.md)。

## 编译

```sh
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> set-target esp32p4
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> build
```

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/run_3_0_host_tests.py
python3 tools/run_win_sample.py
```

## 排查

- 开机停在 `Store access fault` 或 `Load access fault`、地址看着正常：检查 `cache_arbiter.c` 是否编进去了（`l1_dcache_round_robin` 在不在符号表里）。
- 编译报引导程序太大：`sdkconfig.defaults` 里的引导程序日志级别要保持 warning。

## 验证状态与已知限制

- 板卡清单 `status` 为 `bring-up`：不进下载页和发布资产。
- 实板（2026-12-16，芯片 rev3.2）：
  - 固件：ESP-IDF 6.1.0 干净编译，0 告警，0 个 TiRTC 符号；应用 257552 字节（0x3ee10，不到 `factory` 槽的 2%），SHA-256 `71263853c262592f917d8aff01de4ccb84c51df743a25586f57729a41f1fcee7`。
  - 烧写：只擦写 0x10000–0x4efff，写入后哈希校验一致。写前写后（中间没有开机）分段 MD5 一致：引导程序区 0x0–0x8000、分区表、`nvs`、`phy_init`；只有应用槽变了，且等于镜像。
  - 开机：复位 3 次，3/3 正常启动，没有访问异常，没有错误或警告日志；启动日志认出 32 MB PSRAM。每次的串口摘要都是：

    ```text
    hal init 0x0: waveshare-p4-rev3-v3 rev rev3 (ESP32-P4-WIFI6-Touch-LCD-3.5, ESP32-P4)
    product needs 0x1d: not met, missing 0x1d
    PASS：10/10 步符合预期
    xiaotai 3.0 basic self-test: 10/10
    ```

    `missing 0x1d` 是预期结果：音频输入、音频输出、屏和触摸的驱动还没接入板表（后几版固件已补上，见下文）。
  - 复位方式是经串口的 EN 复位，没有拔电冷启动。
- 屏与触摸（2026-12-16，第二版固件）：
  - 驱动：`hal/drivers` 的 ST7796（SPI，80 MHz，用 Espressif 的 `esp_lcd_st7796` 1.5.0）+ FT5x06 系触摸（I2C 直读寄存器）+ PWM 背光；对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，373888 字节，SHA-256 `f0d0a3362ba4c2fc9aeef8cbe2edf2b28c3c5b16cf31532b290ccf34a91cb75e`。烧写只改了应用槽：分段 MD5 写前写后对比，引导程序、分区表、`nvs`、`phy_init` 都没变。
  - 复位 3 次，3/3 正常启动；每次都是：I2C 总线上应答 4 个器件（含触摸 0x38）；屏打开 0 错误（447 ms）；整帧 8 个条带 79 ms 发完，0 次超时；背光 100% 设置成功；触摸控制器读到芯片 0x64、厂商 0x11，轮询 0 错误；能力缺口从 0x1d 降到 0x05（只剩音频输入、输出）；`self-test: 10/10`；错误/警告日志 0 条，异常 0 次。
  - 内存（自测后）：内部 RAM 空闲 424431 字节、最低 228412 字节；PSRAM 空闲约 32 MB。分配失败计数的钩子要等原生启动接管后才装，这一版读数恒为 0，不能当证据。
  - 画面靠串口日志确认提交成功，没有人工目视检查颜色和方向；触摸只做了无人触摸时的轮询，没有实际按压测试。
- 音频（2026-12-17，第三版固件）：
  - 驱动：`hal/drivers` 的 ES8311（用 Espressif 的 `esp_codec_dev` 1.6.2 配置编解码器，I2C 走共享总线；采样直接经 I2S 通道读写，读写都有 100 ms 上限）。播放通道做时钟主机，采集通道作同一控制器的从机，组成全双工。对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，446704 字节，SHA-256 `742d7983bb159df580faebdfe63fb5e0cb13bbb7ce9d6d138ed9bb8332327e3a`。烧写只改了应用槽：分段 MD5 写前写后对比，引导程序、分区表、`nvs`、`phy_init` 都没变。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x1d: met, missing 0x0`（音频输入、输出、屏、触摸都齐了）；屏检查 0 失败；音频打开 0 错误（56 ms）；丢掉 100 ms 起始暂态后采集 405 ms（6480 帧），0 次读错误、采集期间 0 次溢出；麦克风声道 RMS 146～150、峰峰值 576～613（安静房间里的本底噪声，不是全零）；回采声道全零，符合预期（扬声器没放内容）；功放关着写 14 块静音（每块 240 帧，共 121 ms），0 次写错误、写入期间 0 次欠载；`self-test: 10/10`；错误/警告日志 0 条，异常 0 次。
  - 内存（自测后）：内部 RAM 空闲 422235 字节、最低 219320 字节；PSRAM 空闲约 32 MB。分配失败计数同上，读数不能当证据。
  - 没做的：没有对着麦克风说话比较声级，没有开功放放测试音听声音，回采声道没有在放音时核对；回声耦合没测（`echo_coupling_db` 报未知）。
  - 计数口径：播放通道和采集共用时钟，没写数据的空转也记欠载（开机到自检结束共 29 次，采集打开到首次读取之间共 3～4 次溢出），所以自检只统计“正在读/写的那段时间”的增量。
- 网络（2026-12-17，第四版固件）：
  - 驱动：`hal/drivers/hosted`（组件 `xiaotai_hal_hosted`）实现 3.0 网络零件 `xiaotai_network_t`（类型 `WIFI_COPROCESSOR`）：`prepare()` 等 ESP-Hosted 开机建好链路，再读协处理器的应用描述和协议版本；`coprocessor_info()` 返回它们。对外头文件只有纯 C 的配置结构；固件升级这一版不提供（`coprocessor_update` 为空）。
  - 联网检查在固件工程里（`main/wifi_check.c`）：Wi-Fi 配置只放内存；凭据经端口的键值存储只读读出（与 2.x 同一格式）；只做 DHCP，拿到地址就断开，不连任何业务服务。日志不打印网络名、地址和硬件地址。
  - 固件：0 告警，829792 字节，SHA-256 `b650cde3c85e472e11a9ccf4c75bc39419a361b182af2a5cc153dd267e999b75`，0 个 TiRTC 符号。烧写只改了应用槽；另外在 3 次开机联网之后再读一次分段 MD5，`nvs` 与写前一字不差（开机读凭据、联网都没有写 `nvs`）。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x21d: met, missing 0x0`（加上了网络）；屏、音频检查都是 0 失败，麦克风 RMS 149～255；C6 协处理器握手通过（`prepare` 555 ms），读到协处理器固件 `eh_cp_wifi_sta` 3.0.7（基于 ESP-IDF v5.5.4，Hosted 协议 3.0.7，与主机一致）；被动扫描 1.7 s 扫到 3～4 个接入点；Wi-Fi 连网获取 IP 成功（关联约 2.9 s，DHCP 地址约 3.9 s）；`self-test: 10/10`；异常 0 次。
  - 日志：每次开机 1 条警告、0 条错误。这条警告是 ESP-Hosted 正常启动时自己打的“用 GPIO54 复位协处理器”，不是故障，如实保留没有屏蔽。
  - 内存（联网检查后）：内部 RAM 空闲 360351～360507 字节、最低 158092 字节（比第三版少约 61 KB，是 ESP-Hosted 和网络栈的常驻开销）；PSRAM 空闲约 32 MB。
  - 没做的：没有长时间在线、断线重连和吞吐测试；没有走 3.0 网络引擎（`net/`）的重试、配网和存储，联网检查是固件工程里的一次性检查；协处理器固件升级没接。
- 摄像头与按键（2026-12-17，第五版固件）：
  - 驱动：`hal/drivers/camera`（组件 `xiaotai_hal_camera`，只有带 MIPI CSI 摄像头的板才引入 `esp_video`）实现 3.0 摄像头零件：上电时起视频设备并核对传感器 ID，打开时用应用自己分配的缓冲开流（3 块，按缓存行对齐放 PSRAM），借帧只拿最新一帧、旧帧放回并记为跳过。按键驱动在 `hal/drivers` 的 `button_gpio`。对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，1054960 字节，SHA-256 `d79535226bce297a33cf6c0c5f9fb67fad0471ae894961ff25de20f3b26e98b3`，0 个 TiRTC 符号。烧写只改了应用槽；3 次开机后再读分段 MD5，`nvs` 与写前一字不差。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x33d: met, missing 0x0`（加上了按键和摄像头）；屏、音频检查 0 失败；摄像头上电 61 ms、打开 4 ms，3 s 内取到 3/3 帧（共 279 ms），每帧 1280×960、1843200 字节，字节值最小 2、最大 131～134、均值 48～49、非零占 100%（不是全黑或全零），0 次跳帧、0 次错误；关闭和下电都成功。
  - 按键打开 0 错误，空闲电平 1（低电平按下，符合预期），200 ms 无人按时 0 个事件；C6 握手和 Wi-Fi 联网照旧成功（3 次都是第 1 次尝试就拿到地址）；`self-test: 10/10`；0 条错误日志，异常 0 次，每次开机仍只有那 1 条 ESP-Hosted 复位协处理器的警告。
  - 内存（联网检查后）：内部 RAM 空闲 344451～344607 字节、最低 151452 字节；PSRAM 空闲 27979080 字节（3 块帧缓冲约 5.5 MB 常驻，关流后不释放，供下次打开复用）。
  - 联网检查改为最多试 2 次：这一版第一次上板时，3 次开机里有 1 次第一次关联就报“找不到接入点”（原因 201），后 2 次正常；加一次重试后 3/3 第一次就成功，重试没有被用到。
  - 没做的：没有人工看画面内容、颜色和方向（只用字节统计确认不是空帧），没有 H.264 编码、长时间取流和帧率测试；按键只核对了空闲状态，没有实际按下测试。
- TiRTC：基础版不含。
