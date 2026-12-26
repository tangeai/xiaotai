# SPDX-License-Identifier: MIT
"""Synthetic boundary cases. No SDK, device or flash image required."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

if __package__:
    from . import check_flash as flash
else:
    import check_flash as flash


# Match the repeated sections, decimal output of set /a and trailing semicolons.
REFERENCE = """[SYS_CFG_PARAM]
UTBD=115200;
[RESERVED_CONFIG]
VM_ADR=2920448;
VM_LEN=32768;
VM_OPT=1;
[RESERVED_CONFIG]
KWSRESIF_ADR=0x3f9000;
KWSRESIF_LEN=16384;
KWSRESIF_OPT=1;
[RESERVED_CONFIG]
BTIF_ADR=0x3fe000;
BTIF_LEN=0x1000;
BTIF_OPT=1;
"""

IDENTITY = """CHIP_NAME=JL701N;
PID=byleF3;
ENTRY=0x6000120;
FORCE_4K_ALIGN=YES;
FLASH_WRITE_PROTECT=YES;
"""
HISTORY = "FLASH_BIN_SIZE=0x26c000\nFLASH_NEED_SIZE=0x3ff000\nERASE MODE=vm\n"


class OfflineAudit(unittest.TestCase):
    def test_identity(self):
        config = REFERENCE.replace("UTBD=115200;", IDENTITY)
        self.assertEqual(flash.reservations(config), flash.RESERVED)
        for missing in ("KWSRESIF_OPT=1;", "BTIF_OPT=1;"):
            with self.subTest(missing=missing), self.assertRaises(ValueError):
                flash.reservations(config.replace(missing, ""))
        for field in IDENTITY.splitlines():
            for replacement in ("", field + "\n" + field, field.split("=")[0] + "=other;"):
                with self.subTest(field=field, replacement=replacement), self.assertRaises(ValueError):
                    flash.reservations(config.replace(field, replacement))

    def history(self, text, *extra):
        # Exercise the real CLI with no SDK, pi32 toolchain, or hardware inputs.
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "history.txt"
            path.write_text(text, encoding="utf-8-sig")
            result = subprocess.run(
                [sys.executable, "-B", str(Path(flash.__file__).resolve()), "--history", str(path), *extra],
                cwd=folder, text=True, capture_output=True, timeout=10)
            self.assertEqual(list(Path(folder).iterdir()), [path])
            self.assertEqual(path.read_text(encoding="utf-8-sig"), text)
            return result

    def test_destructive_erase(self):
        for mode in ("vm", "all"):
            result = self.history(HISTORY.replace("vm", mode))
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(f"ERASE MODE={mode}", result.stderr)
            self.assertIn("0x26C000", result.stdout)
            self.assertIn("0x3FF000", result.stdout)
            self.assertIn("380928", result.stdout)

    def test_inconsistent_history(self):
        for changed in (HISTORY.replace("26c000", "2ca000"), HISTORY.replace("26c000", "26c001"),
                        HISTORY.replace("26c000", "0"), HISTORY.replace("3ff000", "400000"),
                        HISTORY.replace("3ff000", "3fe000"), HISTORY.replace("vm", "unknown"),
                        HISTORY.split("ERASE")[0], HISTORY + "ERASE MODE=all\n",
                        HISTORY + "FLASH_BIN_SIZE=0x26c000\n", HISTORY + "extra=private_value\n"):
            with self.subTest(changed=changed):
                result = self.history(changed)
                self.assertEqual(result.returncode, 2)
                self.assertIn("history unverified", result.stderr)
                self.assertNotIn("private_value", result.stdout + result.stderr)

    def test_history_must_not_use_build_inputs(self):
        for option in ("--build", "--assets", "--config", "--flash-bytes", "--erase-bytes"):
            with self.subTest(option=option):
                result = self.history(HISTORY, option, "4096")
                self.assertEqual(result.returncode, 2)
                self.assertNotIn("Linked sections", result.stdout)


class FlashTest(unittest.TestCase):
    def test_reference(self):
        regions = flash.reservations(REFERENCE)
        self.assertEqual(regions, flash.RESERVED)
        flash.check_layout(regions, 4194304, 4096, 0x2c8fff)

    def test_ambiguous_configuration(self):
        for changed in (REFERENCE + "BTIF_OPT=1;", REFERENCE + "OTHER_ADR=0;",
                        REFERENCE + "[RESERVED_EXPAND_CONFIG]",
                        REFERENCE.replace("VM_OPT=1;", ""), REFERENCE.replace("32768", "-1"),
                        REFERENCE.replace("32768", "0x100000000"), REFERENCE.replace("32768", "%vm_size%")):
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                flash.reservations(changed)

    def test_wrong_reservations(self):
        for name, entry in (("VM", (0x29000, 32768, 1)), ("VM", (flash.VM, 32768, 0)),
                            ("VM", (flash.VM, 0, 1)), ("KWSRESIF", (0x2ca000, 16384, 1)),
                            ("KWSRESIF", (flash.KWS, 8192, 1)), ("BTIF", (0x3fe100, 4096, 1)),
                            ("BTIF", (0x3ff000, 8192, 1))):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                flash.check_layout({**flash.RESERVED, name: entry}, 4194304, 4096, 102400)

    def test_payload_and_geometry(self):
        for capacity, erase, size in ((4194304, 4096, 0), (4194304, 4096, flash.VM),
                                      (4194304, 4096, flash.VM + 1), (8388608, 4096, 102400),
                                      (4194304, 65536, 102400), (4194304, 0, 102400)):
            with self.subTest(size=size), self.assertRaises(ValueError):
                flash.check_layout(flash.RESERVED, capacity, erase, size)

    def test_companion_lengths(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name in flash.COMPANIONS:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"x" * 16)
            self.assertEqual(flash.payload_size(root, 1024), 1088)
            path.write_bytes(b"")
            with self.assertRaises(ValueError):
                flash.payload_size(root, 1024)
            with self.assertRaises(ValueError):
                flash.payload_size(root / "missing", 1024)

    def test_linked_ranges(self):
        symbols = dict(_start=0x6000120, CODE_BEG=0x6000120, text_begin=0x6000120,
                       data_begin=0x600c05c, data_addr=0x107040, data_code_begin=0x600c45c,
                       data_code_addr=0x109c60, aec_begin=0x6010bac,
                       text_size=48956, data_size=1024, data_code_size=18256)
        sections = {".text": (48956, 0x6000120), ".data": (1024, 0x107040), ".data_code": (18256, 0x109c60)}
        self.assertEqual(flash.image_size(symbols, sections), 68236)
        for key in symbols:
            with self.subTest(key=key), self.assertRaises(ValueError):
                flash.image_size({**symbols, key: symbols[key] - 1}, sections)


if __name__ == "__main__":
    unittest.main()
