# 参与小钛开发

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](CONTRIBUTING.md) · [English](CONTRIBUTING.en.md)

修复小钛 3.0 的问题，从 `3.0` 开始。增加功能、芯片或驱动，从 `3.1` 开始。先在议题中写清使用场景、复现步骤或预期效果，再选择目标分支和验证方式。

## 准备环境

### 分支、PR 与发布流程

`main` 是默认分支，由维护者从 `3.0` 同步稳定发布线。下载固件请查[各板正式索引](docs/downloads.md)。默认分支、源码中的 `VERSION` 和设备可以安装的版本分别核对。

| 任务 | 从哪条线分支，向哪里提拉取请求（PR） | 要求 |
|---|---|---|
| 修复 3.0 缺陷、必要的测试与文档纠错 | `3.0` → `3.0` | 唯一版本标签 `3.0` |
| 新功能、新板适配、新芯片、新驱动 | `3.1` → `3.1` | 唯一版本标签 `3.1` |
| 2.1 紧急修复 | `2.1` → `2.1` | 先确认上游维护分支可用。缺失时由维护者确认基线。必要时另提移植修复 |
| 维护者发版同步 | `3.0` → `main` | 仅发版 PR，必须带 `release` |

**版本标签是提交与合并前的硬性检查。** 3.x 议题和 PR 必须各有且只有一个与目标线一致的版本标签。缺失、同时标 `3.0` 和 `3.1`、或与目标不符时先纠正。`documentation`、`interface-change` 等用途标签可叠加，不能替代版本标签。无打标权限请维护者处理。

[主分支检查](.github/workflows/reject-main-pr.yml)核对 `release` 标签。贡献者和评审人仍须核对工作内容、版本标签和目标分支。不要从 `main` 开日常开发分支，不建 `develop`，不直接推送长期分支。

以下示例用于修复 3.0 文档。先检查工作区、已有议题和开放 PR，保留本地工作。每个议题从最新目标线创建一个短分支，按用途命名为 `fix/`、`feat/`、`docs/` 或 `chore/`。

```bash
git status --short --branch
git fetch origin 3.0
git switch -c docs/board-guide origin/3.0
```

新功能改用 `git fetch origin 3.1` 和 `git switch -c feat/new-device origin/3.1`。外部贡献者先 Fork，将上游配置为 `upstream`，从 `upstream/<目标分支>` 分出，推到自己的 Fork，再向上游同名目标提交。

### GitHub 设置与验收

维护者核实长期分支的 PR、必需检查、讨论解决、线性历史和禁止强推、删除等保护。检查名称以该目标线的实际工作流为准。Actions 默认只读，写权限按任务授予。用小型 PR 核实失败会阻止合并、通过后可合并及短分支清理行为。

### 工具链与构建

