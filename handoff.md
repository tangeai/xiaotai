# 纯 Lua 鱼缸与 TiRTC 交接

**两台 M5Stack CoreS3-Lite（ILI9342C，ESP32-S3）最后实测均为 2.1.2+build.302。各自冷启动、读档和空闲长窗通过，接通后两边的正式 Lua 均退出，未达到 90 秒双向验收。build.304 是未试刷的单槽隔离基线；双槽已做离线原型，当前没有可用于实板验收的新候选。**

目标是在原有音频优先级和 DMA 内存配置下，让正式 Lua 鱼缸首次开页直接出画，保留投喂成长与非空存档，并在双麦开启的正式 TiRTC 通话中持续动画与 LCD 提交。鱼缸规则和场景资产由 Lua 包提供，宿主承担通用绘制、事务提交与音频。自 build.299 起原生鱼缸初始化、模拟、绘制和专用资产均在固件构建时排除；加载失败明示，可退出后从正规入口重试。共用 RTC 宿主保留。

## 本地分支与兼容边界

- 交接分支 `handoff/aquarium-pure-lua` 从技术提交 `603b87574440c9037bcd598b42ebcec9f473a19e` 建立，与本地及已缓存上游 main 的共同祖先为 `6889b72c0f456c46cd64bf738cf46a4402492417`。保留历史原始提交，便于按精确源码重放；默认分支保持原位。
- 正式包 `aquarm` rev.6，SHA-256 `533610071b324068b55821eab11699fe962c1bcc11def0a7b58ee94ab4eb879e`。Lua 存档使用 `scriptdual/s_aquarm`，原生档 `aquarium/state1` 独立保存。31201 曾通过正规装包将 rev.6 写入已确认空的非活动脚本槽，保留 rev.5、两套存档与旧槽。后续同版更新只改 OTA0 应用区（偏移 `0x20000`，大小 `0x700000`），两板有备份与整槽读回。
- build.302 源 `6f7d141a20e4d4718f622aefc56f826dcabb15d7`，OTA SHA-256 `6ea7efa1d6fc17eb298b262c83101f54cbacac6689ed1b7e823e056c85bb31ab`。build.304 源 `6b0d701ed121aa717c47906c3971d9b39f03e67c`，OTA SHA-256 `51318aefb8a06a275f965625346e616fc91a919a0492a69c411482306e0fdfd5`。两者历史构建均为 ILI9342C、ESP-IDF 6.1.1（`051e4c4eb20346e043cdd47bc388fde75ff8af63`）。逐帧保持 CPU 6 ms、UI 提交 146 ms、整帧 150 ms 的门槛。
- 链路索引：`62d2a55`／`157fc73` 保全早期 checkpoint、作用域与绘制过期处理；`347267d` 接通产品 UI 与通用场景 worker；`d1cebb9` 编译排除原生鱼缸；`811fcc3` 过期准入；`be962a4` 独立有界重开；`6f7d141` 修复旧显示与审批作用域交接；`c85597e`／`6b0d701` 隔离迟到与未交还 worker、补投喂槽变化判据；`b3cf4e5`／`603b875` 双槽和带效果退休回复的离线回归。

正式 Lua 入口与场景资产源码见 `product/lua_apps/aquarium_checkpoint.lua` 和 `product/lua_apps/aquarium_scene_spec.py`。执行槽和租约接口见 `product/src/xiaotai_script_lease.c` 与 `product/include/xiaotai_script_lease.h`。

下列证据链接以主项目根目录为基准。交付目录为 `output/validation/aquarium-two-slot-lease-offline/`。仓库只纳入本交接文本，原始录制、设备备份和身份值、凭据、大二进制均留在各自的原位置。

## 里程碑与首次开页

