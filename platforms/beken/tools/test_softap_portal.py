#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""SoftAP provisioning page layout and JavaScript syntax checks.

Restores the SoftAP portal contract checks previously run from
lckfb-bk7258-xiaotai/tools/test_contract.py for platforms/beken/runtime and
extends JavaScript syntax checking to the 3.0 shared net/web/setup.html page.
"""
from __future__ import annotations

import ast
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
LEGACY_NETWORK = ROOT / "platforms/beken/runtime/src/xiaotai_network.c"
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
    def test_beken_runtime_softap_page_layout_and_js_syntax(self) -> None:
        network_source = LEGACY_NETWORK.read_text(encoding="utf-8")
        for token in (
            "Location: http://192.168.6.1/",
            "generate_204",
            "hotspot-detect.html",
            "connecttest.txt",
        ):
            self.assertIn(token, network_source, "SoftAP must intercept DNS and redirect OS captive probes")

        page_match = re.search(
            r'static const char s_setup_page\[\]\s*=\s*((?:"(?:\\.|[^"\\])*"\s*)+);',
            network_source,
            re.DOTALL,
        )
        self.assertIsNotNone(page_match, "embedded SoftAP page is missing")
        page_literals = re.findall(r'"(?:\\.|[^"\\])*"', page_match.group(1))
        setup_page = "".join(ast.literal_eval(value) for value in page_literals)

        for token in (
            "<section id=choose>",
            "<section id=password class=hidden>",
            "max-width:480px",
            "/api/setup",
        ):
            self.assertIn(token, setup_page, "embedded SoftAP page does not preserve the approved A layout")

        script_match = re.search(r"<script>(.*?)</script>", setup_page, re.DOTALL)
        self.assertIsNotNone(script_match, "embedded SoftAP JavaScript is missing")
        syntax = _check_js_syntax(script_match.group(1))
        self.assertEqual(
            syntax.returncode,
            0,
            "embedded SoftAP JavaScript is invalid: " + syntax.stderr.strip(),
        )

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
