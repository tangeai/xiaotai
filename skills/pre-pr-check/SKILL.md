---
name: pre-pr-check
description: 向 3.0 提交拉取请求前，执行本地门禁、审查改动并按仓库模板起草说明。
---

# 提交前预审

本推荐指南供贡献者与编码助手在 `git push` 或开启 PR、以及追加评审修改前使用。违反指南的改动应打回。如有异议，另提规则 PR。

## 第一道必跑命令

提 PR 与每次追加修改后，**先同步基线并运行统一一键自查脚本**：

```bash
git fetch origin 3.0
python3 tools/check_pr_ready.py --base origin/3.0
```

- 快速增量自查可用 `--quick`；推送前或涉及跨模块/板卡/构建改动时运行 `--full`（或加 `--json` 输出结构化结果）。
- 逐项修复所有 `FAIL`，仔细核对每条 `WARN`（例如 `interface-change` 标签提示、落后基线或混改预警）；对 `SKIP` 记录原因并在对应 Linux 容器中补验，未补验前保留待验证项。
- 如需在本地安装 `pre-push` 自动门禁钩子，可另行使用 `python3 tools/pre_pr_check.py --install-hook`。

## 六条提交前高频自查清单

1. **公开文档红线**：`docs/` 与各目录 `README*.md` 只写「能做什么 / 怎么用 / 怎么开发」，严禁写入内部排期、Issue 跟踪清单、复查待办、内部协作角色简称或本机绝对路径，新增相对 Markdown 链接须无断链。
2. **受保护路径拆分与干净基线**：从最新 `origin/3.0` 切干净短分支并变基，绝不携带含未登记大文件/二进制的旧提交历史（切勿仅在后续提交删除）；触及受保护路径时须独立拆分接口/规则 PR 并挂 `interface-change` 标签。
3. **跨平台内存与任务栈契约**：遵守 ESP-IDF FreeRTOS `StaticSemaphore_t` / `StaticQueue_t` 内部 RAM 契约——严禁将内嵌 `xiaotai_mutex_t`、`xiaotai_signal_t`、`xiaotai_queue_t`、`xiaotai_events_t` 的结构体分配到 `XIAOTAI_MEM_BULK`（应拆分为内部 RAM 控制头 + BULK 纯数据负载）；任务大栈须按 `xiaotai_mem_has_external()` 对无 PSRAM 板卡分档；ARMv8-M 禁止在 PSRAM 上做独占原子操作；涉及 Flash/NVS 的任务必须使用内部 RAM 栈。
4. **板卡官方型号命名规则**：新增或改名 `board.json` 的 `id` 按厂商官方型号全小写连字符转写（如 `esp32-c6-touch-amoled-1-8`），禁止自造后缀；仅当硬件引脚不兼容改版时经维护者确认保留版次后缀。
5. **板卡与产品裁剪矩阵**：改动 `boards/`、`tools/firmware/board_wiring.py`、`board_codegen.py`、`product_build.py` 或 `generate_3_0_config.py` 时，必跑覆盖 `companion`、`doorbell`、`elderly-care`、`voice-companion` 四份产品清单的裁剪矩阵与可选引脚缺省用例（如无功放/无触摸/无 IO 扩展器）。
6. **测试保留、跨目标链接与干净环境构建**：清理代码时不得误删仍在仓组件的回归测试；改动 `CMakeLists.txt` 必跑全量主机测试（`python3 tools/run_3_0_host_tests.py`）核对关联测试目标链接；改动 ESP-IDF 工程或构建脚本必用 `env -u IDF_PATH python3 tools/build.py --board <board-id>` 验证构建并核对 `flasher_args.json`。

## 审查差异

阅读 `git diff origin/3.0...HEAD`，逐项附文件行号或命令证据。

1. 按架构需求文档第 1.4、5、6 节核对七层依赖矩阵与六条铁律。
2. 列出受保护路径。跨层接口、规则变更单独提 PR，标记 `interface-change`，由代码所有者审批，合入后再提实现。
3. 行为变更须有同一回归用例先失败后通过的记录。纯文档或机械重构说明已有覆盖。
4. 对照关联问题，排除越界改动、无关重构和为通过检查而放宽的门槛。
5. 检查新增内容、日志和示例，移除密钥、凭证、内部跟踪流水账及本机绝对路径。
6. 区分「主机或 CI 已验证」「已编译」「待实板验证」。仅凭指定板卡、固件版本和实际测试记录才可写「已实板验证」。

## 输出

逐项给出「通过 / 打回 / 待验证」及依据。读取 `.github/pull_request_template.md`，
按原顺序生成中文 PR 正文草案，填写目标分支、所属层、关联问题、保护路径、变更影响、
验证状态、命令退出码、实板记录、兼容性、发布与授权。缺证据的项目不勾选，不适用的说明原因。
提醒开发者用 `git commit -s -m "中文变更摘要"` 提交，正文附 `Refs #<Issue编号>`，逐条核对 DCO 签署人与作者一致。
