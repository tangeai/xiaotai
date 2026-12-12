# 小钛桌面虚拟板

[中文](README.md) · [English](README.en.md)

## 安装

安装本页列出的依赖，按[编译](#编译)一节运行桌面程序。

## 首次使用

启动后点击鱼缸投喂，点击画布左上角切换配色。进度保存在当前操作系统用户的应用数据目录。点击底部的 Microphone、Speaker 或 Camera 行可以分别启动和停止检查。扬声器检查会短暂播放测试音，摄像头检查可能点亮摄像头指示灯，关闭对应检查或退出程序时释放设备。插拔摄像头后按 R 可重新枚举，正在进行的摄像头检查会停止，点击 Camera 可重新检查。收到首帧后摄像头才显示 Open。

## 规格

`xiaotai-desktop` 支持 macOS ARM64 和 Windows x64，使用 `default` 变体和 304 × 192 的 Lua 逻辑画布。

## 音视频参数

本机音频检查使用系统默认输入和默认输出，各自转换为 8 kHz 单声道 16 位 PCM。摄像头可选，测试时打开 SDL 枚举到的第一台摄像头。本阶段验收范围为本机设备和鱼缸。

## 环境与依赖

- macOS ARM64 需要 Xcode Command Line Tools、CMake、Ninja 和 SDL 3.4。可运行 `brew install cmake ninja sdl3`。
- Windows x64 在 MSYS2 的 UCRT64 终端运行 `pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,python}`。
- Python 3 用于仓库构建入口。运行时由 C、Lua 和 SDL 组成。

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

联网构建需要 libcurl、cJSON、OpenSSL 和 libmosquitto。macOS 可安装 `brew install cjson openssl@3 mosquitto`，Windows 使用 MSYS2 UCRT64 的 `curl`、`cjson`、`openssl` 和 `mosquitto` 软件包。

```sh
XIAOTAI_DESKTOP_THING_CONNECT=ON python3 tools/build.py --board xiaotai-desktop --host macos-arm64
```

Windows 用相同的构建开关和 `--host windows-x64`。从取得许可的渠道准备当前宿主的 TiRTC-Nano standard v2.6.3，入口库和其配套媒体库放在同一目录。两份库的 SHA-256 均在加载前校验。将下文的 `APP`、`ENDPOINT` 和 `SDK_LIBRARY` 设成可执行文件、HTTPS 服务发现入口和 SDK 入口库的绝对路径。

```sh
"$APP" --platform-preflight "$ENDPOINT" "$SDK_LIBRARY"
"$APP" --platform "$ENDPOINT" "$SDK_LIBRARY"
```

预检执行只读 HTTPS 服务发现并检查 TiRTC 本机 ABI。联网窗口显示验证码，完成绑定后可接收设备来电。收到来电时点击 Accept 或 Reject，接听后点击 Hang up。麦克风首次授权从 Microphone 检查入口发起。

绑定材料保存在 macOS Keychain 或 Windows DPAPI 加密记录。收到来电后等待 TiRTC 建连和双方向订阅，再开放本机 8 kHz 单声道 PCM，并以 20 ms A-law 帧收发。首次发送、提交播放和回合结束有本地计数，双向声音以实际听测为准。

绑定失败后应用会在原窗口自动重试。钥匙串或 DPAPI 记录无法读取时，应用保留原件并显示存储错误。
未收到 broker PUBACK 时，应用重启后会在有效期内重发原确认。临时凭证过期后，应用用已保存的身份请求正式 Token。

桌面显示“Online. Pairing result unconfirmed.”时，可正常接收来电。配对结果以手机上的绑定响应为准。
如果手机显示失败或超时，通话结束后按 `B` 请求签名配对码，再在手机提交绑定。
手机显示绑定成功后按 `C` 确认并清除本机待确认提示。

## 排查

音频路由在操作系统声音设置中选择。设备行显示当前枚举数量及检测、授权或打开状态。macOS 首次打开麦克风时会请求许可，权限可在系统设置的隐私与安全性页面中调整。Windows 打开失败时，检查系统默认输入设备以及隐私设置中的桌面应用麦克风许可。

## 验证状态与已知限制

本机外设检查可单独运行。Thing Connect 构建、服务发现和 SDK 初始化可本地预检。绑定成功、连续两通语音的端到端验收、Windows 实机权限和 USB 插拔仍需配对终端与实机。
