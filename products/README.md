# 产品清单

每个产品只维护一份 `products/<id>/product.json`，不因设备、平台或资源级别不同而复制，也不得出现芯片名、开发板型号或器件型号。各参考产品在开源框架下地位平等，通过各自清单与交互规约独立选择产品策略。现有四套正式参考产品：

- [小钛（`companion`）](companion/product.json)（[交互规约](companion/INTERACTION_SPEC.md)）：官方默认参考产品，应用入口为 `companion`，以 AI 语音对话与通话为必需功能，支持微信通话与多人对讲，实时查看按摄像头能力选配，视频通话按摄像头与下行视频能力选配；采用 `schema_version: 3` 显式声明手动接听、手机式仲裁、禁止高风险语音意图、开启救援键与默认品牌配置。
- [智能门铃（`doorbell`）](doorbell/product.json)：首页与应用入口为 `doorbell`，以通话为必需功能，微信通话、AI 对话、多人对讲、实时查看、视频通话与远程硬件控制（`remote_control`）按能力选配；采用 `schema_version: 3` 显式声明自动接听、自动开摄、`doorbell` 仲裁优先级、`aux1`/`aux2` 扩展键映射与关闭语音控制。
- [暖心看护（`elderly-care`）](elderly-care/product.json)（[产品说明](elderly-care/README.md)）：面向居家看护场景的参考产品，首页与应用入口为 `elderly-care`，以通话为必需功能，微信通话、AI 对话、多人对讲、实时查看、视频通话与远程硬件控制（`remote_control`）按能力选配；采用 `schema_version: 3` 显式声明白名单延时自动接听与开摄、`care` 仲裁优先级、关闭单键清设备防误触、允许语音挂断、高音量无屏播报与空闲自动升级。
- [无屏语音示例（`voice-companion`）](voice-companion/product.json)：面向无屏单键语音设备的参考产品，使用 [`headless_key`](../app/headless_key/README.md) 作为唯一应用与首页（注意区分：`headless-key` 为交互档位名，`headless_key` 为无屏按键应用名）；声明 `profile: "headless-key"`、`layout: "none"`、`display_content: "none"`，以 `ai_talk`、`call`、`wechat` 为必需功能，采用 `schema_version: 3` 显式声明手动接听、遇忙拒接、视频不匹配拒接（`reject`）、45 秒响铃超时、`phone` 仲裁、单键 `main` 控制 AI 与来电通话、关闭救援键以及仅允许 `ai_talk` 语音意图。

清单描述应用、首页、必需与可选功能、通话策略、仲裁优先级、交互与按键/语音策略、绑定与升级策略、品牌本地化、可选 AP 配网提示音（`ap_guide_prompt`）和插件。生成器从另行提供的板卡硬件清单取得级别和客观硬件能力。必需项缺失时停止；不支持的可选项自动裁剪，不写回产品。最低资源级别不带插件。

**可选顶层字段 `ap_guide_prompt`**：用于指定 AP 配网热点就绪后播报的本地提示音文件名（构建期导出为 `XIAOTAI_AP_GUIDE_PROMPT`，资源目录固定为 `product/assets/audio/prompts/`，须满足 `[A-Za-z0-9_-]+\.wav` 且文件存在）。该字段默认省略或取空字符串 `""`（不嵌入、不播报本地引导音），以避免非小钛衍生产品默认播报小钛品牌；官方参考产品 `companion` 显式配置 `"ap_guide_prompt": "ap_provisioning_guide_8k.wav"`（播报「已进入配网模式，请连接小钛热点」）。

**可选字段 `interaction.voice.local.wake_words`**（仅 `schema_version: 3`）：用于声明产品的本地离线唤醒词发音数组（最多 8 条；每条为 2～16 个音节或音素、最多 63 字符，同条须统一为无声调小写拼音或大写 ARPAbet 音素；ARPAbet 音素允许末尾带 `0`/`1`/`2` 重音数字，且去重时忽略重音数字）。

配置 `wake_words` 时，一般须显式设置 `interaction.voice.enabled: true`（省略时仅在无触摸无按键且 `force_wake_headless` 启用时自动生效，显式设为 `false` 会直接拒绝），且产品声明并在装配后保留至少一项音频功能；配置为 `[]` 表示显式禁用产品唤醒词，省略时生成文件不导出 `XIAOTAI_WAKE_WORDS`。官方参考产品 `companion` 显式配置 `"wake_words": ["ni hao xiao tai"]`。

产品的交互与显示严格遵循 **4 + 1 独立维度解耦模型**：硬件层（`board.json`）只声明屏幕数量与几何、`full_ui_capable`、`touch` 与物理按键集合（未定义即无响应）；产品层（`product.json`）独立声明屏上显示什么（完整 UI 交互界面、状态字幕、双眼表情、自定义画面或无显示 `none`）、策略开关、按键映射与语音意图白名单，且 `full_ui_capable: false` 的小屏不允许强制启用完整交互 UI。

过渡期交互形态收敛为 `touch-full`、`display-key`、`headless-key` 三档，双眼动画仅作为 UI 层显示内容选择，不再单独定义为交互档名或产品名。框架级通用交互机制、安全默认值原则与可配置策略维度详见[开源框架多形态交互机制与配置指南](../docs/product/PRODUCT_INTERACTION_PROFILES.md)。

官方参考产品「小钛」的具体业务交互规约详见 [`companion/INTERACTION_SPEC.md`](companion/INTERACTION_SPEC.md)。仓库同时兼容 `schema_version: 2` 与 `schema_version: 3` 校验规则，四套正式参考产品均已采用 `schema_version: 3` 显式声明产品策略。

修改后运行 `python3 tools/generate_3_0_config.py --all`，再运行 `python3 tools/generate_3_0_config.py --all --check` 和 `python3 tools/check_3_0_boundaries.py`。详见 [PRD v2.1 第 8 节](../docs/framework/architecture/prd-framework-architecture.md) 与 [product-ui](../skills/product-ui/SKILL.md)。
