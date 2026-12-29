#!/usr/bin/env python3
"""禁止新增按板固件目录：只允许共享工程、桌面样例和迁移白名单。"""

from __future__ import annotations

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_firmware_layout as layout  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def write_allowlist(path: Path, entries: list[str]) -> None:
    path.write_text("".join(f"{item}  # test\n" for item in entries), encoding="utf-8")


class FirmwareLayoutTests(unittest.TestCase):
    def test_git_utf8_allowlist(self):
        with patch.object(subprocess, "check_output", return_value="firmware/旧板  # 迁移") as show:
            entries = layout.base_allowlist(REPO, "HEAD", "tools/firmware_layout_allowlist.txt")
        self.assertEqual(entries, ["firmware/旧板"])
        self.assertEqual(show.call_args.kwargs.get("encoding"), "utf-8")

    def test_repository_layout_currently_passes(self):
        findings = layout.check_layout(REPO)
        self.assertEqual(findings, [])

    def test_firmware_agents_file_is_accepted(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            firmware = root / "firmware"
            firmware.mkdir()
            (firmware / "AGENTS.md").write_text("# agents\n", encoding="utf-8")
            (firmware / "esp-idf" / "app").mkdir(parents=True)
            allowlist = root / "allowlist.txt"
            write_allowlist(allowlist, [])
            self.assertEqual(layout.check_layout(root, allowlist_path=allowlist), [])

    def test_unknown_firmware_root_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            firmware = root / "firmware"
            firmware.mkdir()
            (firmware / "README.md").write_text("# extra\n", encoding="utf-8")
            allowlist = root / "allowlist.txt"
            write_allowlist(allowlist, [])
            findings = layout.check_layout(root, allowlist_path=allowlist)
            self.assertTrue(findings)
            self.assertIn("firmware/README.md", "\n".join(findings))

    def test_unknown_board_project_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "firmware" / "esp-idf" / "app").mkdir(parents=True)
            (root / "firmware" / "esp-idf" / "common").mkdir(parents=True)
            (root / "firmware" / "esp-idf" / "esp32s3" / "brand-new-board").mkdir(parents=True)
            allowlist = root / "allowlist.txt"
            write_allowlist(allowlist, [])
            findings = layout.check_layout(root, allowlist_path=allowlist)
            self.assertTrue(findings)
            text = "\n".join(findings)
            self.assertIn("brand-new-board", text)
            self.assertIn("boards/<芯片>/<开发板>/board.json", text)
            self.assertIn("product.json", text)
            self.assertIn("issues/154", text)

    def test_embedded_linux_shares_one_project_alongside_the_desktop_sample(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            linux = root / "firmware" / "linux"
            for name in ("app", "xiaotai-linux-sample"):
                (linux / name / "main").mkdir(parents=True)
            allowlist = root / "allowlist.txt"
            write_allowlist(allowlist, [])
            self.assertEqual(layout.check_layout(root, allowlist_path=allowlist), [])

    def test_linux_per_board_projects_outside_the_shared_tree_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            linux = root / "firmware" / "linux"
            (linux / "app").mkdir(parents=True)
            (linux / "app-board").mkdir()
            (linux / "soc" / "custom-board").mkdir(parents=True)
            allowlist = root / "allowlist.txt"
            write_allowlist(allowlist, [])
            findings = "\n".join(layout.check_layout(root, allowlist_path=allowlist))
            self.assertIn("firmware/linux/app-board", findings)
            self.assertIn("firmware/linux/soc", findings)

    def test_byle_shared_project_is_accepted_without_allowlist(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for sdk in ("byle", "esp-idf", "beken"):
                (root / "firmware" / sdk / "app" / "src").mkdir(parents=True)
            self.assertEqual(layout.check_layout(root), [])

    def test_byle_projects_outside_shared_tree_are_rejected(self):
        for project in ("br28/ace86s-xiaotai", "other-board", "app-copy"):
            with self.subTest(project=project), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "firmware" / "byle" / "app").mkdir(parents=True)
                (root / "firmware" / "byle" / project).mkdir(parents=True)
                findings = layout.check_layout(root)
                self.assertIn(f"firmware/byle/{project}:", "\n".join(findings))

    def test_allowlisted_legacy_project_is_accepted(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = root / "firmware" / "esp-idf" / "esp32s3" / "lckfb-esp32s3-xiaotai"
            project.mkdir(parents=True)
            allowlist = root / "allowlist.txt"
            write_allowlist(
                allowlist,
                ["firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"],
            )
            self.assertEqual(layout.check_layout(root, allowlist_path=allowlist), [])

    def test_allowlist_cannot_gain_entries(self):
        findings = layout.allowlist_additions(
            previous=["firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"],
            current=[
                "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai",
                "firmware/esp-idf/esp32s3/brand-new-board",
            ],
        )
        self.assertEqual(findings, ["firmware/esp-idf/esp32s3/brand-new-board"])

    def test_allowlist_may_shrink(self):
        findings = layout.allowlist_additions(
            previous=[
                "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai",
                "firmware/esp-idf/esp32s3/m5stack-cores3-lite",
            ],
            current=["firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"],
        )
        self.assertEqual(findings, [])

    def test_cli_fails_on_new_board_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "firmware" / "beken" / "bk7258" / "new-bk-board").mkdir(parents=True)
            allowlist = root / "tools" / "firmware_layout_allowlist.txt"
            allowlist.parent.mkdir(parents=True)
            write_allowlist(allowlist, [])
            script = Path(__file__).resolve().parents[1] / "check_firmware_layout.py"
            result = subprocess.run(
                [sys.executable, str(script), "--root", str(root)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            output = result.stderr + result.stdout
            self.assertIn("new-bk-board", output)
            self.assertIn("boards/<芯片>/<开发板>/board.json", output)


if __name__ == "__main__":
    unittest.main()
