#!/usr/bin/env python3
"""Contract checks for the Byle ACE86S (BR28) board."""

from __future__ import annotations

import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from board_registry import build_command, find_board, load_boards  # noqa: E402


class ByleBoardTests(unittest.TestCase):
    def setUp(self) -> None:
        self.boards = load_boards(ROOT)
        self.board = find_board(self.boards, "ace86s-baseboard-v3")

    def test_manifest_identity(self) -> None:
        self.assertEqual(self.board.data["platform"], "byle")
        self.assertEqual(self.board.data["target"], "br28")
        self.assertEqual(self.board.data["project_dir"],
                         "firmware/byle/br28/ace86s-xiaotai")
        self.assertEqual(self.board.default_variant(), "default")

    def test_variant_is_headless_key(self) -> None:
        variant = self.board.data["variants"][0]
        self.assertEqual(variant["interaction_profile"], "headless-key")
        self.assertEqual(variant["layout_profile"], "none")

    def test_build_command_uses_native_script(self) -> None:
        command, cwd = build_command(ROOT, self.board, "default")
        self.assertEqual(command, ["bash", "tools/build.sh"])
        self.assertEqual(cwd, self.board.project_path(ROOT))

    def test_project_layout(self) -> None:
        project = self.board.project_path(ROOT)
        for relative in (
            "VERSION.md",
            "tools/build.sh",
            "tools/sdk_patch.py",
            "app/cfg.inc",
            "app/filelist.inc",
            "app/include_dir.inc",
            "app/include_lib.inc",
        ):
            self.assertTrue((project / relative).is_file(), relative)

    def test_platform_tree(self) -> None:
        platform = ROOT / "platforms/byle"
        self.assertTrue((platform / "README.md").is_file())
        self.assertTrue((platform / "third_party/tirtc/lib/libTiRTC_comb.a").is_file())
        self.assertTrue((platform / "third_party/tirtc/lib/libwebrtc_nosctp.a").is_file())

    def test_no_select_or_poll_in_platform_sources(self) -> None:
        platform = ROOT / "platforms/byle"
        offenders = []
        for path in platform.rglob("*"):
            if path.suffix not in {".c", ".h"}:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            if re.search(r"\b(lwip_)?(select|poll)\s*\(", text):
                offenders.append(str(path.relative_to(ROOT)))
        self.assertEqual(offenders, [])

    def test_network_timeout_contract(self) -> None:
        platform = ROOT / "platforms/byle"
        offenders = []
        for path in platform.rglob("*.c"):
            text = path.read_text(encoding="utf-8", errors="replace")
            if "SO_RCVTIMEO" in text or "SO_SNDTIMEO" in text:
                if "struct timeval" in text:
                    offenders.append(str(path.relative_to(ROOT)))
        self.assertEqual(offenders, [])


if __name__ == "__main__":
    unittest.main()
