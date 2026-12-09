# 安全政策 / Security Policy

[中文](#中文) · [English](#english)

## 中文

### 适用范围与版本

本政策适用于 `tangeai/xiaotai` 仓库的固件。请从[固件下载页](docs/downloads.md)确认对应开发板和显示变体的最新正式版。五款板横跨 ESP32-S3、ESP32-P4 和 BK7258，各板可用的正式版可能不同。

如能安全确认，请说明问题是否也出现在该板的最新正式版或 `main`。安全修复按[贡献指南](CONTRIBUTING.md#分支pr-与发布流程)进入 `main`，对应板型的固件按[发行规则](docs/development/release-policy.md)完成验证后发布。

### 私下报告漏洞

**请勿在公开 Issues、Discussions 或 PR 中披露漏洞细节。** 请登录 GitHub，在 [`tangeai/xiaotai` 的 Security Advisories 页面](https://github.com/tangeai/xiaotai/security/advisories)选择 **Report a vulnerability**，也可直接打开[本仓库的私密漏洞报告表单](https://github.com/tangeai/xiaotai/security/advisories/new)。

若问题也影响独立的 `tangeai/xiaotai-esp32` 固件，可按[该仓库的安全政策](https://github.com/tangeai/xiaotai-esp32/security/policy)使用 [`tangeai/xiaotai-esp32` 的私密报告入口](https://github.com/tangeai/xiaotai-esp32/security/advisories/new)。请列明受影响的仓库及各自的版本，包括同时受影响的 `tangeai/xiaotai` 版本（如有）。仅影响 `tangeai/xiaotai` 固件的问题请使用本仓库入口。

### 报告内容

- 开发板型号、显示变体（如适用）、固件文件名及版本，或源码提交 SHA。
- 受影响的组件、观察到的行为、触发所需条件和可能的影响。
- 能说明问题的日志或截图。附上前请遮盖绑定码、Wi-Fi 密码、令牌、设备密钥和个人信息。

请在私密报告中协调后续沟通与披露。

## English

### Scope and versions

This policy covers firmware in `tangeai/xiaotai`. Use the [firmware downloads page](docs/downloads.en.md) to find the latest stable release for your board and display variant. The five boards span ESP32-S3, ESP32-P4, and BK7258, and their latest stable releases may differ.

If you can safely check, say whether the issue also affects the latest stable release for that board or `main`. Security fixes go through the [contribution workflow](CONTRIBUTING.en.md) into `main`. Firmware for each affected board is released after verification under the [release policy](docs/development/release-policy.en.md).

### Reporting a vulnerability privately

**Keep vulnerability details out of public Issues, Discussions, and pull requests.** Sign in to GitHub and select **Report a vulnerability** on the [`tangeai/xiaotai` Security Advisories page](https://github.com/tangeai/xiaotai/security/advisories), or open [this repository's private vulnerability reporting form](https://github.com/tangeai/xiaotai/security/advisories/new) directly.

If the issue also affects the separate `tangeai/xiaotai-esp32` firmware, follow [its security policy](https://github.com/tangeai/xiaotai-esp32/security/policy) and use [the `tangeai/xiaotai-esp32` private reporting form](https://github.com/tangeai/xiaotai-esp32/security/advisories/new). Identify each affected repository and version, including any affected `tangeai/xiaotai` versions. For issues specific to `tangeai/xiaotai` firmware, use this repository's reporting form.

### What to include

- Board model, display variant where applicable, firmware filename and version, or source commit SHA.
- The affected component, observed behavior, conditions needed to trigger it, and potential impact.
- Logs or screenshots that illustrate the issue. Redact binding codes, Wi-Fi passwords, tokens, device keys, and personal information before attaching them.

Use the private report to coordinate follow-up and disclosure.
