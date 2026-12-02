# BK7258 在线升级分区评估

立创实战派和觅感的 8 MiB Flash 都能容纳本次 CP、AP 组合升级包。建议把现有空闲区 `[0x59c000, 0x7fa000)` 全部用于暂存，共 2424 KiB。两块板均可保留当前代码、资源、用户数据和校准分区。实施前需确认能否接受覆盖安装后依赖 USB 恢复的限制。

## 实际包大小

使用 SDK `398cab28b938e69ba2071a597daf00845dd080b6` 的原生构建流程。两块板分别运行 `python3 tools/build.py --board <id>` 和加 `--release` 的发布候选构建。CP、AP 为各核的 app.bin；RBL 为 SDK 的 bk_ota_pack.py 合并应用、填充、压缩并生成头部后的实际 app_pack.rbl。表内单位为字节。

|板|配置和构建号|CP|AP|RBL|RBL × 1.25|
|---|---|---:|---:|---:|---:|
|立创|development 117|998948|2042784|1967072|2458840|
|觅感|development 64|1003820|2017244|1951216|2439020|
|立创|release 118|997364|2022908|1955584|2444480|
|觅感|release 65|1002236|1998344|1941920|2427400|

立创 release RBL 的 SHA-256 为 `b6641ddaa91ebc30714cf95ed8be546b4e38fcfa94d0e36e8eb3c987cb066972`，觅感为 `61dd2ca098f9f4c72c494d55098aec69bca4ebccb54297b57d0ba94cdbe66cd3`。这四次构建使用现有分区表，仅测量打包能力。2.0.0 首刷支持 OTA 的完整固件仍需实现新的暂存区和下载程序。

## 建议的物理布局

|分区|起点|终点（不含）|容量 KiB|
|---|---:|---:|---:|
|primary_bootloader|0x000000|0x011000|68|
|primary_cp_app|0x011000|0x165000|1360|
|primary_ap_app|0x165000|0x40d000|2720|
|resources|0x40d000|0x58d000|1536|
|usr_config|0x58d000|0x59c000|60|
|ota（新增，data）|0x59c000|0x7fa000|2424|
|easyflash|0x7fa000|0x7fc000|8|
|easyflash_ap|0x7fc000|0x7fe000|8|
|sys_rf|0x7fe000|0x7ff000|4|
|sys_net|0x7ff000|0x800000|4|

暂存区容量 2482176 字节。按最大实测包计算，保留 25% 余量后还剩 23336 字节。后续构建应校验 `5 × RBL 字节数 ≤ 4 × 暂存区字节数`。本次打包的 bk_package.json 只列出 bootloader、CP 和 AP，本次首刷包向 resources 写入 0 字节；现场已有资源占用未测，采用本方案无需迁移资源。

## SDK 路径与恢复边界

- `tools/build_tools/build_process/bk_sdk/bk_ota_pack.py` 的非 A/B 分支将 CP、AP 按配置的地址合并并打成 RBL。`bk_ota_partition.py::gen_ota_json` 将分区名 ota 映射为 bootloader 使用的 download。`handle_bootloader_bin` 将分区描述附加到引导镜像；启用新布局时需通过 USB 首刷包含新引导表的整包。
- AP 侧启用 `CONFIG_OTA_FUNCTION`。下载使用 HTTPS 时核对 `CONFIG_OTA_HTTPS`、LWIP 和证书校验；使用 SDK HTTP 分支时需要 `CONFIG_OTA_HTTP`。保持 `CONFIG_HTTP_AB_PARTITION` 和 `CONFIG_SECURE_OTA_XIP` 关闭。CP 使用普通 bootloader。25% 为容量预算；引导器解码工作区占用仍需实测。
- 下载期间，非 A/B 的 `ap/components/ota/ota_base_drv.c` 将写入限制在 `BK_PARTITION_OTA`。实施时应在完整校验长度和 SHA-256 后再使包对引导器可见，例如最后提交有效头部。这样下载中断电时原有 CP/AP 保持完整。旧暂存内容的失效顺序、断点注入和引导器验包均需实板验证。
- 安装阶段会覆盖原有 CP/AP。SDK 随附普通 BK7258 引导程序为预编译文件，SHA-256 为 `53120001cb5b87307567ca0cedd4a94823e7dd726f841b1f4f6abb520c462919`。二进制含头部、包体 CRC 和哈希检查信息。随包 7231 手册说明搬运覆盖流程；这些资料不足以证明 **7258 搬运中断电可以自动续装**。需要厂商实现依据或两块板在 CP、AP 擦写中分别断电的实测。
- 安装后只有一份可执行 CP/AP。新应用启动失败时无法选择旧应用自动回滚。可行的补救是安装前核对板型、完整摘要、大小，先小范围试装，并保留 USB 整包恢复。若产品必须支持现场无人值守自动回滚，需要另行设计双应用槽或外置存储。

2026-12-01 已确认采用上述布局和 USB 恢复方案。设备把 RBL 写入暂存区，逐扇区读回计算 SHA-256。长度与平台摘要均通过后，控制线程等待空闲并提示重启，下载线程最后写入有效头部。重新上电后的搬运、断电恢复和实际任务栈余量仍需两块板分别验证。

固定版本 SDK 的 WebClient 使用 TLS，但其 tls_connect.h 默认关闭 CA 验证。发布前需验证 OTA 元数据来源的真实性；随下载地址返回的摘要只能证明文件与该条元数据相符。
