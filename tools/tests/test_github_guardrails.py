#!/usr/bin/env python3
"""GitHub 关卡：受保护路径、提交卫生、CODEOWNERS 与 3.0 模板必须能拦住越界改动。"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import github_guardrails as gates  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BK_LIBRARY = "platforms/beken/third_party/tirtc/lib/libTiRTC.a"
SOURCES = "net/rtc/sources.json"


def find_bash(platform):
    if platform != "win32":
        return "bash"

    candidates = []
    if os.environ.get("GIT_BASH"):
        candidates.append(Path(os.environ["GIT_BASH"]))
    git = shutil.which("git")
    roots = [Path(git).parent.parent] if git else []
    for key in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"):
        if os.environ.get(key):
            base = Path(os.environ[key])
            roots.append(base / "Programs/Git" if key == "LOCALAPPDATA" else base / "Git")
    for root in roots:
        candidates.extend((root / "bin/bash.exe", root / "usr/bin/bash.exe"))
    path_bash = shutil.which("bash")
    if path_bash and Path(path_bash).parent.name.lower() == "bin":
        candidates.append(Path(path_bash))
    for candidate in candidates:
        if candidate.parent.name.lower() != "system32" and candidate.is_file():
            return str(candidate)
    raise unittest.SkipTest("Git Bash unavailable on Windows, set GIT_BASH to its bash.exe")


class BashTests(unittest.TestCase):
    def test_windows_git_bash(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            git = root / "Git" / "cmd" / "git.exe"
            bash = root / "Git" / "bin" / "bash.exe"
            override = root / "custom" / "bash.exe"
            wsl = root / "Windows" / "System32" / "bash.exe"
            for exe in (git, bash, override, wsl):
                exe.parent.mkdir(parents=True)
                exe.touch()
            with patch.dict(os.environ, {}, clear=True), patch.object(
                shutil, "which", side_effect=lambda name: str(git if name == "git" else wsl)
            ):
                os.environ["GIT_BASH"] = str(override)
                self.assertEqual(find_bash("win32"), str(override))
                os.environ["GIT_BASH"] = str(wsl)
                self.assertEqual(find_bash("win32"), str(bash))
                bash.unlink()
                with self.assertRaisesRegex(unittest.SkipTest, "Git Bash"):
                    find_bash("win32")

    def test_posix_uses_bash(self):
        self.assertEqual(find_bash("linux"), "bash")
        self.assertEqual(find_bash("darwin"), "bash")


class ProtectedPathTests(unittest.TestCase):
    def test_git_utf8_contract_registration(self):
        with patch.object(subprocess, "check_output", return_value="abc\n") as merge_base, \
                patch.object(subprocess, "run") as show:
            show.return_value.stdout = "# 主机测试"
            self.assertTrue(gates.contract_registration(REPO, "base", worktree=False))
        self.assertEqual(merge_base.call_args.kwargs.get("encoding"), "utf-8")
        self.assertEqual(show.call_count, 2)
        for call in show.call_args_list:
            self.assertEqual(call.kwargs.get("encoding"), "utf-8")

    def test_protected_globs_match_codeowners(self):
        patterns = set()
        for line in (REPO / ".github/CODEOWNERS").read_text(encoding="utf-8").splitlines():
            fields = line.partition("#")[0].split()
            if fields[1:] == ["@tangeai-60"]:
                pattern = fields[0].lstrip("/")
                patterns.add(pattern + "**" if pattern.endswith("/") else pattern)
        self.assertEqual(patterns, set(gates.PROTECTED_GLOBS))

    def test_framework_and_media_ownership_matches_gate(self):
        for path, protected in (
            ("hal/drivers/hosted/include/xiaotai/drivers/coprocessor_hosted.h", True),
            ("core/media/include/xiaotai/media_audio_format.h", True),
            ("core/media/include/xiaotai/next/control.h", True),
            ("core/media/src/media_audio_format.c", False),
            ("common/framework/include/xiaotai/resource_lease.h", True),
            ("docs/framework/architecture/prd-framework-architecture.md", True),
            ("tools/3_0_policy.json", True),
            ("tools/arch_metrics.py", True),
            ("tools/tests/test_arch_metrics.py", False),
            ("tools/arch_metrics_thresholds.json", True),
            ("docs/framework/chip-interface.md", True),
            ("docs/framework/porting-new-chip.md", True),
            ("docs/framework/分层目录与Agent-Skill协作框架.md", True),
            ("docs/framework/ui-contract/schema.json", True),
            ("docs/framework/board-capability-and-display-guide.md", False),
            ("docs/framework/another-guide.md", False),
        ):
            with self.subTest(path=path):
                self.assertEqual(gates.is_protected_path(path), protected)
                owner = "@tangeai-60" if protected else "@tangeai/xiaozhengtai"
                self.assertEqual(self.last_owner_rule(path)[1:], [owner])

    def test_media_contracts_require_interface_change(self):
        for name in ("media_control", "media_frame"):
            path = f"core/media/include/xiaotai/{name}.h"
            with self.subTest(path=path):
                self.assertEqual(gates.protected_changes([path]), [path])

    def last_owner_rule(self, path):
        # Last matching rule wins. Directory rules cover their descendants.
        rules = (REPO / ".github/CODEOWNERS").read_text(encoding="utf-8").splitlines()
        for line in reversed(rules):
            fields = line.partition("#")[0].split()
            if fields:
                pattern = fields[0].lstrip("/")
                if gates._glob_match(path, pattern + "**" if pattern.endswith("/") else pattern):
                    return fields
        self.fail(f"No CODEOWNERS match for {path}")

    def test_hal_media_headers_require_interface_change(self):
        for name in ("hal_audio_aec", "hal_video_encoder", "hal_video_decoder", "hal_tensor"):
            path = f"hal/include/xiaotai/{name}.h"
            with self.subTest(path=path):
                self.assertEqual(gates.protected_changes([path]), [path])
                self.assertEqual(self.last_owner_rule(path)[1:], ["@tangeai-60"])

    def test_cloud_media_bridge_requires_interface_change(self):
        path = "net/api/include/xiaotai/cloud_media_bridge.h"
        self.assertEqual(gates.protected_changes([path, "net/api/src/cloud_media_bridge.c"]), [path])
        self.assertEqual(self.last_owner_rule(path), ["/net/api/include/xiaotai/", "@tangeai-60"])

    def test_net_api_public_headers_are_protected(self):
        protected_headers = (
            "net/api/include/xiaotai/cloud_service.h",
            "net/api/include/xiaotai/cloud_media_bridge.h",
            "net/api/include/xiaotai/api.h",
            "net/api/include/xiaotai/cloud_async.h",
            "net/api/include/xiaotai/cloud_recognition.h",
            "net/api/include/xiaotai/next/ext.h",
        )
        open_paths = (
            "net/api/src/cloud_service.c",
            "net/api/src/cloud_async.c",
            "net/api/tests/cloud_service_contract_test.c",
        )
        for path in protected_headers:
            with self.subTest(protected=path):
                self.assertEqual(self.last_owner_rule(path), ["/net/api/include/xiaotai/", "@tangeai-60"])
                self.assertTrue(gates.is_protected_path(path))
                self.assertEqual(gates.protected_changes([path]), [path])
        for path in open_paths:
            with self.subTest(open_path=path):
                self.assertEqual(self.last_owner_rule(path)[1:], ["@tangeai/xiaozhengtai"])
                self.assertFalse(gates.is_protected_path(path))

    def test_net_api_new_and_existing_headers_require_interface_change(self):
        changed = [
            "net/api/include/xiaotai/cloud_service.h",
            "net/api/include/xiaotai/cloud_async.h",
            "net/api/include/xiaotai/cloud_recognition.h",
            "net/api/include/xiaotai/sub/detail.h",
            "net/api/src/cloud_async.c",
            "net/api/tests/cloud_service_contract_test.c",
        ]
        self.assertEqual(
            gates.protected_changes(changed),
            [
                "net/api/include/xiaotai/cloud_async.h",
                "net/api/include/xiaotai/cloud_recognition.h",
                "net/api/include/xiaotai/cloud_service.h",
                "net/api/include/xiaotai/sub/detail.h",
            ],
        )

    def test_framework_and_contract_paths_are_protected(self):
        protected = [
            "hal/include/xiaotai/hal.h",
            "port/include/xiaotai/port/os.h",
            "port/contract.json",
            "common/framework/include/xiaotai/framework.h",
            "net/include/xiaotai/net.h",
            "hal/drivers/include/xiaotai/drivers/i2c_bus.h",
            "boards/schema/board.schema.json",
            "docs/framework/architecture/prd-framework-architecture.md",
            "LICENSE",
            "tools/firmware_layout_allowlist.txt",
            "tools/check_firmware_layout.py",
            ".github/CODEOWNERS",
            ".github/workflows/host-tests.yml",
            "CODEOWNERS",
            "tools/check.sh",
            "tools/check_3_0_boundaries.py",
            "tools/github_guardrails.py",
            "tools/3_0_header_layers.json",
            "AGENTS.md",
            "docs/collaboration.md",
            "docs/framework/architecture/README.md",
            "skills/master-gate/SKILL.md",
            "app/contract/ui.contract.json",
        ]
        for path in protected:
            with self.subTest(path=path):
                self.assertTrue(gates.is_protected_path(path), path)

    def test_only_architecture_baseline_requires_interface_change(self):
        baseline = "docs/framework/architecture/README.md"
        for path in ("README.md", "README.en.md", "ARCHITECTURE.md", "ARCHITECTURE.en.md"):
            with self.subTest(path=path):
                self.assertEqual(gates.protected_changes([path, baseline]), [baseline])
                self.assertEqual(self.last_owner_rule(path)[1:], ["@tangeai/xiaozhengtai"])
        self.assertEqual(self.last_owner_rule(baseline)[1:], ["@tangeai-60"])

    def test_implementation_paths_are_not_protected(self):
        open_paths = [
            "hal/src/hal.c",
            "core/call/src/call.c",
            "app/desk_console/src/desk.c",
            "boards/lckfb/esp32s3/board.json",
            "products/companion/product.json",
            "docs/product/PRODUCT_REQUIREMENTS.md",
            "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/main/main.c",
            "tests/host/foo.c",
        ]
        for path in open_paths:
            with self.subTest(path=path):
                self.assertFalse(gates.is_protected_path(path), path)

    def test_changed_protected_files_are_listed(self):
        changed = [
            "core/call/src/call.c",
            "hal/include/xiaotai/hal.h",
            ".github/pull_request_template.md",
        ]
        found = gates.protected_changes(changed)
        self.assertEqual(
            found,
            [".github/pull_request_template.md", "hal/include/xiaotai/hal.h"],
        )


class HygieneTests(unittest.TestCase):
    def test_private_key_and_github_token_are_rejected(self):
        # 夹具在运行时拼出来，避免本测试文件被提交卫生检查当成真密钥。
        begin = "-----BEGIN "
        samples = {
            "id_rsa": begin + "OPENSSH PRIVATE KEY-----\nabc\n-----END OPENSSH PRIVATE KEY-----\n",
            "leak.txt": "token " + "ghp_" + "abcdefghijklmnopqrstuvwxyz1234567890AB\n",
            "aws.txt": "AKIA" + "IOSFODNN7EXAMPLE\n",
        }
        for name, text in samples.items():
            with self.subTest(name=name):
                findings = gates.scan_text(name, text)
                self.assertTrue(findings, name)

    def test_ordinary_source_and_test_secrets_are_allowed(self):
        text = 'static char device_secret[257]; strcpy(device_secret, "old-secret");\n'
        self.assertEqual(gates.scan_text("core/identity/src/id.c", text), [])

    def test_new_unlisted_binary_is_rejected(self):
        findings = gates.scan_binary_path("tools/payload.bin", tracked=False)
        self.assertTrue(findings)

    def test_registered_paths_require_actual_contents(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            esp = REPO / "platforms/esp-idf/third_party/tirtc"
            for manifest in [REPO / SOURCES, *esp.rglob("SHA256SUMS.txt")]:
                dst = root / manifest.relative_to(REPO)
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(manifest.read_bytes())
            for name in gates.REGISTERED_LIBRARIES:
                with self.subTest(path=name):
                    path = root / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(b"untrusted")
                    self.assertIn("SHA-256 与登记值不符", gates.scan_paths(root, [name])[0])
                    self.assertTrue(gates.scan_binary_path(name, tracked=True))

    def test_tar_suffix_only_matches_the_basename(self):
        for path in ("x.tar", "x.TAR.ZST", "file.tar.lz", "a.tar.custom.2"):
            self.assertTrue(gates.scan_binary_path(path, tracked=False), path)
        for path in ("x.target", "tar.txt", "x.tar.src/README.md"):
            self.assertEqual(gates.scan_binary_path(path, tracked=False), [], path)

    def test_repository_tree_currently_passes_hygiene(self):
        findings = gates.scan_repository(REPO)
        self.assertEqual(findings, [])


class HistoryTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.git("init", "-q")
        self.git("config", "commit.gpgsign", "false")
        self.git("config", "user.name", "Fixture")
        self.git("config", "user.email", "fixture@example.org")
        self.commit({"legacy.c": 524289, "code.c": 1})
        self.git("branch", "baseline")

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, text=True).strip()

    def commit(self, sizes):
        for name, size in sizes.items():
            path = self.root / name
            if size is None:
                path.unlink()
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"x" * size)
        self.git("add", "-Af")
        self.git("commit", "-qm", "fixture")
        return self.git("rev-parse", "HEAD")

    def check(self, base="baseline"):
        return subprocess.run(
            [sys.executable, str(REPO / "tools/check_commit_hygiene.py"),
             "--root", str(self.root), "--base", base],
            capture_output=True, text=True,
        )

    def test_deleted_archives_and_intermediate_oversize_remain_visible(self):
        files = {"a b.ZIP": 8 * 1024 * 1024, "板卡.elf": 1, "code.c": 524289}
        bad = self.commit(files)
        self.commit({"a b.ZIP": None, "板卡.elf": None, "code.c": 2})
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stderr)
        for name in files:
            self.assertIn(name, result.stderr)
        self.assertIn(bad[:12], result.stderr)
        self.assertIn("524289", result.stderr)
        self.assertNotIn("legacy.c", result.stderr)

    def test_registered_library_cannot_be_replaced_then_restored(self):
        manifest = json.loads((REPO / SOURCES).read_text(encoding="utf-8"))
        source = next(item for item in manifest["vendored"]
                      if item["origin_path"] == "platforms/beken/third_party/tirtc")
        real = (REPO / BK_LIBRARY).read_bytes()
        self.assertEqual(hashlib.sha256(real).hexdigest(), source["files"]["lib/libTiRTC.a"])
        registry = self.root / SOURCES
        registry.parent.mkdir(parents=True)
        registry.write_text(json.dumps(manifest))
        base = self.commit({})
        library = self.root / BK_LIBRARY
        library.parent.mkdir(parents=True)
        library.write_bytes(real)
        valid = self.commit({})
        result = self.check(base)
        self.assertEqual(result.returncode, 0, result.stderr)
        bad = self.commit({BK_LIBRARY: 8 * 1024 * 1024})
        source["files"]["lib/libTiRTC.a"] = hashlib.sha256(b"x").hexdigest()
        registry.write_text(json.dumps(manifest))
        forged = self.commit({BK_LIBRARY: 1})
        registry.write_bytes((REPO / SOURCES).read_bytes())
        library.write_bytes(real)
        restored = self.commit({})
        result = self.check(base)
        self.assertEqual(result.returncode, 1, result.stderr)
        for commit in (bad, forged):
            self.assertIn(commit[:12] + " " + BK_LIBRARY + ":", result.stderr)
        for commit in (valid, restored):
            self.assertNotIn(commit[:12], result.stderr)
        self.assertIn("SHA-256", result.stderr)

    def test_exact_limits_and_doc_images(self):
        self.commit({"code.c": 524288, "docs/guide/image.PNG": 2097152,
                     "docs/images/diagram.svg": 524289, "docs/x.JPEG": 2097152,
                     "docs/guide/recording.gif": 2097152})
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_no_extension_or_directory_wide_exemptions(self):
        paths = {"docs/guide/x.webp": 2097153, "elsewhere/x.png": 524289,
                 "docs/images/x.zip": 1, "docs/images/x.dat": 524289,
                 "docs/x.jpeg": 2097153, "docs/y.GIF": 2097153,
                 "other/x.jpeg": 524289, "other/y.gif": 524289, "other/libTiRTC.a": 1}
        paths.update({"file." + ext: 1 for ext in
                      "zip tar tar.gz tgz tar.xz tar.bz2 tar.zst tar.lz 7z rar elf bin o obj so dylib dll exe a".split()})
        bad = self.commit(paths)
        self.commit(dict.fromkeys(paths))
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stderr)
        for name in paths:
            with self.subTest(path=name):
                self.assertIn(name + ":", result.stderr)
        self.assertIn(bad[:12], result.stderr)

    def test_merge_and_renames_are_checked_even_after_deletion(self):
        self.git("checkout", "-qb", "side")
        self.git("mv", "code.c", "renamed.rar")
        renamed = self.commit({"side.c": 2})
        self.git("checkout", "-qb", "topic", "baseline")
        self.commit({"topic.c": 1})
        self.git("merge", "-q", "--no-commit", "side")
        merged = self.commit({"merge.zip": 1})
        self.commit({"renamed.rar": None, "merge.zip": None})
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(renamed[:12] + " renamed.rar:", result.stderr)
        self.assertIn(merged[:12] + " merge.zip:", result.stderr)

    def test_chinese_protected_filename_in_git_diff(self):
        name = "docs/framework/分层目录与Agent-Skill协作框架.md"
        self.commit({name: 1})
        self.assertEqual(gates.changed_files_from_git(self.root, "baseline"), [name])


class RepositoryGateTests(unittest.TestCase):
    def test_codeowners_is_active_and_draft_is_gone(self):
        owners = REPO / ".github" / "CODEOWNERS"
        self.assertTrue(owners.is_file())
        self.assertFalse((REPO / ".github" / "CODEOWNERS.draft").exists())
        text = owners.read_text(encoding="utf-8")
        self.assertIn("@tangeai-60", text)
        self.assertIn("@tangeai/xiaozhengtai", text)
        for account in (
            "tangeai-60",
            "wangtianyuan666",
            "bobaokang-tangeAI",
            "GG925407590",
            "xumeirong207-ops",
        ):
            self.assertIn(account, text)
        for forbidden in (
            "{架构维护人}",
            "王天元",
            "薄保康",
            "张伟杰",
            "以后",
            "填入开发账号",
        ):
            self.assertNotIn(forbidden, text)
        # 受保护路径写在最后，后写的规则覆盖前面的宽规则。
        protected_at = text.rfind("/hal/include/")
        fallback_at = text.find("*")
        team_at = text.find("/app/")
        self.assertGreater(protected_at, fallback_at)
        self.assertGreater(protected_at, team_at)
        self.assertIn("/docs/framework/architecture/", text)
        self.assertIn("/.github/", text)
        self.assertRegex(text, r"(?m)^/app/\s+@tangeai/xiaozhengtai\s*$")
        self.assertRegex(text, r"(?m)^/hal/include/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/net/api/include/xiaotai/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^\*\s+@tangeai/xiaozhengtai\s*$")
        self.assertNotRegex(text, r"(?m)^/docs/framework/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/skills/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/AGENTS\.md\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/docs/framework/architecture/\s+@tangeai-60\s*$")
        self.assertNotRegex(text, r"(?m)^/README[^/\s]*\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/docs/collaboration\.md\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/docs/adr/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/\*\*/AGENTS\.md\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/\.github/\s+@tangeai-60\s*$")

    def test_pull_request_template_requires_layer_interface_and_evidence(self):
        text = (REPO / ".github" / "pull_request_template.md").read_text(encoding="utf-8")
        for needle in (
            "所属层",
            "受保护路径",
            "已合并的接口 PR",
            "主机或 CI 已验证",
            "已编译",
            "已实板验证",
            "待实板验证",
            "需求来源",
            "所有开发 PR 请以 **`3.1`** 为目标分支",
            "`base=3.1`",
            "唯一版本标签为 `3.1`",
            "`2.1` 仅保留作历史维护",
            "`main` 仅供维护者同步正式发布",
            "发版 PR 必须带 `release` 标签",
            "唯一版本标签",
            "开发 PR 请填写",
            "整片 BIN", "IrisFW", "Linux USB 首装包",
            "① 界面与交互",
            "⑦ 芯片 SDK 与统一芯片接口",
        ):
            self.assertIn(needle, text)
        for forbidden in (
            "L1 ", "L2 ", "L3 ", "L4 ", "L5 ", "L6 ", "2.x",
            "日常开发 PR 一律提到", "日常开发从最新 `3.0`", "每板/变体一个版本号在前的 BIN",
        ):
            self.assertNotIn(forbidden, text)

    def test_release_notes_template_lists_formats_in_both_download_tables(self):
        text = (REPO / ".github/release_notes_template.md").read_text(encoding="utf-8")
        for heading, columns, formats, obsolete in (
            ("版本概览", "格式与用途 | 下载链接 | 内嵌固件身份",
             ("整片 BIN", "应用 BIN", "BK 原厂 BIN", "IrisFW", "Linux USB 首装包"), "一个 BIN"),
            ("Overview", "Format and use | Download link | Embedded firmware identity",
             ("Full-flash BIN", "application BIN", "BK vendor BIN", "IrisFW", "Linux USB installer ZIP"),
             "One BIN per board/variant"),
        ):
            with self.subTest(heading=heading):
                overview = text.split(f"### {heading}\n", 1)[1].split("\n### ", 1)[0]
                self.assertIn(columns, overview)
                table = next(block for block in overview.split("\n\n") if columns in block)
                header, separator, row = (line.strip("|").split("|") for line in table.splitlines())
                self.assertEqual(len(header), len(separator))
                self.assertEqual(len(header), len(row))
                format_column = columns.split(" | ")[0]
                format_cell = dict(zip(map(str.strip, header), row))[format_column]
                for name in formats:
                    self.assertIn(name, format_cell)
                self.assertNotIn(obsolete, text)

    def test_issue_templates_cover_chip_peripheral_and_feature(self):
        templates = {
            "chip_bringup.yml": ("新芯片", "所属层", "验收标准", "needs-triage"),
            "peripheral_driver.yml": ("新外设", "所属层", "验收标准", "needs-triage"),
            "product_feature.yml": ("产品功能", "所属层", "验收标准", "needs-triage"),
            "board_request.yml": ("needs-triage",),
            "bug_report.yml": ("needs-triage",),
        }
        root = REPO / ".github" / "ISSUE_TEMPLATE"
        for name, needles in templates.items():
            path = root / name
            self.assertTrue(path.is_file(), name)
            text = path.read_text(encoding="utf-8")
            for needle in needles:
                self.assertIn(needle, text, f"{name} missing {needle}")
        config = (root / "config.yml").read_text(encoding="utf-8")
        self.assertIn("blank_issues_enabled: true", config)

    def test_core_workflow_branches_and_diff_bases(self):
        workflows = REPO / ".github/workflows"
        current = "['3.0', '3.1']"
        shared = "['3.0', '3.1', '2.1']"
        for name, pr, push in (
            ("gates-3.0", current, current),
            ("gates-shared", shared, current),
            ("host-tests", current, current),
            ("firmware-build-3.0", current, None),
            ("license-checks", shared, None),
            ("protected-paths", current, None),
            ("rv1106-terminal", current, current),
        ):
            with self.subTest(workflow=name):
                text = (workflows / f"{name}.yml").read_text(encoding="utf-8")
                self.assertIn(f"  pull_request:\n    branches: {pr}\n", text)
                if push:
                    self.assertIn(f"  push:\n    branches: {push}\n", text)
                else:
                    self.assertNotIn("  push:", text)
                self.assertNotIn("origin/3.0", text)
        gates = (workflows / "gates-3.0.yml").read_text(encoding="utf-8")
        self.assertIn("github.event.pull_request.base.sha || github.event.before", gates)
        self.assertIn("github.base_ref || (github.ref == 'refs/heads/main' && 'main' || '3.1')", gates)
        self.assertIn('BASE="origin/$BASE_REF"', gates)

    def test_baseline_jobs_checkout_trusted_branches(self):
        workflows = REPO / ".github/workflows"
        for name, job in (("gates-3.0", "boundaries"), ("host-tests", "checks")):
            text = (workflows / f"{name}.yml").read_text(encoding="utf-8")
            checkout = text.split(f"  {job}:\n", 1)[1].split("uses: actions/checkout@", 1)[1]
            self.assertIn("fetch-depth: 0", checkout.split("      - ", 1)[0])
        weekly = (workflows / "arch-metrics-weekly.yml").read_text(encoding="utf-8")
        self.assertIn("ref: '3.1'", weekly)

    def test_pr_runs_once_and_only_superseded_pr_runs_are_cancelled(self):
        workflows = REPO / ".github/workflows"
        # 许可工作流只监听 PR，github.ref 自带 PR 编号，不能扩展到主线推送。
        license_checks = (workflows / "license-checks.yml").read_text(encoding="utf-8")
        self.assertIn("  pull_request:", license_checks)
        self.assertNotIn("  push:", license_checks)
        self.assertIn("group: license-checks-${{ github.workflow }}-${{ github.ref }}", license_checks)
        self.assertIn("cancel-in-progress: true", license_checks)
        for name in ("host-tests", "gates-3.0", "gates-shared", "protected-paths", "reject-main-pr",
                     "pr-base-branch-guard"):
            with self.subTest(workflow=name):
                text = (workflows / (name + ".yml")).read_text(encoding="utf-8")
                fallback = "github.run_id" if name in ("host-tests", "gates-3.0", "gates-shared") else "github.ref"
                group = "group: ${{ github.workflow }}-${{ github.event.pull_request.number || " + fallback + " }}"
                self.assertIn(group, text)
                self.assertIn("cancel-in-progress: ${{ github.event_name == 'pull_request' }}", text)

    def test_main_guard_requires_both_release_author_and_actor(self):
        text = (REPO / ".github/workflows/pr-base-branch-guard.yml").read_text(encoding="utf-8")
        self.assertIn("pull_request:\n    branches: [main]", text)
        self.assertNotIn("pull_request_target", text)
        self.assertIn("types: [opened, reopened, synchronize, edited]", text)
        self.assertIn("permissions:\n  contents: read", text)
        self.assertIn("concurrency:", text)
        self.assertIn("PR_AUTHOR: ${{ github.event.pull_request.user.login }}", text)
        script = text.split("run: |", 1)[1]
        self.assertNotIn("${{", script)
        admin = "tangeai-60"
        for author, actor, expected in (
            (admin, admin, 0), ("contributor", admin, 1),
            (admin, "contributor", 1), ("contributor", "contributor", 1),
        ):
            with self.subTest(author=author, actor=actor), tempfile.TemporaryDirectory() as tmp:
                summary = Path(tmp) / "summary"
                summary.touch()
                result = subprocess.run(
                    [find_bash(sys.platform), "-e", "-c", script],
                    env=dict(os.environ, PR_AUTHOR=author, GITHUB_ACTOR=actor,
                             GITHUB_STEP_SUMMARY=summary.as_posix()),
                    capture_output=True, encoding="utf-8",
                )
                self.assertEqual(result.returncode, expected, result.stderr)
                report = summary.read_text(encoding="utf-8")
                if expected:
                    self.assertIn("::error::", result.stdout)
                    for output in (report, result.stdout):
                        for hint in ("稳定发布主干", "release-only", "Edit", "3.1"):
                            self.assertIn(hint, output)
                else:
                    self.assertEqual(report, "")
                    self.assertNotIn("::error::", result.stdout)

    def test_hygiene_ci_checks_full_history_against_event_base(self):
        text = (REPO / ".github/workflows/gates-shared.yml").read_text(encoding="utf-8")
        job = text.split("  secrets:", 1)[1].split("  firmware-layout:", 1)[0]
        self.assertIn("fetch-depth: 0", job)
        self.assertIn("github.event.pull_request.base.sha", job)
        self.assertIn("github.event.before", job)
        self.assertIn('python3 tools/check_commit_hygiene.py --base "$BASE_SHA"', job)

    def test_required_workflow_jobs_are_named_and_independent(self):
        gates_yml = (REPO / ".github" / "workflows" / "gates-3.0.yml").read_text(encoding="utf-8")
        for job in ("boundaries:", "validate:", "coverage:", "contract:"):
            self.assertIn(job, gates_yml)
        self.assertIn("branches: ['3.0', '3.1']", gates_yml)
        shared = (REPO / ".github" / "workflows" / "gates-shared.yml").read_text(encoding="utf-8")
        for job in ("secrets:", "firmware-layout:"):
            self.assertIn(job, shared)
        self.assertIn("branches: ['3.0', '3.1', '2.1']", shared)
        host = (REPO / ".github" / "workflows" / "host-tests.yml").read_text(encoding="utf-8")
        self.assertIn("bash tools/check.sh", host)
        self.assertIn("port-common-3-0:", host)
        self.assertIn("win-sample-3-0:", host)
        protected = (REPO / ".github" / "workflows" / "protected-paths.yml").read_text(
            encoding="utf-8"
        )
        self.assertIn("interface-change", protected)
        self.assertIn("pull_request:", protected)
        reject = (REPO / ".github" / "workflows" / "reject-main-pr.yml").read_text(encoding="utf-8")
        self.assertIn("branches: [main]", reject)
        self.assertIn("release", reject)
        self.assertIn("types: [opened, synchronize, reopened, labeled, unlabeled, edited]", reject)
        self.assertIn("开发 PR 请改投 3.1", reject)
        self.assertIn("2.1 仅保留作历史维护", reject)
        triage = (REPO / ".github" / "workflows" / "issue-triage.yml").read_text(encoding="utf-8")
        self.assertIn("needs-triage", triage)
        self.assertIn("layer:", triage)

    def test_ledger_and_thread_gates(self):
        gates = (REPO / ".github/workflows/gates-3.0.yml").read_text(encoding="utf-8")
        metrics, boundaries = gates.split("  boundaries:", 1)
        self.assertIn("issues: read", metrics)
        self.assertIn("GH_TOKEN: ${{ github.token }}", metrics)
        self.assertIn("python3 tools/arch_metrics.py --check-orphan-issues", metrics)
        self.assertIn("python3 tools/diagnostics/thread_inventory.py", boundaries)
        local = (REPO / "tools/check.sh").read_text(encoding="utf-8")
        self.assertIn('python3 "$repo_dir/tools/diagnostics/thread_inventory.py"', local)
        self.assertNotIn("--check-orphan-issues", local)

    def test_issue_triage_without_checkout(self):
        workflow = (REPO / ".github/workflows/issue-triage.yml").read_text(encoding="utf-8")
        self.assertIn("types: [opened, edited, labeled, unlabeled]", workflow)
        self.assertIn(
            "  needs-triage:\n"
            "    if: github.event.issue.state == 'open' && (github.event.action != 'unlabeled' "
            "|| startsWith(github.event.label.name, 'layer:'))\n",
            workflow,
        )
        self.assertIn("GH_REPO: ${{ github.repository }}", workflow)
        script = workflow.split("run: |\n", 1)[1]
        with tempfile.TemporaryDirectory() as tmp:
            bash = find_bash(sys.platform)
            script_path = Path(tmp) / "triage.sh"
            # A shell function keeps the workflow offline without executable file modes.
            stub = """PATH=/usr/bin:/bin
