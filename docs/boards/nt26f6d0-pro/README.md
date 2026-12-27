# 利尔达 EC718PM Pro

[构建准备](../../openkit.md) · [板卡清单](../../../boards/lierda/nt26f6d0-pro/board.json) · [产品配置](../../../products/voice-touch/product.json)

## 烧录

确认模组为 NT26F6D0、底包为 `F6D_D`，使用 `nt26f6d0-pro` 构建的 `*_pro.binpkg` 完整包。核对同目录的 `SHA256SUMS.txt`。首次安装或更换底包前先备份，再按[原厂工具说明](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/flash/flash-tool.html)操作。首次安装需同时写入配套的外置界面资源，并等待安装完成再断电。

## 首次使用

断电安装已开通数据业务的 SIM 卡并接好 4G 天线。上电等待入网，按屏幕提示完成小钛绑定。点击首页表情开始 AI 对话，听到回复后短按音量键旁的 KEY2 可打断播报。

## 规格

NT26F6D0，4 MiB 内部 Flash，320 × 240 ST7789 彩屏、FT6336 触控，三枚实体键，单声道麦克风和扬声器。外置 4 MiB SPI Flash 存放界面资源。

## 音视频参数

AI 播报期间暂停麦克风上行，播报结束后继续聆听。支持 AI 呼叫联系人、微信与设备语音通话、远端对讲和多人按键发话。本产品仅启用语音通话，无摄像头。

## 环境与依赖

按[Windows 构建准备](../../openkit.md#在-windows-上构建)安装 Git、Python 和 PowerShell。使用 OpenKit 1.7.0 的 `F6D_D` 底包及配套语音库。

## 原理图与硬件资料

对照[板卡及接线说明](https://github.com/tangeai/xiaotai-lierda/tree/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718PM-Pro)核实屏幕、按键和音频接线。自制板请结合实际 PCB 版本的原理图逐项核对，尤其注意外置 Flash 片选和触控中断。

## 开发

`boards/lierda/nt26f6d0-pro/board.json` 声明硬件。`products/voice-touch/product.json` 选择功能与交互。会话和媒体代码的归属见[分层说明](../../openkit.md#分层与迁移范围)。

## 编译

在本分支根目录用 PowerShell 运行。

```powershell
py -3 tools/build.py --board nt26f6d0-pro --out C:\xt\pro
```

## 测试

1. 检查入网、绑定和重启后的音量记忆，连做两轮 AI 提问和打断。
2. 验证微信与设备双向声音、接通计时、拒接、挂断和再次来电。在多人房间按住讲话、松开收听，再接听来电，确认挂断后能恢复。
3. 核对字体、表情、触屏与音量键。依次短按、长按、松开再短按，检查音量步进、长按重复和退出后的按键状态。同时短按两个音量键，完全松开后再单按一次，确认这次单按只调整一档音量。
4. 单独验证平台发起的远程语音对讲。

## 排查

白屏或缺字时先核对 PM Pro 完整包、外置资源安装结果及硬件接线。无法入网时先检查 SIM 卡和天线，再用[原厂 USB 驱动](https://opendocs.lierda.com/docs/CAT.1_Doc_Protal/zh_CN/tools/usb/USB_Driver_Installation_Guide.html)区分调试口与下载口。

## 验证状态与已知限制

已编译，待实板验证。需在配套外置 Flash 上验证首次安装和资源显示。
