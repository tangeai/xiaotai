<!-- SPDX-License-Identifier: MIT -->
# 授权与代码来源

[中文](licensing.md) · [English](licensing.en.md)

本文说明小钛仓库如何接受贡献、如何引入第三方代码，以及发现许可问题后如何处理。
第三方资产的现行登记见[第三方清单](../THIRD_PARTY.md)。

本文不构成法律意见。

## 项目许可

项目自有代码和文档采用 [MIT License](../LICENSE)。
向本仓库提交贡献，即表示你按 MIT 许可授权该贡献（inbound = outbound）。
第三方内容仍按其原始许可证处理，不因进入本仓库而改成 MIT。

新增加的自有源码和文档应带 `SPDX-License-Identifier: MIT`。
现有文件不要求批量补头。

## DCO 签名

本仓库使用 Developer Certificate of Origin 1.1（DCO），不使用 CLA。
原文见根目录 [`DCO`](../DCO) 文件，也可阅读 [developercertificate.org](https://developercertificate.org/)。

每个提交必须包含与作者姓名、邮箱一致的签名行：

```text
Signed-off-by: 姓名 <邮箱>
```

姓名和邮箱须真实、可联系。新提交使用：

```bash
git commit -s
```

漏签时对尚未推送或你有权改写的分支补签：

```bash
git rebase --signoff origin/3.0
```

[许可检查](../.github/workflows/license-checks.yml)对目标为 `3.0`、`3.1` 或 `2.1` 的 PR 运行 `dco` 和 `third-party`。默认发布线 `main` 不触发该工作流，另由[主分支检查](../.github/workflows/reject-main-pr.yml)核对 `release` 标签。所有分支均须遵守签名和来源要求。

合并提交（两个及以上父提交）不检查签名。
作者为 GitHub 且标题以 `Merge ` 开头的自动合并提交也不检查。
其余提交，包括网页编辑产生的普通提交，都必须带匹配的 `Signed-off-by`。

## 许可准入

直接允许：MIT、BSD-2-Clause、BSD-3-Clause、Apache-2.0、ISC、Zlib、BSL-1.0、Unlicense、CC0、IJG。
字体还可使用 OFL-1.1。

IJG（Independent JPEG Group License）属于宽松许可；采用 IJG 的组件以二进制分发时，
须在随附文档中保留其要求的致谢声明（"This software is based in part on the work of the Independent JPEG Group."）。

须维护者逐个审批：LGPL-2.1、LGPL-3.0、MPL-2.0、EPL，以及 CC-BY 类媒体资源等。
默认不允许。批准后必须放在单独目录，保留原许可，并把审批结论写入 `THIRD_PARTY.md`。

禁止引入：GPL-2.0、GPL-3.0、AGPL、SSPL、无许可证、「仅限非商业」、来源不明、
原厂 NDA 或泄露代码，以及 CC-BY-SA、CC-BY-NC 代码片段。

## 第三方代码引入

第三方代码放到独立的 `third_party/` 目录，或沿用仓库已有约定位置，例如 `product/third_party/`、
`platforms/**/third_party/` 和组件内的 `vendor/`。
不要改原许可头。保留上游 `LICENSE` 与 `NOTICE`。

在 `THIRD_PARTY.md` 登记来源 URL、版本或提交、SHA-256 和 SPDX 许可证标识。
修改第三方代码时，在文件或随包说明中标注改动。
不要从博客、论坛或问答网站复制许可不明的代码。

CI 任务 `third-party` 在 Pull Request 新增或修改 `LICENSE*`、`COPYING*`、`NOTICE*`，
或改动 `third_party/`、`vendor/` 路径时，要求同时更新 `THIRD_PARTY.md`。
新增文件若出现 GPL、AGPL 或 SSPL 许可声明，检查失败。
新增文件若出现 LGPL 声明，只提示需要审批，不因此失败。
已有文件不追溯；发现历史命中由维护者另行处理。

## 原厂 SDK

只引用公开可再分发的原厂 SDK 版本。
NDA 资料、未公开包和私下取得的代码不得进入本仓库。

## AI 生成代码

提交者对 AI 辅助生成内容的来源负责。
不得让 AI 复现他人受版权保护的代码。
若发现疑似复制，须说明来源，或重写到无法对应原作品。
AI 生成部分同样适用 DCO 签名。

## 侵权或许可问题

发现侵权、许可冲突或来源不明的内容时，可开 Issue。
若公开讨论会扩大影响，按 [SECURITY.md](../SECURITY.md) 的私下渠道报告。
维护者核实后下架或替换相关内容。
