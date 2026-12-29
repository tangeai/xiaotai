<!-- SPDX-License-Identifier: MIT -->
# app/lua_ui · 受限 Lua 界面运行时

① 层模块。让一个 `.lua` 文件描述一套界面：脚本只搭页面、绑定状态、响应触摸和按键，动画交给 LVGL，脚本不逐帧画。写界面看 [API.md](API.md)，示例在 `examples/`。

## 组成

| 文件 | 职责 |
|---|---|
| `include/xiaotai/lua_ui.h` | 打开、挂载、更新、按键、出错原因、用量、关闭；宿主函数表 |
| `include/xiaotai/ui_switch.h` | 内置 C 界面与 Lua 界面的双向热切换、出错退回、主键救援、脚本没画的来电/联网/绑定由内置界面接管 |
| `src/lua_ui.c` | 虚拟机生命周期、内存记账、指令与时间预算、分拍、清单校验 |
| `src/node.c` | 声明式节点、绑定、动画、页面、骨架组、片段、像素画的绘制 |
| `src/contract.c` | 脚本能看见的状态名和动作名，与 `ui_contract.h` 一致；以后应由契约生成 |
| `src/keys.c` | 键名表与宿主声明的键；打开脚本时查旧键名，报出行号和新名 |
| `src/lib.c` | 自写的受限标准库 |
| `src/shape.c` | 矢量路径栅格化与内置图标 |

## 依赖

- 公共基础：只用 `xiaotai/ui_contract.h` 的快照与 `xiaotai_ui_post()`。
- LVGL 9.5。软件绘制需要 `LV_USE_FLOAT`、`LV_DRAW_SW_COMPLEX`、`LV_GRADIENT_MAX_STOPS` 不小于 4。
- LVGL 私有头，升级 LVGL 时要重看：`draw/lv_draw_private.h`、`draw/lv_draw_image_private.h`、`draw/lv_image_decoder_private.h`（像素画）。`tests/lua_ui_turn_test.c` 还用链接器的 `--wrap` 给三个 LVGL 函数加假耗时，并让对象和定时器按次数建不出来，macOS 的链接器不支持，那里不登记这一组。
- Lua 5.4 核心：从 `product/third_party/lua/core.cmake` 引用源码清单，不改第三方文件，也不链接它的标准库。编译定义 `LUAI_MAXCCALLS=40`（2.x 应用是 24，嵌套页面不够用；要取 10 的倍数，否则 Lua 没有余量报出超限）；两者分属不同组件，互不影响。同一固件不要同时链接两份核心。

## 规则与边界

| 规则 | 做法 |
|---|---|
| 256 KB | 虚拟机堆、位图、每个 LVGL 对象的估算占用一起记账，超限当场停止脚本 |
| 单次回调 | 脚本自己连续跑 20 ms，或 40000 条指令（跨拍累计）；建节点的时间另算，全部加起来 1 秒（`LUA_UI_SPREAD_US`）。加载和搭首页不分拍，各给 400000 条指令、1.5 秒（`LUA_UI_LOAD_US`），建节点算在内。每 250 条指令检查一次；C 函数按工作量折算指令，长循环绕不过去 |
| 分拍 | 见下一节 |
| 沙箱 | 没有 `io os package require load debug coroutine pcall setmetatable`；只收文本，不收字节码 |
| 动作 | 只有契约里登记、清单里声明的动作；只能在用户操作的回调里发；会话代次用手指按下时那一份快照 |
| 出错 | 第一个错误后脚本不再运行；切换器在下一次 `ui_switch_tick()` 装回 C 界面 |
| 一次按下 | 只属于手指真正按下去的那个节点。LVGL 会给滑进来的、按住时露出来的控件补发长按和松开，这里拦掉（`lua_ui_t.touch`）；脚本没听到按下的节点也不给松开（`held`） |
| 按键里建的东西 | `key()` 里建的定时器、`ui.watch`、时间线归建的那一刻正显示的页；没有 `ui.pages` 或并排两组时不归任何页 |
| 键 | 键名和次序同能力表：`main vol_up vol_down ptt call aux1 aux2`。宿主用 `keys`、`full` 说这块板声明了哪些键、能不能跑完整界面，脚本读 `ui.keys.main`、`ui.full`。没声明的键宿主送来也不给脚本；没有声明表时不送任何键，`touch` 为假时忽略触摸。主键长按归系统，不给脚本。旧名 `contact volume_up volume_down` 不再送，脚本里写了就报错并指出新名 |
| 按住说话 | 按住期间打开的话筒，在节点被删、换页、出错、卸载、被接管时一定会关上，正常松手而脚本没写 `on_release` 时也一样：先补一次松手给脚本，脚本不能运行就由运行时发停止动作。动作队列忙，或 AI 会话号还没出来时，每 50 毫秒再试，最多 1 秒，界面卸载了也接着试 |
| 数值 | 进 LVGL 之前逐个查范围。圆角封在 900（LVGL 9.5 的 `circ_calc_aa4` 从 922 起有些半径会越界读写），阴影的角缓冲封在 200×200 |
| 变量 | 读写没声明的全局变量会报错并给行号 |
| 没有的名字 | 读 `ui`、`string` 等里没有的名字得到 `nil`，脚本可以先问再用；同一行因此出错时，报错里说出这个名字；悄悄读到的，日志里最多说 8 句 |
| 源码 | 跳过开头的 BOM；不是 UTF-8 就拒绝并指出行号；报错和文件名太长时按整字截断 |
| 计时 | 契约里四个秒数在读快照时现算，不涨 `revision`。`lua_ui_is_news()` 把它们也算作变化，切换器和脚本都用它；脚本只为自己声明过的秒数刷新，`ui.watch("revision")` 不受影响 |
| `ui.every` | 按原定节拍走，来晚不往后推，漏掉的不补 |
| 救援 | `ui_switch_rescue()` 只写一个原子标志，任何任务都能调，不等锁 |

