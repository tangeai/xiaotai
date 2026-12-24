<!-- SPDX-License-Identifier: MIT -->
# 幸狐 Pico Ultra W · 小钛应用测试包

[下载应用（8.16 MiB）](xiaotai-3.0.0-dev-r9b.zip?raw=true) · [官方系统底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [Windows 烧录与安装](../flash.md) · [English guide](../flash.en.md)

适用 **RV1106 · Ultra W eMMC · Buildroot 250607**。应用版本 `3.0.0-dev`，构建标记 `xt3-rv1106-voice-20261224-r9b`。仅供新板验证，整机首次启动与跨端通话仍待实板验收。已有设备升级请用[应用更新流程](../../../../docs/boards/rv1106/README.md#烧录与应用安装)。

| 文件 | SHA-256 |
| --- | --- |
| `xiaotai-3.0.0-dev-r9b.zip` | `53774fa59a67c342609af763fc79430c8c53a7be30a6e36abdea0e0b2671e26c` |
| `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | `224c1b461e1e4d5cf683308952d191ad81fc207f6349cb0ccaeecc10eed2f992` |
| 官方包内的 `update.img` | `62a0c5f1d4d60e39ff74bf9f0050cfadc74fbe337c74bff892467026b2abddce` |

在下载目录用 PowerShell 运行 `Get-FileHash .\*.zip`。校验通过后解压。先在电脑上执行 `.\install.cmd check` 可以提前准备依赖，期间无需接板。安装时请保留整个解压目录。

应用包内含小钛程序、外设适配模块、Voice R2 唤醒能力、Opus、JPEG、MQTT、curl、安装脚本和许可声明。唤醒默认关闭。可选跌倒检测还需要单独准备经过授权的模型。安装器从[幸狐 SDK](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1)获取音频配置。

[CA 证书集和许可](../../../../port/linux/rv1106/config/trust/provenance.json)由上游提供，系统库取自[板上原件](../../../../port/linux/rv1106/config/ultra-w-250607.sha256)。安装前按固定摘要核验，文件有差异就停止。安装包不带引导程序、Linux 镜像、烧录工具或个人配置。

## Application package

For a fresh **Ultra W eMMC Buildroot 250607** installation. Verify the SHA-256 above, extract the [test application](xiaotai-3.0.0-dev-r9b.zip?raw=true) and follow the [Windows guide](../flash.en.md). The application ZIP cannot be flashed with SocToolKit.

Run `.\install.cmd check` on an online PC to prepare and verify upstream files without a board. Keep the extracted folder intact. The first complete eMMC boot and live calls still need hardware validation.
