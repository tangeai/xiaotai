# 小钛固件发布政策

[中文](release-policy.md) · [English](release-policy.en.md)

找正式固件时，按板卡和变体查[固件下载](../downloads.md)。核验预发布包时，从对应的 [GitHub Release](https://github.com/tangeai/xiaotai/releases) 选择附件，先看写入范围。**Mosaico 禁止整片烧录，幸狐 USB ZIP 只供首装。**

## 时间线与版本

| 分支 | 职责 | 发布边界 |
|---|---|---|
| `main` | 默认分支，维护者从 `3.0` 同步稳定发布线 | 仅接受带 `release` 的发版 PR。正式索引工具从这里运行 |
| `3.0` | 缺陷修复、必要的测试与文档修正 | 核对与 `main` 同步的准确提交后构建候选 |
| `3.1` | 新功能、新板、新芯片和驱动 | 独立验证，不混入 3.0 候选 |
| `2.1` | 旧系列紧急修复 | 先确认维护分支可用，向同名分支提交，按需另提移植 |

开发者从对应目标线分支。[贡献指南](../../CONTRIBUTING.md#分支pr-与发布流程)说明唯一版本标签。发布者另用干净检出，记录合入提交并重跑检查。分支名称、GitHub 的 Latest 标记和各板最新正式版各有含义，不能互推。

一个发行版本对应一个带说明的 Git tag 和一个同名 Release。正式版用 `vX.Y.Z`，候选用 `vX.Y.Z-rc.N` 或 `vX.Y.Z-beta.N`。修复、兼容功能和不兼容变更分别递增补丁、次版本和主版本。已发布 tag 与附件不可移动、覆盖或删除，修正时递增版本或候选序号。

维护者核对远端标签保护，覆盖 `refs/tags/v*` 和历史 `refs/tags/*-v*`，禁止更新和删除。文档约定不会自动改变仓库设置。

## 发行身份与固件身份

每板记录板卡 ID、变体、产品、原始构建提交、整合提交、工具链与 SDK（软件开发工具包）、运行期版本、构建号、产物字节数和 SHA-256。若构建与标签提交不同，保留源码等价性证据。明确记录隔离构建中的版本覆盖，不凭外部文件名认定内部版本。

以下历史候选仅作格式参考。正式包必须按实际交付文件重新生成 SHA-256 清单，严禁沿用候选包哈希。

以 [v3.0.0-rc.5](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.5) 为例，`main` 与 `3.0` 的共同提交是 `e6ace9b23bd40b34720b815712c87080f1d06f10`。隔离构建只将 `VERSION` 设为 `3.0.0-rc.5`，十板均为 build 5。该版已编译，主机或 CI 已验证，待实板验证。

## 下载文件

**3.0 全量正式版和全量候选版必须打包全部 10 板。** 在仓库根目录运行 `python3 tools/build.py --list-boards`。11 个 ID 中，`lckfb-esp32s3` 属于 2.x 独立工程，同一实物的 3.0 ID 是 `lckfb-szpi-esp32s3`。样例清单不计入。注册表变化时逐项核对，不静默漏板。

下表给出文件名前缀 `v<版本>_<board-id>` 后要追加的内容。多变体在板卡 ID 后加 `_<variant>`，唯一默认变体可省略。按当前矩阵应有 **11 个交付件和 1 份 `v<版本>_SHA256SUMS.txt`**。GitHub 自动生成的源码归档另计。

| 板卡 ID | 后缀 | 工具和写入范围 |
|---|---|---|
| `lckfb-szpi-esp32s3` | `_merged.bin` | esptool，整片从 `0x0` 写入 |
| `m5stack-cores3-lite` | `_merged.bin` | esptool，整片从 `0x0` 写入 |
| `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `_merged.bin` | esptool，整片从 `0x0` 写入 |
| `waveshare-esp32p4-touch-lcd-43c-v10` | `_merged.bin` | esptool，整片从 `0x0` 写入，首次更新协处理器时保持供电 |
| `waveshare-esp32-c6-touch-amoled-1-8-v2` | `_merged.bin` | esptool，整片从 `0x0` 写入 |
| `xmini-c3-v3` | `_merged.bin` | esptool，整片从 `0x0` 写入 |
| `espressif-esp-mosaico-v3` | `_app.bin` 和 `.irisfw` | 仅写应用选前者，兼容的 Vibe Mode 更新选后者 |
| `lckfb-bk7258` | `_all-app.bin` | 原厂 BKFIL，`0x0`，保留射频校准和出厂数据 |
| `mgkfb-bk7258` | `_all-app.bin` | 原厂 BKFIL，`0x0`，保留射频校准和出厂数据 |
| `luckfox-pico-ultra-w` | `_usb.zip` | Windows USB 首装，无固定偏移 |

**六款 ESP 整片镜像会覆盖间隙内的非易失存储（NVS）。** 先备份，准备重新配网和绑定。镜像内应用分区的地址只用于核验布局。开发时仅更新应用，先读回设备分区表并核对运行槽。

**[Mosaico V3](../boards/espressif-esp-mosaico-v3/README.md) 禁止整片擦除或从 `0x0` 写入。** 原始应用只写 `main_app 0x210000`，保护前 2 MiB 和 `0x200000` 共享 NVS。未签名的 IrisFW 要求兼容的 Vibe Mode 恢复版本 ≥ 0.2.0，会更新 `0x8000` 分区表扇区和应用。两种文件择一。

**BK7258** 只用本板的原厂镜像和工具，禁用 esptool。`CP 0x11000` 和 `AP 0x165000` 是包内布局。先备份，按[板卡指南](../boards/README.md)确认配置和校准区的保留范围。

**[幸狐 RV1106](../../boards/luckfox/pico-ultra-w/flash.md)** 核对 Ultra W eMMC、原厂 Buildroot 250607、720×720 触摸屏、MIS5001、ADB 调试连接和系统根证书。备份后在 Windows 解压，联网执行 `.\install.cmd check`，检查通过再安装。已有小钛的设备用同版本完整更新 `.tar`，不能使用首装 ZIP 或内部 `app.tar`。

## 本地固件产物

验收件放 `output/validation/<发行版本>-candidate/<board-id>/`，日志放 `.local/`。保留同次原生工程输出、分区表、构建收据、清单、符号和验证记录。把 ELF、MAP 和未剥离符号限制在内部归档中，检查附件及日志不含凭据、设备身份或本机路径。

[传统打包器](../../tools/package_validation_firmware.py)默认按产品版本归档，旧目录移至 `.local/firmware-history/`。指定 `--output` 时传入候选目录下的板卡子目录，自行保存历史。完整包支持范围和共享 ESP 收据限制见[编译与打包](../../CONTRIBUTING.md#编译与打包)。

把核验过的文件逐字节复制到候选目录的 `public/`，仅更改公开名称。保留原文件并比对摘要。内部验证 ZIP、单独的在线升级（OTA）包、调试符号均不作为公开附件。

## 发布门槛与流程

### 方案 A 验包

在授权的干净环境按目标逐板构建。当前由发布者汇总验证，单个持续集成任务通过不能证明全套附件齐备。以下各项都要留下证据。任何一板漏包、构建失败、依赖缺失、身份或校验不符，都停止发布。修复后重跑，不借用旧产物。

1. **核身份。** 从产物核对运行期版本和构建号。扫描所有交付件、解包内容、生成头、ELF、MAP 和取证文件，`3.0.0-dev` 必须零命中。逐件确认签名状态和适用系统，无签名的包不得标为已签名。
2. **核七款 ESP。** 比对应用描述符、目标芯片、版本与 ELF 摘要。六个整片按本次 `flasher_args.json` 逐段核地址、原始字节、总长、`0xFF` 填充、分区表 MD5 和适用的 OTA 初值与校验和。4.3C 另核 `0x10000` 升级器内嵌的本次 C6 固件。
3. **核 Mosaico 双件。** 用 `tools/firmware/app_only_flash.py` 核对应用写入计划。用 `python3 tools/firmware/irisfw_package.py --read <文件.irisfw>` 回读，核对分区表扇区、应用偏移、容量、组件摘要及与独立应用的一致性。
4. **核两款 BK。** 反汇编核对运行期身份，校验每个 CRC16 块，将双核载荷与同次 CP、AP 构建逐字节比对。核对分区边界和 AP 上限 2,621,440 字节。公开文件与原厂 `all-app.bin` 摘要相同。
5. **核 RV1106。** 解开 USB ZIP 和内层包，核对安装清单、文件摘要、ARMv7 EABI5 硬浮点架构与运行期版本。确认首装脚本及依赖齐备。
6. **核全集。** 按上表逐一清点名称和字节数，排除缺件、重复和额外附件。生成 SHA-256 清单，再从 `public/` 复验全部 11 件。rc.5 仅示范命名格式，请换成待验版本的清单，以下命令应逐件返回 `OK`。

```bash
shasum -a 256 -c v3.0.0-rc.5_SHA256SUMS.txt
```

### 发布与回读

使用[双语模板](../../.github/release_notes_template.md)及[发布说明规则](../../CONTRIBUTING.md#发布说明模板)，逐板列实物图、中英文型号、变体、准确附件链接、写入方式、风险和验证范围。基线须为同板同变体。已有内部验证包可用 `python3 tools/release_firmware.py --package <ZIP> --notes-file <说明>`，ESP 完整包另加 `--merged <BIN>`。

`notes_validated: true` 只说明结构检查通过。旧工具生成的板级 tag 和标题不能用于公开命名。十板验包与双语内容仍由发布者逐项确认。

- 主机和构建通过、尚未完成硬件在环测试（HIL）时，保留 `BUILD_VERIFIED_HIL_PENDING`。只建草稿或标为 Pre-release，不设 Latest，不更新正式索引。
- 每块板、每个变体按准确文件哈希记录实测。正式发布只收录通过验收且身份符合正式版要求的产物。重新编译或修改内嵌版本必须重验，不能把候选改名冒充正式版。
- 发布后回读 tag 指向、同名标题、渠道、发布时间、双语正文和附件全集。核对每项 `uploaded`、字节数及 `digest` 中的 `sha256:<值>`。摘要未生成时等待再查，不一致时停止切换。切换正式入口前实际下载并复算摘要。

## 正式发布与索引同步

[正式索引校验器](../../tools/firmware/download_index.py)仅接受已登记发布板的正式 `vX.Y.Z` 整片 BIN（`merged` 或 `all-app`）。它按板卡和变体比较数字版本，保留较新的正式入口和历史记录。旧 M5 的 `_ili9342c` 后缀继续保留。十板候选和校验清单不能直接送入此流程。

1. 发布者在最新 `main` 检出核对附注 tag 的提交可从 `origin/main` 到达。使用获授权的 Git、`gh` 与 `curl`。草稿双语说明中逐项列下载链接、`X.Y.Z+build.N` 身份、字节数和 SHA-256。
2. [发布事件工作流](../../.github/workflows/release-download-index.yml)从 `main` 检出并核实正式状态。符合条件时准备 `docs/download-index-vX.Y.Z` 分支，发布者从摘要链接开索引 PR。向 `main` 提交时必须补齐 `release` 标签。
3. 仅在获准发布正式草稿时使用 `python3 tools/release_firmware.py --publish-draft vX.Y.Z`。已发布后用 `--sync-download-index vX.Y.Z` 同步，`--check-download-index vX.Y.Z` 只核验。发布事件本身不能证明正式资格。
4. 审查中英文索引、公开附件和板级记录，合并后复核跳转与摘要。未被索引器支持的格式需先补齐兼容性验证，保留现有正式链接。

## 平台 OTA 文件

OTA 平台另取 ESP 应用 BIN 或 BK7258 原厂双核压缩包。按适用平台用 `<board-id>-<version>+build.<N>-ota.bin`，字节数与 SHA-256 取自验证清单。先核对[升级协议和适用范围](../../CONTRIBUTING.md#ota-检查响应)。

## 历史归档

以下日期对应源码。补录 tag 要说明补录时间和含义，不倒签。旧板级 Release 链接已经失效，复现时按原始构建提交与哈希核对。

| tag | 源码日期 | 提交 | 含义 |
|---|---|---|---|
| `v1.0.0` | 2026-11-06 | `01841cb8d0dee54e1d302e3b8ee92e66905a7903` | 五板功能与声音识别整合，补录的历史源码里程碑 |
| `v1.1.0` | 2026-11-11 | `0540ad0fe9c6166625220147ba8d0d822c5c1b77` | 五板媒体缓冲与四观看端对讲策略统一，补录的历史源码里程碑 |
| `v1.2.0-beta.1` | 2026-11-21 | `1e9f0811f251c8d9fdab7b910ba2c74bc7596ec1` | PLC/FEC、SDK、串口恢复与生命周期修复 |
| `v1.2.0-beta.2` | 2026-11-23 | `4dc2f93d278d0fcb39be9bc7f7bbfe651f000a55` | 五板重新构建，TiRTC 2.6.3，待实板验收 |
| `v1.2.0-beta.3` | 2026-11-23 | `6b6a9d607f1f2bb181298ac32f068e011261bff6` | AI 短包与并发接收修复，统一维护串口，待实板验收 |
| `v1.2.0` | 2026-11-23 | `3db47969be8bd17bce5068a10fc4bbd65d51505f` | 正式发行，AI 对讲词间停顿还原与播放缓冲调整，五板同源 |

前两个版本保留原始镜像身份。M5 只归档 ILI9342C，`v1.1.0` 复用 build.48，立创 S3 build.68 有已知问题，该版保持预发布。三次 `v1.2.0-beta.N` 保留源码标签。下表记录 beta.1 当时复用的身份，beta.2 起五板基础版本为 `1.2.0`，旧构建计数按板独立递增。

| 板卡 / 变体 | 复用的内嵌固件身份 |
|---|---|
| 立创 BK7258 | `1.0.2+build.99` |
| 觅感 BK7258 | `1.0.3+build.49` |
| 立创 ESP32-S3 | `1.1.0+build.82` |
| 微雪 ESP32-P4 | `1.1.0+build.48` |
| M5 ILI9342C | `1.1.0+build.91` |