| 版本 | 已验证结果 |
| --- | --- |
| .293 · `347267d` | 固件与 rev.6 正常识别。21201 正规入口回执 applied、准入 OK，始终未提交正式首帧；150 ms 处处于 READY（stage 2）。原生兜底短窗 12.124 秒、231 次 LCD 提交，正式 Lua 步进 0。该次日志缺少 READY 前后分段。 [首帧报告](output/validation/2.1.2+build.293-fish-acceptance/21201/REPORT.md) |
| .294 · `9e37a10` | 21201 entry 1 冷读，至 worker 143.064 ms，只剩 6.936 ms；准备端点 174.173 ms，`business-open/load-expired`，UI 交接 48.826 ms，总 222.999 ms。entry 2 缓存对照，至 worker 16.266 ms，READY 63.257 ms，UI 交接 90.039 ms，总 153.296 ms；CPU 3.654+1.024=4.678 ms，仍越墙钟门。 [分段](output/validation/2.1.2+build.294-hil/21201/REPORT.md) |
| .295 · `5437b4f` | 有界准备、预取存档。主人现场实测游动与触摸投喂。21201 重启后原吃食进度和鱼龄准确冷读；首次开页在设备时间 9.568 s 仍未见 READY，随后 `load-expired`，语音服务就绪在 11.019 s。同 boot entry 2 首帧 137.771 ms／5.116 ms CPU，92.624 s、1,308 步／1,307 次 LCD。冷读已通过，首次正常打开仍失败。 [重启对照](output/validation/2.1.2+build.295-cold-readback/21201/REPORT.md) |
| .296 · `1fd003f`；.298 · `37c540e`／`e295053` | .296 服务就绪后仍有 157.497 ms 迟交，CPU 4.960 ms、READY→UI 42.867 ms；另一次早进启动门 2.425829 s，实际 attach→首帧 55.444 ms。.298 将 READY 提前到诊断日志与堆统计前，作为离线与链接对照；日志、堆锁和 Core 1 调度各占多少仍未知。归档没有 .297 或 .303 的独立验收结果。 [启动对照](output/validation/2.1.2+build.299-lua-only-hil/21201/REPORT.md) |
| .299 · `d1cebb9` | 纯 Lua 首板三个独立冷启动，attach→首次出画 40.416／143.064／70.742 ms，CPU 2.569／2.993／2.524 ms；两个早进入场另等启动门 1,622.388／1,480.551 ms。首个长窗 92.675 s、1,356 步／1,354 次 LCD。第二板首帧 35.799 ms／3.573 ms，初始空闲窗 92.524 s，但约 565 s 的保护退出使短窗不能算长期稳定。两端曾通话接通后退出。 [首板](output/validation/2.1.2+build.299-lua-only-hil/21201/REPORT.md) · [第二板与空闲复测](output/validation/2.1.2+build.299-duplex-retest/REPORT.md) |
| .300 · `811fcc3` | 21201 两次冷启动、原档冷读与约 594 s 长窗通过。31201 首帧 60.305 ms／2.422 ms，约 168 s 后连续帧 2502–2504 保护退出。2502 墙钟 159.256 ms 的 hook 过期，CPU 1.270 ms；2503 重开 5.505 ms 加业务 1.012 ms；2504 业务 5.747 ms 只余 0.253 ms，绘制实际 0.534 ms，合计 6.281 ms。2504 已提交业务未重做；2502 的 149.108 ms 离核等待无法归因。 [首板](output/validation/2.1.2+build.300-lua-only-hil/21201/REPORT.md) · [第二板](output/validation/2.1.2+build.300-lua-only-hil/31201/REPORT.md) |
| .301 · `be962a4` | 首次出画 21201 为 35.077 ms、31201 为 67.089 ms；长窗 610.937／610.830 s。31201 在一帧静默 hook 过期后实际观察到独立重开 CPU 4.980 ms，后续继续发布。到访时发起方撞旧显示作用域，审批方报 `checkpoint-input-conflict`；该次审批端具体谓词日志不足。 [首板](output/validation/2.1.2+build.301-lua-only-hil/21201/REPORT.md) · [第二板](output/validation/2.1.2+build.301-lua-only-hil/31201/REPORT.md) |
| .302 · `6f7d141` | 21201 正规第一次首帧 63.585 ms／CPU 4.119 ms，610.108 s 内 8,902 步、8,899 次 LCD、122 次保存、4 次保护跳帧；31201 为 68.047 ms／4.048 ms，614.175 s 内 9,037 步、9,033 次 LCD、122 次保存、8 次保护跳帧。两端原非空档冷读，长窗覆盖 168 和 565 s，正式 Lua 均无退出、有效发布 CPU 峰值 5.970／5.981 ms，发布龄峰值 118.770／128.267 ms，无缺样，未观测到独立重开。本版到访作用域处理奏效，但进入 active 附近触发了两种迟到失败。 [实板](output/validation/2.1.2+build.302-lua-only-hil/REPORT.md) |
| .304 · `6b0d701` | 用实际 proposal、检查点和票据判断旧结果，纯显示或结果已结算且有证据时可拒收并保留最后画面；不能证明的带效果提案明确拒收为未提交，保留处置需要。取消为协作式，单槽不能强杀或提前再用。旧 worker 迟交或一直未交，写回被拒，但新 Lua 进入仍会忙退；原生 RTC 宿主仍可独立。Debian 720 项（跳过 16）、真实 Lua 3×14,000 帧、音频与 ILI9342C 完整构建通过，实板未试。 [离线候选档](output/validation/2.1.2+build.304-candidate/m5stack-cores3-lite/REPORT.md) |

