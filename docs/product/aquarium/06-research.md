# 研究依据与可选方案

> **版本与范围说明**：第一期已落地一对一到访与本地模拟（详见[2.x 一对一首版实现](11-local-mvp.md)与[版本状态](12-current-status-and-rtc-apps.md)）；本文保留技术选型调研与 2.x 动效预研依据。

查阅日期：2026-12-06。以下链接均实际联网读取官方/原作者正文；不以搜索摘要或泛博客作为唯一依据。版本化页面用于对应现仓库，`stable/latest/main`文档变化时实施前需再锁版本。研究是方法借鉴，不是这些产品/运行时已移植到小钛的证据。

## 成熟做法如何裁剪到MCU

| 一手来源 | 核实内容 | 采用与不采用 |
|---|---|---|
| [Nintendo：Animal Crossing岛屿互访礼仪](https://play.nintendo.com/news-tips/tips-tricks/animal-crossing-new-horizons-tips-tricks-etiquette/) | 房主/访客、受邀访问、朋友同处一岛的产品模式 | 借鉴“自己的家+去朋友家”，不照搬其人数、网络或商业服务到MCU |
| [Unity Addressables 1.20：内容更新](https://docs.unity3d.com/Packages/com.unity.addressables@1.20/manual/ContentUpdateWorkflow.html) | 构建生成catalog/hash/bundle，已存在未变资源可复用 | 借鉴manifest+内容hash+缓存；不加载Unity AssetBundle/引擎 |
| [Unity：远端内容分发](https://docs.unity3d.com/Packages/com.unity.addressables@1.20/manual/RemoteContentDistribution.html) | 静态/动态内容分组、变更包增量下载 | 用小型独立资源blob；GitHub是开发期分发，设备RTC只补缺失资源 |
| [Godot 4.5：资源包/补丁/mod](https://docs.godotengine.org/en/4.5/tutorials/export/exporting_pcks.html) | 资源可以与程序分离，mod需要约定预期目录结构 | 借鉴公开包契约与独立贡献；不直接接收PCK/ZIP或其中可执行场景脚本 |
| [Glenn Fiedler原文：Snapshot Interpolation，2014-11-30](https://gafferongames.com/post/snapshot_interpolation/) | 低频网络状态可在接收端缓存插值，处理丢包/抖动 | 取低频权威状态+本地插值；不照搬射击游戏物理/高频网络量 |
| [Fiedler：Deterministic Lockstep，2014-11-29](https://gafferongames.com/post/deterministic_lockstep/) | 输入锁步依赖严格确定性，跨平台浮点存在困难 | seed只驱动固定程序目标，仍有权威snapshot纠偏；不为鱼缸做锁步引擎 |

A（标准参数）、B（参数+可选图片）、C（脚本）的产品取舍见[PRD](01-prd.md)。产品设计选定路线 B 分阶段：第一期内置基础包，第二期再评估图片包与 RTC 分发；脚本运行时不作为第一期默认。这是基于 MCU 可控成本与社区复用的设计，而非引入桌面游戏引擎。

## 显示、资源与板型的一手约束

- [LVGL 8.3 Images](https://docs.lvgl.io/8.3/overview/image.html)：图像可内置变量或文件；自定义decoder有info/open/read/close，可逐行解码；压缩尺寸不能代表解码工作集。采用开发期转码与受限运行时格式，解码cache设上限。P4当前依赖清单为LVGL 8.3.*，不要用v9数据结构ABI传资源。
- [LVGL 8.3 Display interface](https://docs.lvgl.io/8.3/porting/display.html)：draw buffer可小于屏幕，双缓冲用于渲染/刷屏并行；direct/full-refresh需要对应全帧buffer。预算分开draw与scanout，不能笼统说“LVGL只要30KiB”。
- [ESP-IDF 6.1.1 S3 external RAM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-guides/external-ram.html)：PSRAM有cache/flash访问限制；DMA描述符不可在PSRAM；DMA带宽与CPU竞争。保留内部DMA/连续堆并实测flash写入期间音频行为；虚拟映射上限不是板上RAM容量。
- [ESP-IDF 6.1.1 P4 external RAM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-guides/external-ram.html)：外部内存由能力分配器管理，任务栈默认内部；PSRAM映射/访问与配置受限制。P4显示/DMA具体缓冲按实际驱动检查，不套S3全部假设。
- [M5 CoreS3](https://docs.m5stack.com/en/core/CoreS3)：ESP32-S3、16MB Flash/8MB PSRAM、320×240屏、ES7210双麦与AW88298扬声器等是该型号规格，不等于空闲预算。
- [M5 CoreS3-Lite](https://docs.m5stack.com/en/core/CoreS3-Lite)：官方列S3、16MB Flash/8MB PSRAM、320×240、双麦/扬声器、其电源/机械配置；仓库有对应板型。它与CoreS3应分别确认，不因名字相近合并硬件身份。
- [M5 Core2](https://docs.m5stack.com/en/core/Core2)：芯片为ESP32-D0WDQ6-V3（非S3），音频/电源器件也不同。仅说明M5不能当单一平台；未认定该板已受当前小钛支持。

上述官方标称规格与仓库board.json只是规格/清单证据；实际余量、DMA可用、声音质量和帧率均待实板。资源档与公式见[技术预算](02-technical.md)。

## Room、语音与自定义数据契约

[官方Room设备集成](https://docs.tange.ai/products/room/guides/device-integration.html)规定SDK启动后WHIP建连、join_room、协商输入输出音频、流1和命令0x2200；[官方Room信令](https://docs.tange.ai/products/room/api-reference/signaling.html)列join/leave/snapshot/mic/成员事件，并明确set_mic_state只是状态同步。本报告使用这些契约复用Room。

两份页面未公开任意app-data广播方法；因此SDK SendCommand存在不能证明Room广播存在。xiaotai-server的多人对讲文档说明TiRTC混音，但混音媒体服务本身实现不在该仓库。真实三台及总四台互听、mix-minus、自定义数据广播、大小/顺序/速率仍需G1验证，不能从标题或“P2P”一词推断。

## 脚本运行时：可行不等于可默认执行

| 方案 | 可强制的边界 | 不能据此保证的事 | 对小钛建议 |
|---|---|---|---|
| C/C++编译期扩展 | 构建审查、固定API、静态配额 | 同地址空间原生代码没有语言级沙箱 | MVP使用，贡献者代码受review；包本身不含代码 |
| Lua 5.4 | 独立state的自定义allocator可拒绝超额分配；count hook可按Lua指令中止；只暴露白名单API | hook不计阻塞C函数耗时；标准库/原生扩展会打开权限；同进程不是OS隔离 | 后期若需要，优先小范围受信行为脚本实验；禁止自动RTC脚本 |
| MicroPython | 独立GC heap可规划、自动GC；可裁模块 | GC不是逐脚本安全边界；未从已读官方内存文档获得默认硬指令配额保证，native/viper或底层模块不能视为无权限 | 不作为不可信社区脚本默认宿主 |
| WAMR/WebAssembly | pool allocator、线性内存max、operand stack、受控imports；现main API提供instruction count limit/terminate | 执行模式/构建选项必须核实；native imports仍可阻塞/越界，异步终止有平台条件；并非MCU进程隔离 | 比较可选实验，需S3/P4目标构建与对抗测试，默认不带WASM/WASI |

Lua依据：[5.4官方手册](https://www.lua.org/manual/5.4/manual.html#lua_newstate)的lua_Alloc/lua_newstate、[lua_sethook](https://www.lua.org/manual/5.4/manual.html#lua_sethook)的LUA_MASKCOUNT。独立state全分配经过自定义allocator；hook只在Lua指令执行时触发。不能只写“沙箱”而开放io/os/debug/package/loadlib等标准接口。

MicroPython依据：[官方Memory Management](https://docs.micropython.org/en/latest/develop/memorymgt.html)，GC堆及root管理。该页面为开发版；没有测量或承诺“几十KB就足够整个鱼缸+语音”。

WAMR依据：

- [Embedding](https://github.com/wasm-micro-runtime/wasm-micro-runtime/blob/main/doc/embed_wamr.md)：Alloc_With_Pool。
- [Memory model](https://github.com/wasm-micro-runtime/wasm-micro-runtime/blob/main/doc/memory_tune.md)：global/operand/linear分区。
- [wasm_export.h](https://raw.githubusercontent.com/wasm-micro-runtime/wasm-micro-runtime/main/core/iwasm/include/wasm_export.h)：instruction_count_limit与terminate。

实际移植须锁commit并验证所选interpreter/AOT路径确实执行配额；不得把文档main的符号当当前小钛已链接。

### 若后期启用，必须真实实施的限制

仅用户开发期/本机明确安装，固定签核版本/hash；RTC自动资源管线拒绝脚本类型。每app独立VM实例，禁文件/网络/系统/任意原生模块、动态load/FFI/指针；只提供有界draw/参数读取/发送“意图”API，不能开麦、开门或直接写设备。每tick指令限额+宿主deadline，所有host函数无阻塞且独立限时，allocator/linear-memory硬上限，递归/栈界限，超限卸载退回标准动画。输入大小、生成对象数量、消息频率也要配额，不能只限VM堆。

可研究的初始实验预算：Lua heap64KiB、每tick10000条VM指令、宿主耗时≤2ms；WASM linear memory2页=128KiB且不可增长，VM总pool额外预算256–512KiB。**这些是需验证的限制目标，不是VM真实占用成绩或足够保证**；如初始化/加载无法满足，拒绝启用。死循环、超大字符串、递归、GC、阻塞native调用、损坏bytecode必须分别测试，保留watchdog但不靠重启整机充当正常隔离。

因此第一期使用内置基础鱼/海藻/颜色/图集/场景元素，第二期B开放自定义图片包与受限数据；C仅保留后期研究方向，不把复杂VM塞进所有板固件。

## 320×240 鱼缸动效预研 · 2026-12-07

范围是 CoreS3-Lite 本地渲染，以 build.162 为对照。下列近似已独立实现并构建到 build.164。原生、宿主和板上证据见[当前状态](12-current-status-and-rtc-apps.md)。

| 目标 | 可用做法 | 小钛首轮试验 |
| --- | --- | --- |
| 水草随流摆动 | 鳗草具有细长带叶。柔性叶片受水流拖曳，沿叶长弯曲并滞后。 [NYSDEC 鳗草](https://dec.ny.gov/nature/waterbodies/oceans-estuaries/seagrass-management) · [Luhar 与 Nepf 的柔性叶片实验](https://dspace.mit.edu/entities/publication/6502a334-04fd-4ea7-a556-06a85dd207e1) | 固根，以同一缓流的两组低频相位和叶片滞后驱动少量曲线节点。渲染带叶并收尖，稳定种子控制日增量。自动布局第 3、6、9 个有效日各最多增加一丛近根新芽，已有根坐标保留。 |
| 鱼有推进、滑行与成长 | 持续漫游可用渐进转向，摆尾后可滑行。成长借用渐近曲线的递减形状。 [Reynolds 转向行为](https://www.red3d.com/cwr/papers/1999/gdc99steer.html) · [FAO 渐近成长曲线](https://www.fao.org/4/x5685e/x5685e03.htm) | 原有四种简笔轮廓和尾形继续共用 AQV1。核心限制角速度变化，渲染由加速与滑行速度控制尾摆，弯曲沿身体向后传播。实际吃到的累积量驱动封顶的二次缓出，任何记录的尺寸均不小于旧直线规则。 |
| 水有深度和微动 | 水面波动可在水下产生低对比度焦散。 [GPU Gems 水下焦散](https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-2-rendering-water-caustics) | 使用原创亮度表和既有正弦表，保留昼夜底色。自家最多两块，每 330 毫秒更新，通话期间减为一块，入场水景换色期间暂停。只使纹理旧、新包围盒失效。 |

2.x build.164 预研采用仓库内原生定点运算和原创 LUT，依赖保持原样。ASCII Aquarium 的画法仅作风格参考，未引入外部代码或素材。实验和成长公式用于选择近似形状与响应，参数按 320×240 交互预算确定。

同轨迹的 300 帧宿主回放中，自家 p95 待刷像素从 19,178 增至 19,600，成熟双鱼从 37,412 增至 38,355。以 40 MHz、RGB565 换算，成熟双鱼 p95 的纯像素线速下界为 15.3 毫秒。实际 LCD 刷新时序、语音并行播放欠载和回声消除仍需真板通话证据。
