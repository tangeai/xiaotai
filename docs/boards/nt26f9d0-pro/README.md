# 利尔达 EC718HM Pro

[构建准备](../../openkit.md) · [板卡清单](../../../boards/lierda/nt26f9d0-pro/board.json) · [产品配置](../../../products/video-touch/product.json)

## 烧录

确认模组为 NT26F9D0、底包为 `F9D_D`，使用 `nt26f9d0-pro` 构建的 `*_hm_pro.binpkg` 完整包。核对同目录的 `SHA256SUMS.txt`。首次安装或更换底包前先备份，再按[原厂工具说明](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/flash/flash-tool.html)操作。切勿将 PM 的 F6D_D 包或其他 F9D 分区的单独应用写到本板。

## 首次使用

断电安装已开通数据业务的 SIM 卡并接好 4G 天线。上电等待入网，按屏幕提示完成小钛绑定。点击首页表情开始 AI 对话，听到回复后短按音量键旁的 KEY2 可打断播报。在空闲的表情首页长按 KEY2 约 1.5 秒进入录音。可暂停、继续，点击「上传」或再次长按 KEY2 提交整条录音。需先为设备启用支持音频的识别服务，失败后保留录音供重试。

## 规格

NT26F9D0，8 MiB 内部 Flash，320 × 240 ST7789 彩屏、FT6336 触控，三枚实体键，单声道麦克风和扬声器。摄像头为 GC032A。

## 音视频参数

AI 播报期间暂停麦克风上行，播报结束后继续聆听。支持 AI 呼叫联系人、微信与设备语音通话、远端对讲和多人按键发话。双向视频使用 MJPEG。微信通话使用 192 × 192 的方形画面，目标为上行 12 帧/秒、下行显示 8 帧/秒。设备互呼以双向 8 帧/秒为目标。实际帧率取决于网络和设备负载。录音使用 Opus，目标码率 16 kbps。

## 环境与依赖

按[Windows 构建准备](../../openkit.md#在-windows-上构建)安装 Git、Python 和 PowerShell。使用 OpenKit 1.7.0 的 `F9D_D` 底包及 TiRTC 2.5.0 mini。

## 原理图与硬件资料

对照[板卡及接线说明](https://github.com/tangeai/xiaotai-lierda/tree/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro)核实屏幕、按键和音频接线。自制板请结合实际 PCB 版本的原理图逐项核对，尤其注意相机时钟、供电与触控复用。

## 开发

`boards/lierda/nt26f9d0-pro/board.json` 声明硬件。`products/video-touch/product.json` 选择功能与交互。会话和媒体代码的归属见[分层说明](../../openkit.md#分层与迁移范围)。

## 编译

在本分支根目录用 PowerShell 运行。

```powershell
py -3 tools/build.py --board nt26f9d0-pro --out C:\xt\hm
```

## 测试

1. 检查入网、绑定和重启后的音量记忆，连做两轮 AI 提问和打断。
2. 验证微信与设备双向声音、接通计时、拒接、挂断和再次来电。在多人房间按住讲话、松开收听，再接听来电，确认挂断后能恢复。
3. 验证微信和设备双向画面、实时查看与退出。录音暂停后继续，测试上传成功、失败重试、返回后再做 AI 和通话。

## 排查

缺少视频时先确认使用 HM 的库和底包，再检查摄像头、触控、麦克风权限及对端能力。录音待上传时可保留本地文件并返回首页。无法入网时先检查 SIM 卡和天线，再用[原厂 USB 驱动](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/usb/USB_Driver_Installation_Guide.html)区分调试口与下载口。

## 验证状态与已知限制

已编译，待实板验证。需验证相机、录音文件完整性及录音退出后音频恢复。
