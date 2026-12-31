---
name: master-gate
description: 小钛 3.0 总控把关。提 PR 前、合入前、或现场出现说不清是哪一层的问题时使用：把改动逐个归到 PRD v2.1 模块，调用对应检查 Skill，核对依赖矩阵与受保护路径，汇总成通过、打回、待验证结论。
---

# 总控把关

> **推荐指南**：不按本指南的 PR 打回；认为规则不合理，提 PR 修改本文件和对应边界文档，评审通过即合入。
> 依据：[PRD v2.1](../../docs/framework/architecture/prd-framework-architecture.md)、[AGENTS.md](../../AGENTS.md)、[分层协作框架](../../docs/framework/分层目录与Agent-Skill协作框架.md)。

## 什么时候用

- 任何向 `3.0` 分支提交的 PR，提交前跑一次，结论贴进 PR 描述。
- 审核人合入前复核一次。
- 现场或测试发现问题，但说不清该哪一层修时。

## 输入

- 本次改动清单：`git diff --name-only origin/3.0...HEAD`
- 改动内容：`git diff origin/3.0...HEAD`
- 定位故障时：现象描述、设备日志、失败的测试

## 第一步：逐个文件归层

按路径前缀归层，从上往下第一条命中为准：

| 路径 | 归属 |
|---|---|
| `AGENTS.md`、`**/AGENTS.md`、`skills/`、`docs/framework/architecture/`（含 PRD v2.1 与评审基线）、`docs/adr/`、`.github/`、`tools/github_guardrails.py`、`tools/check_3_0_boundaries.py`、`tools/3_0_boundary_exceptions.json`、`tools/3_0_policy.json` | 规则本身（受保护） |
| `app/contract/`、`docs/framework/ui-contract/` | 规划中的界面契约路径，已列入保护规则 |
| `common/framework/include/xiaotai/ui_contract.h` | 当前界面契约，按公共头保护 |
| `app/`（其余目录） | ① 界面与交互 |
| `products/` | 产品清单 |
| `core/media/` | ④b 独立媒体管线（过渡位置） |
| `core/media_plugins/<name>/` | ④b 可选图像分析插件，具名独立编译 |
| `core/`（其余目录） | ② 业务 |
| `common/framework/` | 公共基础（`framework.h` 维持归公共基础；其中仲裁实现按 ③ 检查） |
| `net/rtc/tirtc/` | ④a TiRTC 薄适配（唯一允许引用 TiRTC 头与 `TiRtc*` 符号） |
| `net/`（其余目录） | ④a 云服务与传输 |
| `hal/include/`、`hal/src/` | ⑤ 外设抽象 |
| `hal/drivers/` | ⑥ 跨芯片外设驱动 |
| `boards/` | ⑤ 板级硬件事实 |
| `port/include/` | ⑦ 公开芯片接口（受保护） |
| `port/`（其余目录） | ⑦ 芯片移植实现 |
| `assembly/` | 从 `live_start.c` 连接公开接口，检查装配依赖与反向链接 |
| `firmware/<平台>/app/` | ⑦ 共享工程。按 ESP-IDF、Beken、Linux 各自的入口核对启动与板表。Byle 目录是最小启动工程 |
| `firmware/`（其余目录） | 按构建目标区分平台公共组件、旧工程和样例，均无目录级豁免 |
| `common/`、`tools/` | 公共基础与构建校验 |
| `product/assets/`、`platforms/` 中共享的依赖 | 按实际构建引用检查所有使用方，含 3.0 |
| `product/`、`platforms/` 的旧运行时与适配代码 | 2.x 维护范围 |
| `tests/`、其余 `docs/` | 跟随被测或被描述的模块 |

