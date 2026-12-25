#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""PR 本地自查（tools/check_pr_ready.py）与公开文档红线（tools/check_docs_redlines.py）回归测试。"""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools"
CHECK_DOCS = TOOLS / "check_docs_redlines.py"
CHECK_PR = TOOLS / "check_pr_ready.py"
HELPER_SCRIPTS = (
    "check_docs_redlines.py",
    "check_pr_ready.py",
    "check_commit_hygiene.py",
    "check_dco.py",
    "check_protected_paths.py",
    "check_licenses.py",
    "github_guardrails.py",
)


class _TempGitRepoMixin:
    def init_repo(self) -> Path:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        tools_dir = root / "tools"
        tools_dir.mkdir(parents=True, exist_ok=True)
        for name in HELPER_SCRIPTS:
            shutil.copy2(TOOLS / name, tools_dir / name)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env["PYTHONDONTWRITEBYTECODE"] = "1"
        self.root = root
        self.git("init", "-q")
        self.git("config", "commit.gpgsign", "false")
        self.git("config", "user.name", "Tester")
        self.git("config", "user.email", "tester@example.org")
        (root / "docs").mkdir(exist_ok=True)
        (root / "docs/guide.md").write_text("# 指南\n\n正常说明。\n", encoding="utf-8")
        (root / "docs/existing.md").write_text("# 既有文档\n\n已有目标。\n", encoding="utf-8")
        (root / "README.md").write_text("# Demo\n\n介绍。\n", encoding="utf-8")
        self.git("add", "-A")
        self.git("commit", "-qm", "chore: 初始化基线\n\nRefs #1\n\nSigned-off-by: Tester <tester@example.org>")
        self.git("branch", "baseline")
        return root

    def git(self, *args: str) -> str:
        return subprocess.check_output(
            ["git", *args], cwd=self.root, env=self.env, text=True, encoding="utf-8", errors="replace"
        ).strip()

    def write(self, rel_path: str, content: str | bytes) -> Path:
        full = self.root / rel_path
        full.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(content, bytes):
            full.write_bytes(content)
        else:
            full.write_text(content, encoding="utf-8")
        return full

    def commit_all(self, message: str, *, signoff: bool = True) -> str:
        self.git("add", "-Af")
        full_msg = message
        if signoff and "Signed-off-by:" not in full_msg:
            full_msg = full_msg.rstrip() + "\n\nSigned-off-by: Tester <tester@example.org>"
        self.git("commit", "-qm", full_msg)
        return self.git("rev-parse", "HEAD")


