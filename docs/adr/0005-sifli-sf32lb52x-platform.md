# ADR 0005　思澈 SF32LB52x 黄山派的联网与语音接入边界

- 状态　已接受
- 日期　2026-12-26
- 修订　2026-12-29
- 取代　无

## 背景

立创黄山派具备彩屏、触摸、麦克风和经典蓝牙，板上没有独立 Wi-Fi。手机可以提供上网链路，但网络保活、屏幕刷新和双向音频会同时占用片内 SRAM。是否能维持通话取决于运行时峰值，不能从外部存储容量推断。

## 决定

保留黄山派作为手机伴随式彩屏语音设备的候选板。首阶段接受手机蓝牙网络共享（PAN）。需要脱离手机持续联网的产品应另选联网方案。

**启动正式端口开发须同时满足以下两项条件。**

1. 仓外探针将绘制缓冲迁出片内 SRAM，在持续刷屏、网络保活和 AI 双向语音同时运行时，验证真实音频收发和回放，片内堆在用量峰值时仍须剩余至少 **64 KiB**。记录从启动到挂断的最低空闲量、最大连续块、任务栈水位及分配失败次数。外部 PSRAM 余量不计入该指标。
2. 取得 TiRTC 发布方 CI 产出的、匹配平台与 ABI 的未修改测试包。将其纳入 [net/rtc/sources.json](../../net/rtc/sources.json) 的开发制品校验，固定源码提交、构建号、官方下载地址、整包 SHA-256 及各库和头文件的逐文件 SHA-256。本地编译的试验库仅限仓外联调，不得登记入仓或作为开发准入依据。

   使用该测试包在板端验证多轮 Init/Uninit、并发关闭和异常断线恢复，核清常驻锁及其他资源的归属，确认资源零泄漏、关闭后回调停止、硬件熵源并发安全。严格校验证书链、有效期和主机名，验证校时失败、证书无效或主机名不符时均拒绝连接。

**正式交付与整机最终验收前**，须通过独立的受保护 PR 将 `net/rtc/sources.json` 切换至匹配平台与 ABI 的 TiRTC 正式 Release 发行包，并使用该正式包在相同条件下重跑上述全部验证，全部通过后方可交付。

### 参考板与共享工程