调用 `ui_switch_*` 和 `lua_ui_*` 的任务，栈不要小于 32 KB，可以放在外部 RAM。最费栈的是源码嵌套：按 ESP32-S3 的栈帧算，编译一份套到上限的坏脚本约用 18 KB，还要加上 LVGL 和任务自己的部分；3.0 主题默认的 16 KB 不够。脚本函数套脚本函数（`table.sort` 的比较函数、`ui.bind` 的函数、`go` 和 `add` 当场搭的页面函数、`play` 当场回来的 `done`）合计最多 8 层，每层 0.4～0.8 KB，不到 7 KB，片段播放器自己用的另算。这些是按目标编译结果估算的，实板余量还没有量过。

LVGL 的 `LV_USE_ASSERT_MALLOC` 打开时，LVGL 自己的堆耗尽会停在断言里（默认是死循环），脚本预算救不了。运行时已经把脚本能引出的大块申请封住，但别处用光了 LVGL 堆时仍会遇到。上板时 LVGL 堆要留出 256 KB 以上的余量，或关掉 `LV_USE_ASSERT_NULL` 和 `LV_USE_ASSERT_MALLOC`：运行时和切换器建不出页面、节点、定时器时报 `LUA_UI_MEMORY` 并退回，内置界面一时也建不出来就每拍再试（`lua_ui_turn` 的 `no_object` 用例）。样式、绑定这些更小的申请失败时 LVGL 自己怎样处理，还没有逐个核对。

## 一次建很多节点时怎么分拍

最外层的回调跑在一条 Lua 协程上。这一拍过了 8 ms（`LUA_UI_TURN_US`；宿主没给时钟就按 8 个节点）就让出，由一个 LVGL 定时器在下一轮接着做；文字断行和排版放到回调结束以后，也分批做。脚本照常从上往下写，不知道自己被分过拍。

- 新页没建好之前藏着，屏幕上一直是旧页，旧页的动画照走。改到一半的画面用推迟 LVGL 刷新定时器的办法压住，不露半成品。
- 做到一半时来的按键、点按、松手、到点的定时器按先后排队；状态只留最新一份。直接写动作名的按钮不排队，当场生效。来电接管、卸载、出错时当场收尾，并关掉按住时开的话筒。
- 看该不该让出的地方有两处：写完一个节点描述，建完一个节点。页面函数由 `pages:go()` 用 `lua_callk` 调，里面同样能让出。只算不建的长循环没有让出点，仍受 20 ms 和 40000 条指令约束。
- Lua 垃圾回收走小步（每分配约 1 KB 走一步，默认是 8 KB）。默认步长在脚本只有几十 KB 时，一步就能扫完整个堆，耗时会算进脚本连着跑的时间。
- `mount` 和起始页不分拍，走加载预算。
- 用量里的 `turns_peak` 是最多分过几拍。单独一次 LVGL 排版或一张大图的栅格化拆不开，仍可能超过 8 ms。

## 滚动框和像素画

- 能滚动的框自己接手指，拖动时不会碰到叠在后面的按钮；点在框的空处，算点到装着它的那一层。
- `ui.sprite` 不用 LVGL 的缩放。LVGL 按像素中心取样再插值，放大后首尾两格会少半格。这里登记一个图片解码器，绘制时一行一行现算每一点落在哪一格，所以放多大都不多占脚本内存；带旋转、缩放时用逆矩阵取格子。解码器在第一个界面挂载时登记，最后一个关闭时注销。

## 没有外部内存的板

组件的 `CMakeLists.txt` 在没有外部内存的目标上直接停止配置。主机测试可单独开启，产品按需接入。

## 验证

指定 LVGL 9.5.0 并开启可选的 Lua 主机测试。该配置会为 LVGL 启用浮点、四个渐变色标和所需字体。

```bash
cmake -S tests/host -B .local/lua -DXIAOTAI_HOST_LVGL9=/path/to/lvgl-9.5.0 -DXIAOTAI_HOST_LUA_UI=ON -DXIAOTAI_HOST_SANITIZE=ON
cmake --build .local/lua --target lua_ui lua_ui_hw_control lua_hw_control_replay
ctest --test-dir .local/lua -R '^(lua_ui$|lua_ui_hw_|lua_hw_control_replay|lua_ui_needs_external_ram)' --output-on-failure
```

| 测试 | 看什么 |
|---|---|
| `lua_ui` | 沙箱、预算、绑定、动作、松手、滑进滑出、热切换、滚动框、像素画逐像素核对；`examples/` 四套样板走遍全部场景，再各注入语法错、运行错、指令超限、一帧太久、内存超限，核对退回和回收 |
| `lua_ui_hw_control`、`lua_hw_control_replay` | 控制事件字段、脚本回执与默认确认、脚本异常、代次、无视频连接和队列满 |
| `lua_ui_turn` | 分拍：每拍封顶、不露半成品、排队次序、半路来电、半路卸载、死循环照停 |
| `lua_ui_needs_external_ram` | 没有外部内存的目标要在配置阶段停下 |

毫秒上限在主机上用假时钟核对逻辑，板上真实耗时要另外实测。

LVGL 和它的配置都用 `xiaotai_ui_core` 那一份（`app/ui_core/host/lv_conf.h`）。显式开启 Lua 测试却未提供有效的 LVGL 目录时，配置阶段会报错。