class DocsRedlinesTests(_TempGitRepoMixin, unittest.TestCase):
    def setUp(self):
        self.init_repo()

    def run_docs_check(self, *extra: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, str(self.root / "tools/check_docs_redlines.py"), "--root", str(self.root), *extra],
            cwd=self.root,
            env=self.env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )

    def test_catches_pr409_pr381_pr348_tracking_and_jargon(self):
        self.write(
            "port/byle/README.md",
            "# BR28 移植\n\n"
            "### #263 后续验证清单\n\n"
            "- [ ] #400 复查。补充并发初始化测试。\n",
        )
        self.write(
            "docs/boards/sample.md",
            "# 板卡说明\n\n"
            "手写 board.c 随 #157 移除。\n"
            "待 #348 完成 后同步更新内部排期。\n"
            "请小钛架构与架构侧按 Wave 2★ 复核。\n",
        )
        self.commit_all("docs: 添加违规示例\n\nRefs #409")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        rules = {(item["rule"], item["path"], item["line"]) for item in payload["findings"]}
        self.assertIn(("INTERNAL_TRACKING", "port/byle/README.md", 3), rules)
        self.assertIn(("INTERNAL_TRACKING", "port/byle/README.md", 5), rules)
        self.assertIn(("INTERNAL_TRACKING", "docs/boards/sample.md", 3), rules)
        self.assertIn(("INTERNAL_TRACKING", "docs/boards/sample.md", 4), rules)
        self.assertIn(("INTERNAL_JARGON", "docs/boards/sample.md", 5), rules)

    def test_catches_local_paths_and_broken_links(self):
        self.write(
            "docs/guide.md",
            "# 指南\n\n"
            "正常说明。\n"
            "本地路径：/Users/alice/xiaotai/build\n"
            "Linux 路径：/home/dev/work\n"
            "Windows 路径：C:\\Users\\bob\\repo\n"
            "参见 [缺失文档](not-exists.md) 与 [有效文档](existing.md)。\n",
        )
        self.commit_all("docs: 本地路径与断链\n\nRefs #10")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        by_rule = {}
        for item in payload["findings"]:
            by_rule.setdefault(item["rule"], []).append(item)
        self.assertEqual(len(by_rule.get("LOCAL_PATH", [])), 3)
        self.assertEqual(len(by_rule.get("BROKEN_LINK", [])), 1)
        self.assertIn("not-exists.md", by_rule["BROKEN_LINK"][0]["message"])

    def test_ignores_untouched_legacy_lines(self):
        # 在基线之前已有存量违规行
        self.write("docs/legacy.md", "# 存量\n\n后续验证清单：历史遗留。\n普通行。\n")
        self.commit_all("chore: 基线存量\n\nRefs #1")
        self.git("branch", "-f", "baseline", "HEAD")

        # 本次只修改普通行，不碰历史违规行
        self.write("docs/legacy.md", "# 存量\n\n后续验证清单：历史遗留。\n普通行。\n新增正常技术说明，参见 [指南](guide.md)。\n")
        self.commit_all("docs: 补充说明\n\nRefs #2")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_allows_normal_docs_adr_changelog_and_fenced_examples(self):
        self.write(
            "docs/adr/0009-sample.md",
            "# ADR-0009 示例\n\n"
            "背景：过渡实现随 #157 移除，正式接口见 [指南](../guide.md)。\n",
        )
        self.write(
            "CHANGELOG.md",
            "# Changelog\n\n- 后续验证清单与 Wave 1 属于非 docs/README 文件，不误拦。\n",
        )
        self.write(
            "docs/guide.md",
            "# 指南\n\n"
            "正常说明，参见 [已有文档](existing.md#section) 和 [官网](https://example.com/x)。\n"
            "行内代码示例 `[示例](fake.md)` 不算断链。\n\n"
            "```markdown\n"
            "[代码块内示例](also-fake.md)\n"
            "```\n",
        )
        self.commit_all("docs: 正常技术文档与 ADR\n\nRefs #12")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_real_repo_recent_20_prs_zero_false_positives(self):
        # 在主仓库浅克隆（不足 21 笔提交）时自动跳过
        check_ref = subprocess.run(
            ["git", "-C", str(REPO), "rev-list", "-n", "21", "origin/3.0"],
            capture_output=True,
            text=True,
            check=False,
        )
        commits = [c for c in check_ref.stdout.splitlines() if c.strip()]
        if check_ref.returncode != 0 or len(commits) < 21:
            self.skipTest("origin/3.0 历史不足 20 笔提交（浅克隆）")
        for sha in commits[:20]:
            res = subprocess.run(
                [sys.executable, str(CHECK_DOCS), "--root", str(REPO), "--base", f"{sha}~1", "--head", sha],
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                check=False,
            )
            self.assertEqual(res.returncode, 0, f"提交 {sha[:10]} 出现文档红线误报：\n{res.stdout}\n{res.stderr}")