## 接通后的两条故障时序

build.299 已出现两种 wall 超时。21201 入 VM 时队列龄 128.770 ms，151.552 ms hook 过期，155.658 ms 被 UI 观察到，179.553 ms 返回、201.152 ms 交还，CPU 1.163 ms 有效。31201 8.878 ms 进业务 VM，225.643 ms 首见超时仍在执行，270.903 ms 有返回戳，305.138 ms 仍无交还，无完整 CPU 样本。另一次 31201 空闲次帧重开关联的尝试 CPU 为 6.108 ms；成功发布峰值 5.922 ms 看不到这条失败。 [build.299 对照与改进基线](output/validation/2.1.2+build.300-candidate/m5stack-cores3-lite/REPORT.md) · [空闲 CPU](output/validation/2.1.2+build.299-duplex-retest/REPORT.md)

build.302 的精确重放以各自入队为 0，设备日志中 active 与停机的设备时钟另外列出。两台时钟独立，无法用绝对值确定跨设备先后。

| 端点 | 作用域和接通 | 迟到和事务 |
| --- | --- | --- |
| 21201（发起方，entry 2） | scope 0→1 后，旧预备显示帧 1 被丢弃并保留画面。TiRTC 于本机 5,066,154 ms active；5,066,278 ms（+124 ms）帧 32 报 `checkpoint-expired-proposal`。 | 帧 32 在 0.424 ms 领取、0.856 ms 入 VM、3.420 ms 返回、3.751 ms READY。CPU 2.626 ms 有效，worker 探针范围内离核 0。UI 观察龄约 257 ms（毫秒日志估算），代码分支证实 ≥146 ms。非静默标志使原版不能安全丢弃；拒收发生于提交前，帧 32 未写状态、保存或发出请求，真实暂存字段和 UI 等待来源未知。 |
| 31201（审批方，entry 1） | `approval-deferred` 帧 63978 让位给同一当前令牌对应的合法同意，scope 0→1 后旧显示帧 63979 被丢弃。本机 4,330,695 ms 首次观察截止，4,330,707 ms active，4,330,794 ms（+87 ms）帧 63985 报 `worker-deadline`。 | 25.480 ms 领取、25.857 ms 入 VM；173.191 ms 仍在执行、337.949 ms 仍未返并触发 UI 停机，423.707 ms 才返回，516.669 ms 才关闭交还。CPU 为 `worker-in-flight`，没有有效完成样本；476.759 ms 是 Core 1 跟踪溢出统计，不能当 CPU 也无法定位哪个任务或锁。UI 没拿到可提交提案；同值保存回执发生于交还前，不能归于该帧。 |

此次两端确实接通，真实送／收／播增量分别为 21201 **1／0／0**、31201 **0／1／1**，仅见单方向单帧。末次两麦均关闭，合成音未触发。两端末次掉包、解码、I2S、AEC 错误及播放溢出均为 0，当前音频代次的 AEC 期限遗漏分别为 4／5。正式 Lua 均退出，后续 LCD 数值可能来自错误页；主人反馈「鱼缸加载失败，请返回后重试」。记录证明旧作用域保护和合法审批让位分支被触发，日志没有完整数值票据链，也没有见到 .301 的两项冲突。 [事件分析和复现](output/validation/2.1.2+build.302-lua-only-hil/INCIDENT.md)

