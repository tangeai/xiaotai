# 利尔达 EC718PM Lite

[构建准备](../../openkit.md) · [板卡清单](../../../boards/lierda/nt26f6d0-lite/board.json) · [产品配置](../../../products/voice-keys/product.json)

## 烧录

确认模组为 NT26F6D0、底包为 `F6D_D`，使用 `nt26f6d0-lite` 构建的 `*_lite.binpkg` 完整包。核对同目录的 `SHA256SUMS.txt`。首次安装或更换底包前先备份，再按[原厂工具说明](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/flash/flash-tool.html)操作。Lite 与 PM Pro 使用相同模组，固件和按键布局各自独立。

## 首次使用

断电安装已开通数据业务的 SIM 卡并接好 4G 天线。上电等待入网，按屏幕提示完成小钛绑定。用 KEY0 切换选项、KEY1 确认、KEY2 返回。进入 AI 对话后，短按 KEY1 可打断当前回复并继续提问。

## 规格

NT26F6D0，4 MiB 内部 Flash，128 × 64 SSD1306 单色屏，三枚实体键，单声道麦克风和扬声器。

## 音视频参数

AI 播报期间暂停麦克风上行，播报结束后继续聆听。支持 AI 呼叫联系人、微信与设备语音通话、远端对讲和多人语音对讲。本产品仅启用语音通话，无摄像头。

## 环境与依赖

按[Windows 构建准备](../../openkit.md#在-windows-上构建)安装 Git、Python 和 PowerShell。使用 OpenKit 1.7.0 的 `F6D_D` 底包及配套语音库。

## 原理图与硬件资料

对照[板卡及接线说明](https://github.com/tangeai/xiaotai-lierda/tree/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718PM-Lite)核实屏幕、按键和音频接线。自制板请结合实际 PCB 版本的原理图逐项核对，尤其注意三键顺序和显示器接口。

## 开发

`boards/lierda/nt26f6d0-lite/board.json` 声明硬件。`products/voice-keys/product.json` 选择功能与交互。会话和媒体代码的归属见[分层说明](../../openkit.md#分层与迁移范围)。

## 编译

在本分支根目录用 PowerShell 运行。

```powershell
py -3 tools/build.py --board nt26f6d0-lite --out C:\xt\lite
```

## 测试

1. 检查入网、绑定和重启后的音量记忆，连做两轮 AI 提问和打断。
2. 分别验证微信与设备双向声音、拒接、挂断、再次来电和多人房间发话。
3. 在平台分配多人房间。首页空闲时长按 KEY2 约 2 秒进入，等到 `LISTENING` 后按 KEY1 开麦，再按一次关麦。接听来电后挂断，检查恢复收听。按 KEY2 返回，确认房间分配保留。

## 排查

显示或按键异常时先确认选中 Lite，检查屏幕和 KEY0 至 KEY2 的实际接线。无法入网时先检查 SIM 卡和天线，再用[原厂 USB 驱动](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/usb/USB_Driver_Installation_Guide.html)区分调试口与下载口。

## 验证状态与已知限制

已编译，待实板验证。应用区余量较小，扩展功能前请复核链接结果与打包上限。