从[板卡目录](docs/boards/README.md)核对型号、印刷电路板（PCB）版次、变体、软件开发工具包（SDK）和编译器。ESP-IDF、Beken 和 Linux 保留各自的原生工程。以下在仓库根目录预演立创实战派 S3 的 3.0 构建。

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --board lckfb-szpi-esp32s3 --dry-run
```

核对板卡 ID、产品和实际命令。缺 TiRTC 时按[组件清单](net/rtc/sources.json)取官方包并校验，不能用缺少通话能力的构建验收通话。ESP-IDF 依板卡指南激活环境并用 `idf.py --version` 核实版本。去掉 `--dry-run` 执行完整构建。

### 约束规则索引

| 要检查什么 | 依据 | 验证入口 |
|---|---|---|
| 协作、层级、受保护路径 | [AGENTS.md](AGENTS.md)、[协作规范](docs/collaboration.md)、[架构](ARCHITECTURE.md#目录导览)、[所有者](.github/CODEOWNERS) | `tools/check_pr_ready.py`、`tools/check_3_0_boundaries.py` |
| 板卡身份、SDK、分区、工具链 | `boards/<vendor>/<board>/board.json`、板卡指南、依赖清单和原生脚本 | `tools/build.py --validate`、目标构建与实测 |
| 产品、交互和媒体 | [产品需求](docs/product/PRODUCT_REQUIREMENTS.md)、[交互](docs/product/PRODUCT_INTERACTION_PROFILES.md)、[媒体合同](docs/product/MEDIA_CONTRACT.md) | 业务接口、跨板回放 |
| 测试与覆盖率 | [测试说明](tests/README.md) | `bash tools/check.sh`、硬件在环测试（HIL） |
| 文档和翻译 | [文档要求](#文档要求) | `test_repository_layout.py`、人工对照 |
| 版本、打包和交付 | [发布政策](docs/development/release-policy.md) | 打包回归、逐件校验、远端回读 |
| 授权与来源 | [授权说明](docs/licensing.md)、[第三方清单](THIRD_PARTY.md) | `dco`、`third-party` |

### 统一检查约定

未指定范围的“检查”覆盖索引全部类别。指定范围时检查该范围和受影响的依赖。先读适用的 `AGENTS.md`，运行完整检查，人工核对双语导航、硬件证据、发布范围和许可。逐类报告通过、发现问题、待验证或不适用，并附命令、文件或记录。

检查本身不授权烧录、推送、发布或删除资料。先列问题、影响和建议，写明未做的构建、实板步骤和远端核对。

## 选择正确的开发方式

一个 PR 解决一个问题。先用[七层架构](ARCHITECTURE.md)判断归属，再看是否要改公开契约。

```mermaid
flowchart TB
    Q{"改跨层契约或受保护路径？"} -->|是| C["独立 PR，代码所有者审批"]
    C -->|契约合入后再做实现| T{"改动落在哪里？"}
    Q -->|否| T
    T -->|产品策略或交互| U["products / app"]
    T -->|业务或媒体| B["core/live / core/media"]
    T -->|云协议与传输| N["net"]
    T -->|板卡或器件| H["boards / hal"]
    T -->|芯片或启动| P["port / firmware"]
    U & B & N & H & P --> V["按影响范围补测试与文档"]
