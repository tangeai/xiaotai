# SPDX-License-Identifier: MIT
"""Offline BR28 link regressions with the pinned SDK and target tools."""

import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import check_flash, link
else:
    import check_flash
    import link


class BootLink(unittest.TestCase):
    def setUp(self):
        self.assertTrue(os.getenv("BYLE_SDK_DIR"), "Set BYLE_SDK_DIR to the local SDK repository")
        self.sdk = Path(os.environ["BYLE_SDK_DIR"]).resolve(strict=True)
        self.tc = link.toolchain()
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

    def test_missing_ble_receiver(self):
        self.check_rejected(self.source.replace("if (!byle_ble_rx_check())", "if (0)"), "app_main")

    def test_ble_reference_without_call(self):
        # Keep the receiver in the ELF, but never invoke it from the entry.
        self.check_rejected(self.source.replace("if (!byle_ble_rx_check())",
                            "bool (*volatile address)(void) = byle_ble_rx_check; if (!address)"), "app_main")

    def test_missing_uart_queue(self):
        self.check_rejected(self.source.replace("if (!byle_uart_tx_check())", "if (0)"), "app_main")

    def test_uart_reference_without_call(self):
        self.check_rejected(self.source.replace("if (!byle_uart_tx_check())",
                            "bool (*volatile address)(void) = byle_uart_tx_check; if (!address)"), "app_main")

    def test_missing_and_late_sampling(self):
        start = self.source.index("    if (!byle_time_init())")
        logger = "    xiaotai_log_start();\n"
        pos = self.source.index(logger, start)
        before, init, after = self.source[:start], self.source[start:pos], self.source[pos + len(logger):]
        self.check_rejected(before + logger + after, "app_main")
        self.check_rejected(before + logger + init + after, "app_main")

    def test_bad_task_table(self):
        changes = (
            ('"systimer"', '"timer"'),
            ('"sys_event"', '"systimer"'),
            ('128, 0}', '129, 0}'),
            ('256, 0}', '0, 0}'),
            ('1536, 1024}', '1536, 0}'),
            ('1536, 1024}', '1536, 1023}'),
            ('{NULL, 0, 0, 0, 0}', ''),
            ('{NULL, 0, 0, 0, 0}', '{"extra", 1, 0, 128, 0}'),
        )
        for i, (before, after) in enumerate(changes):
            with self.subTest(change=(before, after)):
                self.assertEqual(self.source.count(before), 1)
                self.main.write_text(self.source.replace(before, after), encoding="utf-8")
                out = self.root / f"bad-{i}"
                with self.assertRaisesRegex(SystemExit, "Invalid SDK task"):
                    link.build(self.sdk, self.tc, out)
                self.assertFalse(out.exists())

    def test_changed_task_budget(self):
        self.main.write_text(self.source.replace("1536, 1024", "1568, 1024"), encoding="utf-8")
        report = json.loads(link.build(self.sdk, self.tc, self.out))
        self.assertEqual(report["sdk_tasks"]["app_core"]["stack_bytes"], 6272)

    def test_same_basename_and_existing_output(self):
        self.main.write_text(self.source, encoding="utf-8")
        for folder in ("include", "byle", "common"):
            shutil.copytree(link.ROOT / "port" / folder, self.root / "port" / folder,
                            ignore=shutil.ignore_patterns("tests", "__pycache__"))
        units = ("byle/probe/main", "common/probe/main", "byle/probe/spi")
        for i, unit in enumerate(units):
            probe = self.root / "port" / (unit + ".c")
            probe.parent.mkdir(parents=True, exist_ok=True)
            probe.write_text(f"int probe_{i}(void) {{ return {i}; }}\n", encoding="utf-8")
        with patch.object(link, "ROOT", self.root), patch.object(link, "PORT_UNITS", units + link.PORT_UNITS):
            link.build(self.sdk, self.tc, self.out)
        report = json.loads((self.out / "budget.json").read_text(encoding="utf-8"))
        self.assertEqual(report["sdk_tasks"], {
            "app_core": {"stack_bytes": 6144, "queue_bytes": 1024},
            "sys_event": {"stack_bytes": 1024, "queue_bytes": 0},
            "systimer": {"stack_bytes": 512, "queue_bytes": 0},
        })
        self.assertGreater(check_flash.inspect(self.out), 0)
        elf = (self.out / "boot.elf").read_bytes()
        with self.assertRaisesRegex(SystemExit, "Output already exists"):
            link.build(self.sdk, self.tc, self.out)
        with self.assertRaisesRegex(SystemExit, "Output already exists"):
            link.build(self.sdk, self.tc, self.root / "unused" / ".." / "out")
        self.assertFalse((self.root / "unused").exists())
        self.assertEqual((self.out / "boot.elf").read_bytes(), elf)


if __name__ == "__main__":
    link.require(os.getenv("BYLE_SDK_DIR"), "Set BYLE_SDK_DIR to the local SDK repository")
    link.toolchain()
    unittest.main()
