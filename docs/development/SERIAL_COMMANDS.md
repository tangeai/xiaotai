# ESP32 与 BK7258 串口命令

[中文](SERIAL_COMMANDS.md) · [English](SERIAL_COMMANDS.en.md)

先按[板卡指南](../boards/README.md)核对硬件和已装版本。本文以启用控制台的 3.0 共享工程为主。2.x 独立工程只用文中标明的旧版命令。

## 连接与输入

关闭烧录工具，用数据线连接本板的控制台口。串口按 115200 波特、8 位数据、无校验、1 位停止位（8N1）设置。设备启动后每次输入一行，按回车发送。先查帮助，再查版本。

| 3.0 入口 | 查询帮助 | 核对镜像 |
|---|---|---|
| ESP32 应用控制台 | `AT+HELP` | `AT+VERSION` |
| BK7258 通信核（CP）串口 | `ap_cmd xt AT+HELP` | `ap_cmd xt AT+VERSION` |
| BK7258 同一入口的别名 | `ap_cmd xiaotai AT+HELP` | `ap_cmd xiaotai AT+VERSION` |

BK 的 `ap_cmd` 把一行送到应用核（AP），`xt` 或 `xiaotai` 再交给小钛。直接输入 `help` 会列出 CP 命令。下文 3.0 示例写应用命令，在 BK 的 CP 串口每一行都要加 `ap_cmd xt `。

帮助应返回 `+HELP:` 条目和 `OK`。核对版本回显中的 `board` 和 `version`，以运行中固件列出的子命令为准。启动早期、控制台受限或构建裁剪时，清单可能较短。无需等旧版 `starter>` 提示符。

**2.x 旧工程**　在提供旧终端的 ESP 上用 `help`、`version`。旧 BK 固件若支持直接转发，用 `ap_cmd help`、`ap_cmd version`。不要把这种前缀套到 3.0。

## 查看状态与日志

| 想确认什么 | 3.0 查询 | 如何判断 |
|---|---|---|
| 已连 Wi-Fi | `AT+NET` | `connected=1` 表示网络已连接，绑定另查 |
| 应用是否就绪 | `AT+STATE`、`AT+STATUS` | 对照前台应用、运行时间与任务状态 |
| 可用内存 | `AT+MEM` | 比较会话前后的剩余量和最低水位 |
| 正在做什么 | `AT+BIND`、`AT+AI`、`AT+CALL`、`AT+ROOM`、`AT+VIEW` | 分别查绑定、AI、通话、房间、查看 |
| 日志级别 | `AT+LOGLEVEL` | 先记录应用原值 |

例如在立创或觅感 BK7258 上查网络，完整输入为 `ap_cmd xt AT+NET`。如需短时调试，先查原值，再用 `AT+LOGLEVEL APP 4`。复现后恢复原值，例如原来为 3 时用 `AT+LOGLEVEL APP 3`。详细日志有额外开销，分享前删除网络名、设备标识、验证码和联系人信息。

## 配网、绑定与重启

先结束通话、对讲和查看，按板卡指南使用手机配网。串口配网必须启用 `XIAOTAI_NET_PROVISION_SERIAL`，并在帮助中看到 `AT+NET WIFI`。格式为 `AT+NET WIFI <网络名十六进制> <密码十六进制或->`，开放网络第二项用 `-`。尖括号内是占位符，十六进制内容仍能还原，切勿公开。

`+NET-WIFI: accepted=1` 只表示请求受理。收到 `provision=rejected` 时检查网络和信号，收到 `provision=done` 后再查连接。用 `AT+BIND` 查看绑定状态，按设备提示完成授权。六位绑定码须保留前导零，微信联系人授权另行操作。

只在帮助列出且能接受服务中断时使用 `AT+RESTART`。若设备拒绝操作，先查会话状态。2.x 的 `wifi-clear`、`tirtc-clear` 会删除本机网络或绑定信息，不用于试探连接。

## AI 与通话

下面的动作可能采集音视频或发起真实呼叫。先征得在场者与对方同意，逐条执行并复查状态。返回 `OK` 只能说明命令处理成功，不能证明已接通或有声音。

- 用 `AT+AI` 查看状态。空闲时用 `AT+AI START`，结束用 `AT+AI STOP`。rc.4 的 C6 主控板与 Xmini C3 跳过语音测试。
- 用 `AT+CALL` 核对来电。接听用 `AT+CALL ANSWER`，拒接用 `AT+CALL REJECT`，在通挂断用 `AT+CALL HANGUP`。每次操作前确认仍是目标通话。
- 对端同意后才用 `AT+CALL WECHAT AUDIO` 试呼。找不到目标、权限不足或状态已变时，先在设备通讯录确认。

<a id="多人对讲esp32-三板及立创-bk"></a>

## 多人对讲

构建需启用房间功能。用 `AT+ROOM` 查状态，`AT+ROOM REFRESH` 请求刷新分配。在设备上加入目标房间后，再发 `AT+ROOM TALK` 发言，结束立即用 `AT+ROOM LISTEN` 恢复收听。`AT+ROOM LEAVE` 会退出房间，不能代替松开讲话键。

## 修改平台服务发现地址

