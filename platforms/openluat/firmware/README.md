<!-- SPDX-License-Identifier: MIT -->
# 固件下载与校验

**小钛 0.1.0 测试版**　合宙 Air780Exx V1.4 · Air780EHV_A11 · EC718HM

[官方命令行烧录教程](../docs/全量烧录.md) · [版本与兼容范围](../docs/版本发布.md) · [固件许可](NOTICE.txt)

| 文件 | 字节数 | 用法 |
| --- | ---: | --- |
| [XiaoTai-Air780EHV-A11-V14-v0.1.0.soc](XiaoTai-Air780EHV-A11-V14-v0.1.0.soc) | 2,376,319 | 新板全量安装用这个文件。仅更新应用时也要用它读取分区参数 |
| [XiaoTai-Air780EHV-A11-V14-v0.1.0-app.img](XiaoTai-Air780EHV-A11-V14-v0.1.0-app.img) | 1,609,728 | 已装原配底包的设备，用它配合上面的 `.soc` 只写应用 |
| [SHA256SUMS](SHA256SUMS) | | 两个文件的 SHA-256 |

在 GitHub 点文件名，再点 **Download raw file**。固件通过 Git LFS 存储。如果你下载的是源码 ZIP，请单独核对固件大小。文件若只有一百多字节，或内容以 `version https://git-lfs.github.com/spec/v1` 开头，请重新下载实际文件。

使用 Git 的开发者可以在已切换到 `hezhouAir718` 分支的仓库根目录运行以下命令。

```shell
git lfs pull --include="platforms/openluat/firmware/*"
```

<a id="hash"></a>
## 如何校验

在固件所在目录打开 PowerShell，运行 `Get-FileHash -Algorithm SHA256 -Path .\*.soc, .\*.img | Format-List Path,Hash`。结果与下表逐项比较，大小写不影响比对。任一文件长度或摘要不匹配时停止烧录。

| 文件 | SHA-256 |
| --- | --- |
| 完整包 `.soc` | `9ed10d0788c5585de3e2193b55c6c56e3784ce26ed3ffec492eb43180993ea80` |
| 应用 `-app.img` | `57e32a1f9f9bf0a0904f0241f199e705469e6a9571874ec75f38487e17a13001` |

本教程使用[合宙发布的命令行工具](https://docs.openluat.com/common/luatos_cli/)。[Windows x64 v1.11.0 压缩包](https://github.com/wendal/luatos-cli/releases/download/v1.11.0/luatos-cli-x86_64-pc-windows-msvc.zip) 的 SHA-256 为 `9a1dfe126e4989871c8878dc22c417ceaa0721347b1127c316b54e8bd838b884`。工具由合宙单独提供。

## 开发者核对

完整包中有 `info.json` 和 `airbase.binpkg`。容器的 BL、AP、CP 与 0.7.0 底包一致，第四段 APP 与独立应用镜像相同。详见[分段摘要](../xiaotai-openluat-0.1.0/openkit/firmware/app/install.json)和[分区布局](../docs/硬件与底包.md#flash)。首次安装和仅更新应用是两种独立操作，请按板上已有系统选择其一。