| 项目 | 约束 |
|---|---|
| 板卡 | [立创黄山派](https://wiki.lckfb.com/zh-hans/hspi-sf32lb52/hardware/board.html)，SF32LB525UC6，模组 SF32LB52x-MOD-1-N16R8。板表路径为 `boards/lckfb/hspi-sf32lb52/board.json`，永久 ID 为 `lckfb-hspi-sf32lb52` |
| SDK 与 ABI | [SiFli-SDK v2.5.2](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/customer/boards/sf32lb52-lchspi-ulp/hcpu/board.conf)，HCPU 目标 `sf32lb52-lchspi-ulp_hcpu`。Arm GNU 14.2.1，Cortex-M33 Thumb、小端、FPv5-SP-D16、hard-float、短枚举、2 字节 wchar。按实际编译参数核对头文件与库 |
| 平台工程 | `firmware/sifli/app/` 是唯一共享工程根，只做启动、板表挂载和配置。接入时在 [布局检查](../../tools/check_firmware_layout.py) 的 `SHARED_PROJECTS` 登记，不为单板新增白名单。平台 README 按[协作规范第 4 节](../collaboration.md)列出 SDK 和 Arm GNU 官方下载地址、锁定版本、校验和及干净环境安装步骤 |

平台适配集中在 ⑦ `port/sifli/`。先单独评审[板表 Schema](../../boards/schema/board.schema.json) 的 `sifli` 枚举、引脚与托管端点、生成器校验。原厂类型留在实现内部，①②③ 无需包含 SDK 头文件。

### 多网络与配网

Wi-Fi、有线、蓝牙 PAN 和其他承载平行扩展。板表描述蓝牙硬件和可用承载，⑦ 管理 PANU 配对、手机 NAP 连接、DHCP、地址变化和重连。手机只提供 IP 链路。按照 [chip.h](../../port/include/xiaotai/port/chip.h)，现有 NETWORK 族没有 PAN 位，仅取得 IP 时不发布该族，不冒报 Wi-Fi 或有线。TLS 验收后可单独声明 TLS 位。

`product.json` 只选择语音交互、Lua 界面、OTA 等产品功能，不写入 PAN 等承载协议。无 Wi-Fi 时不启动 ② `provisioning` 的 Wi-Fi 凭据流程，设置页隐藏对应的「重新配网」入口。若需展示配对引导、选择网络或切换承载，先独立扩展公共能力与配网接口。

④a 通过 [HTTP](../../port/include/xiaotai/port/http.h) 和 [MQTT](../../port/include/xiaotai/port/mqtt.h) 契约访问云服务。两族须脱离 TiRTC 独立验收。断链恢复分步检查配对、地址、DNS、TLS、HTTP 取消与重定向策略、MQTT 确认和重订阅。取得 IP 不代表域名解析和业务请求已恢复。

### 板级交互与芯片能力

按[显示与交互指南](../framework/board-capability-and-display-guide.md)的 4 + 1 模型，前四项记录硬件事实，最后一项选择产品画面。

| 维度 | 声明与归属 |
|---|---|
| 屏幕与几何 | 声明 `display`，`peripherals.display` 为单块 CO5300 彩屏，`count: 1`、`width: 390`、`height: 450`。由 LCDC 驱动，⑤ 对接 SDK 托管端点 |
| 完整界面能力 | 单独核验布局、可读性和资源预算，能承载完整交互界面才填 `full_ui_capable: true`。未知时省略，不从触摸或分辨率推定 |
| 触摸 | 独立声明 `touch` 和 `peripherals.touch`。FT6146 由 SDK TOUCHD 托管，⑦ 映射 [XIAOTAI_CHIP_TOUCH](../../port/include/xiaotai/port/touch.h)（ID 38），按面板原生像素上报单点。⑥ 不重复初始化 I2C 设备 |
| 物理键 | 顶层 `keys` 分列功能键（`main`，用户键）和开关机键（`power`，系统键）。对照 BSP 的两路输入核验软件可读性，按可读路数声明 `buttons` 和 `peripherals.buttons.count`。电源键长按复位不另计为输入 |
| 产品画面 | 由 `product.json` 的 `interaction.display_content` 选择内容。完整触摸菜单须同时具备完整界面能力和触摸输入 |

⑦ 通过 RT-Thread 和原厂 HAL 提供线程、队列、定时器与总线原语，验证共享事务、片选和中断注销。可选 [XIAOTAI_CHIP_HASH](../../port/include/xiaotai/port/hash.h)（ID 8）由 ⑦ 对接流式 SHA-256，完整验证四项操作和单次输入上限后才发布。缺失时返回不支持，不跳过完整性校验。

音频由 ⑤ 对接 SDK 托管的 AUDPRC 和 CODEC，MEMS 麦克风采集，AW8155 功放需外接扬声器。④b 负责板端 16 kHz PCM 与 AI 会话 8 kHz 单声道 G.711 A-law 之间的重采样、回声消除与抖动处理。设备身份和服务拨号复用现有云会话，仅 [④a TiRTC 后端](../../net/rtc/tirtc/README.md) 引用发行包私有接口。

### 内存与存储

- HCPU 的 512 KiB SRAM 优先留给内核对象、实时栈、控制块和 DMA。8 MiB OPI-PSRAM 用作 `XIAOTAI_MEM_BULK`，承载绘制缓冲等大块数据。Cortex-M33（ARMv8-M）上禁止在该池放置内嵌内核同步对象的结构体或执行依赖独占访问的原子操作。显示传输须验证缓存一致性、带宽和缓冲区生命周期。
- 16 MiB NOR 须重新划分业务 KV、应用、下载及回滚空间。按完整镜像尺寸核算并验证断电恢复，不能直接沿用 [PAN OTA 示例分区](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/example/bt/pan_ota/project/sf32lb52-lchspi-ulp_hcpu/ptab.json)。

### SDK 许可与依赖合规

依据 [FR-OS-06](../framework/architecture/prd-framework-architecture.md) 和[许可规范](../licensing.md)，下表限定于 SDK v2.5.2 随附版本。开源部分可在履行各自条款后与项目代码一起分发，原许可继续适用，逐文件例外须另核。

| 来源 | SPDX 与分发要求 |
|---|---|
| [SiFli-SDK 主体](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/LICENSE)、[RT-Thread 3.1.3](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/rtos/rtthread/LICENSE) | Apache-2.0。随附许可文本，保留适用的版权、归属及 NOTICE 声明，标明修改过的文件 |
| [lwIP 2.1.2](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/rtos/rtthread/components/net/lwip/lwip-2.1.2/COPYING) | BSD-3-Clause。源码保留版权、条件和免责声明，二进制分发在随附材料中重现上述内容，不得借作者名义背书 |
| [mbedTLS 2.28.1](https://github.com/OpenSiFli/SiFli-SDK/blob/v2.5.2/external/mbedtls_228/mbedtls/LICENSE) | 默认 Apache-2.0，履行同上义务，按文件核查例外 |
| [蓝牙栈预编译库](https://github.com/OpenSiFli/SiFli-Bluetooth/tree/9dac34e4e78de4323cb50fb61110b0d28bb0c037/lib)及 LCPU 闭源固件 | 视为受限依赖。不能从 SDK 主体许可推定二进制再分发权。须向原厂核实 NDA、芯片使用范围、固件链接和再分发授权。闭源文件不入仓，授权不明确时不得发布包含它们的镜像 |

蓝牙子模块中[部分文件的专用条款](https://github.com/OpenSiFli/SiFli-Bluetooth/blob/9dac34e4e78de4323cb50fb61110b0d28bb0c037/include/avrcp_api.h)限用于思澈芯片，并限制对适用二进制的修改和逆向工程。需逐件核对适用范围，不能将单个头文件的条款外推到整个协议栈。

正式引入前在 [THIRD_PARTY.md](../../THIRD_PARTY.md) 登记来源 URL、版本、SHA-256、SPDX 许可标识、适用范围与分发限制。官方 TiRTC 包另在 [net/rtc/sources.json](../../net/rtc/sources.json) 固定平台、下载来源及 SHA-256，核验头库配套与 ABI。SDK、工具链和试验库不随仓库分发。

## 后果

按 T2 彩屏资源预算优先使用原生 C 界面和基础云通道。候选板资格不等于已支持实时语音。正式端口仍须验证重启登录、断网恢复、重复通挂、长通话与资源回收。OTA、休眠唤醒、视频和额外媒体通道分别验收，未验证的能力保持关闭。