用[架构导览](../../ARCHITECTURE.md#目录导览)定位实现，再按 [CODEOWNERS](../../.github/CODEOWNERS) 与 `tools/github_guardrails.py` 核对保护范围。公开文档扫描与受保护路径分别判定。根目录双语首页和架构导览按普通文档评审。

对不上任何一条的路径，列为「未归层」，结论记「待验证」，请作者说明。

## 第二步：判断是否该拆 PR

- 规则本身的改动必须单独 PR。与实现代码混在同一 PR → **打回**。
- 跨层公开接口、Schema 或依赖规则与实现代码混在同一 PR → **打回**，请接口先行。
- 一个实现 PR 只做一件事。无说明地同时改多个模块 → **打回**。
- 例外：纯迁移且行为不变并说明覆盖测试；与改动配套的测试和文档。

## 第三步：调用检查 Skill

| 触发条件 | 调用 |
|---|---|
| 改 `app/` 或界面交互 | [layer-l1-app](../layer-l1-app/SKILL.md)、[product-ui](../product-ui/SKILL.md) |
| 改 `core/` 业务 | [layer-l2-core](../layer-l2-core/SKILL.md) |
| 改 `net/` | [layer-l3-net](../layer-l3-net/SKILL.md) |
| 改 `hal/`、`boards/` | [layer-l4-hal](../layer-l4-hal/SKILL.md) |
| 新增外设驱动 | [new-peripheral-driver](../new-peripheral-driver/SKILL.md) |
| 改 `port/` | [layer-l5-port](../layer-l5-port/SKILL.md) |
| 改 `firmware/` 或接入新芯片 | [layer-l6-chip](../layer-l6-chip/SKILL.md)、[port-new-chip](../port-new-chip/SKILL.md) |
| 改回调、任务、队列、调度时序 | [guide-serial-scheduling](../guide-serial-scheduling/SKILL.md) |
| 改来电、AI、通话、对讲、查看或仲裁 | [guide-call-arbitration](../guide-call-arbitration/SKILL.md) |
| 改交互、按键、语音或 `product.json` | [check-interaction-fallback](../check-interaction-fallback/SKILL.md) |
| 改 TiRTC、SDK、清单或打包 | [check-sdk-and-packaging](../check-sdk-and-packaging/SKILL.md) |

## 第四步：全链路检查

1. **依赖矩阵与混合头**：对照 PRD 第 1.4 节，以头文件实际目录判层并解析相对路径 `#include`。不在白名单内的引用、`port/http.h` 或 `port/mqtt.h` 离开 ④a、② 引用 `xiaotai/api.h`、④a 引用 `xiaotai/media.h`、`firmware/` 在启动装配许可模式之外引用上层头 → **打回**。
   - 图像分析插件只引用本插件内部头（仅引号）、允许的 C 标准头（引号或尖括号，不含信号与线程接口）、`xiaotai/media_analysis.h` 和 `xiaotai/port/mem.h` 的公开类型与函数。
   - 观测值由分析头引入，插件不直接引用 `media_observation.h`，不使用宿主机测试接口。禁止添加私有搜索根、跨插件引用、访问控制口及硬件。按头文件真实路径检查所有子目录，私有头仅在本插件内解析，不得覆盖共享头、系统或原厂头。函数原型（含省略 extern 的写法）与外部对象声明必须对应本插件定义或获准的公开契约。禁止创建线程、访问进程、动态库、文件或网络。`tests`、`src`、`include`、`internal` 不作插件名。
   - 通用媒体管线通过分析契约调用插件，禁止反向依赖私有头。② 只接收数值事件，禁止引用分析头。`products/` 只放产品清单，不放源码和头文件。
2. **铁律**：①②③ 出现芯片/器件型号或原厂 API；④a 之外自拼云路径、MQTT Topic 或调用裸透传符号；TiRTC 头或 `TiRtc*` 符号离开 `net/rtc/tirtc/`；⑥ 层任意子目录引入原厂 SDK/RTOS 头或 `boards/` 手写 `board.c`；⑤⑦ 公开头泄露原厂类型名；① 层或 Lua 越过界面契约直调文件/网络/外设 → **打回**。
3. **例外台账**：`tools/3_0_boundary_exceptions.json` 以 `origin/3.0` 为受信基线，只许删减或下调次数，禁止新增、等量替换、增长或重引入已退役条目；存量清除后须同步删除台账项 → 违者**打回**。
4. **公共基础不反向依赖**：`common/` 引用 ①–⑥ 的实现 → **打回**。
5. **规则与检查同步**：改了规则却没改对应 Skill（或反过来）→ **打回**。
6. **验证状态**：把「已编译」写成实板通过 → **打回**。
7. **公开文档与干净提交历史**：`docs/` 或 `**/README*.md` 新增行写入内部跟踪/排期/复查清单/本机路径或相对断链，或提交历史携带超限大文件/未登记二进制、与 `origin/3.0` 存在合并冲突 → **打回**。
8. **2.x 路径**：旧运行时与适配代码的越层问题记为「待迁移」提示。新代码按层归位。变更共享资源或平台依赖前，核对 3.0 工程的构建引用并覆盖相应回归。

提交与追加返修提交前，先运行第一道一键自查命令：

```bash
python3 tools/check_pr_ready.py --base origin/3.0
```

再按改动范围补齐 `python3 tools/check_pr_ready.py --base origin/3.0 --full`（或分别确认 `bash tools/check.sh`、`python3 tools/check_3_0_boundaries.py`、`python3 tools/build.py --validate`、`python3 -B tools/tests/test_check_3_0_boundaries.py`、`python3 -B tools/tests/test_p0_boundary_matrix.py`）。

## 第五步：汇总结论

- 任一项「打回」 → 总结论**打回**。
- 没有打回、但有「待验证」（例如缺实板证据）→ 总结论**待验证**。
- 全部通过 → **通过**。
- 按 `.github/CODEOWNERS` 写出需要谁审核；涉及受保护路径时注明须由代码所有者批准，AI 生成的改动不能自审合入。

## 定位跨层故障

按数据流从上往下逐道边界对账，**第一处输入输出对不上的边界就是断口**：

```text
用户操作 → ① 是否发出已注册动作 → ② 状态是否变化 → ③ 租约是否授予
        → ④a 连接与收发 / ④b 媒体帧 → ⑤ 外设是否就绪 → ⑦ 芯片接口与原厂日志
```

- 证据先行：先取日志和测试，再看代码；没有证据的边界标「未知」，不算通过。
- 每定位一处断口，把复现场景补进本该拦住它的 Skill 或测试。

## 输出

```text
## 总控把关结论：通过 / 打回 / 待验证

改动归层：①–⑦ / 公共基础 / 规则本身
需要审核：代码所有者（受保护路径）或对应模块维护人

| 编号 | 检查项 | 结论 | 依据（文件:行 或 命令输出） | 怎么改 |
|---|---|---|---|---|
| G1 | 是否应拆 PR | | | |
| G2 | 依赖矩阵与铁律 | | | |
| G3 | 模块检查 Skill | | | |
| G4 | 推荐指南 Skill | | | |
| G5 | 规则与检查同步 | | | |
| G6 | 验证状态写法 | | | |

跨层故障定位（如有）：首个断口在哪一模块，证据：……
```
