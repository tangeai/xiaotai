# 统一发行版本与 BIN 发布规则

[中文](release-policy.md) · [English](release-policy.en.md)

从本次整理起，一个发行版本对应一个 GitHub Release，每个可烧录板卡/变体提供一个完整 BIN。
不上传固件 ZIP，用户下载后直接烧录。版本号放在文件名最前面，校验值和烧录说明写在发布页。
Release 标题与 tag 完全一致，例如 `v1.2.0-beta.1`；板卡数量、型号及中英文说明放在正文。
GitHub 自动生成的 Source code 压缩包不是固件，也不受固件附件规则控制。

## 时间线与版本

以下是按源码时间线整理的统一发行里程碑，不修改原有板卡版本历史。
下表记录当时的统一版本 tag，现行固件见各板下载索引。按板卡命名的旧 Release 已从 GitHub 删除，旧附件地址失效。
新增 tag 使用带说明的 annotated tag，说明补录时间和含义。
不得将 tag 创建时间伪装成历史发布时间。

| tag | 源码日期 | 提交 | 含义 |
|---|---|---|---|
| `v1.0.0` | 2026-11-06 | `01841cb8d0dee54e1d302e3b8ee92e66905a7903` | 五板功能与声音识别整合；补录的历史源码里程碑 |
| `v1.1.0` | 2026-11-11 | `0540ad0fe9c6166625220147ba8d0d822c5c1b77` | 五板媒体缓冲与四观看端对讲策略统一；补录的历史源码里程碑 |
| `v1.2.0-beta.1` | 2026-11-21 | `1e9f0811f251c8d9fdab7b910ba2c74bc7596ec1` | PLC/FEC、SDK、串口恢复与生命周期修复 |
| `v1.2.0-beta.2` | 2026-11-23 | `4dc2f93d278d0fcb39be9bc7f7bbfe651f000a55` | 五板重新构建，TiRTC 2.6.3，待实板验收 |
| `v1.2.0-beta.3` | 2026-11-23 | `6b6a9d607f1f2bb181298ac32f068e011261bff6` | AI 短包与并发接收修复，统一维护串口，待实板验收 |
| `v1.2.0` | 2026-11-23 | `3db47969be8bd17bce5068a10fc4bbd65d51505f` | 正式发行：AI 对讲词间停顿还原与播放缓冲调整，五板同源 |

`v1.0.0` 和 `v1.1.0` 按时间线补录源码 tag，并归档当时真实的完整 BIN。各板保持原始
内嵌版本、构建源码和哈希，不宣称历史 BIN 全部由统一 tag 编译。M5 只归档 ILI9342C，
`v1.1.0` 复用其较早的 build.48；立创 S3 build.68 仍有已知问题，因此 v1.1.0 保留 pre-release。

按板卡命名的旧 Release 已删除，附件地址失效。下载页用统一版本归档代替这些入口。

复现历史源码使用发布说明中的提交 SHA。现有版本 tag 不移动、不覆盖。一次性清理旧板卡 Release 不构成日后随意删除 tag 的授权。后续兼容修复用 `1.2.1`，兼容功能用
`1.3.0`，不兼容变更用 `2.0.0`；构建次数不决定 minor 版本。

## 发行身份与固件身份

历史候选 `1.2.0-beta.1` 的统一版本标签与复用的固件内嵌版本分别记录。
复用已验证构建时必须保留原始身份，不得声称设备会显示 `1.2.0`。

| 板卡 / 变体 | 复用的内嵌固件身份 |
|---|---|
| 立创 BK7258 | `1.0.2+build.99` |
| 觅感 BK7258 | `1.0.3+build.49` |
| 立创 ESP32-S3 | `1.1.0+build.82` |
| 微雪 ESP32-P4 | `1.1.0+build.48` |
| M5 ILI9342C | `1.1.0+build.91` |

发布说明记录发行版本、渠道、board ID、变体、内嵌版本、构建号、原始构建提交、整合提交及
下载 BIN 的 SHA-256。原始构建提交不同于发布 tag 时，要提供源码等价核对证据，不能混称。
从 beta.2 起，五板基础产品版本统一为 `1.2.0`。
各板构建号继续独立递增，失败和重试也消耗编号。

## 下载文件

附件格式：`v<发行版本>_<board-id>[_<variant>]_<镜像类型>.bin`，默认且唯一变体可省略后缀。
发布说明顶部及下载页必须逐行列出开发板中文名、英文名、主页对应实物图与完整 BIN 下载链接（不单列屏幕列）。
镜像类型固定为 ESP 的 `merged` 或 BK 的 `all-app`，必须出现在文件名中。
当前五板五份完整镜像的文件如下；版本与硬件身份都保留，避免下载后混淆。

