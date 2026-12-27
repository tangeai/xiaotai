# ADR 0006　3.0 组装根（Composition Root）与跨层装配边界

- 状态　提议
- 日期　2026-12-27
- 取代　无

## 背景

[PRD v2.1](../framework/architecture/prd-framework-architecture.md) 第 1.4、5、6 节规定了运行时依赖方向。启动时需要同时选择界面、业务、传输、媒体与外设实现。把这些实现的声明汇入 `common/framework/include/xiaotai/live_assembly.h`，会让只依赖公共基础的模块也能直接调用其他层。

`core/cloud/assembly/live_start.c` 已超过 2,400 行。启动接线、联网重试、绑定、恢复出厂和联系人同步共用文件级状态，改动任一流程都可能改变启动次序或提前确认试运行固件。

## 决定

### 唯一组装入口

推荐在仓库顶层设 `assembly/`，由它实现平台无关的 `xiaotai_app_start`。备选的 `products/<id>/assembly/` 会把源码引入只存清单的产品目录，且各产品需分别维护启动次序和检查范围。顶层入口可共用一套接线逻辑，由生成配置选择实现。每个构建只链接一个组装根。

只有组装根可为依赖注入同时引用下列公开装配契约。各层不得反向包含组装根头或链接其内部实现。`firmware/` 仅通过 `xiaotai/app_start.h` 调用平台无关的启动入口和健康查询，Linux 前台进程入口也纳入这一契约。运行时调用仍遵守依赖矩阵，注入的回调也必须属于调用方获准使用的契约。

`firmware/` 完成最小平台初始化后调用入口。`products/` 只存清单。组装根按生成配置创建实例、连接控制口、注入回调并依序启动。停止或部分启动失败时，先解除回调，再按依赖逆序释放已取得的资源。根只保存生命周期所需的句柄和注册信息，禁止保存业务状态机、重试计数或定时策略，也不得解析协议。

### 组装根的依赖矩阵

在引入首个组装源文件前，独立评审门禁变更。将 `assembly/` 作为独立调用方加入 `tools/check_3_0_boundaries.py` 的扫描范围和模块矩阵，并纳入 `tools/arch_metrics.py` 的源码、头和构建文件扫描。以下限制仅适用于组装根，未列入允许范围的依赖一律禁止。

| 规则 | 允许 | 禁止 |
|---|---|---|
| CR-01 公开依赖 | C 标准头、生成的产品配置、公共基础原语、界面契约、⑦ `port_base`（限 `PORT_BASE` 列出的公开头），以及 ① app、② core、③ arb、④a net 与 net_api、④b media、⑤ hal 已登记的公开装配头 | 各模块其他入口、混合禁用头、RTC 内部接口、媒体插件、板表、固件实现和旧版目录 |
| CR-01 硬件与私有依赖 | 硬件能力只经 ⑤ 的公开契约注入 | ⑥ drivers、⑦ port 私有实现、⑦ `port_hw_net`、任何其他模块的 `src/` 或内部头。禁止用相对路径、私有搜索路径、手写 extern 或弱符号绕过 |
| CR-02 平台隔离 | 平台无关的能力值 | 芯片名、器件型号、RTOS 名、原厂 SDK 头和 API |
| CR-03 网络隔离 | ④a 提供的装配入口与只读值 | `port/http.h`、`port/mqtt.h`、云端 REST 路径、MQTT Topic、底层传输和裸透传符号 |
| CR-04 传输隔离 | 经 ④a 选择传输实现 | TiRTC 头与 `TiRtc*` 符号，仅 `net/rtc/tirtc/` 可用 |

### 声明随提供方归属

`common/framework/include/xiaotai/` 中与装配有关的共享内容仅保留纯值类型、错误码、事件和基础原语。`common/` 公开头禁止声明 ①、②、③、④a、④b、⑤、⑥、⑦ 的函数。按实现提供方拆分声明，调用方只包含获准使用的头。

