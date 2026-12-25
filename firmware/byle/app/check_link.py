# SPDX-License-Identifier: MIT
"""Offline BR28 link regressions with the pinned SDK and target tools."""

import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

import link


class BootLink(unittest.TestCase):
    def setUp(self):
        self.sdk = Path(os.environ["BYLE_SDK_DIR"]).resolve(strict=True)
        self.tc = Path(os.environ["BYLE_PI32_DIR"]).resolve(strict=True)
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.out = self.root / "out"
        self.main = self.root / "main/main.c"
        self.main.parent.mkdir()
        shutil.copyfile(link.APP / "profile.h", self.root / "profile.h")
        self.source = (link.APP / "main/main.c").read_text(encoding="utf-8")
        self.enterContext(patch.object(link, "APP", self.root))

    def check_rejected(self, source, caller):
        self.main.write_text(source, encoding="utf-8")
        with self.assertRaisesRegex(SystemExit, "Unexpected startup path at " + caller):
            link.build(self.sdk, self.tc, self.out)
        self.assertFalse(self.out.exists())

    def test_sdk_weak_entry(self):
        self.check_rejected(self.source.replace("void app_main(", "void unused_entry("), "app_task_init")

    def test_missing_and_late_sampling(self):
        start = self.source.index("    if (!byle_time_init())")
        logger = "    xiaotai_log_start();\n"
        pos = self.source.index(logger, start)
        before, init, after = self.source[:start], self.source[start:pos], self.source[pos + len(logger):]
        self.check_rejected(before + logger + after, "app_main")
        self.check_rejected(before + logger + init + after, "app_main")

    def test_same_basename_and_existing_output(self):
        self.main.write_text(self.source, encoding="utf-8")
        for folder in ("include", "byle", "common"):
            shutil.copytree(link.ROOT / "port" / folder, self.root / "port" / folder,
                            ignore=shutil.ignore_patterns("tests", "__pycache__"))
        units = ("byle/main", "common/main", "byle/spi")
        for i, unit in enumerate(units):
            probe = self.root / "port" / (unit + ".c")
            probe.write_text(f"int probe_{i}(void) {{ return {i}; }}\n", encoding="utf-8")
        with patch.object(link, "ROOT", self.root), patch.object(link, "PORT_UNITS", units + link.PORT_UNITS):
            link.build(self.sdk, self.tc, self.out)
        self.assertTrue((self.out / "budget.json").is_file())
        elf = (self.out / "boot.elf").read_bytes()
        with self.assertRaisesRegex(SystemExit, "Output already exists"):
            link.build(self.sdk, self.tc, self.out)
        self.assertEqual((self.out / "boot.elf").read_bytes(), elf)


if __name__ == "__main__":
    unittest.main()
