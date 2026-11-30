# 微雪 P4 rev v1.3 首刷

2.0 工厂包以 `0x0` 为起始地址。P4 从擦除的 OTA 选择区启动 独立 factory 分区（0x10000）中的升级器，升级器通过 SDIO 检查 C6，必要时传送 ESP-Hosted 2.13.1，重启读回版本后选择 ota_0（0x200000）中的小钛。C6 需要预装可响应 SDIO OTA 的固件。空白 C6 无法执行这段协议。

`c6-updater.img` 使用 factory1 升级器。旧版的尝试记录不影响重试。传送中断后重新上电会从头传送。完整传送后自动重启只核验版本，核验失败会停止并提示重新上电。此版本的断电恢复仍待实板验证。它的源文件为 `upgrade.c`，使用工程的 ESP-Hosted 组件加 `legacy-init.patch`，嵌入 SHA-256 为 `37646ad5cd708ff207afc9012de964bfffce1cffc68c5e68dae3e89c70410c8b` 的 C6 应用。替换升级器需要更新打包校验值并重新验板。

2026-11-30 用户串口记录确认旧 C6 升级成功，P4 读回 2.13.1，主程序 build.73 已配网并完成绑定。在进入 TiRTC 初始化时 CPU 于 0x400d5784 执行 TiRtcLogSetLevel 的 Zbb max 指令后停机。build.73 暂停交付。SDK 供应方需使用 IDF 的早期 P4 配置和 Newlib、ilp32f、1000 Hz 重新构建全部库对象及依赖。更换后需用最终完整包复验出厂板首刷、绑定、TiRTC 启动及音视频通话。

在线更新仅下发 `xiaotai_esp32p4.bin`。新旧布局都通过设备自己的分区表选择下一个 OTA 槽，两个槽各为 0x730000 字节。新布局的 ota_1 位于 0x930000，在线更新保留 factory。完整 merged BIN 用于新板串口首刷。旧板继续使用应用 OTA 即可保留原分区表和 storage。已有本地 sdkconfig 的开发者须将 CONFIG_PARTITION_TABLE_CUSTOM_FILENAME 改为 factory/partitions.csv 后重新配置。
