# ACE86S 模组 + 底板 V3

百里 ACE86S（BR28，pi32v2，uC/OS-II）模组与底板 V3。无屏、无摄像头、单麦单喇叭、
一个按键；音频能力包括 AI 对话、设备呼叫、微信网络通话、H5 音频对讲和多人房间。

## 烧录

TODO：实板确认烧录入口、UBOOT/USB Device 进入方式与固件文件选择顺序。
当前构建产物位于 `firmware/byle/br28/ace86s-xiaotai/build/`，烧录工具与地址以
百里 ByleStudio / 官方升级工具为准。

## 首次使用

1. 上电后设备进入 BLE 配网模式（`lnWIFI_ble_net_mode`）。
2. 手机使用百里配网 App/BLE 工具下发家庭 Wi-Fi 的 SSID 与密码。
3. 配网成功后设备保存凭证并重启，连接家庭 Wi-Fi。
4. 联网后设备自动进入 xiaotai 绑定流程：语音播报 6 位验证码。
5. 手机打开 `https://xiaotai.chat`，添加设备并输入验证码。
6. 绑定成功后进入待机；短按按键开始 AI 对话，双击呼叫第一个微信联系人。

TODO：实板确认 BLE 名称、配网 App 版本与验证码播报音量。

## 规格

| 项 | 值 |
|---|---|
| 芯片 | BR28（pi32v2，uC/OS-II） |
| 模组 | ACE86S（Wi-Fi 经 UART 2 Mbps 透传） |
| Flash | 8 MiB（双 bank，构建窗口以产物名为准） |
| RAM | 片内，无 PSRAM |
| 屏幕 | 无 |
| 摄像头 | 无 |
| 麦克风 | 单麦（ADC MIC_0 差分） |
| 扬声器 | 单喇叭（DAC H1 + PA） |
| 按键 | 1 个 |
| 配网 | BLE |
| 唤醒 | 百里 KWS 引擎 |

## 音视频参数

| 场景 | 上行 | 下行 |
|---|---|---|
| AI 对话 | A-law / 16 kHz | Opus / 16 kHz |
| H5 实时对讲 | A-law / 8 kHz | A-law / 8 kHz |
| 设备呼叫 | A-law / 8 kHz | A-law / 8 kHz |
| 微信网络通话 | A-law / 8 kHz | A-law / 8 kHz |
| 多人房间 | A-law / 8 kHz | A-law / 8 kHz |
| 视频 | 不支持 | 不支持 |

## 环境与依赖

- 百里 SDK：`F:\tangework\byle_ai_audio_ui_sdk`（基线提交 `e7d78bb`）
- 工具链：`C:\byle\ByleStudio\pi32\bin`（pi32v2 clang 4.0.1）
- 构建宿主：Windows + `byletools/compiler_tools/make.exe`（`SHELL=cmd.exe`）
- 源码 junction：`C:\xiaotai-src` → 本仓库；SDK 内 `apps/bylesdk/xiaotai_app` → `C:\xiaotai-src`

TODO：在第二台机器上复现工具链与 junction 步骤。

## 原理图与硬件资料

TODO：补 ACE86S 模组与底板 V3 的原理图、器件清单、ADC/DAC 引脚、PA/MUTE 脚、
按键 GPIO 与电源时序。未核对前不得把引脚写入板级代码。

## 开发

- 平台适配：`platforms/byle/`（runtime、net、osal、third_party/tirtc）
- 板级适配：`boards/byle/ace86s-baseboard-v3/`
- 固件工程：`firmware/byle/br28/ace86s-xiaotai/`
- 网络约束：禁止 `select/poll`；`SO_RCVTIMEO/SO_SNDTIMEO` 传 int 毫秒

## 编译

```bash
python tools/build.py --board ace86s-baseboard-v3 --dry-run
python tools/build.py --board ace86s-baseboard-v3
```

原生入口是 `firmware/byle/br28/ace86s-xiaotai/tools/build.sh`，它校验 junction 与
SDK patch 后调用百里 `make pre_build && make -j4`，并把 `.fw` 与 sha256 放到
`build/`。

## 测试

TODO：实板回归项包括 BLE 配网、绑定、AI 对话、设备呼叫、微信通话、H5 音频对讲、
多人房间、断网重连、唤醒、AEC 和长时间稳定性。主机侧先跑 `bash tools/check.sh`。

## 排查

- 串口：PA6 @ 1 Mbps（CP2102）。设备日志以 `[XIAOTAI]` / `[NET]` / `[KWS]` 开头。
- 无日志：先确认 PA6 接线与波特率，再确认固件确实烧录成功。
- 连不上 Wi-Fi：确认 BLE 配网下发的 SSID/密码，再看 `[NET]` 状态行。
- 无法绑定：确认设备已拿到 IP、NTP 成功、`xiaotai.chat` 服务可达。

## 验证状态与已知限制

- 构建：已产出 `.fw`（引导壳阶段），未做完整产品功能构建。
- 实板：未验证（等待用户烧录）。
- 已知限制：AP 门户不启用（SDK 的 AP 模式为空桩）；视频/屏幕/触摸不支持；
  唤醒词使用百里 KWS，不是 ESP 的 TFLite 模型。