| 提供方 | 公开头位置 | 代表职责 |
|---|---|---|
| ① 界面 | `app/*/include/xiaotai/*_live.h` | 安装界面、创建应用 |
| ② 业务 | `core/*/include/xiaotai/*_live.h`（不含媒体） | 安装业务、登记业务回调 |
| ④a 网络（`net`） | `net/include/xiaotai/*_live.h` | `net/src/` 的 `xiaotai_net_live_snapshot`、`xiaotai_net_live_module`、`xiaotai_net_live_boot_network`、`xiaotai_net_live_profiles`、`xiaotai_net_live_profile_row`、`xiaotai_net_live_profile_submit`、`xiaotai_net_live_retry` 和 `xiaotai_net_live_boot_wifi_saved` |
| ④a 云服务（`net_api`） | `net/api/include/xiaotai/*_live.h` | `net/api/src/` 的 `xiaotai_net_live_pump_get` |
| ④b 媒体 | `core/media/include/xiaotai/*_live.h` | 提供视频源、复制视频帧 |
| ⑤ 外设 | `hal/include/xiaotai/*_live.h` | 准备外设、报告可用能力 |

`net/include/xiaotai/*_live.h` 的模块外使用者仅限组装根。② 不得直接或经聚合头访问 `net`，只消费获准的 `net_api` 服务和注入的只读快照。`xiaotai_net` 不因拆头而包含或链接 `xiaotai_api`。两组头使用不同文件名，只共享必要的值类型。

`common/framework/src/live_accel.c` 的全局注册表随调用方迁移而删除。`xiaotai_live_accel_register` 与 `xiaotai_live_accel_get` 一并退场。⑤ 提供可选加速操作表和上下文，组装根在安装显示面时注入 ①，卸载界面后才释放上下文。① 不直接查询 ⑤。

独立接口 PR 先新增归属头，同步登记 `tools/3_0_header_layers.json`。旧 `live_assembly.h` 冻结存量声明，最多保留一个发布版本。CR-01 按词法扫描包含指令，旧头不以条件编译或其他方式转发各层头。按提供方迁移使用者，最后一个旧使用者迁出后，在独立接口 PR 删除对应旧声明。共用值类型先提取到中立头，避免重复定义。旧头引用清零后删除空头并移除头层登记。用 M10 和引用清单核对进度，不新增双轨或边界例外条目，遵守 R1 的 `ledger_growth: 0`。

### 启动与业务分离

将 `live_start.c` 的接线迁入组装根，业务状态留在 `core/cloud/`。每个状态机独占自己的状态，按事件处理转换，跨模块只使用公开契约。

| 模块 | 状态与转换 |
|---|---|
| `online.c` | 联网、登录、重试、档案上报及当前会话的接受结果 |
| `binding.c` | 绑定请求、本地确认、取消和身份变更 |
| `factory_reset.c` | 停止会话、清除数据、完成或失败 |
| `contact_sync.c` | 同步请求、结果提交、丢弃过期结果 |

其余装配文件按生命周期和业务职责拆分。

- `app/companion_ui/src/companion_start.c` 保留 ① 的应用工厂、引擎和主题描述，通过公开提供函数返回选项及清理回调。状态面板回退走 ① 公开契约，移除跨目录私有头。组装根选择工厂，在根内完成 `xiaotai_live_options_resolve` 和 `xiaotai_live_options_install` 的校验、默认选择与保存，取消对外安装入口。① 不再启动框架。平台直接调用 `xiaotai_app_start`，删除 UI 和云模块中的 `xiaotai_esp_app_start` 定义及全部引用。
- `core/cloud/assembly/live_process.c` 的进程启停、显示面接线和失败清理迁到组装根。迁移前先通过独立接口 PR 将 `xt_live_process` 对应的进程入口、参数与回调契约纳入 `xiaotai/app_start.h`。随后 `firmware/linux/app/main.c` 改用该公开入口，移除对 `live_process.h` 的依赖。前台循环与首帧快照等待归 ① 的前台适配器，根只调用生命周期钩子。`hal/src/surface.c` 留在 ⑤，`xiaotai_live_surface_open/close` 由 ⑤ 公开装配头声明。根先打开再安装，停止刷新并卸载后关闭，失败路径也只关闭一次。
- `core/cloud/assembly/live_station.c` 的网络快照、配置行读取、提交和重试适配归 ④a 的 `net/src/`。② 保留本地授权、动作校验、事件订阅与业务视图更新，通过公开服务契约提交意图。组装根注入适配器，② 不接触网络实现头。