## 内存实测与双槽模型

.298→.299 同配置 OTA 从 4,298,912 降到 4,277,824 B（−21,088 B），内部 `.dram0.bss` 从 101,264 到 100,640 B（−624 B），`.dram0.data` 与 `.ext_ram.bss` 不变。原生排除由实际 ELF 证实。Lua VM 分配、16 KiB 加载栈、包和场景计划以及 153,600 B LVGL 画布已用 PSRAM；LCD 6,400 B 传输缓冲和音频关键区保持原 DMA/内部配置。21201 在 .299 开机 pre-platform-worker 内部 RAM 当前空闲／最大块／全 boot 低水位为 16,539／7,680／9,100 B，PSRAM 当前空闲／最大块为 5,678,736／5,636,096 B。 [纯 Lua 内存分阶段样本](output/validation/2.1.2+build.299-lua-only-hil/21201/REPORT.md)

| build.302 实板样本 | 21201（B） | 31201（B） |
| --- | ---: | ---: |
| 空闲长窗 internal，采样最小 free／采样最小 largest／全 boot 最低 free | 28,023／11,776／9,100 | 26,371／11,776／9,100 |
| 空闲长窗 PSRAM，三项同上 | 5,627,420／5,505,024／5,626,332 | 5,627,408／5,505,024／5,625,384 |
| active 后末次快照 internal，当时 free／当时 largest／全 boot 最低 free | 28,699／13,312／9,100 | 27,035／7,680／9,100 |
| active 后末次快照 PSRAM，三项同上 | 5,583,092／5,505,024／5,544,356 | 5,536,852／5,373,952／5,504,180 |

双槽原型接通离线生产提交，独立 POSIX 线程和 VM 各持有自己的输入、截止、检查点、提案和时钟。原子租约标识阻止过期写回。工作者退役后仍保留其对象，另一槽从最近提交的快照开始；UI 单一提交并结算账本。32 轮回放覆盖旧 517 ms 迟归和迟归前新槽的真实 Lua 推进，隔离了旧投喂变化和与新槽数值相同的 RTC 票据；另有永久等待至判定后才解除的夹具。最多一个退休槽，两槽都忙时入场立即忙退，保留最近完整画面。另有 1,000 次混合 READY 压力，21201 非静默迟到及未决票据明确未提交；无效 CPU、超预算、混合效果和重复回复均不能写回。没有同 VM 并发或强杀。

- Debian 13.6 arm64 在 `603b875` 全量发现 **721 项，16 项跳过**；三轮各 14,000 帧真实 Lua 像素一致；RTC／音频 34 项、2 项跳过；双槽 ASan／UBSan 通过。两线程同时存活时真实 Lua 动态分配峰值 **26,804 B**（Linux 主机）。
- macOS arm64 复用 ESP-IDF 6.1.1 TLSF 算法做独立内存模型，外存池 512 KiB、内部池 32 KiB。外存两槽同活用量峰值 81,360 B，最低最大连续块 **434,176 B**（单槽为 450,560 B）；内部放入控制与 TCB 后最大块 30,720 B。池尺寸、分配顺序和元数据均属模型；这组真实 Lua 与主机模型口径各自独立。
- build.304 完整 ELF 单槽数据和同配置 Xtensa 可重定位链接核对：原型控制块与 TCB 224 B internal，双槽和双栈及 UI 账本与场景计划静态 52,000 B PSRAM。加两份各 32,768 B VM 上限后名义 117,536 B PSRAM，未包含生产并发取样、分配碎片和动态 RTOS 开销。当前没有双槽的 ESP 实物堆、栈高水位、DMA 或音频实时实测。 [原型、字节口径和检查证据](output/validation/aquarium-two-slot-lease-offline/REPORT.md) · [内存表](output/validation/aquarium-two-slot-lease-offline/MEMORY.json) · [测试摘要](output/validation/aquarium-two-slot-lease-offline/CHECK-EVIDENCE.txt)

## 离线复现

