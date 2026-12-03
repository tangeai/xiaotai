# BK7258 在线升级分区与恢复

立创·实战派和觅感的 BK7258 2.0.0 固件已将 8 MiB Flash 的 `[0x59c000, 0x7fa000)` 用作 OTA 暂存区，共 2424 KiB。两块板保留原有应用、资源、用户数据和校准分区的边界。从旧布局迁移时，先通过 USB 烧录对应板型的 2.0.0 整包 `all-app.bin`，之后使用本板的 `app_pack.rbl` 在线升级。

## 实施前的包大小测量

使用 SDK `398cab28b938e69ba2071a597daf00845dd080b6` 的原生构建流程。两块板分别运行 `python3 tools/build.py --board <id>` 和加 `--release` 的发布候选构建。CP、AP 为各核的 app.bin；RBL 为 SDK 的 bk_ota_pack.py 合并应用、填充、压缩并生成头部后的实际 app_pack.rbl。表内单位为字节。

|板|配置和构建号|CP|AP|RBL|RBL × 1.25|
|---|---|---:|---:|---:|---:|
|立创|development 117|998948|2042784|1967072|2458840|
|觅感|development 64|1003820|2017244|1951216|2439020|
|立创|release 118|997364|2022908|1955584|2444480|
|觅感|release 65|1002236|1998344|1941920|2427400|

立创 release RBL 的 SHA-256 为 `b6641ddaa91ebc30714cf95ed8be546b4e38fcfa94d0e36e8eb3c987cb066972`，觅感为 `61dd2ca098f9f4c72c494d55098aec69bca4ebccb54297b57d0ba94cdbe66cd3`。这四次构建使用引入 OTA 暂存区之前的分区表，数据用于估算暂存容量。

## 2.0.0 物理布局

|分区|起点|终点（不含）|容量 KiB|
|---|---:|---:|---:|
|primary_bootloader|0x000000|0x011000|68|
|primary_cp_app|0x011000|0x165000|1360|
|primary_ap_app|0x165000|0x40d000|2720|
|resources|0x40d000|0x58d000|1536|
|usr_config|0x58d000|0x59c000|60|
|ota（data）|0x59c000|0x7fa000|2424|
|easyflash|0x7fa000|0x7fc000|8|
|easyflash_ap|0x7fc000|0x7fe000|8|
|sys_rf|0x7fe000|0x7ff000|4|
|sys_net|0x7ff000|0x800000|4|

暂存区容量为 2482176 字节。按表内最大包计算，预留相当于包大小 25% 的空间后还剩 23336 字节。当前[构建校验](../../platforms/beken/tools/build_identity.py)执行 `5 × RBL 字节数 ≤ 4 × 暂存区字节数`。容量评估时的 `bk_package.json` 仅列出 bootloader、CP 和 AP，评估用整包向 resources 写入 0 字节。现场已有资源占用未测。

## SDK 路径与恢复边界

- `tools/build_tools/build_process/bk_sdk/bk_ota_pack.py` 的非 A/B 分支将 CP、AP 按配置的地址合并并打成 RBL。`bk_ota_partition.py::gen_ota_json` 将分区名 ota 映射为 bootloader 使用的 download。`handle_bootloader_bin` 将分区描述附加到引导镜像；启用新布局时需通过 USB 首刷包含新引导表的整包。
- 两块板的 AP 均启用 `CONFIG_OTA_FUNCTION`，关闭 `CONFIG_HTTP_AB_PARTITION`、`CONFIG_SECURE_OTA_XIP` 和 SDK 的 `CONFIG_OTA_HTTPS`。小钛 OTA 通过 WebClient 下载，并由普通 bootloader 安装。引导器解码工作区占用仍需实测。
- [BK7258 OTA 下载器](../../platforms/beken/runtime/src/xiaotai_bk_ota.c)将 RBL 写入 `BK_PARTITION_OTA`，逐扇区读回并校验长度和 SHA-256。校验通过后，控制线程等待设备空闲并提示重启，下载线程最后提交有效头部，再触发重启。旧暂存内容的失效顺序、断电和引导器验包仍需专项实测。
- 安装阶段会覆盖原有 CP/AP。SDK 随附普通 BK7258 引导程序为预编译文件，SHA-256 为 `53120001cb5b87307567ca0cedd4a94823e7dd726f841b1f4f6abb520c462919`。二进制含头部、包体 CRC 和哈希检查信息。随包 7231 手册说明搬运覆盖流程；这些资料不足以证明 **7258 搬运中断电可以自动续装**。需要厂商实现依据或两块板在 CP、AP 擦写中分别断电的实测。
- 安装后只有一份可执行 CP/AP。新应用启动失败时无法选择旧应用自动回滚。可行的补救是安装前核对板型、完整摘要、大小，先小范围试装，并保留 USB 整包恢复。若产品必须支持现场无人值守自动回滚，需要另行设计双应用槽或外置存储。

固定版本 SDK 的 WebClient 使用 TLS，但其 tls_connect.h 默认关闭 CA 验证。发布前需验证 OTA 元数据来源的真实性；随下载地址返回的摘要只能证明文件与该条元数据相符。
