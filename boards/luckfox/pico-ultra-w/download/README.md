<!-- SPDX-License-Identifier: MIT -->
# 幸狐 Pico Ultra W · 编译与文件校验

[官方系统底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [English](#build-from-source) · [烧录与安装](../flash.md) · [English guide](../flash.en.md)

## 从源码编译

在 Linux 上[准备幸狐 SDK 和小钛源码](../../../../docs/boards/luckfox-pico-ultra-w/README.md#从源码生成安装包)，然后在小钛仓库根目录运行以下命令。

```bash
python3 tools/build_rv1106.py
```

把 `port/linux/rv1106/dist/xiaotai-ultra-w.zip` 复制到 Windows。核对下表后，按[烧录与安装指南](../flash.md)操作。

## 文件校验

只有 **Ultra W · eMMC · Buildroot 250607** 与此首次安装流程匹配。[幸狐镜像说明](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/overview/)

| 文件 | SHA-256 |
| --- | --- |
| `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | `224c1b461e1e4d5cf683308952d191ad81fc207f6349cb0ccaeecc10eed2f992` |
| 上述 ZIP 解压出的 `update.img` | `62a0c5f1d4d60e39ff74bf9f0050cfadc74fbe337c74bff892467026b2abddce` |
| 本地生成的 `xiaotai-ultra-w.zip` | 与本次编译结束时打印的 SHA-256 比较 |

在文件所在目录用 PowerShell 运行 `Get-FileHash .\文件名 -Algorithm SHA256`，将“文件名”换成表中对应的名字。若结果不一致，停止操作。官方底包只包含系统，应用 ZIP 请在本机生成。

应用包包含小钛程序、外设适配模块、开源依赖、安装脚本和许可声明。安装前在解压目录执行 `.\install.cmd check`，从[幸狐 SDK](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1)和[证书来源](../../../../port/linux/rv1106/config/trust/provenance.json)取得并校验音频配置、CA 证书集和许可。安装时复用[板上原厂库](../../../../port/linux/rv1106/config/ultra-w-250607.sha256)。[第三方依赖与许可](../../../../THIRD_PARTY.md)

## Build from source

[Prepare the Luckfox SDK and XiaoTai sources](../../../../docs/boards/luckfox-pico-ultra-w/README.en.md#build-the-usb-kit) on Linux. Run `python3 tools/build_rv1106.py` at the repository root. Copy `port/linux/rv1106/dist/xiaotai-ultra-w.zip` to Windows and follow the [installation guide](../flash.en.md).

## Checksums

Check the two factory files against the table above. Compare the local ZIP with the SHA-256 printed at build time. Use `Get-FileHash .\xiaotai-ultra-w.zip -Algorithm SHA256` in PowerShell. Stop on any mismatch. Extract the ZIP, run `.\install.cmd check` online and follow the [Windows guide](../flash.en.md).
