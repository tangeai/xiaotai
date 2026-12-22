#!/usr/bin/env python3
"""GitHub 关卡：受保护路径、提交卫生、CODEOWNERS 与 3.0 模板必须能拦住越界改动。"""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import github_guardrails as gates  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


class ProtectedPathTests(unittest.TestCase):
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
        for name in ("hal_audio_aec", "hal_video_encoder"):
            path = f"hal/include/xiaotai/{name}.h"
            with self.subTest(path=path):
                self.assertEqual(gates.protected_changes([path]), [path])
                self.assertEqual(self.last_owner_rule(path)[1:], ["@tangeai-60"])

    def test_cloud_media_bridge_requires_interface_change(self):
        path = "net/api/include/xiaotai/cloud_media_bridge.h"
        self.assertEqual(gates.protected_changes([path, "net/api/src/cloud_media_bridge.c"]), [path])
        self.assertEqual(self.last_owner_rule(path), ["/" + path, "@tangeai-60"])

    def test_cloud_service_header_protection_is_exact(self):
        header = "net/api/include/xiaotai/cloud_service.h"
        for path in (header, "net/api/src/cloud_service.c", "net/api/include/xiaotai/api.h"):
            with self.subTest(path=path):
                rule = self.last_owner_rule(path)
                if path == header:
                    self.assertEqual(rule, ["/" + header, "@tangeai-60"])
                else:
                    self.assertEqual(rule[1:], ["@tangeai/xiaozhengtai"])
            with self.subTest(guardrails=path):
                self.assertEqual(gates.is_protected_path(path), path == header)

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
            "README.3.0.md",
            "skills/master-gate/SKILL.md",
            "app/contract/ui.contract.json",
        ]
        for path in protected:
            with self.subTest(path=path):
                self.assertTrue(gates.is_protected_path(path), path)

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

    def test_known_vendor_library_is_allowed(self):
        path = "platforms/esp-idf/third_party/tirtc/esp32s3/lib/libTiRTC.a"
        self.assertEqual(gates.scan_binary_path(path, tracked=True), [])

    def test_repository_tree_currently_passes_hygiene(self):
        findings = gates.scan_repository(REPO)
        self.assertEqual(findings, [])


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
        self.assertRegex(text, r"(?m)^\*\s+@tangeai/xiaozhengtai\s*$")
        self.assertRegex(text, r"(?m)^/docs/framework/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/skills/\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/AGENTS\.md\s+@tangeai-60\s*$")
        self.assertRegex(text, r"(?m)^/README\.3\.0\.md\s+@tangeai-60\s*$")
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
            "日常开发 PR 一律提到 `3.0`",
            "提到 `2.1`",
            "不要提到 `main`",
            "① 界面与交互",
            "⑦ 芯片 SDK 与统一芯片接口",
        ):
            self.assertIn(needle, text)
        for forbidden in ("L1 ", "L2 ", "L3 ", "L4 ", "L5 ", "L6 ", "2.x"):
            self.assertNotIn(forbidden, text)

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

    def test_required_workflow_jobs_are_named_and_independent(self):
        gates_yml = (REPO / ".github" / "workflows" / "gates-3.0.yml").read_text(encoding="utf-8")
        for job in ("boundaries:", "validate:", "coverage:", "contract:"):
            self.assertIn(job, gates_yml)
        self.assertIn("branches: [3.0]", gates_yml)
        shared = (REPO / ".github" / "workflows" / "gates-shared.yml").read_text(encoding="utf-8")
        for job in ("secrets:", "firmware-layout:"):
            self.assertIn(job, shared)
        self.assertIn("branches: [3.0, 2.1]", shared)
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
        triage = (REPO / ".github" / "workflows" / "issue-triage.yml").read_text(encoding="utf-8")
        self.assertIn("needs-triage", triage)
        self.assertIn("layer:", triage)


class CommandLineTests(unittest.TestCase):
    def test_protected_path_cli_lists_files_and_exits_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            listing = Path(tmp) / "changed.txt"
            listing.write_text("hal/include/xiaotai/hal.h\ncore/call/src/call.c\n", encoding="utf-8")
            code, output = gates.run_protected_cli(["--changed-files", str(listing)])
            self.assertEqual(code, 0)
            self.assertIn("hal/include/xiaotai/hal.h", output)
            self.assertNotIn("core/call/src/call.c", output)

    def test_hygiene_cli_fails_on_secret_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            leak = root / "leak.txt"
            leak.write_text("-----BEGIN " + "PRIVATE KEY-----\nabc\n-----END PRIVATE KEY-----\n", encoding="utf-8")
            findings = gates.scan_paths(root, ["leak.txt"])
            self.assertTrue(findings)


if __name__ == "__main__":
    unittest.main()
