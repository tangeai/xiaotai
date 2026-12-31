<!--
Copy this bilingual template for each unified release. Fill every {{placeholder}}.
Follow docs/development/release-policy.md for public names and the board download map.
Within each section, distinguish changes and validation for every board/variant.
Follow CONTRIBUTING.md: review actual changes since a stated baseline, limit claims
 to this board/variant, and keep Chinese and English facts identical.
Use “无 / None” for an empty change category. Do not copy examples as facts.
This file is a project convention, not an automatically applied GitHub feature.
-->

[中文](#中文) · [English](#english)

## 中文

### 版本概览

{{一句话说明本次版本的主要变化和适用用户。}}

| 项目 | 内容 |
| --- | --- |
| 开发板 / 变体 | {{完整板名、board ID、硬件/屏幕变体}} |
| 版本 / 类型 | {{统一发行版本}} · {{正式发布 / pre-release}} |
| 比较基线 | {{同板同变体的上一版本或明确的源码提交；缺失时如实说明}} |

| 开发板（中文） | Board (English) | 开发板实物图 | 格式与用途 | 下载链接 | 内嵌固件身份 |
| --- | --- | --- | --- | --- | --- |
| {{中文型号与变体}} | {{English model and variant}} | {{主页对应开发板图片}} | {{整片 BIN、应用 BIN、BK 原厂 BIN、IrisFW 或 Linux USB 首装包（ZIP）}} | {{准确附件名和直达链接}} | {{内嵌身份，使用反引号包裹的 X.Y.Z+build.N}} |

### 新增

- {{新能力、适用场景及用户现在能做什么；没有则写“无”。}}

### 调整

- {{原有行为如何变化、调整后的行为及升级影响；没有则写“无”。}}

### 修复

- {{触发条件 → 原来的问题 → 本版处理结果；没有则写“无”。}}

### 已知问题与遗留事项

- {{仍未解决的问题、受影响场景、可用规避方法和后续验证要求；无新增问题也要保留仍适用的旧问题。}}

### 验证情况

- 自动化：{{实际执行的构建、测试及结果；不将编译通过视为功能验收。}}
- 实板：{{精确镜像、板卡/变体、测试来源、场景和结果；用户反馈与自动化/HIL 测量分开。}}
- 待验证：{{未覆盖的场景、弱网/AEC/长时间运行等；没有证据不能填“通过”。}}

| 发布附件 | 字节数 | SHA-256 |
| --- | ---: | --- |
| `{{准确附件名}}` | {{实际字节数}} | `{{实际 SHA-256}}` |

### 下载与升级

- 附件：{{按板卡和变体逐件列出附件名与 SHA-256。同板多种格式分行列出，说明如何选择。}}
- 升级影响：{{写入工具与范围、适用地址或首装步骤、配置保留、分区与硬件兼容性、风险和迁移步骤。}}
- 来源：{{源码提交与验证记录链接；如实区分原始构建身份和打包提交。}}

## English

### Overview

{{One sentence describing the main change and intended users.}}

| Item | Details |
| --- | --- |
| Board / variant | {{Full board name, board ID, hardware/display variant}} |
| Version / channel | {{Unified distribution version}} · {{Stable / pre-release}} |
| Comparison baseline | {{Previous version for the same board/variant or explicit source commit; disclose if unavailable}} |

| 开发板（中文） | Board (English) | Board photo | Format and use | Download link | Embedded firmware identity |
| --- | --- | --- | --- | --- | --- |
| {{中文型号与变体}} | {{English model and variant}} | {{Matching board image from the homepage}} | {{Full-flash BIN, application BIN, BK vendor BIN, IrisFW, or Linux USB installer ZIP for first installation}} | {{Exact asset filename and direct link}} | {{Embedded identity as X.Y.Z+build.N in backticks}} |

### Added

- {{New capability, applicable use case, and what users can now do; write “None” if empty.}}

### Changed

- {{Previous behavior, new behavior, and upgrade impact; write “None” if empty.}}

### Fixed

- {{Trigger → previous failure → behavior in this version; write “None” if empty.}}

### Known issues and outstanding work

- {{Unresolved issue, affected scenario, available workaround, and remaining validation; retain applicable earlier issues.}}

### Validation

- Automated: {{Builds and tests actually run, with results; compilation alone is not feature acceptance.}}
- Hardware: {{Exact image, board/variant, evidence source, scenarios, and results; distinguish user feedback from measured HIL.}}
- Pending: {{Unverified scenarios, weak-network/AEC/long-run checks; never claim success without evidence.}}

| Release asset | Bytes | SHA-256 |
| --- | ---: | --- |
| `{{Exact asset filename}}` | {{Actual byte count}} | `{{Actual SHA-256}}` |

### Downloads and upgrade

- Assets: {{List filenames and SHA-256 for each board and variant. Give each format its own row and explain how to choose.}}
- Upgrade impact: {{Tool, write scope, applicable address or first-install steps, configuration retention, partition and hardware compatibility, risks and migration steps.}}
- Provenance: {{Source commit and validation-record link; distinguish original build identity from the packaging commit.}}
