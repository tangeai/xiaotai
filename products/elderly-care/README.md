# 参考产品「暖心看护」（`elderly-care`）

本目录定义面向居家看护场景的参考产品清单 [`product.json`](product.json)（`schema_version: 3`）。产品策略与硬件事实完全解耦，不包含芯片、开发板、器件或引脚信息。

## 策略要点

- **通话与开摄**：采用 `whitelist_auto`（白名单延时 3 秒自动接听）与 `camera_permit: "whitelist_auto"`，视频能力不匹配时自动降级为纯语音通话（`fallback_audio`），遇忙按优先级抢占（`preempt_by_priority`），响铃超时 45 秒，挂断后不自动恢复对讲房间。
- **仲裁优先级**：选用 `care` 策略，业务优先级顺序为 `emergency > call > live_view > room > ai_talk`。
- **按键与防误触**：关闭单键 10 秒长按清设备（`rescue_key.enabled: false`）以防老人误触，保留组合键独立救援通道；`aux1` 绑定紧急呼叫（`custom:emergency_call`），`aux2` 绑定自定义辅助动作（`custom:care_assist`）。
- **语音与无屏播报**：开启语音控制并显式允许 `call_hangup` 语音挂断与自定义技能透传（`custom_skills_passthrough: true`），禁止通过语音触发配网与恢复出厂；无屏播报最低音量设为 `90%`。
- **静默升级与品牌**：无屏升级采用空闲自动升级（`auto_idle`）；默认展示名「暖心看护」、配网热点前缀 `CareHub-`，并支持 `remote_control` 远程硬件控制按板卡网络能力选配。

更多框架级通用交互机制与策略维度见 [开源框架多形态交互机制与配置指南](../../docs/product/PRODUCT_INTERACTION_PROFILES.md)。
