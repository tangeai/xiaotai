# 小钛文档中心

[中文](README.md) · [English](README.en.md)

欢迎来到探鸽小钛（XiaoTai）文档总地图。无论你是首次刷机体验、排查串口与配网问题，还是基于 3.0 七层架构定制产品与移植新板，都可以按下方五个主题直接进入对应入口。

## 新手上手

首次体验建议按「[首页](../README.md) → [开发板目录](boards/README.md) → [固件下载](downloads.md) → 对应板卡指南」依次完成；相同芯片不代表固件可互换，烧录前请核对完整型号与 PCB（印刷电路板）版本。

- [项目首页](../README.md)：60 秒了解小钛能力、版本通道分流与快速烧录流程。
- [固件下载](downloads.md)提供 [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 正式版（Latest）十板安装文件、SHA-256、烧录注意事项及五板 2.x 归档。
- [开发板目录](boards/README.md)：全量对比全部已注册开发板的芯片、存储、外设、能力与实板验证范围。
- [2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)：升级 3.0 必读，涵盖同实物双 ID 对照、NVS（非易失性存储）备份、分区变化与回退条件。
- [常用术语](glossary.md)：音视频编码、AEC（声学回声消除）、固件身份与硬件缩写速查。

### 开发板指南直达

| 芯片平台 | 开发板与用途 | 板卡 ID | 指南入口 |
|---|---|---|---|
| ESP32-S3 | 立创·实战派 ESP32-S3（2.x 稳定工程） | `lckfb-esp32s3` | [开发板指南](boards/lckfb-esp32s3/README.md) |
| ESP32-S3 | 立创·实战派 ESP32-S3（3.0 共享工程） | `lckfb-szpi-esp32s3` | [开发板指南](boards/lckfb-szpi-esp32s3/README.md) |
| ESP32-S3 | M5Stack CoreS3-Lite（K128-Lite / ILI9342C） | `m5stack-cores3-lite` | [开发板指南](boards/m5stack-cores3-lite/README.md) |
| ESP32-P4 | 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3（PCB V1.0） | `waveshare-esp32p4-touch-lcd-43c-v10` | [开发板指南](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md) |
| ESP32-P4 | 微雪 ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | [开发板指南](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| ESP32-C6 | 微雪 ESP32-C6-Touch-AMOLED-1.8（V2） | `waveshare-esp32-c6-touch-amoled-1-8-v2` | [开发板指南](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| ESP32-C3 | Xmini-C3 V3（单色 OLED） | `xmini-c3-v3` | [开发板指南](boards/xmini-c3-v3/README.md) |
| ESP32-S31 | 乐鑫 ESP-Mosaico（仅应用槽写入） | `espressif-esp-mosaico-v3` | [开发板指南](boards/espressif-esp-mosaico-v3/README.md) |
| BK7258 | 立创·实战派 BK7258（3.0 共享工程 + 2.x 稳定） | `lckfb-bk7258` | [开发板指南](boards/lckfb-bk7258/README.md) |
| BK7258 | 觅感 AI 玩具开发板 BK7258（双屏眼睛） | `mgkfb-bk7258` | [开发板指南](boards/mgkfb-bk7258/README.md) |
| RV1106 Linux | 幸狐 Luckfox Pico Ultra W（Buildroot Linux） | `luckfox-pico-ultra-w` | [开发板指南](boards/luckfox-pico-ultra-w/README.md) · [USB 首装](../boards/luckfox/pico-ultra-w/flash.md) |

## 故障排查与串口诊断

遇到异常先按症状定位，再结合对应板卡指南的「排查」一节验证；反馈问题时务必脱敏 Wi-Fi 密码、设备凭证与本机路径。

| 常见现象 | 优先核查要点 | 参考入口 |
|---|---|---|
| 无串口 / 进不了下载模式 | 确认使用数据线、关闭占用端口的终端；按各板 BOOT/RESET 组合进入下载模式 | 对应板卡指南「烧录」与「排查」 |
| 无配网热点 / 配网页打不开 | 先确认固件已启用热点门户。[Mosaico S31](boards/espressif-esp-mosaico-v3/README.md) 默认关闭门户，检查已存网络或 Vibe Mode。[幸狐 RV1106](boards/luckfox-pico-ultra-w/README.md) 在屏上选网。启用门户的设备会在热点就绪时播放本地语音提示。手机连上 `XiaoTai-XXXX`，关闭蜂窝数据自动切换，未弹窗时打开 `http://192.168.6.1` | [首页首次体验](../README.md#首次体验) |
| 绑定码无效或无法绑定 | 确认设备已连 2.4 GHz 外网并完成时间同步，输入完整 6 位码（保留前导零） | [首页首次体验](../README.md#首次体验) |
| 无声 / 单向视频 / 画面方向反 | 核对 2.x 与 3.0 的音频编码和摄像头/屏方向说明；C6 与 Xmini C3 在 rc.4 中跳过语音测试 | 对应板卡指南「音视频参数」与「排查」 |
| 升级失败 / 烧录后无法启动 | 核对整片与单应用槽偏移；S31 禁止整片写 `0x0`，P4 4.3 寸首启更新 C6 期间切勿断电 | [2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md#nvs-备份分区变化与跨版本烧录安全) |

串口诊断请严格区分 **3.0 与 2.x**：

- **3.0 固件**：以当前构建的 `AT+HELP` 输出为准；BK7258 由 CP 占用 UART0，需在 CP 串口通过 `ap_cmd xt AT+HELP`（或 `ap_cmd xiaotai AT+HELP`）转发到 AP 执行。板级速查见 [CoreS3-Lite AT](boards/m5stack-cores3-lite/AT.md) 与 [微雪 P4 4.3 寸 AT](boards/waveshare-esp32p4-touch-lcd-43c-v10/AT.md)。
- **2.x 稳定固件**：命令与 OTA（空中升级）别名见 [ESP32 与 BK7258 串口命令](development/SERIAL_COMMANDS.md) 与 [BK7258 串口补充](development/BK7258_SERIAL_COMMANDS.md)（仅限对应 2.x 版本，勿直接套用到 3.0）。

## 产品与交互

3.0 底座通过声明式 `product.json` 解耦产品策略，同一份硬件底座可按需装配不同产品形态与交互降级方案：

- [产品配置目录](../products/README.md)：查看四套内置声明式产品清单（`companion`、`doorbell`、`elderly-care`、`voice-companion`）与字段语义。
- [交互档位与降级能力](framework/board-capability-and-display-guide.md)：了解 `touch-full`（全触摸）、`display-key`（有屏按键）与 `headless-key`（无屏按键）如何随板卡能力自动匹配。
- [Lua 界面扩展](../app/lua_ui/README.md) 与 [Lua API 参考](../app/lua_ui/API.md)：在受限沙箱内通过界面契约扩展自定义页面与交互。

> 内部产品设计规范（`docs/product/`）不作为公开用户导航主入口，由开发契约与架构文档按需引用。

## 架构与移植

- [架构与二次开发](../ARCHITECTURE.md)：快速理解分层方式、目录边界、会话与媒体生命周期及二次开发路径。
- [架构需求与评审目录](framework/architecture/README.md)：以 [架构产品需求文档 PRD v2.1](framework/architecture/prd-framework-architecture.md) 为小钛 3.0 唯一架构基准。
- [架构决策记录（ADR）](adr/README.md)：查看关键架构选型、平台接入与组装根边界的历史决策依据。
- [2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)：架构演进、板卡 ID 与工程变更、配置映射和回退流程。
- [开发板能力声明与显示/交互对接指南](framework/board-capability-and-display-guide.md)：板卡清单编写、能力声明与校验步骤。
- [统一芯片接口](framework/chip-interface.md) 与 [新芯片接入指南](framework/porting-new-chip.md)：面向 ⑦ 层移植与新增芯片平台的完整步骤。
- [二次开发易错点](development/pitfalls.md)：长期有效的生命周期、内存与回归约束（注意区分 2.x 与 3.0 适用目标）。
- [BK7258 Opus 丢包补偿实践](development/bk-opus-plc.md)：面向历史 BK7258 Opus 下行方案的 PC 回放与板级验证参考。
- [测试与硬件验证](../tests/README.md)：主机测试、覆盖率门禁与实板验证口径。

## 参与贡献

- [参与开发](../CONTRIBUTING.md)：环境准备、分支与 PR 流程、测试要求、文档与发布规范。
- [AI 开发协作入口](../AGENTS.md) 与 [架构与协作方式](collaboration.md)：七层边界、防漂移红线、跨层接口变更单与四级验证状态口径。
- [Skill 清单与推荐指南总览](skills/Skill清单与推荐指南总览.md)：按模块查阅对应的检查与移植 Skill。
- [统一发行规则](development/release-policy.md)：公开版本号、资产命名、预发布与正式发布门槛。
- [授权与代码来源](licensing.md) 与 [第三方资产清单](../THIRD_PARTY.md)：MIT 许可、DCO 签名及第三方依赖与资源来源。

## 文档范围与维护约定

对外文档先核实中文事实、命令与操作步骤，再同步维护同目录 `*.en.md`，范围以[翻译清单](../CONTRIBUTING.md#对外文档与翻译范围)为准。临时调试记录与本机日志放入被忽略的 `.local/`，维护源码与追溯发布所必需的规范、来源及证据随仓库长期保留，详见[内部资料规则](../CONTRIBUTING.md#内部资料与保留方式)。