class CheckPrReadyTests(_TempGitRepoMixin, unittest.TestCase):
    def setUp(self):
        self.init_repo()

    def run_pr_ready(self, *args: str) -> tuple[int, dict]:
        res = subprocess.run(
            [sys.executable, str(self.root / "tools/check_pr_ready.py"), "--root", str(self.root), "--json", *args],
            cwd=self.root,
            env=self.env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        payload = json.loads(res.stdout)
        return res.returncode, payload

    @staticmethod
    def find_check(report: dict, check_id: str) -> dict:
        for item in report["checks"]:
            if item["id"] == check_id:
                return item
        raise AssertionError(f"未找到检查项 {check_id}，已有：{[c['id'] for c in report['checks']]}")

    def test_conflict_detection_via_merge_tree(self):
        self.write("shared.txt", "line-base\n")
        self.commit_all("chore: 基线文件\n\nRefs #1")
        self.git("branch", "-f", "baseline", "HEAD")

        # 基线分支改同一行
        self.git("checkout", "-q", "baseline")
        self.write("shared.txt", "line-from-baseline\n")
        self.commit_all("chore: 基线修改\n\nRefs #2")

        # 开发分支改同一行制造冲突
        self.git("checkout", "-qb", "feat-conflict", "HEAD~1")
        self.write("shared.txt", "line-from-feature\n")
        self.commit_all("feat: 冲突修改\n\nRefs #3")

        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "baseline_conflict")
        self.assertEqual(chk["status"], "FAIL")
        self.assertIn("git rebase", chk["fix"])

    def test_history_oversize_blob_detected_even_after_deletion(self):
        self.write("blob.dat", b"A" * (600 * 1024))
        self.commit_all("feat: 误提交大文件\n\nRefs #384")
        (self.root / "blob.dat").unlink()
        self.commit_all("chore: 删除大文件\n\nRefs #384")

        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "commit_hygiene")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("blob.dat" in line for line in chk["details"]))

    def test_protected_path_label_and_mixed_change_warning(self):
        # 仅改受保护路径：提示挂 interface-change，不报混改
        self.write("skills/pre-pr-check/SKILL.md", "# test\n")
        self.commit_all("docs(skills): 更新预检技能\n\nRefs #100")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        self.assertTrue(report["needs_interface_change_label"])
        chk = self.find_check(report, "protected_paths")
        self.assertEqual(chk["status"], "WARN")
        self.assertIn("interface-change", chk["summary"])
        self.assertNotIn("混改", chk["summary"])

        # 再混入业务实现文件：触发显著混改告警
        self.write("core/call/src/demo.c", "int demo(void) { return 0; }\n")
        self.commit_all("feat(core): 混入业务实现\n\nRefs #100")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "protected_paths")
        self.assertEqual(chk2["status"], "WARN")
        self.assertIn("混改", chk2["summary"])

    def test_bulk_kernel_sync_object_is_blocked_and_split_passes(self):
        # 反例：将内嵌 xiaotai_mutex_t / xiaotai_signal_t 的结构体分配进 XIAOTAI_MEM_BULK
        self.write(
            "net/api/src/bad_session.h",
            "typedef struct {\n"
            "    xiaotai_mutex_t lock;\n"
            "    xiaotai_signal_t ready;\n"
            "    char buf[4096];\n"
            "} BadSession;\n",
        )
        self.write(
            "net/api/src/bad_session.c",
            '#include "bad_session.h"\n'
            "BadSession *create_bad(void) {\n"
            "    BadSession *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*s));\n"
            "    return s;\n"
            "}\n",
        )
        self.commit_all("fix(net/api): 错误迁入 BULK\n\nRefs #394")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "c_memory_guardrails")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("BULK_KERNEL_OBJ" in d and "BadSession" in d for d in chk["details"]))

        # 正例：拆分为内部 RAM 控制头 + BULK 纯数据负载
        self.write(
            "net/api/src/bad_session.h",
            "typedef struct {\n"
            "    char buf[4096];\n"
            "} SessionData;\n"
            "typedef struct {\n"
            "    xiaotai_mutex_t lock;\n"
            "    xiaotai_signal_t ready;\n"
            "    SessionData *data;\n"
            "} BadSession;\n",
        )
        self.write(
            "net/api/src/bad_session.c",
            '#include "bad_session.h"\n'
            "BadSession *create_bad(void) {\n"
            "    BadSession *s = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*s));\n"
            "    s->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*s->data));\n"
            "    return s;\n"
            "}\n",
        )
        self.commit_all("fix(net/api): 拆分为内部控制头与 BULK 纯数据负载\n\nRefs #394")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "c_memory_guardrails")
        self.assertEqual(chk2["status"], "PASS", chk2)

    def test_raw_heap_and_unconditioned_stack_warnings(self):
        self.write(
            "core/demo/src/worker.c",
            "void start_demo(void) {\n"
            "    void *p = malloc(64);\n"
            "    xiaotai_task_config_t cfg = {\n"
            "        .stack_bytes = 16384U,\n"
            "        .stack = XIAOTAI_MEM_BULK,\n"
            "    };\n"
            "}\n",
        )
        # 测试文件允许裸 malloc，不应告警
        self.write(
            "core/demo/tests/worker_test.c",
            "void test_demo(void) { void *p = malloc(32); free(p); }\n",
        )
        self.commit_all("feat(core): 裸堆与固定大栈样例\n\nRefs #394")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "c_memory_guardrails")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("RAW_HEAP" in d and "worker.c" in d for d in chk["details"]))
        self.assertTrue(any("UNCONDITIONED_STACK" in d for d in chk["details"]))
        self.assertFalse(any("worker_test.c" in d for d in chk["details"]))

    def test_board_id_naming_warning_and_clean_pass(self):
        self.write(
            "boards/waveshare/demo/board.json",
            json.dumps({"id": "waveshare-esp32c6-touch-amoled-18"}, ensure_ascii=False) + "\n",
        )
        self.commit_all("feat(boards): 新增未连字符芯片名板卡\n\nRefs #361")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "board_naming")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("esp32-c6" in d for d in chk["details"]))

        # 修正为官方连字符命名后通过
        self.write(
            "boards/waveshare/demo/board.json",
            json.dumps({"id": "waveshare-esp32-c6-touch-amoled-1-8"}, ensure_ascii=False) + "\n",
        )
        self.commit_all("fix(boards): 修正为官方连字符命名\n\nRefs #361")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "board_naming")
        self.assertEqual(chk2["status"], "PASS")

    def test_commit_refs_and_json_contract(self):
        self.write("note.txt", "hello\n")
        self.commit_all("chore: 误写自动关单\n\nCloses #160")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "commit_refs")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("Closes #160" in d for d in chk["details"]))
        for key in (
            "base",
            "mode",
            "overall",
            "summary",
            "changed_files",
            "protected_files",
            "needs_interface_change_label",
            "checks",
        ):
            self.assertIn(key, report)

    def test_invalid_base_exits_two(self):
        code, report = self.run_pr_ready("--base", "nonexistent-ref", "--quick")
        self.assertEqual(code, 2)
        self.assertIn("error", report)


if __name__ == "__main__":
    unittest.main()
