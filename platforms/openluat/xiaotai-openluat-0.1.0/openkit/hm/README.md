# HM Pro · TiRTC × 利尔达 OpenKit 触屏音视频示例

[返回产品选择](../../../README.md) · [探鸽小钛项目主页](https://github.com/tangeai/xiaotai)

探鸽小钛 HM Pro 是基于利尔达 NT26F9D0（EC718HM）OpenKit 的开源 4G 触屏音视频固件。使用 320×240 触屏和 GC032A 摄像头，支持 AI 语音和字幕、AI 录音笔、微信与设备双向视频通话、网页实时查看与远程对讲，以及多人语音对讲。

> **首次烧录先看 [HM Pro 固件与烧录](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro/README.md)**
>
> 从 [HM Pro 固件目录](https://github.com/tangeai/xiaotai-lierda/tree/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro) 下载对应 NT26F9D0 的完整包。界面资源随应用打包，使用 OpenKit 1.7.0 自带的 `F9D_D`。

**阅读顺序** [认识功能](#features) → [看演示](#demo-videos) → [准备硬件](#hardware) → [快速烧录](#lierda-guides) → [烧录与体验](#run) → [源码接入与开发](#development)。

<a id="features"></a>

## 1. 先看设备能做什么

| 功能 | 从哪里操作 | 当前实现 | 操作说明 |
| --- | --- | --- | --- |
| 联网与绑定 | 开机按屏幕提示获取绑定码 | 4G 联网、小钛平台绑定 | [联网与绑定](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#binding) |
| AI 语音对话 | 点击首页表情 | 语音对话和字幕 | [AI 语音对话](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#ai) |
| AI 录音笔 | 表情首页长按 KEY2 约 1.5 秒 | 本地录音、暂停与继续、上传生成会议纪要 | [录音与上传](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#recorder) |
| AI 呼叫联系人 | 在 AI 对话中说出联系人 | 配置设备插件后，可指定语音或视频 | [AI 呼叫配置](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/AI%E5%91%BC%E5%8F%AB%E5%BE%AE%E4%BF%A1%E4%B8%8E%E8%AE%BE%E5%A4%87%E9%85%8D%E7%BD%AE%E8%AF%A6%E8%A7%A3.md) |
| 微信和设备音视频通话 | 通讯录或来电页 | 语音及双向视频、接听与拒绝、开关麦克风和摄像头 | [通话操作](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#calls) |
| 实时查看与远程对讲 | 从小钛网页端发起 | 查看设备画面并语音对讲 | [实时查看](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#live) |
| 多人对讲 | 菜单 → 多人对讲 | 创建或加入房间、按住讲话 | [多人对讲](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#group) |
| 声音设置与状态 | 设置、网络信息、运行状态 | 调节音量和麦克风增益，查看网络与设备信息 | [设置与状态](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#settings) |

设备屏幕为 320×240。微信视频使用方形 MJPEG，当前源码默认配置为 192×192。多人房间使用语音。

<a id="demo-videos"></a>

### 操作演示视频

点击标题展开，可在 GitHub 页面内直接播放。两段通话录像已遮挡联系人备注，接通后的通话声音保留。

<a id="video-ai-talk"></a>
<details>
<summary>AI 语音对话（03:00）</summary>

https://github.com/user-attachments/assets/1f2e5b1e-a4f8-402a-baf4-28d5a35e0eed

[下载 MP4](https://github.com/tangeai/xiaotai-lierda/raw/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/assets/videos/ai-talk.mp4?raw=true)

</details>

<a id="video-wechat-call"></a>
<details>
<summary>微信视频通话（00:41）</summary>

https://github.com/user-attachments/assets/ca32dcb1-b71c-4256-961b-01f99f86c94f

[下载 MP4](https://github.com/tangeai/xiaotai-lierda/raw/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/assets/videos/wechat-call.mp4?raw=true)

</details>

<a id="video-device-call"></a>
<details>
<summary>设备间视频通话（00:38）</summary>

https://github.com/user-attachments/assets/a828237c-47b5-4db2-b4b5-e565daf1aa6d

[下载 MP4](https://github.com/tangeai/xiaotai-lierda/raw/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/assets/videos/device-call.mp4?raw=true)

</details>

<a id="hardware"></a>

## 2. 准备硬件与账号

- 硬件包括 NT26F9D0 视频板、配套触屏与 GC032A 摄像头，以及可传输数据的 USB 线。 [板级配置](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/boards/f9d_d/README.md)
- 联网需要已开通数据业务的 SIM 卡和 4G 主天线。用小钛账号绑定设备，再在微信小程序中完成设备授权。 [小钛设备页](https://xiaotai.chat/devices)

<a id="lierda-guides"></a>

## 3. 快速烧录与官方资料

打开 [HM Pro 网页烧录](https://xiaotai.chat/web-flasher/?board=lierda-ec718hm-pro)，选择本板完整包并按页面提示操作。首次安装或换底包时，先备份设备并确认要写入的范围。 [HM Pro 烧录步骤](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro/README.md#flash) · [利尔达快速上手](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/general/quick_run_demo.html) · [原厂烧录教程](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/flash/flash-tool.html)

<a id="run"></a>

## 4. 烧录并体验 TiRTC

### 4.1 选择固件，或从源码编译

固件目录中的预编译包对应已发布的应用版本，下载后按同目录的 `SHA256SUMS.txt` 核对。使用当前源码时，请按构建说明生成固件。 [固件下载与校验](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro/README.md#download) · [构建与固件](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%9B%BA%E4%BB%B6.md)

### 4.2 烧录完整包

使用原厂工具时，选择同一个完整包。已安装匹配的 `F9D_D` 1.7.0 和原生分区时，可仅更新 APP。首次安装或从旧布局迁移时，先备份整片 Flash，核对底包、应用和文件系统的写入范围。 [原厂烧录步骤](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro/README.md#flash)

### 4.3 开机并体验

1. 检查触屏和 4G 注册，按屏幕提示完成绑定。 [联网与绑定](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#binding)
2. 从首页进入 AI 对话，检查语音与字幕。 [AI 语音对话](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#ai)
3. 从通讯录尝试微信或设备通话，再体验网页实时查看和多人语音对讲。 [设备操作](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md)
4. 在表情首页长按音量键旁的独立功能键，体验 [AI 录音笔](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#recorder)。

<a id="development"></a>

## 5. 从源码接入与二次开发

在 Windows 上使用与 Lite、PM Pro 相同的 OpenKit SDK 1.7.0 目录。在应用仓库中运行 `python tools/setup_sdk.py --product hm-pro`，准备脚本使用 OpenKit 自带的 `F9D_D` 并获取 TiRTC 2.5.0 mini。然后在这个 SDK 目录中执行本产品的 `build.bat`。 [准备与构建命令](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%9B%BA%E4%BB%B6.md)

| 内容 | 文档 |
| --- | --- |
| 准备 SDK、编译和烧录 | [构建与固件](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%9B%BA%E4%BB%B6.md) |
| 下载和校验发布固件 | [固件目录说明](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/firmware/hm-pro/README.md) |
| 产品功能和操作入口 | [当前设备操作](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md) |
| 代码布局与业务流程 | [代码与流程详解](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E4%BB%A3%E7%A0%81%E4%B8%8E%E6%B5%81%E7%A8%8B%E8%AF%A6%E8%A7%A3.md) |
| 平台插件接入 | [AI 呼叫配置](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/AI%E5%91%BC%E5%8F%AB%E5%BE%AE%E4%BF%A1%E4%B8%8E%E8%AE%BE%E5%A4%87%E9%85%8D%E7%BD%AE%E8%AF%A6%E8%A7%A3.md) |

## 参考与许可

应用代码采用 [MIT 许可](LICENSE)。原厂派生代码、TiRTC SDK 和第三方资源保留各自的条款。 [许可与第三方说明](THIRD_PARTY_NOTICES.md)