```text
v1.2.0-beta.1_lckfb-bk7258_all-app.bin
v1.2.0-beta.1_mgkfb-bk7258_all-app.bin
v1.2.0-beta.1_lckfb-esp32s3_merged.bin
v1.2.0-beta.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin
v1.2.0-beta.1_m5stack-cores3-lite_ili9342c_merged.bin
```

正式版的 `<发行版本>` 不带 `-beta.N`，例如 `v1.2.0_lckfb-esp32s3_merged.bin`；其余规则相同。

## 本地固件产物

原生编译在各板工程的 `build/` 生成镜像和中间文件，临时编译日志保存在仓库根目录的 `.local/`。

实板验收用的文件统一交付到 `output/validation/<发行版本>-candidate/`，每块板使用
`<board-id>/` 子目录。`tools/package_validation_firmware.py` 默认按固件产品版本归档，
例如 `output/validation/2.0.0-candidate/`。指定不同发行版本时，用 `--output`
传入对应的候选目录下的板卡子目录。

提交哈希和构建号记入交付清单。使用默认目录重新打包时，脚本先生成并校验新包，
再把原候选目录整体归档到 `.local/firmware-history/`，并将未重打包的板卡包保留在候选目录。
旧的五板汇总清单、完整镜像副本和整包随原候选目录归档。

显式指定 `--output` 时按调用者约定管理历史文件。需要重新交付全板汇总时，
用新候选目录中的板卡包生成汇总。校验后移除为打包临时创建的工作树。

验收通过的镜像字节可直接作为公开附件：

1. 内部验证 ZIP、OTA BIN 和原始名称的完整 BIN 留在各板子目录。
2. `public/` 子目录放五个公开名称的 BIN。它们是已校验 BIN 的逐字节副本，只更改文件名：
   ESP 取 `merge_esp_firmware.py` 的输出，BK 取验证包内的 `all-app.bin`。
3. `public/SHA256SUMS.txt` 逐行记录这五个文件；发布说明和验收记录引用同一份哈希。
4. 构建号、`BUILD_VERIFIED_HIL_PENDING` 状态和各板原始构建提交写入发布说明，
   不写入文件名。

ESP 下载完整 raw BIN，从本次原生 `flasher_args.json` 的实际地址合并，基址 `0x0`。
校验每段原始字节、地址、总长度及 `0xFF` 填充；不得遗漏 P4 的 OTA 初始化数据。
完整烧录覆盖间隙内 NVS，需重新配置 Wi-Fi 和绑定，不承诺保留配置或 OTA。

BK 下载官方 `all-app.bin` 的逐字节副本，仅更改外部文件名，核对 SHA-256 不变。
使用本板指南中的 BK 串口工具与参数，不使用 esptool，不把扩展名相同理解为格式相同。
按完整烧录准备重新配置；配置影响以原生分区和实际烧录操作为准。

维护者保留原生分文件、ELF、清单、校验值与测试证据，不上传为默认固件附件。
现有 `tools/release_firmware.py --package <ZIP> --notes-file <说明>` 继续用于内部校验；
ESP 加 `--merged <原始名称的完整 BIN>`。校验后复制为公开名称，逐字节比对，不增加构建号。
当前工具输出的旧 tag/标题只是旧格式元数据；公开发布按本页规则生成，不能直接照搬旧名称。

## 发布门槛与流程

从最新 `main` 建短期分支，经 PR、CI、审查和 Squash 合并，验证整合提交后发布。
不使用 `develop`，不创建日常 `release` 集成分支。配置 tag 规则同时保护 `refs/tags/v*`
与旧前缀 `refs/tags/*-v*`，禁止更新和删除。一次性迁移删除只临时放行准确旧 ref，
完成后恢复保护并回读验证；不能仅修改规则文档而不检查 GitHub 实际设置。

发布前按[双语模板](../../.github/release_notes_template.md)核对明确基线和逐板实际变化。
同一栏目可逐板列出；中文版与英文版的版本、哈希、已知问题和验证范围一致。
主机检查和原生构建通过但实板待测时，只发布 pre-release、不设 Latest，保留
`BUILD_VERIFIED_HIL_PENDING`。未成功构建的变体不能拿旧镜像冒充，缺席原因要说明。