从 `core/cloud/CMakeLists.txt` 的所有构建分支删除 `../identity/src` 与 `../live/src`（原 `../desk/src`）等跨模块私有搜索路径。缺失的能力先单独评审公开契约。NTP 服务器与时区由产品清单或平台配置提供，经生成配置注入时间服务。业务与组装根均不得硬编码 `ntp.aliyun.com`、`CST-8` 或隐式回退到这些值。

### OTA 启动健康与回滚确认

保留 [启动健康查询契约](../../common/framework/include/xiaotai/app_start.h) 与平台确认钩子，兼容 [#406](https://github.com/tangeai/xiaotai/issues/406)。组装根在每次有效启动前将健康结果重置为 `PENDING`，接入启动结果和在线状态机的只读健康快照。启动返回后，平台仅对待确认镜像调用非阻塞的 `xiaotai_app_ota_health()`。

- 启动失败返回 `START_FAILED`，平台停止轮询。启动未成功完成、初始绑定或自动联网来源尚未查明时保持 `PENDING`，轮询最多每秒一次。读取失败不能当作无绑定或无网络。
- 启动时已绑定且有可用自动联网来源（含备用和导入配置）时，只有云端接受本次启动、当前身份、网络和登录代次的设备档案，才可返回 `READY`。断网、拒绝、过期回包、后续解绑或联系人同步成功均不能代替接受。
- 启动成功且初始事实均已确定，若初始未绑定或确无可用自动联网来源，开机满 10 秒才可返回 `READY`。该时限不替代已绑定且具备联网来源时的云端确认。
- 仅 `READY` 允许平台复核运行分区仍待确认并执行确认。确认成功才取消回滚。未知结果、启动失败或确认失败均不得解除回滚保护。组装根和在线状态机都不得直接写分区。

## 后果

### 迁移与回退

本决策经代码所有者批准后，先以独立接口 PR 拆头并保留旧入口，再逐项迁移调用方、提取状态机、切换组装入口和配置来源，最后单独删除兼容头。涉及清单 Schema、依赖登记或检查规则的变化须先独立评审。每个实现 PR 保持可构建，一次只切换一个职责，同一资源只能有一个启动者和一个确认者。

若发生重复启动、回调越过实例寿命或健康判定变化，撤回引入该变化的实现 PR，沿用已合入的公开契约。存在后续依赖时按合入逆序撤回。旧声明删除后发现遗漏，单独修正遗漏的调用方，使其使用归属头。不得借回退增加跨层声明、放宽检查或跳过 OTA 确认。

### 验收与防回退

- 运行 `python3 tools/check_3_0_boundaries.py`，核对公开头归层、依赖矩阵和例外台账。新目录须纳入扫描，并核查各构建目标的私有搜索路径。不得利用目录未被扫描来绕过检查。 用正反用例验证公开接线可编译、② 引用网络装配头及根引用私有头或底层端口均被拒绝。
- 运行 `python3 tools/arch_metrics.py --diff origin/3.0`，要求零退步。M7 中本次装配引入的公共头跨层声明与私有引用归零，M10 的旧头引用层数和文件数归零，M9 不遗留兼容条目。
- M3 统计超过 1,500 行的生产文件，原巨型文件退场，组装根与拆出的单文件均不得超过该线。M11 跟踪 `core/live`、`core/desk` 占业务源码的比例，核对职责没有转移到这两个目录。M11 不衡量组装文件大小，另须逐文件核对行数和职责。
- 主机回归覆盖启动失败清理、重复启停、重连后迟到的档案回包、未绑定和无网络分支。沿用 [启动测试](../../core/cloud/tests/live_start_test.c) 和 [平台确认测试](../../tools/tests/test_esp_app_ota_confirm.py)。实现切换还须在代表性双槽板验证正常启动、确认成功和未确认重启回滚并记录结果。
