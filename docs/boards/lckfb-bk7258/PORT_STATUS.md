# 立创 BK7258 旧版故障诊断

[中文板卡指南](README.md) · [English guide](README.en.md) · [镜像验证记录](VALIDATION.md)

下列证据来自 1.0.0 系列旧工程。3.0 共享工程的硬件能力和烧录范围以板卡指南为准。

## 待机冻结与重启

build.48 在控制任务重复入链后出现链表自环、AP 心跳停止和 CP 超时。build.49 将关闭状态变量移至 SDK 的 `.sram_spinlock_section`。主机检查只能确认段归属，不能证明普通 SRAM 独占访问导致写丢失。

复现时从冷启动开始记录版本、镜像哈希、首次重复入链、心跳序号、复位原因和内存最低值。历史待机日志没有完整启动身份，最长片段有截断。单次 `rwnxl_sleep timeout` 后心跳仍在继续，不能据此认定泄漏或重启原因。

## 挂断后重连异常

旧版传输断开时，媒体清理可能尚未完成。build.50 在清理期间保持忙状态。按[实板验收步骤](HARDWARE_ACCEPTANCE.md)重复挂断重拨、AI 转通话及断网恢复，检查旧音视频是否残留、清理后能否接入及任务数是否持续增长。待机日志不能替代[负载与长稳测试](STABILITY_TESTING.md)。

## English summary

On older 1.0.0 images, a duplicate list insertion preceded a heartbeat timeout. The later memory placement change does not prove the hardware cause.

For freezes or failed redials, capture the boot identity, first timeout and resource usage across repeated calls. Idle traces without an image hash cannot establish 3.0 stability.
