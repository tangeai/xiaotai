# 自组 ESP32-S3 Phone

[中文](README.md) · [English](README.en.md)

`custom-esp32s3-phone` 是参照贡献者接线制作的纯音频开发板。默认构建为 `ssd1306`，
需要核对模组、供电和接线，并自行编译验证。当前阶段没有该板的公开固件。

## 烧录

核对 16 MB Flash、8 MB 八线 PSRAM 和下表接线。按模组或底板手册连接支持下载的接口，
在 ESP-IDF 环境中烧录和打开 UART0 串口监视器。端口名以本机识别为准。

```bash
idf.py -C firmware/esp-idf/esp32s3/phone-xiaotai -p PORT flash monitor
```

## 首次使用

未保存 Wi-Fi 时，手机或电脑连接 OLED 或串口日志所示的设备热点，打开配网页并输入 Wi-Fi 凭证。
联网后，在 OLED 读取六位验证码并登录 `xiaotai.chat` 完成设备绑定。绑定成功后继续在
网页检查设备在线状态。屏幕不可用时，共用无屏路径仍运行，可按设备语音提示操作。
串口用于确认配网、绑定状态和启动错误。配网失败时按串口的热点提示重新连接，或使用
`wifi-change` 重新打开配网页。

## 规格

接线来自 PR #74 的作者记录。[Hardware IR](../../../boards/custom/esp32s3-phone/hardware-ir.json)
记录来源和证据等级。板型、模组料号、供电、接地、上电顺序和 GPIO48 的 WS2812 均待作者核对。

| 设备 | 预期接口及引脚 |
|---|---|
| INMP441 | I2S0 RX，BCLK GPIO5、WS GPIO4、麦克风数据 → GPIO6；固件采集左时隙 |
| MAX98357A | I2S1 TX，BCLK GPIO15、WS GPIO16、GPIO7 → 功放 DIN |
| SSD1306 | I2C0，SDA GPIO41、SCL GPIO42，七位地址 `0x3C`，128×32 |
| BOOT 主键 | GPIO0，低电平按下 |
| 控制台 | UART0，TX GPIO43、RX GPIO44 |

## 音视频参数

采集和播放使用 16 kHz。麦克风走 32 位标准 I2S 并做直流偏置滤除，向声学回声消除
（AEC）提供交织的麦克风与播放参考。功放走 16 位双时隙，写入相同的单声道样本。
原 PR 数字增益五档为 ×1、×2、×4、×8、×10，默认 ×8，需在作者实物上确认削波和唤醒表现。
播放前导为 80 ms，软件 AEC 参考延时为 24 ms，端到端效果待实测。

文字屏用四行 ASCII 显示状态和绑定码。显示初始化或传输失败时降级到无屏模式。设备通过
BOOT 键、唤醒词和网页操作，微信及 H5 使用语音。摄像头、触摸及彩色界面均未配置。

## 环境与依赖

使用 ESP-IDF 6.1.1，启用 SDK 环境并让 Bash 可用。TiRTC 库和唤醒模型使用仓库内
的公共来源。

## 原理图与硬件资料

目前缺少可公开的实物照片和原理图。以 [Hardware IR](../../../boards/custom/esp32s3-phone/hardware-ir.json) 为核对入口。

## 开发

原生工程在 `firmware/esp-idf/esp32s3/phone-xiaotai/`，板级实现位于
`boards/custom/esp32s3-phone/`。

## 编译

```bash
python3 tools/build.py --validate
python3 tools/build.py --board custom-esp32s3-phone --variant ssd1306
bash tools/check.sh
```

## 测试

在实物上确认模组完整型号、供电及接地、麦克风 L/R、功放 SD/MODE 与 GAIN 接法、
扬声器规格、OLED 型号与 I2C 上拉，以及 GPIO48 是否接灯。使用对应提交的固件验证
配网和 OLED 绑定码，拔掉 OLED 后复测音频启动。再验证 BOOT 单击、双击和长按，
唤醒和各增益档，H5 与微信纯语音双向通话、双讲回声，以及挂断后再次通话。
记录提交、固件版本和应用 BIN 的 SHA-256，保留相关串口日志。

## 排查

启动失败先核对 Flash/PSRAM 和供电。OLED 不显示时检查地址、接线和上拉。有麦克风采样但
唤醒异常时检查左时隙选择和削波。

## 验证状态与已知限制

Windows 原生构建和本分支实板验收待测。
