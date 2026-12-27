# 利尔达 4G 终端开发指南

本分支将 [小钛 3.0](https://github.com/tangeai/xiaotai/tree/3.0) 与 [利尔达板端实现](https://github.com/tangeai/xiaotai-lierda/tree/aff8e2bd5b144cdeac9b48026d52a76959e431ab) 组合构建。三个目标均已生成完整烧录包，待实板验证。需要已发布的固件请用[稳定版](https://github.com/tangeai/xiaotai-lierda/releases)。

## 选择开发板

| 板卡与操作说明 | `--board` | 产品 | 模组与底包 | 识别特征 |
|---|---|---|---|---|
| [EC718PM Lite](boards/nt26f6d0-lite/README.md) | `nt26f6d0-lite` | [voice-keys](../products/voice-keys/product.json) | NT26F6D0 / F6D_D | 单色屏，三键 |
| [EC718PM Pro](boards/nt26f6d0-pro/README.md) | `nt26f6d0-pro` | [voice-touch](../products/voice-touch/product.json) | NT26F6D0 / F6D_D | 彩色触屏，外置资源 |
| [EC718HM Pro](boards/nt26f9d0-pro/README.md) | `nt26f9d0-pro` | [video-touch](../products/video-touch/product.json) | NT26F9D0 / F9D_D | 彩色触屏，摄像头 |

两款 PM 有不同的按键和资源布局。两款 Pro 的底包也不同。请先核对模组丝印、屏幕和外设，再选择目标。

## 在 Windows 上构建

准备 Git、Python 3.10 或更高版本和 Windows PowerShell。建议在本地磁盘使用短的英文路径，避开空格和网络共享。首次构建需联网。

```powershell
git clone --single-branch --branch feat/lierda --filter=blob:none https://github.com/tangeai/xiaotai.git x3
Set-Location x3
py -3 tools/build.py --validate
py -3 tools/build.py --board nt26f6d0-lite --dry-run
```

在仓库根目录选择与板卡匹配的一行。每款使用独立输出目录。`--dry-run` 仅检查装配计划，不下载 SDK 或编译。

```powershell
py -3 tools/build.py --board nt26f6d0-lite --out C:\xt\lite
py -3 tools/build.py --board nt26f6d0-pro  --out C:\xt\pro
py -3 tools/build.py --board nt26f9d0-pro  --out C:\xt\hm
```

构建入口自动匹配产品并生成配置，准备和检查 [OpenKit 1.7.0](https://github.com/lierda-iot/CAT1.bis_OpenCPU/tree/59f1250c4b8caad4bbf4f74167b7b39c79097f8c)，调用配套 Arm GNU 10.2.1 工具链和原厂打包流程。成功后在输出目录查找本次打印的 `.binpkg`，对照 `SHA256SUMS.txt`。例如在 PowerShell 中执行 `Get-FileHash C:\xt\lite\*.binpkg -Algorithm SHA256`。

上述命令已生成 OpenKit 完整包，无需再运行 `tools/package_validation_firmware.py`。本地构建不会自动连接、重启或烧写设备。

当前三款板均处于实板验证阶段。请用 `--board` 单独构建，暂不支持 `--release`。`--all --dry-run` 保持原有预览顺序，按注册表列出板卡，Linux 板排在最后。Windows 普通批量构建最后处理 OpenKit，其他系统的实际批量构建和全部批量发布都跳过这三款板。

- 默认在输出目录下准备专用 `sdk` 工作区。要复用已准备好的独立 SDK，可将环境变量 `XIAOTAI_OPENKIT_SDK` 指向它。构建会安装受管文件，请勿使用含有手工修改的生产工程。
- 构建仅读取锁定提交中的板端源文件。缺少历史对象时会从公开仓库按需取回。可将 `XIAOTAI_LIERDA_SOURCE` 指向含有该提交和相关文件对象的本地 Git 仓库。未提交的旧工程改动不会进入编译。
- HM Pro 使用 TiRTC 2.5.0 mini。可附加 `--tirtc-dir C:\xt\hm-sdk` 指向与原工程相符的本地 TiRTC SDK 目录。PM 两款沿用各自配套库。
- 首次下载因网络中断时，网络恢复后重试原命令。已有本地 SDK 时，可使用上面的 `XIAOTAI_OPENKIT_SDK`，脚本仍会检查提交和底包。
- 收到 SDK 版本、内容或在用锁提示时，请先核对 SDK 路径及构建进程。保留原目录，用新的空输出目录重试。切勿关闭底包、分区、镜像或资源校验。

### 沿用已有分区配置

默认使用 OpenKit 1.7.0 原生底包和对应产品的分区。需要调整 APP 与内部文件系统边界时，按[分区约束](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/README.md#自定义应用与内部文件系统分区)准备匹配底包的文件。设置 `TIRTC_PARTITION_LAYOUT`，再执行上面的单板构建命令。文件路径可用绝对路径，或相对 SDK 根目录的路径。

PM 两款如需使用已核验的 F6D_D 测试底包，可在同一 PowerShell 窗口中运行下例。请自行提供原始文件。HM Pro 只能用配套的 F9D_D。

```powershell
$env:TIRTC_BASE_PROFILE = 'f6d-d-20261207'
$env:XIAOTAI_F6D_D_ARCHIVE = 'C:\xt\F6D_D.zip'
try {
    py -3 tools/build.py --board nt26f6d0-lite --out C:\xt\lite
} finally {
    Remove-Item Env:TIRTC_BASE_PROFILE, Env:XIAOTAI_F6D_D_ARCHIVE
}
```

非默认构建在输出目录下按产品、底包和分区配置使用独立子目录，以命令打印的包路径和同目录的 `SHA256SUMS.txt` 为准。使用自定义分区后请通过 `Remove-Item Env:TIRTC_PARTITION_LAYOUT` 清除设置。切换底包或分区时先备份，再用匹配的完整包迁移，避免跨布局仅刷应用。

## 分层与迁移范围

| 目录 | 本次接入 |
|---|---|
| [boards/lierda](../boards/lierda)、[products](../products) | 板卡描述屏幕、按键、音频、4G 与摄像头，产品选择应用、交互和服务。构建检查二者与实际板端能力是否一致。 |
| [app/terminal](../app/terminal) | 注册首页、对讲和录音视图。Lite 生成单色菜单，两款 Pro 共用表情与触屏页面，视频款另有录音页面与滚动波形。 |
| [core/terminal](../core/terminal)、[common/framework](../common/framework) | 启动公共框架，管理资源租约、通话接通与超时、录音操作。仲裁与音视频工作线程分开运行。 |
| [net/terminal](../net/terminal)、[net/rtc/tirtc](../net/rtc/tirtc) | 两款触屏产品共用联系人呼叫解析，按设备能力选择语音或视频。传输层处理收发控制。 |
| [core/media/terminal](../core/media/terminal) | 处理 G.711、设备语音播放缓冲、MJPEG 裁剪与调度、录音电平和 Ogg Opus 封装。 |
| [hal](../hal)、[port/openkit](../port/openkit) | 按键采样和消抖，任务、队列、信号、时钟、内存、日志与键值存储。 |
| [firmware/openkit/app](../firmware/openkit/app)、[tools/firmware](../tools/firmware) | 入口、工程配置、固定版本板端源码的接入补丁、依赖准备与原厂镜像打包。 |

原有绑定、4G 接入、音视频工作线程、屏幕驱动、外设时序、录音存储和上传等继续复用固定提交的实现。构建工具从该提交取出所需文件，在临时目录应用对应的 `bsp/*.patch`，加入上表源码，再通过 SDK 准备脚本安装。维护时请修改本分支的分层源码、配置或对应补丁，避免编辑生成目录。更新兼容基线须同时复核补丁、库、底包和资源格式。设计背景见 [ADR 0006](adr/0006-openkit.md)。

## 功能与资源切换

- 三款产品都保留原有设备身份和绑定流程。微信通话需要在小程序中授权。让 AI 呼叫联系人前，请先配置联系人和 AI 呼叫插件。
- 微信与设备来电的默认响铃期限均为 45 秒，取自产品清单的 `arbitration.ring_timeout_s`。多方房间遇到电话时沿用原有暂停和恢复流程。Lite 用确认键切麦，两款 Pro 在房间页按住讲话。
- 语音和画面可以属于同一通话，分别释放。旧会话的迟到回调不能关闭新会话。HM 录音页独占会话，暂停、保存和上传时维持占用，退出后再开始对话或通话。
- 三款产品的来源和许可见[利尔达组件说明](../THIRD_PARTY.md#利尔达-openkit)。录音、视频和触控操作可参照各板指南中的现行板卡说明。原有演示视频对应稳定分支。

## 验证与上板

主机可在不连接设备的情况下检查清单、互斥、退让、迟到归还及媒体处理。在 Linux 上准备 Git、Python 3、C 编译器和 cJSON 开发包（Ubuntu 的 `libcjson-dev`），运行以下命令。

```bash
python3 tools/tests/test_openkit.py
python3 tools/tests/test_openkit_native.py
python3 tools/build.py --validate
python3 tools/check_3_0_boundaries.py
```

实板验证需分板进行。首次安装或更换分区前先备份，按[原厂说明](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/flash/flash-tool.html)选择对应完整包。记录启动、4G 入网、原有绑定、接听、挂断、再呼叫、AI 收音、音量与重启恢复的结果。再完成各板指南中的专有功能检查。主机测试不能证明实机网络质量、帧率、音频连续性或掉电恢复。