gh() (
set -eu
test "$GH_REPO" = owner/repo
case "$*" in
  "issue view 42 "*) echo "$LABELS" ;;
  "issue edit 42 --add-label needs-triage") echo added ;;
  *) exit 1 ;;
esac
)
"""
            script_path.write_bytes((stub + script).encode("utf-8"))
            for labels, add in (("", True), ("bug", True), ("bug\nlayer:net", False),
                                ("needs-triage", False), ("needs-triage-2", True),
                                ("x-layer:net", True)):
                with self.subTest(labels=labels):
                    env = {"PATH": os.environ["PATH"], "GH_REPO": "owner/repo",
                           "ISSUE_NUMBER": "42", "LABELS": labels}
                    if "SystemRoot" in os.environ:
                        env["SystemRoot"] = os.environ["SystemRoot"]
                    result = subprocess.run([bash, "-e", str(script_path)], cwd=tmp,
                                            env=env, capture_output=True, encoding="utf-8")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout.splitlines().count("added"), int(add))


class CommandLineTests(unittest.TestCase):
    def test_protected_path_cli_lists_files_and_exits_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            listing = Path(tmp) / "changed.txt"
            listing.write_text("hal/include/xiaotai/hal.h\ncore/call/tests/call.c\n", encoding="utf-8")
            code, output = gates.run_protected_cli(["--changed-files", str(listing)])
            self.assertEqual(code, 0)
            self.assertIn("hal/include/xiaotai/hal.h", output)
            self.assertNotIn("core/call/src/call.c", output)

    def test_interface_path_sets(self):
        # 固化合法契约改动集合，使浅克隆也能回放。
        cases = (
            (
                "core/call/include/xiaotai/call.h",
                "core/intercom/include/xiaotai/intercom.h",
                "core/intercom/tests/intercom_test.c",
                "net/api/include/xiaotai/cloud_service.h",
                "net/api/tests/cloud_service_contract_test.c",
            ),
            (
                "core/media/include/xiaotai/media_control.h",
                "core/media/tests/control_contract.c",
                "hal/include/xiaotai/hal.h",
                "hal/tests/hal_test.c",
                "port/include/xiaotai/port/camera.h",
                "port/tests/chip_contract.c",
            ),
            (
                "common/framework/include/xiaotai/ui_contract.h",
                "core/desk/tests/ui_contract_test.c",
            ),
            (
                "common/framework/include/xiaotai/live_types.h",
                "common/framework/include/xiaotai/ui_contract.h",
                "common/framework/tests/live_assembly_contract_test.c",
            ),
            (
                "core/media/include/xiaotai/media_audio_format.h",
                "core/media/include/xiaotai/media_control.h",
                "core/media/tests/frame_contract.c",
                "net/api/include/xiaotai/cloud_media_bridge.h",
            ),
            (
                "docs/framework/chip-interface.md",
                "hal/include/xiaotai/hal_tensor.h",
                "hal/tests/CMakeLists.txt",
                "hal/tests/tensor_contract.c",
                "port/include/xiaotai/port/chip.h",
                "port/include/xiaotai/port/tensor.h",
                "port/tests/chip_contract.c",
                "port/tests/chip_probe.py",
                "port/tests/chip_suite.c",
                "tools/3_0_header_layers.json",
                "tools/check.sh",
                "tools/check_3_0_boundaries.py",
                "tools/tests/test_github_guardrails.py",
                "tools/tests/test_p0_boundary_matrix.py",
            ),
            (
                "common/framework/include/xiaotai/live_types.h",
                "common/framework/tests/live_assembly_contract_test.c",
                "hal/include/xiaotai/hal_video_decoder.h",
                "hal/tests/video_decoder_contract.c",
            ),
        )
        with tempfile.TemporaryDirectory() as tmp:
            listing = Path(tmp) / "paths"
            for paths in cases:
                with self.subTest(paths=paths):
                    listing.write_text("\n\n".join(paths) + "\n  \n", encoding="utf-8")
                    code, output = gates.run_protected_cli(["--changed-files", str(listing)])
                    self.assertEqual(code, 0, output)
                    self.assertIn("受保护路径改动", output)

    def test_all_public_header_roots(self):
        for header in ("core/media/include/xiaotai/media.h", "net/include/cloud.h",
                       "common/json/include/json.h", "hal/drivers/a/b/include/driver.h",
                       "core/call/include/xiaotai/call.h"):
            self.assertTrue(gates.is_protected_path(header))
            self.assertFalse(gates.public_header_conflicts([header, "core/desk/src/ui_test.c"]))
            for impl in ("core/media/src/a.c", "net/src/b.c", "common/json/src/c.c", "hal/drivers/d/e.c"):
                with self.subTest(header=header, impl=impl):
                    self.assertEqual(gates.public_header_conflicts([header, impl]), [impl])

    def test_public_header_split(self):
        with tempfile.TemporaryDirectory() as tmp:
            listing = Path(tmp) / "paths"

            def check(*paths):
                listing.write_text("\n".join(paths), encoding="utf-8")
                return gates.run_protected_cli(["--changed-files", str(listing)])[0]

            ledger = "tools/3_0_boundary_exceptions.json"
            self.assertEqual(check(ledger, "app/main.c", ".github/workflows/check.yml"), 0)
            for prefix in ("common/framework", "net/api", "hal", "port"):
                header = f"{prefix}/include/xiaotai/sub/api.h"
                self.assertEqual(check(header, ledger, "tools/3_0_header_layers.json",
                                       "docs/api.md", "tests/api.c", "hal/tests/api.c"), 0)
                for other in ("app/main.c", "hal/src/tests/private.h", "port/driver.cpp",
                              "hal/CMakeLists.txt", ".github/workflows/check.yml"):
                    with self.subTest(header=header, other=other):
                        self.assertEqual(check(header, other), 1)

    def test_hygiene_cli_fails_on_secret_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            leak = root / "leak.txt"
            leak.write_text("-----BEGIN " + "PRIVATE KEY-----\nabc\n-----END PRIVATE KEY-----\n", encoding="utf-8")
            findings = gates.scan_paths(root, ["leak.txt"])
            self.assertTrue(findings)


if __name__ == "__main__":
    unittest.main()