```

跨层公开头、清单结构、依赖规则及受保护路径单独提 PR，标 `interface-change`，由[代码所有者](.github/CODEOWNERS)批准。说明提出方、提供方、输入输出、错误码、线程、频率和验收标准，必要时附[架构决策记录](docs/adr/README.md)。契约合入后再提实现。

### 新增开发板

1. 收集官方型号、PCB 版次、正反面照片、原理图、器件、引脚、供电时序、内存、分区和烧录工具。未知项标明 `unknown`，用探针或实测确认。
2. 在 `boards/<vendor>/<board>/board.json` 登记永久 ID。用官方型号的小写连字符形式，只有引脚不兼容的版次经确认才加后缀。已有 ID 和原生工程名变更按迁移处理。
3. 在硬件信息记录（Hardware IR）或探测报告中保存来源与证据等级。清单只写硬件事实。复用逻辑外设与驱动，产品由构建时另选。
4. 补板卡指南和目录，验证清单、主机测试、目标构建与实板。交付记录包含版次、提交、SDK、TiRTC 版本和固件 SHA-256。

### 新增芯片平台

先读[移植指南](docs/framework/porting-new-chip.md)。锁定 SDK、工具链、链接脚本、启动方式、分区及应用二进制接口（ABI）。在 `port/` 实现可选能力，在 `firmware/` 建立最小原生工程。

先验证启动、串口、内存和网络，再接入首板、能力上报、媒体与会话。登记构建矩阵，补契约测试，验证崩溃地址解析、弱网恢复和实板业务。第二块板复用时再核对驱动抽象。

## 手工开发与 AI 协作

人和 AI 都从同一份证据开始。先读根目录和目标目录的 `AGENTS.md`，再选[对应指南](docs/skills/Skill清单与推荐指南总览.md)。提供板卡 ID、版本、资料来源、最小复现、脱敏日志、允许的串口与烧录操作、必须保留的分区和数据。

先用最小探针验证假设，沿事件和数据流找出第一处偏差。记录媒体方向、流编号、编码、采样率、帧数、返回码和会话代次。禁止通过放宽门槛或修改规则掩盖失败。AI 生成的改动也需独立评审。

## 产品与媒体变更

- [产品清单](products/)只选策略。每个字段都要有消费点和可验证效果。缺省或零值不擅自启用敏感能力。界面映射输入、读取快照，业务状态归 `core/`。
- 改按键、语音或用户流程前核对[交互规范](docs/product/PRODUCT_INTERACTION_PROFILES.md)和[旧版适配器](product/interaction/README.md)。[房间分配刷新](docs/product/PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新)只由消息通知（MQTT）和用户明确进入触发。小钛默认待机主键双击发起语音呼叫。
- 改编解码、流编号、分辨率、帧率、码率或声学回声消除（AEC）时，同步[媒体合同](docs/product/MEDIA_CONTRACT.md)、能力上报和测试。先查[易错点](docs/development/pitfalls.md)。

### 共享实现与跨板回归

按[跨板策略](docs/product/MEDIA_CONTRACT.md#跨板策略一致性)复用业务策略，板级只覆盖资源预算。每个适配器加入 `tools/tests/test_media_queue_policy.py` 的同组回放。新抖动缓冲或丢包隐藏先独立实现，通过主机回归和实板对照后再切换。

列出所有链接共享实现的目标。修改 BK7258 共用驱动或 SDK 补丁时，立创和觅感两板分别编译与实测。改铃声交接还要测 AI、H5、设备呼叫和房间按住发言。迁移与修复分开提交。

### 固件日志分级

`INFO` 记录启动和状态变化，`ERROR` 写阻断步骤与错误码，`WARN` 记录可恢复异常与降级，`DEBUG` 保留耗时和队列统计。连续失败先报首次，再限频计数。

### 工具目录

[工具索引](tools/README.md)列出构建与打包入口。通用实现放 `tools/firmware/`，可复用诊断放 `tools/diagnostics/`，回归放 `tools/tests/`。一次性脚本、日志与抓包只放 `.local/diagnostics/`。

### 固件版本与发布

以[统一发布政策](docs/development/release-policy.md)为准。文档修改不单独升级固件。区分发行 tag、构建所用 `VERSION`、设备运行期版本和构建号。记录实际产物身份，不能从文件名推断。

#### 编译与打包

`tools/build.py` 是跨平台构建入口。一次编译选一块板和一个变体，`--release` 选择配置。打包沿用同一产品、变体、输出和配置，不增加构建号。按[本地产物规则](docs/development/release-policy.md#本地固件产物)交付。

传统完整烧录包的打包脚本目前只支持 `lckfb-esp32s3`、`lckfb-bk7258`、`mgkfb-bk7258`。显式指定 `--board`。两块 BK 的发布构建加 `--beken-build-profile release` 打包。

完整烧录包和应用验证包各有用途。省略 `--board` 会使预检失败。按构建选项保留原生文件、配置和身份，缺件时重新编译。

3.0 共享 ESP 的[单板验证 ZIP](firmware/esp-idf/common/chips/README.md#单板构建与验证包)要求干净的同一提交、正式格式 `3.x.y`、正构建号和有效收据。用 `--build-dir` 指向同次构建的 `build/`。它只含应用和符号等文件，禁止从 `0x0` 写入。

S31 另走应用与 IrisFW。十板候选发布按[分平台附件表](docs/development/release-policy.md#下载文件)验包，RV1106 的 USB ZIP 只供首装。

#### 发布说明模板

按[双语模板](.github/release_notes_template.md)先中文后英文，依次写版本概览、新增、调整、修复、已知问题与遗留事项、验证情况、下载与升级。空项写“无 / None”。逐板按同变体明确基线核对触发条件、前后行为、升级影响、已知风险与验收范围。

保留实际图片、下载链接、内嵌身份、字节数和摘要。删除占位符，逐项核对翻译。工具检查结构，发布者核实内容。候选版只发预发布，不设 Latest，不替换正式索引。

#### OTA 检查响应

以下为在线升级（OTA）的版本边界。

##### 3.0 双槽主固件

共享工程默认关闭在线升级。首批支持立创·实战派 S3 和微雪 P4 4.3C 的双槽触摸配置。
用 `tools/build_3_0.py --cloud-ota` 显式选用，指定仓外空目录 `--out`，通过环境变量
`XIAOTAI_OTA_DEVICE_ORIGIN` 提供获准的 HTTPS 查询源（只含协议、主机和可选端口）。
不要提交地址或暂存目录。仅非发行验证件可用 `--ota-validation VERSION BUILD`。
发行构建只读仓库根的 `VERSION`。本机和候选都必须是三段式 `3.0.x`，构建号为正整数。

查询成功时，HTTP 状态为 200，业务码为 `200`（也兼容 `0`）。按 `data.has_update` 区分两种情况。

- `false` 时，接受仅含该字段的 `data`，也接受不矛盾的扩展字段。若返回
  `board_model`、`chip_model`、`firmware_family` 中的任一项，该项必须是与请求一致的字符串。
  类型错误、值不符，或同时提供非空下载地址、非零镜像长度等候选信息，均判为数据不符。
- `true` 时，上述三个字段必须全部返回且逐项匹配，不用本机值补缺。还须提供更新的
  `firmware_version` 和 `build_number` 组合（先比版本，同版本再比构建号）、HTTPS
  `url`、不超过实际备用槽容量的正数 `size`（字节）和完整的 `sha256`。

用户在本机「设置 → 关于 / 升级」手动检查并明确确认当前候选，设备等会话收尾后才安装。
查询和下载都验证 HTTPS 证书、拒绝重定向。下载不携带设备认证头。下载时可取消，
校验与提交时不可取消。实收长度、整包 SHA-256 和写入回读均通过才切换启动槽。
等待重启或试运行不代表升级成功。此流程不开放 2.x 在线跨系列升级。

##### 2.x 固件

服务端以 HTTP 200 和业务码 `200` 返回检查结果。`data.has_update` 为 `false` 时，
`data` 只包含该字段。下例展示有可用更新时的响应。

```json
{
  "code": 200,
  "msg": "ok",
  "data": {
    "has_update": true,
    "release_id": "0de87b52-b793-42d0-a03b-807b340a9b07",
    "firmware_version": "2.0.0",
    "build_number": 120,
    "url": "https://example.com/device-ota.bin",
    "size": 1048576,
    "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "signature": "",
    "force": false,
    "changelog": "修复设备重连"
  }
}
```

固件使用目标版本、构建号、下载地址、长度和 SHA-256。先比较三段版本，版本相同时比较
整数构建号。固件暂未接入升级状态上报和签名验证，升级仍按空闲策略安装。

平台向 `device/sn_{device_id}/cmd` 发送 `{"type":"ota_check"}` 后，MQTT 传输层
确认收到命令。固件等到设备在线、已绑定且空闲后执行检查。该通知独立于上线或重连的
6 小时检查间隔。命令可用性以该固件的串口帮助为准。

## 测试要求

行为变更和缺陷修复采用测试驱动开发。通过受影响的公开接口先复现失败，再改实现，确认同一用例通过，登记到 `tools/check.sh`。纯文档或行为不变的机械重构说明已有测试覆盖。板卡、布局或构建分发变化另跑以下检查。

```bash
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
```

| 验证状态 | 附什么证据 |
|---|---|
| 主机或 CI 已验证 | 本地命令和退出码，或持续集成（CI）记录 |
| 已编译 | 目标板、变体、版本、完整构建记录与产物 |
| 已实板验证 | 具体硬件、固件哈希、步骤和实测结果 |
| 待实板验证 | 已完成的主机检查或构建及未执行的实板步骤 |

## 文档要求

先写谁在哪台设备上做什么，给出输入、成功信号和失败恢复方式。每段围绕一件事，中英文普通段落均不超过 320 字符。缩写首次出现时解释。首页说明用途、选板、下载与首用，具体参数放板页。

每板指南依次包含烧录、首次使用、规格、音视频参数、环境与依赖、原理图与硬件资料、开发、编译、测试、排查、验证状态与已知限制。硬件资料链接官方来源。工具链和参考副本留在 `.tools/`、`.references/`，不得成为隐式依赖。

### 对外文档与翻译范围

维护根 `README.md` 和下表中文源文件的英文版。清单表示维护范围。其他已有双语页也同步更新。

| 类别 | 中文源文档 |
|---|---|
| 项目架构 | `ARCHITECTURE.md` |
| 贡献指南 | `CONTRIBUTING.md` |
| 第三方说明 | `THIRD_PARTY.md` |
| 授权与代码来源 | `docs/licensing.md` |
| 文档总入口 | `docs/README.md` |
| 固件下载 | `docs/downloads.md` |
| 版本迁移 | `docs/migration/2.x-to-3.0.md` |
| 常用术语 | `docs/glossary.md` |
| 开发板总览 | `docs/boards/README.md` |
| 立创 ESP32-S3 | `docs/boards/lckfb-esp32s3/README.md` |
| 立创 BK7258 | `docs/boards/lckfb-bk7258/README.md` |
| 微雪 ESP32-P4 | `docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md` |
| M5Stack CoreS3-Lite | `docs/boards/m5stack-cores3-lite/README.md` |
| 觅感 BK7258 | `docs/boards/mgkfb-bk7258/README.md` |
| ESP32 与 BK7258 串口命令 | `docs/development/SERIAL_COMMANDS.md` |
| BK7258 Opus 丢包补偿实践 | `docs/development/bk-opus-plc.md` |
| 开发注意事项 | `docs/development/pitfalls.md` |
| 统一发行规则 | `docs/development/release-policy.md` |
| 测试指南 | `tests/README.md` |

### 翻译与同步检查

先核实中文，再更新同目录 `<文件名>.en.md`，双向链接。逐一核对章节、锚点、命令、协议、型号、版本、地址、参数、哈希、限制和证据等级。英文优先链接英文页，未译资料保留原址并标语种。`pitfalls.md` 只译长期经验，测试指南只译流程。

### 内部资料与保留方式

`docs/product/` 供开发契约引用，不列入公开操作导航。内部实验、回归流水和第三方原文不批量翻译。临时报告放 `.local/` 或 `tests/.local/`。保留历史验证、硬件来源、固件哈希、设计依据和许可，标明适用版本。移动已有资料前核对引用与依赖。

## 提交前检查

提 PR 和每次追加修改后，先同步并自查。以下以 3.0 为例，其他开发线换成实际基线。合并前变基到最新目标分支并重跑检查。

```bash
git fetch origin 3.0
python3 tools/check_pr_ready.py --base origin/3.0
bash tools/check.sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
```

按范围补跑 `python3 tools/check_port_contract.py`、`python3 tools/generate_3_0_config.py --all --check`、`python3 tools/run_3_0_host_tests.py`。逐项处理失败、警告和跳过，核对差异、产物、隐私数据和第三方来源。

### 授权与签名

自有代码和文档采用 [MIT](LICENSE)。新增库、字体、模型或媒体要登记许可与来源。每笔提交用 `git commit -s` 签署开发者原创声明（DCO），确认 `Signed-off-by` 与作者一致。正文用 `Refs #<议题号>` 关联需求，避免提前关闭多 PR 议题。

按[PR 模板](.github/pull_request_template.md)填写目标、归层、接口影响、证据及未验证项，推送短分支。解决评审意见，在最新提交确认必需检查。普通目录由团队互审，受保护路径由所有者审批，负责人执行 Squash 合并。

合并后核对目标分支实际提交，重跑完整检查及相关构建和实板步骤。清理短分支前确认已合并的分支头或可达性，保留额外提交和工作区修改。
