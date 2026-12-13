# 小钛桌面虚拟板

[中文](README.md) · [English](README.en.md)

## 安装

安装本页列出的依赖，按[编译](#编译)一节运行桌面程序。

## 首次使用

首页可切换表情与时钟，右下角菜单可进入设备设置、运行状态、玩一玩或调试信息。「玩一玩」当前打开鱼缸。联网功能需要按下文开启 Thing Connect 并提供匹配的 TiRTC 库。点击顶部把手可展开返回、AI 和通讯录，空闲 5 秒后自动收起。点击水面投喂，进度保存在当前操作系统用户的应用数据目录。

## 规格

`xiaotai-desktop` 支持 macOS ARM64 和 Windows x64，使用 `default` 变体。主界面由 C 和 LVGL 绘制，SDL3 负责窗口和输入，逻辑尺寸为 320 × 240。鱼缸沿用共享 Lua 应用和 304 × 192 画布。

## 音视频参数

本机音频检查使用系统默认输入和默认输出，各自转换为 8 kHz 单声道 16 位 PCM。摄像头可选，测试时打开 SDL 枚举到的第一台摄像头。联网功能和视频支持范围见下文。

## 环境与依赖

- macOS ARM64 需要 Xcode Command Line Tools、CMake、Ninja 和 SDL 3.4。可运行 `brew install cmake ninja sdl3`。
- Windows x64 在 MSYS2 的 UCRT64 终端运行 `pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,python}`。
- Python 3 用于仓库构建入口。运行时由 C、LVGL、Lua 和 SDL 组成。首次配置下载校验过的 LVGL 8.3.11，离线 CMake 构建可指定 `-DFETCHCONTENT_SOURCE_DIR_XIAOTAI_LVGL=/path/to/lvgl-8.3.11`。

## 外设与权限

外设由宿主系统提供。音频输入和输出随系统枚举与设备打开结果更新。摄像头列表在启动和按 R 重扫时重新枚举，设备行会显示本次检查的授权和首帧状态。

## 开发

`firmware/desktop/xiaotai-desktop/` 组合主程序、共享 Lua 和 RGB565 渲染器，`platforms/desktop/` 实现宿主外设。桌面内置与立创 ESP32-S3 和 CoreS3-Lite 共用的鱼缸 checkpoint 包，用共享脚本宿主运行其业务角色及 Lua 渲染角色。桌面以单独的 `--board` 参数构建，`--all` 继续构建全部实体固件。

## 编译

macOS ARM64

```sh
python3 tools/build.py --board xiaotai-desktop --host macos-arm64
open firmware/desktop/xiaotai-desktop/build/macos-arm64-debug/xiaotai-desktop.app
```

Windows x64

```sh
python tools/build.py --board xiaotai-desktop --host windows-x64
./firmware/desktop/xiaotai-desktop/build/windows-x64-debug/xiaotai-desktop.exe
```

本机应用候选包使用桌面独立目录。将下例的 `macos-arm64` 换成 `windows-x64` 即可在 Windows 打包。

```sh
python3 tools/build.py --board xiaotai-desktop --host macos-arm64 --release
cpack --config firmware/desktop/xiaotai-desktop/build/macos-arm64-release/CPackConfig.cmake -B output/validation/desktop-0.1.0-candidate/xiaotai-desktop
```

ZIP 包含 SDL 运行库与许可证。macOS 候选包使用本地临时签名，公开分发签名、公证及 Windows Authenticode 待完成。

## 测试

用 `ctest --test-dir firmware/desktop/xiaotai-desktop/build/<host>-debug --output-on-failure` 验证程序经共享 Lua 宿主更新配色和投喂进度，分别从业务及渲染帧超时恢复，重新载入旧存档并回退损坏的存档。测试使用隐藏的软件渲染窗口和独立的临时文件。

给桌面可执行程序传入 `--inspect-devices` 可输出实际系统枚举结果，传入 `--startup-test` 可显示原生窗口首帧后退出。`--probe-input` 请求打开当前默认麦克风，最多等待五秒，并只输出收到的 PCM 字节数。

### Thing Connect 与设备来电开发验证

联网构建需要 libcurl、cJSON、OpenSSL、Opus 和 libmosquitto。两端使用 WebRTC AEC3 对 8 kHz 通话和 16 kHz AI 对讲做回声消除。macOS 可安装 `brew install cjson openssl@3 mosquitto opus meson pkgconf`，再运行 `bash tools/build_desktop_webrtc.sh`，Windows 使用 MSYS2 UCRT64 的 `curl`、`cjson`、`openssl`、`opus` 和 `mosquitto` 软件包。

```sh
XIAOTAI_DESKTOP_THING_CONNECT=ON python3 tools/build.py --board xiaotai-desktop --host macos-arm64
```

Windows 用相同的构建开关和 `--host windows-x64`。从取得许可的渠道准备当前宿主的 TiRTC-Nano standard v2.6.3，入口库和其配套媒体库放在同一目录。两份库的 SHA-256 均在加载前校验。将下文的 `APP`、`ENDPOINT` 和 `SDK_LIBRARY` 设成可执行文件、HTTPS 服务发现入口和 SDK 入口库的绝对路径。

```sh
"$APP" --platform-preflight "$ENDPOINT" "$SDK_LIBRARY"
"$APP" --platform "$ENDPOINT" "$SDK_LIBRARY"
```

预检执行只读 HTTPS 服务发现并检查 TiRTC 本机 ABI。联网窗口显示验证码，完成绑定后可接收设备来电。可从运行状态页检查音频设备和麦克风权限。

绑定只保存在程序旁的 `device_creds.json`。Mac 放在 `.app` 同级，Windows 放在 `.exe` 同级。请解压到可写目录后启动。文件包含设备密钥，请勿分享。缺少有效 `mac` 时保留原文件并提示存储错误。

收到来电后等待 TiRTC 建连和双方向订阅，再开放本机 8 kHz 单声道 PCM，并每两个 20 ms 音频块组成一帧 320 字节的 A-law 数据。双向声音以实际听测为准。

绑定失败后应用会自动重试。本地 JSON 读取失败时，应用提示检查文件并保留原件。

未收到 broker PUBACK 时，应用重启后会在有效期内重发原确认。临时凭证过期后，应用用已保存的身份请求正式 Token。

桌面显示“Online. Pairing result unconfirmed.”时，可正常接收来电。配对结果以手机上的绑定响应为准。
如果手机显示失败或超时，通话结束后按 `B` 请求签名配对码，再在手机提交绑定。
手机显示绑定成功后按 `C` 确认并清除本机待确认提示。

## 排查

音频路由在操作系统声音设置中选择。设备行显示当前枚举数量及检测、授权或打开状态。macOS 首次打开麦克风时会请求许可，权限可在系统设置的隐私与安全性页面中调整。Windows 打开失败时，检查系统默认输入设备以及隐私设置中的桌面应用麦克风许可。

## 验证状态与已知限制

本机外设检查可单独运行。Thing Connect 构建、服务发现和 SDK 初始化可本地预检。绑定成功、连续两通语音的端到端验收、Windows 实机权限和 USB 插拔仍需配对终端与实机。

## 桌面控制台与日志

桌面所有页面由 LVGL 合成，与 ESP-IDF 触屏版共用基础控件、菜单、时钟、设置主控件和调试控件。暂停只冻结屏幕，清屏不删除日志文件。桌面用滚轮翻阅状态记录。真机读取最近的运行事件，按上页或下页翻阅，点输入框打开软键盘，OK 收起，发送提交。真机只开放部分串口命令，可先试 status、version 和 call-status。凭据、数据导出与重置请用 USB 串口。

macOS 正常前台启动时依次请求尚未决定的麦克风与摄像头权限。拒绝后可从「运行状态 → 音频」点击对应设备进入系统设置。「试听」使用当前音量和回应声，不会开启采集。

从功能菜单打开「调试信息」，或按 Tab 或 F2。点击「帮助」查看命令，输入后按回车或点「发送」，Esc 关闭。
滚轮可浏览最近 64 条状态记录。「复制」复制近期日志，「日志目录」打开完整日志所在文件夹。Mac 也可以从终端运行
`xiaotai-desktop.app/Contents/MacOS/xiaotai-desktop`，每行一条指令。
控制台只接收支持的设备命令，不执行系统命令，也不要求连接物理串口。

- 查看状态用 `status`、`call-status`、`media-diag`、`room-status`。
- 对讲用 `ai-start`、`ai-stop`。微信语音用 `wechat-call "名称"`，省略名称会呼叫平台顺序第一位微信联系人。
- 设备语音用 `device-call "名称"`。来电用 `call-answer`、`call-hangup`。
- 房间用 `room-sync`、`room-create`、`room-join 房间号 [密码]`、`room-leave`。
  发送 `room-talk-start` 后必须用 `room-talk-stop` 停止发言。
- `requested` 只表示提交了请求，连接结果以界面和状态为准。调试台遮挡密码和密钥输入，终端仍可能保留输入记录。

AI 可按名称代拨已加载的联系人。重名、设备离线或正在刷新通讯录时不会拨号。接受请求后会先结束 AI 对讲，再尝试拨号。七列嘴型跟随播放采样，静音时停止。

在「玩一玩」打开鱼缸，经通讯录发起设备语音通话，或留在鱼缸接听设备语音来电。接通后可看双鱼、切换麦克风或挂断。双方运行兼容鱼缸时会交换鱼的外观，挂断后保留自己的成长存档。

Windows 也可通过标准输入管道逐行发送。命令兼容 `ap_cmd ` 前缀。参数参见[串口命令](../../development/SERIAL_COMMANDS.md)。
在调试台输入 `help` 后按组查询。

| 帮助 | 桌面行为 |
|---|---|
| `help status` | `version` 显示应用版本与已加载的 SDK。日志分应用与 SDK 两级，重启恢复默认。任务诊断采样 5 秒进程 CPU 和主循环。媒体计数按音视频方向统计，视频上行按编码器出帧计。 |
| `help call` | `wechat-answer` 和 `device-answer` 校验来电类型。空闲时 `call-wideband on` 仅对设备互呼启用试验。双方订阅流 12 后发送 16 kHz，否则保留流 10 的 8 kHz。 |
| `help audio` | `voice-config` 设置本次运行的本地电平阈值。`voice-diag` 按指定秒数采样，闭麦或通话中拒绝。`voice-test self-test` 检查唤醒文本，非语音识别测试。`audio-control` 音量与闭麦会保存。 |
| `help video` | `camera-snapshot capture` 拍一帧，宽度上限 640。用 `capture-native` 或 `capture-full` 保留系统相机帧尺寸。`video-submit` 控制设备视频通话。 |
| `help capture` | 音频用 `arm`，视频用 `start`，再用 `status`、`stop`、`dump`、`clear`。音频需空闲时开启。 |
| `help network` | `wifi-change` 打开系统设置。`wifi-set` 经确认临时连接，Windows 使用首个无线网卡，支持开放或 WPA2 个人网络。`wifi-clear` 或 `wificlear` 仅断开小钛发起的连接。系统管理无线配置，桌面不开放配网热点。 |
| `help system` | `restart` 重启应用运行时。`tirtc-set` 可指定 SDK client ID。`tirtc-clear` 清除本机身份。桌面不参与 MCU OTA，`ota-check` 明确返回不可用。 |
| `help app` | `aquarium-open`、`aquarium-status`、`aquarium-return` 操作本地鱼缸。`script-app` 提供内置应用的 open 和 status，不运行 USB 安装协议。 |

`ep-set` 只接受受信任的 HTTPS 基址，不带用户信息、查询参数或片段。切换前确认平台归属。
`ntp-set` 使用主服务器和备用服务器校时，仅影响桌面板显示时间。通过 `ep-show`、`ntp-show` 查询，使用 `ep-reset`、`ntp-reset` 恢复默认。
保存成功后重启桌面运行时，原有通话会结束。

旧服务地址含查询参数等无效内容时，保留音量和静音设置并保持离线。请在调试台使用 `ep-set` 修改地址，或用 `ep-reset` 恢复默认地址。
通过 `--platform` 启动时，地址固定，网络页只读，`ep-set` 和 `ep-reset` 不会写入。
运行时重启保留显式启动参数。若音视频内核未能停止，须完全退出应用后重新打开。

音频抓取在空闲时预备，仅用于下一次会话。失败或取消后需重新预备。视频抓取仅可在视频会话中启动。
网页纯音频查看不允许视频抓取，视频查看仅支持上行抓取。取消订阅后需重新启动抓取。
只在参与者同意后抓取。每次抓取最多 4 MiB，`audio-trace` 仅记录包头，最多 64 KiB。
`dump` 导出到用户应用数据目录。快照为 BMP，包文件每条记录按小端 32 位整数依次保存毫秒时间、方向（0 音频发、1 音频收、2 视频发、3 视频收）、媒体类型和字节数，随后是载荷。包头跟踪省略载荷。
`clear` 清理内存，已导出的文件需自行删除。

调试台和程序旁的 `logs/xiaotai.log` 共用业务事件。默认 INFO 记录重要状态变化、
异常和错误。使用 `status` 按需查看状态，空闲时不重复写入快照。
`log-level app 1` 只看 ERROR，2 加上 WARN，3 加上 INFO，4 加上开发用 DEBUG，
0 关闭。TiRTC SDK 级别独立设置。
在 F2 或 Tab 控制台输入 `log-path` 查看实际路径。程序旁不可写时，Mac 回退到
`~/Library/Logs/XiaoTai/`，Windows 回退到 `%LOCALAPPDATA%\XiaoTai\logs\`。

每次写入前检查大小，单文件最多 1 MiB，保留上一份，合计最多 2 MiB。
文件不记录命令正文、联系人、验证码、令牌、语音或字幕。

### 桌面微信视频试验

联网构建在通讯录的微信联系人详情页提供「视频通话」。首次使用请授权摄像头后再点一次。
首页微信快捷键按平台顺序呼叫首位微信联系人。检测到摄像头时显示「视频」并默认视频呼叫，
未授权时提示授权，不会改拨语音。无摄像头时使用语音。控制台微信拨号保留语音。
通话页可独立开关摄像头，关闭期间继续接收远端音视频。微信端需打开摄像头才能验证下行。
设备互呼视频右上角的「旋转」每次顺时针旋转本地接收画面 90°，新通话复位，不影响上行。

首页左右滑动或点底部圆点切换时钟。「玩一玩」打开通讯录后，返回会回到原游戏。
运行 `--ui-test` 可用模拟状态检查页面、按钮和点击路径，不会开启摄像头或拨号。
接通后视频走流 1，Mac 用 VideoToolbox 发送 640×480 H.264，接收 H.264。
音频继续使用流 0 和 AEC3。设备语音互呼、房间及 AI 不打开摄像头。

在本机验证时将 `--video-probe` 的标准输出直接送入 H.264 解码器。
该命令会开启摄像头并输出真实视频。测试结束会关闭摄像头，不连接联系人。
验收要分别核实对端画面、远端首帧、语音、挂断释放以及再次通话。

### Mac 网页查看与设备视频

联网版在「运行状态 → 资源 → 平台设置」中打开本次网页访问权限，再从绑定账号的网页打开实时查看。
启用后允许访问摄像头和麦克风。最多四路共享一次编码，最早接入的活跃端可以对讲，退出后按顺序接替。未启用共享租约。点顶栏可停止全部查看。
重启、最小化或离线后需重新开启。网页使用 H.264 流 11，A-law 上行流 10、对讲下行流 14。
微信独立上报 camera_rotation=270，网页与设备互呼保留本机镜头原始方向。

从在线设备的联系人详情选择视频，设备互呼与 P4 使用 MJPEG 流 11，语音使用流 10。
接通并收到对方视频订阅后才启动摄像头。双机测试需分别确认两边可见、可听和挂断释放。

### 待机与提示音

在首页空闲 45 秒后表情放松，3 分钟后困倦。设置可选 1、5、10、30 分钟或永不息屏。
只停止绘制模拟器窗口，首次点击仅唤醒。在「运行状态 → 资源」可进入平台设置或切换声唤醒。长内容用滚轮查看。开启声音唤醒后，首页使用本地麦克风检测音量。
关闭麦克风或退出程序停止检测。切换回应声会试听对应的设备语音，不改变云端 AI 音色。