在本分支仓库根目录运行以下命令。全量及真实 Lua 正式结果采用已有 Debian arm64 环境。

```sh
python3 tools/tests/test_aquarium_lease.py
python3 tools/tests/test_aquarium_scene_slice.py
bash tools/check.sh

evidence="$HOME/Workspace/xiaotai/output/validation"
archive="$evidence/aquarium-two-slot-lease-offline"
(cd "$archive" && shasum -a 256 -c SHA256SUMS)
bash "$archive/heap-replay.sh" "$PWD" "$HOME/.espressif/v6.1.1/esp-idf"
```

用独立离线检出重放 .302 原始线索推导出的两条时序；脚本会核对精确 HEAD。可选链接探针需要已有 build.304 目标构建目录（含 `compile_commands.json`），把下列占位路径替换为本地目录即可。

```sh
incident_tree="$(mktemp -d)"
git worktree add --detach "$incident_tree" 6f7d141a20e4d4718f622aefc56f826dcabb15d7
bash "$evidence/2.1.2+build.302-lua-only-hil/deadline-replay/run.sh" "$incident_tree"
git worktree remove "$incident_tree"

probe_dir="$(mktemp -d)"
cp "$archive/xtensa-memory.c" "$probe_dir/"
python3 "$archive/link-probe.py" "$PWD" /path/to/build.304/build "$probe_dir"
```

交接核验已重跑双槽夹具、14,000 帧真实 Lua 场景检查及 .302 的精确提交回放。保存的 Debian 全量结果基于文档提交前的同一技术树。

## 接手顺序

1. **先解决 ESP CPU 取样所有权和独立调度。** 生产 `starter_script_profile_begin` 的全局单所有者 `s_owner` 和 Core 1 公用切换跟踪，已用提取的生产代码验证：旧 worker 不释放时，即使第二槽换模拟核也拿不到独立有效 CPU 样本。共享调度线程下第二槽不能领取；独立线程遇共享锁也错过截止。PSRAM 分配器仍可能共享锁，.302 的实际阻塞者未知。先做每 worker 可归属的有效 CPU/离核探针、队列和归还记录，跑同核、异核与实际分配锁对照，不能用墙钟填补无效 CPU。
2. **用生产入口证明双槽完整执行。** 把离线租约接进真正独立的 worker 与有界缓冲，保留 6／146／150 ms 和音频优先级。重放 173／338／424／517 ms 和永久未交还；覆盖双槽耗尽、并发进页、合法与旧 scope、晚到输入清理，验证带投喂、非空保存、RTC 的效果和回执只结算一次。迟到的带效果回复需要明确事务证据，不能盲丢或重新执行。量两个槽同活时 internal、PSRAM、DMA 的 free／largest／min 和两工作栈高水位，同时跑真实 Lua、长抖动、音频压力及完整 ILI9342C 构建。若共享依赖暂不能拆，优先评估由 UI 保留可重绘的完整画面并标明暂停，RTC 和挂断保持独立；现有 detach 会清画面，该替代当前只有路径和成本评估，动画也不能保证及时恢复。
3. **取得可追溯候选后再逐台验证。** 先 21201、再 31201，确认身份与空闲、备份、只更新应用区与整槽读回。至少三个独立冷启动覆盖服务起动时第一次正常入口和服务就绪后首次入口，区分进页、启动门、排队、VM、READY/UI 与 CPU。原非空档须冷读并核对投喂等持久字段；验证至少一段连续 90 秒正式 Lua/LCD，同时用约 10 分钟覆盖 168／565 秒历史故障点。专门标注实际 LCD 提交、触摸和目视证据的范围。
4. **同版逐台达标后才开始双向。** 两端同步录制就绪后，请主人任一台发起、另一端正常批准，两麦保持开启。连续 ≥90 秒两端实际 TX、RX、播放均增长，且同一正式 Lua 会话的步进与 LCD 都增长。录作用域和票据结算、双端帧墙钟和 CPU 有效性、堆的窗口与全 boot 低水位以及 underrun／AEC／溢出、退出恢复和存档。若重新失败，先保存两端精确阶段、输入与已提交证据，避免因接通或错误页仍刷新而误判通过。