发布后读取 GitHub 的 tag 指向、Release 标题、发布状态和附件元数据。逐项比对附件集合、文件名、
上传状态（`uploaded`）、字节数，以及 GitHub 提供的 `digest`（`sha256:<值>`）与本地发布清单。

在本地计算 BIN 的 SHA-256。摘要和字节数一致即可确认上传内容。GitHub 摘要尚未生成时标记为待核验并稍后重试。摘要或字节数不一致时先排查。
正式索引切换前还要实际下载公开 BIN 并核对摘要与字节数。

`v1.0.0` 为历史正式归档，`v1.1.0` 因已知问题保持 pre-release。`v1.2.0-beta.1`、
`v1.2.0-beta.2` 和 `v1.2.0-beta.3` 当前为仅源码标签。
当前正式版、历史发行及源码入口见[固件下载](../downloads.md)。历史发布及附件不覆盖。

实板验收绑定精确 BIN。通过后可复用同一 BIN 发布正式版本，外部改名不改变哈希；
若更改内嵌版本或重新编译，必须重新验证。正式版仅收录已验收的板卡/变体，不能借用其他变体结论。
测试中修复问题时发布 `beta.2` 等新候选，不覆盖 `beta.1`。

## 正式发布与索引同步

发布负责人在包含此工具的最新 `main` 检出中操作，使用已登录且能发布、推送普通分支和开 PR 的
`gh` 账号、可推送到同一 GitHub 仓库的 Git 凭据和可访问公开附件的 `curl`。保持现有构建与实板门禁。

先为已验证的主干提交推送 annotated tag，在 GitHub 建立正式草稿并上传已校验的公开 BIN。
双语概览逐板列出准确的公开 BIN 链接和来自构建产物的内嵌身份，例如 `2.1.5+build.308`。
双语正文还各提供一次同一文件的 SHA-256 校验记录。表格格式见[发布说明模板](../../.github/release_notes_template.md)。
草稿可以先用预期的公开 URL 填写 BIN 链接。

上传完成后，通过 GitHub 网页或 `gh release` 发布正式版。版本标签包含工作流后，
`release.published` 会启动 Prepare firmware download index，检验正式状态、标签、
双语构建身份，以及公开 BIN 的字节数、SHA-256 和内嵌身份。
工作流读取最新 `main`，把中英文变更推到普通分支 `docs/download-index-vX.Y.Z`。
在工作流摘要中打开 PR 链接，由发布者发起 PR，再按正常流程运行 `Host tests`、审查和 Squash 合并。

仓库现有设置限制 Actions 令牌创建 PR。工作流只为本次任务声明分支写入和 PR 读取权限。
发布者如已有授权，可用下面的命令发布草稿并在同一次操作中自动开 PR：

```bash
python3 tools/release_firmware.py --publish-draft vX.Y.Z
```

命令核对标签指向、正式状态、双语身份与附件清单，发布草稿后重新读取已发布记录，
并沿用同一套 BIN 校验和索引生成逻辑。每个板型和变体按数字版本比较，旧版回放可补历史记录。
较新的当前链接继续保留，索引随 PR 合并生效。

若主干前进或已有待合并的索引 PR，发布者运行 `--sync-download-index vX.Y.Z` 更新该 PR。
若发布事件到达时附件仍不可用，等待上传和摘要就绪后重跑工作流或使用相同命令。
`--check-download-index vX.Y.Z` 只核验已发布记录、公开 BIN 和本地索引。
旧标签尚无此工作流时，可通过发布者命令同步。

若要网页发布后自动创建 PR，还需一个可供自动化使用的 PR 写入身份，例如具备相应权限的
GitHub App 安装凭据。当前流程使用已登录的发布者创建 PR，保持现有主干保护。

GitHub 的 `release.published` 也包括由草稿发布的预发布版本，事件本身不能判定正式资格。使用 Actions 的 `GITHUB_TOKEN` 发布时，GitHub 不会触发此工作流。
本流程核对发布状态及 `published_at`，按板型和变体比较版本，不使用仓库级 `releases/latest`。

[GitHub 发布事件](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#release)
· [GitHub Actions 令牌触发规则](https://docs.github.com/en/actions/concepts/security/github_token#when-github_token-triggers-workflow-runs)

## 平台 OTA 文件

ESP 使用应用 BIN，BK7258 使用 SDK 生成的 CP 与 AP 压缩包。将 `<board-id>-<version>+build.<N>-ota.bin` 上传到 OTA 平台，字节数和 SHA-256 取自验证包清单。GitHub Release 附件沿用公开命名规则。
