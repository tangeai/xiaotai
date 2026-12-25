#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""SoftAP provisioning page JavaScript syntax checks for 3.0 shared setup.html."""
from __future__ import annotations

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
V3_SETUP_PAGE = ROOT / "net/web/setup.html"


def _check_js_syntax(script: str) -> subprocess.CompletedProcess[str]:
    with tempfile.NamedTemporaryFile("w", suffix=".js", encoding="utf-8") as script_file:
        script_file.write(script)
        script_file.flush()
        return subprocess.run(
            ["node", "--check", script_file.name],
            capture_output=True,
            text=True,
            check=False,
        )


class SoftApPortalTests(unittest.TestCase):
    def test_v3_shared_setup_page_js_syntax(self) -> None:
        setup_page = V3_SETUP_PAGE.read_text(encoding="utf-8")
        script_match = re.search(r"<script>(.*?)</script>", setup_page, re.DOTALL)
        self.assertIsNotNone(script_match, "3.0 shared SoftAP JavaScript is missing")
        syntax = _check_js_syntax(script_match.group(1))
        self.assertEqual(
            syntax.returncode,
            0,
            "3.0 shared SoftAP JavaScript is invalid: " + syntax.stderr.strip(),
        )


if __name__ == "__main__":
    unittest.main()
