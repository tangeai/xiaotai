# 百里 JL701N 平台

[ACE86S 开发板](../../docs/boards/ace86s-baseboard-v3/README.md)以 `br28` 为 SDK 目标。
`src/` 连接底板、百里音频引擎、无线模组和应用。`runtime/` 承载会话和媒体适配。
`third_party/tirtc/` 保存预编译输入，版本和摘要见[清单](../../third_party/BINARIES.md)。

[构建配置](../../third_party/tools/byle_profile.sh)统一选择正式或诊断模式。
RTC 主动唤醒和 UART 节奏控制在两种模式下均保留。修改统计时应验证关闭后仍能唤醒发送线程。
SDK 修改通过[补丁集](../../third_party/README.md)维护。