仅针对提供旧命令的 2.x 工程。`ep-show` 查询，`ep-set <地址>` 修改，`ep-reset` 恢复默认值。修改会改变后续连接目标并可能重启。先记录原值，只使用获准地址。3.0 兼容表中有名称映射也须检查实际处理器是否注册。

## 时间同步服务器

2.x 的 `ntp-show` 查看时间服务器配置，不能证明已校时。仅在设备空闲且帮助列出时用 `ntp-set <服务器>` 或 `ntp-reset`，保存成功后检查重启与校时结果。3.0 没有对应条目时按本板网络与时间设置排查。

## 板级诊断

支持界面诊断时，用 `AT+UI` 查页面，`AT+UI PERF` 读刷新与错误计数。P4 可按[4.3C 速查](../boards/waveshare-esp32p4-touch-lcd-43c-v10/AT.md)比较 `AT+COMPANION` 的缓存与 `AT+COMPANION LIVE` 的实时信息。`AT+HAL` 来自桌面诊断样例，不能据此要求板端支持。

## 实现与验证入口

按顺序核对[BK 转发](../../port/beken/console.c)、[帮助与权限](../../common/at/src/at_console.c)、[兼容别名](../../common/at/src/at_plain.c)、[网络](../../net/src/serial.c)、[界面](../../app/ui_core/src/ui_commands.c)和[业务动作](../../app/desk_console/src/live_commands.c)。

实时会话在 [`core/live`](../../core/live/)，云服务装配和绑定在 [`core/cloud`](../../core/cloud/)。源码注册与主机测试只证明相应路径存在。实板验证请记录版本、端口、脱敏输入、返回码和最终状态。

## 启动异常时使用串口

无回显时先检查端口、波特率、数据线和端口占用，确认没有停在下载模式。3.0 只出现少量本地命令或 `STARTING` 时，等应用完成初始化后再查帮助。`AT+CLI` 可查询控制台状态。若命令不可用，保存首个错误，不要反复重启或擦除分区。

## ESP 与 BK7258 在线升级

3.0 共享控制台没有 `ota-check`、`ota-status` 别名。在线升级（OTA）取决于构建与板型，默认关闭。不要给旧命令加 `xt` 尝试升级。

仅对明确列出命令的 2.x 设备，`ota-status` 查看状态，`ota-check` 可能触发实际安装和重启。先确认空闲、联网、已绑定且允许升级，保持供电。重启后核对实际版本与构建号，另见 [BK7258 版本说明](BK7258_SERIAL_COMMANDS.md#ota)。

## ESP 2.x 命令索引

[旧版 ESP 注册表](../../platforms/esp-idf/components/starter_console/src/starter_console.c)包含可选功能。只用设备 `help` 列出的命令，先核对参数。不要把口令写进日志。拨号和录音前先征得同意。

每行按用途归类，不能整行顺序执行。BK7258 和 3.0 共享工程请分别查本机帮助。

| 用途 | 旧版 ESP 命令名 | 操作前确认 |
|---|---|---|
| 检查运行状态 | `help`、`version`、`status`、`task-diag`、`log-level` | 先查版本，任务采样持续 5 秒。更改日志级别前记下原值。 |
| 更换网络 | `wifi-change`、`wifi-set`、`wifi-clear`、`wificlear` | 第一项保留原配置并打开配网，第二项写入网络，后两项清除配置。 |
| 管理设备绑定 | `tirtc-set`、`tirtc-clear`、`restart` | 写入或清除本机绑定信息会影响下次连接。重启将中断当前会话。 |
| 检查服务与时间 | `ep-show`、`ep-set`、`ep-reset`、`ntp-show`、`ntp-set`、`ntp-reset` | 分别查询、设置或重置服务发现地址和校时服务器。 |
| 检查升级 | `ota-status`、`ota-check` | 先查状态。主动检查可能开始安装。 |
| 对话与拨号 | `ai-start`、`ai-stop`、`call-status`、`device-call`、`wechat-call` | 设备呼叫需要联系人名。微信呼叫省略姓名可能直接拨出。 |
| 接听与挂断 | `call-answer`、`device-answer`、`wechat-answer`、`call-hangup` | 先确认来电来源。中间两项分别限定设备和微信来电。 |
| 检查和进出房间 | `room-status`、`room-sync`、`room-join`、`room-leave` | 加入时按帮助提供房间号和可选口令。 |
| 按住发言 | `room-talk-start`、`room-talk-stop` | 发言后立即停止，检查收听是否恢复。 |
| 检查音视频 | `video-submit`、`media-diag`、`audio-trace`、`audio-capture` | 可能暂停画面、重置计数或采集私人音频。只在获准的测试环境使用。 |
| 调整本机音频 | `audio-control`、`voice-config`、`voice-diag`、`voice-test` | 检查音量、识别阈值和麦克风电平。观测时长为 5 到 30 秒。 |
| 可选实验 | `face-animation`、`call-wideband` | 表情动画与通话宽带试验只在当前运行期生效。 |
| 可选应用 | `aquarium-open`、`aquarium-status`、`aquarium-return`、`script-app` | 查看水族箱或管理脚本应用。安装前确认脚本来源。 |
