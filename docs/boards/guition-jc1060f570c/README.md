# GUITION JC1060F570C

[返回开发板目录](../README.md) · [固件下载与发布说明](../../downloads.md#guition-jc1060f570c)

[中文](README.md) · [English](README.en.md)

板卡 ID：`guition-jc1060f570c`。7 寸 1024×600 触摸屏，主芯片 ESP32-S31，没有摄像头，适合放在室内：
AI 对话、设备对讲、微信语音通话、多人对讲，也能当门禁室内机看门口。

这块板属于**小钛 ESP32 线**：源码在 [`firmware/xiaotai-esp32`](../../../firmware/xiaotai-esp32/README.md)，
固件从这条线自己的 [Release](https://github.com/tangeai/xiaotai-esp32/releases/latest) 下载，版本号也是这条线自己的。

## 烧录

### 确认开发板

对照购买订单或板子背面核对型号：GUITION JC1060F570C，模组 ESP32-S31-WROOM-3-N16R16V。
同系列其他尺寸、其他芯片的屏不能用这份固件。

### 下载固件

在[小钛 ESP32 线的 Release](https://github.com/tangeai/xiaotai-esp32/releases/latest) 的 Assets 列表里，
下载文件名带 `guition-esp32s31`、以 `_merged.bin` 结尾的完整镜像。

当前正式版是
[v0.5.3_guition-esp32s31_merged.bin](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.3/v0.5.3_guition-esp32s31_merged.bin)，
SHA-256 为 `a24d864b29b1fcd800f6595df798030b74134765d42806117e886e47b80114b0`。

### 写入开发板

用 USB 数据线接板上的 USB-C 口（芯片原生 USB，电脑不用装驱动）。这块板不用手动进下载模式，
烧录工具会让芯片自动进入。先关闭占用这个串口的日志终端。

完整镜像从 `0x0` 写入，会覆盖设备里保存的 Wi-Fi 和绑定信息，烧录后要重新配网、绑定。

1. 用电脑上的 Chrome 或 Edge 打开 [esptool-js](https://espressif.github.io/esptool-js/)，点 **Connect**，选中开发板的串口。
2. **Flash Address** 填 `0x0`，选择下载的 `_merged.bin` 文件。
3. 点 **Program**。记录里出现 `Hash of data verified.` 表示写入并核对成功，屏幕随后显示「连接 Wi-Fi」页。

也可以用命令行。芯片名写 `esp32s31`，要用认识这款芯片的 esptool，ESP-IDF 6.1 自带的版本可以：

```bash
esptool --chip esp32s31 -p <串口> -b 460800 write-flash 0x0 v0.5.3_guition-esp32s31_merged.bin
```

## 首次使用

1. **配置 Wi-Fi**：屏幕显示「连接 Wi-Fi」页时，用手机连接 `XiaoTai-` 开头的开放热点，提示“无互联网”属于正常。
   多数手机会弹出配网页；没有弹出时打开 `http://192.168.6.1`。选择能上网的 2.4 GHz Wi-Fi，输入密码并提交。
2. **绑定设备**：设备联网后显示「设备绑定」页和六位验证码。让手机恢复上网，打开
   [小钛控制台](https://xiaotai.chat/devices) 点「添加设备」，或在微信里打开“小钛”小程序，输入屏幕上的数字。
   验证码过期后填屏幕上新显示的那个。
3. **开始对话**：绑定成功后进入首页，屏幕上是小钛的人物。点一下人物的脸或身体中间，就开始和 AI 对话。

首页左右翻页能换到门禁的四种模式页和闹钟页；换 Wi-Fi 时在菜单里进「设置 → 网络信息」断开当前连接，再重新配网。
各项功能的用法见小钛 ESP32 线的[使用说明](../../../firmware/xiaotai-esp32/docs/使用说明.md)。

## 规格

| 项目 | 配置 |
|---|---|
| 芯片 / 框架 | ESP32-S31，CPU 320 MHz / **ESP-IDF v6.1.0** |
| 模组与存储 | ESP32-S31-WROOM-3-N16R16V：16 MB Flash / 16 MB 八线 PSRAM（200 MHz） |
| 屏幕 / 触摸 | 7 寸 IPS 1024×600，16 位 RGB 并口 / GT911（I²C 0x5D） |
| 音频 | ES8389 编解码器，单麦克风加电气回采；NS4150 功放 |
| 摄像头 | 无 |
| 网络 | Wi-Fi 6 |
| 交互 | `touch-full` / `large` |

板上的 SD 卡、百兆网口、RX8025T 时钟、RS485 和电池管理没有接入小钛功能。

## 音视频参数

硬件采集和播放都是 16 kHz 单声道，回声消除按单麦加回采在 16 kHz 上做；网络上的格式如下。

| 场景 | 编码与采样率 | 说明 |
|---|---|---|
| AI 对讲 | 双向 Opus / 16 kHz，每包 20 ms | 服务端不接受 Opus 时，这次对话结束，之后到重启前改用 G.711 |
| 设备对讲、多人对讲 | 双向 PCMA（G.711 A-law）/ 8 kHz | 设备间的视频通话只显示对方的画面 |
| 微信通话 | 双向 PCMA / 8 kHz | 微信的视频来电按语音接听 |
| 实时查看 | 上行声音；下行只接收 PCMA / 8 kHz | 没有摄像头，不上行画面 |

## 环境与依赖

这条线的 ESP32-S31 只在 **ESP-IDF v6.1.0** 上编译，提交 `fff9895c82d744c7237be8847347bdd1b07c6643`；
编译入口会核对当前激活的 ESP-IDF 是不是这个提交。ESP32-S31 在 ESP-IDF 6.1 里还是预览目标。

TiRTC SDK 2.6.3 的 6.1 线 ESP32-S31 包由 `scripts/fetch_tirtc.py` 下载并按契约核对哈希；
这条线的包还没上发布站时，先用 `--from <放 .tgz 的目录>` 从本地安装，详见
[TiRTC SDK 说明](../../../firmware/xiaotai-esp32/components/tirtc_sdk/README.md)。

主要组件：LVGL 9.5.0、esp-sr 2.6.1、esp_audio_codec 2.6.2、esp_codec_dev 1.6.2、esp_lcd_touch_gt911 1.2.1。
全部实际版本和哈希见 `firmware/xiaotai-esp32/profiles/dependency-locks/idf6.1/xiaotai-jc1060f570c-native.lock`。

## 原理图与硬件资料

厂家资料包 `JC1060F570C_I_W_Y.zip` 来自 GUITION 官方网盘，内含原理图 `JC1060F570_V1.0.pdf`
和 ESP-IDF 示例工程。引脚取自示例工程的板级配置生成文件，原理图用来佐证。

引脚、外设和布线要点见这条线的[板包说明](../../../firmware/xiaotai-esp32/boards/guition/jc1060f570c/README.md)：
I²C0 为 SDA GPIO2 / SCL GPIO3，屏幕 PCLK GPIO40，背光 GPIO52，ES8389 的 I2S0 为 BCLK 54 / WS 47 / DIN 16 / DOUT 56，功放使能 GPIO42。

## 开发

小钛 ESP32 线按“板包 + 产品清单”组织：

- 板包 `firmware/xiaotai-esp32/boards/guition/jc1060f570c/` 写芯片、内存、屏幕、触摸和音频零件；
- 产品清单 `firmware/xiaotai-esp32/products/xiaotai-jc1060f570c/product.json` 选应用和功能模块；
- 共享代码在这条线的 `sdk/`、`apps/` 和 `components/`，不为某块板加分支。

接入过程从头到尾的例子见[新板接入](../../../firmware/xiaotai-esp32/docs/新板接入.md)，
整体结构见[架构总览](../../../firmware/xiaotai-esp32/docs/架构总览.md)。

## 编译

先激活 ESP-IDF v6.1.0，再在仓库根目录执行：

```bash
python3 tools/build.py --board guition-jc1060f570c
```

它转调这条线自己的编译入口，等价于在 `firmware/xiaotai-esp32` 里执行
`python3 scripts/build.py guition/jc1060f570c --name xiaotai-jc1060f570c`。
产物在 `firmware/xiaotai-esp32/build/xiaotai-jc1060f570c/sdk-firmware-idf6.1/`。

带串口诊断命令的台架版加 `--variant diagnostics`。这条线的固件由它自己的发布流程打包，
`tools/build.py --release` 和 `tools/package_validation_firmware.py` 不处理这块板。

## 测试

在 Linux 或 WSL 里，进入 `firmware/xiaotai-esp32` 执行：

```bash
python3 -B scripts/sdk_selection.py --check --strict
python3 -B tests/fetch_components.py --download --set all
python3 -B tests/sdk/run.py --board guition/jc1060f570c --skip-dependency-tests -j 2
python3 -B tests/sdk/product/run.py --product xiaotai-jc1060f570c --ledger-report-only
```

这些主机测试覆盖板包选型、零件驱动和产品业务流程。本仓库的 `bash tools/check.sh`
校验这块板的板卡清单，CI 另有一个 job 跑这条线的全套主机测试。

## 排查

- **烧录连不上**：换一根能传数据的 USB 线，确认插的是 USB-C 口，关掉其他占用这个串口的软件。
- **烧录后黑屏或反复重启**：重新插一次 USB 线；核对文件名带 `guition-esp32s31`、起始地址为 `0x0`。
- **编译停在 ESP-IDF 版本核对**：当前激活的不是 v6.1.0 的官方提交，换成 v6.1.0 后重新激活。
- **编译停在 TiRTC 包核对**：按[环境与依赖](#环境与依赖)安装 6.1 线的包，再重新编译。

更多现象见这条线的[常见问题](../../../firmware/xiaotai-esp32/docs/常见问题.md)，
串口命令见 [AT 指令](../../../firmware/xiaotai-esp32/docs/AT指令.md)。

## 验证状态与已知限制

下载页给的是小钛 ESP32 线 v0.5.3 正式版的固件。各版本的功能和变化见这条线的
[CHANGELOG](../../../firmware/xiaotai-esp32/CHANGELOG.md)。

- 没有摄像头：不能上行画面，微信视频来电按语音接听。
- 只在 ESP-IDF 6.1 上编译；本仓库其他 ESP32 板用的 6.1.1 不适用于这块板。
- SD 卡、网口、RTC、RS485 和电池管理暂未接入。
