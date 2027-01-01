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
HELPER_SCRIPTS = (
    "check_docs_redlines.py",
    "check_pr_ready.py",
    "check_3_0_static_gates.py",
    "check_commit_hygiene.py",
    "check_dco.py",
    "check_protected_paths.py",
    "check_licenses.py",
    "github_guardrails.py",
)


class _TempGitRepoMixin:
    def init_repo(self, *, with_initial_commit: bool = True) -> Path:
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
        if with_initial_commit:
            self.git("add", "-A")
            self.git(
                "commit",
                "-qm",
                "chore: 初始化基线\n\nRefs #900\n\nSigned-off-by: Tester <tester@example.org>",
            )
            self.git("branch", "baseline")
        return root

    def git(self, *args: str) -> str:
        return subprocess.check_output(
            ["git", "-c", "core.quotepath=false", *args],
            cwd=self.root,
            env=self.env,
            text=True,
            encoding="utf-8",
            errors="replace",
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

    def test_catches_internal_tracking_and_scheduling_patterns(self):
        self.write(
            "port/sample/README.md",
            "# 示例移植\n\n"
            "### #901 后续验证清单\n\n"
            "- [ ] #902 复查。补充并发初始化测试。\n"
            "### 复查清单\n",
        )
        self.write(
            "docs/boards/sample.md",
            "# 板卡说明\n\n"
            "旧接口随 #903 重命名，待 #904 合入后调整。\n"
            "#905 排期：下周处理内部排期。\n"
            "此项待接口组拍板后再待服务端同步。\n",
        )
        self.commit_all("docs: 添加内部跟踪与排期示例\n\nRefs #999")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        rules = {(item["rule"], item["path"], item["line"]) for item in payload["findings"]}
        self.assertIn(("INTERNAL_TRACKING", "port/sample/README.md", 3), rules)
        self.assertIn(("INTERNAL_TRACKING", "port/sample/README.md", 5), rules)
        self.assertIn(("INTERNAL_TRACKING", "port/sample/README.md", 6), rules)
        self.assertIn(("INTERNAL_TRACKING", "docs/boards/sample.md", 3), rules)
        self.assertIn(("INTERNAL_TRACKING", "docs/boards/sample.md", 4), rules)
        self.assertIn(("INTERNAL_TRACKING", "docs/boards/sample.md", 5), rules)

    def test_allows_formal_public_titles_and_neutral_placeholders(self):
        self.write(
            "docs/public-index.md",
            "# 小钛架构与二次开发\n\n"
            "## 小钛产品文档\n\n"
            "## 小钛测试与硬件验证\n\n"
            "## 小钛硬件平台说明与小钛应用开发指南\n\n"
            "详见 [既有文档](existing.md)，未知参数标记为 [待维护方确认……] 或 [待排期]。\n",
        )
        self.commit_all("docs: 正式公开标题放行验证\n\nRefs #906")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_allows_runtime_wait_sync_and_user_or_hardware_confirm(self):
        allowed_phrases = (
            "等待网络同步",
            "等待时间同步",
            "等待时钟同步",
            "等待状态同步",
            "待用户确认",
            "待实板确认",
            "待设备确认",
            "待按键确认",
            "待串口确认",
            "待上电确认",
        )
        for phrase in allowed_phrases:
            with self.subTest(phrase=phrase):
                self.write("docs/runtime-guide.md", f"# 运行说明\n\n当前阶段：{phrase}。\n")
                res = self.run_docs_check("--base", "baseline", "--json")
                self.assertEqual(res.returncode, 0, f"{phrase} 不应误报：\n{res.stdout}\n{res.stderr}")

    def test_catches_internal_collab_wait_and_scheduling_phrases(self):
        blocked_phrases = (
            "待架构同步",
            "待产品确认",
            "待研发排期",
            "待评审拍板",
            "待团队复核",
            "待内部确认",
            "待后续排期",
            "待拆单合入",
        )
        for phrase in blocked_phrases:
            with self.subTest(phrase=phrase):
                self.write("docs/internal-note.md", f"# 说明\n\n此项{phrase}后再推进。\n")
                res = self.run_docs_check("--base", "baseline", "--json")
                self.assertEqual(res.returncode, 1, f"{phrase} 应被拦截：\n{res.stdout}\n{res.stderr}")
                payload = json.loads(res.stdout)
                self.assertTrue(
                    any(item["rule"] == "INTERNAL_TRACKING" and item["path"] == "docs/internal-note.md" for item in payload["findings"]),
                    payload,
                )

    def test_catches_chinese_paths_committed_and_untracked(self):
        self.write(
            "docs/中文开发指南.md",
            "# 中文指南\n\n### #910 后续验证清单\n",
        )
        self.commit_all("docs: 新增中文路径文档\n\nRefs #910")
        # 再放一份未跟踪的中文路径文档在工作区
        self.write(
            "docs/子目录/未跟踪中文说明.md",
            "# 未跟踪文档\n\n本地路径：/Users/alice/demo\n",
        )
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        paths = {(item["rule"], item["path"]) for item in payload["findings"]}
        self.assertIn(("INTERNAL_TRACKING", "docs/中文开发指南.md"), paths)
        self.assertIn(("LOCAL_PATH", "docs/子目录/未跟踪中文说明.md"), paths)

    def test_catches_local_paths_and_broken_links_and_allows_repo_root_link(self):
        self.write(
            "docs/guide.md",
            "# 指南\n\n"
            "正常说明。\n"
            "本地路径：/Users/alice/demo/build\n"
            "Linux 路径：/home/dev/work\n"
            "Windows 路径：C:\\Users\\bob\\repo\n"
            "参见 [缺失文档](not-exists.md)、[有效文档](existing.md) 与 [仓库根](../)。\n",
        )
        self.commit_all("docs: 本地路径与链接检查\n\nRefs #911")
        res = self.run_docs_check("--base", "baseline", "--head", "HEAD", "--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        by_rule: dict[str, list[dict]] = {}
        for item in payload["findings"]:
            by_rule.setdefault(item["rule"], []).append(item)
        self.assertEqual(len(by_rule.get("LOCAL_PATH", [])), 3)
        self.assertEqual(len(by_rule.get("BROKEN_LINK", [])), 1)
        self.assertIn("not-exists.md", by_rule["BROKEN_LINK"][0]["message"])

    def test_pure_git_mv_rename_with_legacy_lines_does_not_false_positive(self):
        self.write("docs/old-legacy.md", "# 历史文件\n\n后续验证清单：历史存量。\n")
        self.commit_all("chore: 基线含历史文档\n\nRefs #912")
        self.git("branch", "-f", "baseline", "HEAD")

        self.git("mv", "docs/old-legacy.md", "docs/renamed-legacy.md")
        self.commit_all("docs: 纯重命名文档\n\nRefs #913")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_shallow_merge_commit_auto_base_catches_pr_redlines(self):
        # 模拟 GitHub Actions pull_request 浅克隆：无 origin/3.1，HEAD 为双亲合并提交
        self.git("checkout", "-qb", "pr-topic")
        self.write("docs/pr-doc.md", "# 新文档\n\n### #920 后续验证清单\n")
        self.commit_all("docs: PR 分支新增违规文档\n\nRefs #920")

        self.git("checkout", "-q", "baseline")
        self.write("docs/base-other.md", "# 基线改动\n\n正常说明。\n")
        self.commit_all("docs: 基线分支演进\n\nRefs #921")

        self.git("merge", "--no-ff", "-qm", "Merge pr-topic into baseline", "pr-topic")
        # 删掉多余分支名，仅留当前双亲合并提交作为 HEAD（无 origin/3.1）
        self.git("branch", "-D", "pr-topic")
        self.git("checkout", "--detach", "-q", "HEAD")
        self.git("branch", "-D", "baseline")

        res = self.run_docs_check("--json")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        payload = json.loads(res.stdout)
        self.assertEqual(payload["base"], "HEAD^1")
        self.assertTrue(any(f["path"] == "docs/pr-doc.md" for f in payload["findings"]))

    def test_unborn_empty_repo_handles_gracefully(self):
        self.init_repo(with_initial_commit=False)
        # 0 提交空仓库、无违规时返回 0（不报 exit code 2）
        res_clean = self.run_docs_check("--json")
        self.assertEqual(res_clean.returncode, 0, res_clean.stdout + res_clean.stderr)

        # 未跟踪新增文档含违规时正常拦截并返回 1
        self.write("docs/first.md", "# 首个文档\n\n内部排期：待定。\n")
        res_bad = self.run_docs_check("--json")
        self.assertEqual(res_bad.returncode, 1, res_bad.stdout + res_bad.stderr)

    def test_ignores_untouched_legacy_lines(self):
        self.write("docs/legacy.md", "# 存量\n\n后续验证清单：历史遗留。\n普通行。\n")
        self.commit_all("chore: 基线存量\n\nRefs #914")
        self.git("branch", "-f", "baseline", "HEAD")

        self.write("docs/legacy.md", "# 存量\n\n后续验证清单：历史遗留。\n普通行。\n新增正常技术说明，参见 [指南](guide.md)。\n")
        self.commit_all("docs: 补充说明\n\nRefs #915")
        res = self.run_docs_check("--base", "baseline", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_allows_normal_docs_adr_changelog_and_fenced_examples(self):
        self.write(
            "docs/adr/0009-sample.md",
            "# ADR-0009 示例\n\n"
            "背景：过渡实现随 #930 移除，正式接口见 [指南](../guide.md)。\n",
        )
        self.write(
            "CHANGELOG.md",
            "# Changelog\n\n- 后续验证清单属于非 docs/README 文件，不误拦。\n",
        )
        self.write(
            "docs/guide.md",
            "# 指南\n\n"
            "正常说明，参见 [已有文档](existing.md#section)、[仓库根](../) 和 [官网](https://example.com/x)。\n"
            "行内代码示例 `[示例](fake.md)` 不算断链。\n\n"
            "```markdown\n"
            "[代码块内示例](also-fake.md)\n"
            "```\n",
        )
        self.commit_all("docs: 正常技术文档与 ADR\n\nRefs #931")
        res = self.run_docs_check("--base", "baseline", "--head", "HEAD", "--json")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_real_repo_recent_30_prs_zero_false_positives(self):
        check_ref = subprocess.run(
            ["git", "-c", "core.quotepath=false", "-C", str(REPO), "rev-list", "-n", "31", "origin/3.1"],
            capture_output=True,
            text=True,
            check=False,
        )
        commits = [c for c in check_ref.stdout.splitlines() if c.strip()]
        if check_ref.returncode != 0 or len(commits) < 31:
            self.skipTest("origin/3.1 历史不足 30 笔提交（浅克隆）")
        for sha in commits[:30]:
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

    def test_default_base_uses_only_trusted_remote_branches(self):
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")
        self.git("update-ref", "refs/remotes/origin/evil-branch", "HEAD")
        self.env["GITHUB_BASE_REF"] = "evil-branch"
        code, report = self.run_pr_ready("--quick")
        self.assertEqual(code, 0, report)
        self.assertEqual(report["base"], "refs/remotes/origin/main")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        code, report = self.run_pr_ready("--quick")
        self.assertEqual(code, 0, report)
        self.assertEqual(report["base"], "refs/remotes/origin/3.1")
        self.env["GITHUB_BASE_REF"] = "main"
        code, report = self.run_pr_ready("--quick")
        self.assertEqual(code, 0, report)
        self.assertEqual(report["base"], "refs/remotes/origin/main")
        code, report = self.run_pr_ready("--quick", "--base", "baseline")
        self.assertEqual(code, 0, report)
        self.assertEqual(report["base"], "baseline")

    def test_thread_inventory_warning(self):
        self.write("tools/diagnostics/thread_inventory.py", 'import sys\nprint("inventory warning", file=sys.stderr)\n')
        _, report = self.run_pr_ready("--base", "baseline", "--quick")
        check = self.find_check(report, "thread_inventory")
        self.assertEqual(check["status"], "WARN")
        self.assertIn("inventory warning", check["details"])

    def test_thread_inventory(self):
        script = Path("tools/diagnostics/thread_inventory.py")
        self.write(str(script), (REPO / script).read_text(encoding="utf-8"))
        self.write("common/threads.json", '{"threads":[]}')
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(self.find_check(report, "thread_inventory")["status"], "PASS")
        self.write("common/work.c", "void start(void) { pthread_create(&id, NULL, run, NULL); }")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        check = self.find_check(report, "thread_inventory")
        self.assertEqual(check["status"], "FAIL")
        self.assertIn("unregistered", str(check["details"]))
        self.assertNotEqual(code, 0)

    def test_conflict_detection_via_merge_tree(self):
        self.write("shared.txt", "line-base\n")
        self.commit_all("chore: 基线文件\n\nRefs #940")
        self.git("branch", "-f", "baseline", "HEAD")

        self.git("checkout", "-q", "baseline")
        self.write("shared.txt", "line-from-baseline\n")
        self.commit_all("chore: 基线修改\n\nRefs #941")

        self.git("checkout", "-qb", "feat-conflict", "HEAD~1")
        self.write("shared.txt", "line-from-feature\n")
        self.commit_all("feat: 冲突修改\n\nRefs #942")

        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "baseline_conflict")
        self.assertEqual(chk["status"], "FAIL")
        self.assertIn("git rebase", chk["fix"])

    def test_history_oversize_blob_detected_even_after_deletion(self):
        self.write("blob.dat", b"A" * (600 * 1024))
        self.commit_all("feat: 误提交大文件\n\nRefs #943")
        (self.root / "blob.dat").unlink()
        self.commit_all("chore: 删除大文件\n\nRefs #943")

        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "commit_hygiene")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("blob.dat" in line for line in chk["details"]))

    def test_staged_whitespace_is_detected(self):
        self.write("docs/guide.md", "# 指南\n\n正常说明。   \n")
        self.git("add", "docs/guide.md")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "diff_whitespace")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("docs/guide.md" in line for line in chk["details"]))

    def test_product_policy_advisory(self):
        for path in ("tools/generate_3_0_config.py", "tools/firmware/product_registry.py",
                     "common/framework/include/xiaotai/framework.h"):
            with self.subTest(path=path):
                self.write(path, "\n")
                self.git("add", path)
                _, report = self.run_pr_ready("--base", "baseline", "--quick")
                check = self.find_check(report, "product_policy")
                self.assertEqual(check["status"], "PASS")
                for word in ("单产品", "零值", "异构"):
                    self.assertIn(word, check["summary"])
                self.git("reset", "-q", "HEAD", "--", path)
                (self.root / path).unlink()

    def test_protected_path_label_and_mixed_change_warning(self):
        self.write("skills/pre-pr-check/SKILL.md", "# test\n")
        self.commit_all("docs(skills): 更新预检技能\n\nRefs #944")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        self.assertTrue(report["needs_interface_change_label"])
        chk = self.find_check(report, "protected_paths")
        self.assertEqual(chk["status"], "WARN")
        self.assertIn("interface-change", chk["summary"])
        self.assertNotIn("混改", chk["summary"])

        self.write("core/call/src/demo.c", "int demo(void) { return 0; }\n")
        self.commit_all("feat(core): 混入业务实现\n\nRefs #944")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "protected_paths")
        self.assertEqual(chk2["status"], "WARN")
        self.assertIn("混改", chk2["summary"])

    def test_public_header_registration(self):
        self.write("net/api/include/xiaotai/sub/demo.h", "#pragma once\n")
        for layer, expected in ((None, "FAIL"), ("net", "FAIL"), ("net_api", "PASS")):
            with self.subTest(layer=layer):
                if layer:
                    self.write("tools/3_0_header_layers.json", json.dumps({"headers": {"xiaotai/sub/demo.h": layer}}))
                code, report = self.run_pr_ready("--base", "baseline", "--quick")
                self.assertEqual(self.find_check(report, "header_registration")["status"], expected)
                self.assertEqual(code, int(expected == "FAIL"))

    def test_contract_registration_only(self):
        self.write("tools/3_0_header_layers.json", '{"headers":{"xiaotai/call.h":"core"}}')
        self.write("core/call/include/xiaotai/call.h", "#pragma once\n")
        self.write("core/call/src/call_test.c", "int test(void);\n")
        self.write("tools/check.sh", 'cc -fsyntax-only "$repo_dir/core/call/src/call_test.c"\n')
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        self.assertTrue(report["needs_interface_change_label"])
        self.write("tools/check.sh", "echo unrelated\n")
        _, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(self.find_check(report, "protected_paths")["status"], "FAIL")

    def test_net_api_headers_mixed_with_implementation_fail(self):
        self.write("net/api/src/cloud_async.c", "int cloud_async_noop(void) { return 0; }\n")
        self.commit_all("feat(net): 新增实现源文件\n\nRefs #944")
        code_impl, report_impl = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code_impl, 0)
        self.assertFalse(report_impl["needs_interface_change_label"])
        self.assertEqual(report_impl["protected_files"], [])

        self.write("net/api/include/xiaotai/cloud_async.h", "#pragma once\n")
        self.write("net/api/include/xiaotai/cloud_recognition.h", "#pragma once\n")
        self.write("net/api/include/xiaotai/sub/ext.h", "#pragma once\n")
        self.commit_all("feat(net): 新增云服务公开头\n\nRefs #944")
        code_hdr, report_hdr = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertNotEqual(code_hdr, 0)
        self.assertTrue(report_hdr["needs_interface_change_label"])
        self.assertEqual(
            report_hdr["protected_files"],
            [
                "net/api/include/xiaotai/cloud_async.h",
                "net/api/include/xiaotai/cloud_recognition.h",
                "net/api/include/xiaotai/sub/ext.h",
            ],
        )
        chk = self.find_check(report_hdr, "protected_paths")
        self.assertEqual(chk["status"], "FAIL")
        self.assertIn("interface-change", chk["summary"])

    def test_bulk_kernel_sync_object_is_blocked_and_split_passes(self):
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
        self.commit_all("fix(net/api): 错误迁入 BULK\n\nRefs #945")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "c_memory_guardrails")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("BULK_KERNEL_OBJ" in d and "BadSession" in d for d in chk["details"]))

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
        self.commit_all("fix(net/api): 拆分为内部控制头与 BULK 纯数据负载\n\nRefs #945")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "c_memory_guardrails")
        self.assertEqual(chk2["status"], "PASS", chk2)

    def test_raw_heap_multiline_block_comment_and_unconditioned_stack(self):
        self.write(
            "core/demo/src/worker.c",
            "/* 多行注释示例：\n"
            " * 历史注释里提到 malloc(128) 不应误报。\n"
            " */\n"
            "void start_demo(void) {\n"
            "    void *p = malloc(64);\n"
            "    xiaotai_task_config_t cfg = {\n"
            "        .stack_bytes = 16384U,\n"
            "        .stack = XIAOTAI_MEM_BULK,\n"
            "    };\n"
            "}\n",
        )
        self.write(
            "core/demo/tests/worker_test.c",
            "void test_demo(void) { void *p = malloc(32); free(p); }\n",
        )
        self.commit_all("feat(core): 裸堆与多行注释样例\n\nRefs #946")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "c_memory_guardrails")
        self.assertEqual(chk["status"], "WARN")
        raw_hits = [d for d in chk["details"] if "RAW_HEAP" in d]
        self.assertEqual(len(raw_hits), 1, raw_hits)
        self.assertIn("worker.c:5", raw_hits[0])
        self.assertTrue(any("UNCONDITIONED_STACK" in d for d in chk["details"]))
        self.assertFalse(any("worker_test.c" in d for d in chk["details"]))

    def test_test_shrinkage_warns_on_removed_cases_and_passes_on_growth(self):
        self.write(
            "tools/tests/test_sample_unit.py",
            "import unittest\n"
            "class Demo(unittest.TestCase):\n"
            "    def test_alpha(self):\n"
            "        self.assertEqual(1, 1)\n"
            "    def test_beta(self):\n"
            "        self.assertEqual(2, 2)\n",
        )
        self.commit_all("test: 基线单测\n\nRefs #947")
        self.git("branch", "-f", "baseline", "HEAD")

        # 反例：删掉一个既有测试函数
        self.write(
            "tools/tests/test_sample_unit.py",
            "import unittest\n"
            "class Demo(unittest.TestCase):\n"
            "    def test_alpha(self):\n"
            "        self.assertEqual(1, 1)\n",
        )
        self.commit_all("test: 误删用例\n\nRefs #947")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "test_shrinkage")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("TEST_SHRINK" in d and "test_beta" in d for d in chk["details"]))

        # 正例：恢复并新增测试函数
        self.write(
            "tools/tests/test_sample_unit.py",
            "import unittest\n"
            "class Demo(unittest.TestCase):\n"
            "    def test_alpha(self):\n"
            "        self.assertEqual(1, 1)\n"
            "    def test_beta(self):\n"
            "        self.assertEqual(2, 2)\n"
            "    def test_gamma(self):\n"
            "        self.assertEqual(3, 3)\n",
        )
        self.commit_all("test: 恢复并补充用例\n\nRefs #947")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "test_shrinkage")
        self.assertEqual(chk2["status"], "PASS", chk2)

    def test_schema_dollar_newline_trap_fails_and_safe_anchor_passes(self):
        self.write(
            "boards/schema/sample.schema.json",
            '{\n'
            '  "properties": {\n'
            '    "board_id": {"type": "string", "pattern": "^[a-z0-9-]+$"}\n'
            '  }\n'
            '}\n',
        )
        self.commit_all("feat(schema): 引入末尾美元符正则\n\nRefs #948")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 1)
        chk = self.find_check(report, "schema_newline_trap")
        self.assertEqual(chk["status"], "FAIL")
        self.assertTrue(any("SCHEMA_DOLLAR_EOF" in d for d in chk["details"]))

        # 修正为 (?![\s\S]) 与 \Z 及转义字面量 \$ 均应通过
        self.write(
            "boards/schema/sample.schema.json",
            '{\n'
            '  "properties": {\n'
            '    "board_id": {"type": "string", "pattern": "^[a-z0-9-]+(?![\\\\s\\\\S])"},\n'
            '    "tag": {"type": "string", "pattern": "^[a-z]+\\\\Z"},\n'
            '    "currency": {"type": "string", "pattern": "^[0-9]+\\\\$"}\n'
            '  }\n'
            '}\n',
        )
        self.commit_all("fix(schema): 替换为安全行尾锚点\n\nRefs #948")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "schema_newline_trap")
        self.assertEqual(chk2["status"], "PASS", chk2)

    def test_board_id_naming_warning_and_clean_pass(self):
        self.write(
            "boards/waveshare/demo/board.json",
            json.dumps({"id": "waveshare-esp32c6-touch-amoled-18"}, ensure_ascii=False) + "\n",
        )
        self.commit_all("feat(boards): 新增未连字符芯片名板卡\n\nRefs #949")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "board_naming")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("esp32-c6" in d for d in chk["details"]))

        self.write(
            "boards/waveshare/demo/board.json",
            json.dumps({"id": "waveshare-esp32-c6-touch-amoled-1-8"}, ensure_ascii=False) + "\n",
        )
        self.commit_all("fix(boards): 修正为官方连字符命名\n\nRefs #949")
        code2, report2 = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code2, 0)
        chk2 = self.find_check(report2, "board_naming")
        self.assertEqual(chk2["status"], "PASS")

    def test_commit_refs_and_json_contract(self):
        self.write("note.txt", "hello\n")
        self.commit_all("chore: 误写自动关单\n\nCloses #950")
        code, report = self.run_pr_ready("--base", "baseline", "--quick")
        self.assertEqual(code, 0)
        chk = self.find_check(report, "commit_refs")
        self.assertEqual(chk["status"], "WARN")
        self.assertTrue(any("Closes #950" in d for d in chk["details"]))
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
