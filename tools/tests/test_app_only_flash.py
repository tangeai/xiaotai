# SPDX-License-Identifier: MIT
"""tools/firmware/app_only_flash.py: the printed command writes only the app slot."""
import contextlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
import app_only_flash as af  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
MOSAICO = ROOT / "firmware/esp-idf/esp32s31/mosaico-s31-xiaotai"
P4 = ROOT / "firmware/esp-idf/esp32p4/waveshare-p4-xiaotai"


def table_bytes(rows):
    data = b"".join(af.ENTRY.pack(b"\xaa\x50", kind, subtype, offset, size, name.encode(), 0)
                    for name, kind, subtype, offset, size in rows)
    return data + b"\xff" * (0xC00 - len(data))


class AppOnlyFlash(unittest.TestCase):
    def build(self, tmp, rows, app_offset=0x210000, app_size=0x1000, chip="esp32s31", files=None):
        build = Path(tmp)
        (build / "partition_table").mkdir()
        (build / "partition_table/partition-table.bin").write_bytes(table_bytes(rows))
        (build / "app.bin").write_bytes(b"\0" * app_size)
        files = files or {"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                          "0x9000": "ota_data_initial.bin"}
        (build / "flasher_args.json").write_text(json.dumps({
            "flash_files": {**files, hex(app_offset): "app.bin"},
            "app": {"offset": hex(app_offset), "file": "app.bin"},
            "extra_esptool_args": {"chip": chip, "before": "default-reset", "stub": chip == "esp32p4"}}))
        return build

    def test_mosaico_layout_writes_only_main_app(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            result = af.plan(self.build(tmp, rows), MOSAICO, "COM3")
        self.assertEqual(result["slot"], "main_app")
        self.assertEqual(result["skipped"], ["0x2000", "0x8000", "0x9000"])
        command = result["command"]
        self.assertEqual(command[command.index("write-flash") + 1:], ["0x210000", str(Path(tmp) / "app.bin")])
        self.assertIn("watchdog-reset", command)
        self.assertNotIn("@flash_args", " ".join(command))

    def test_rom_port_skips_the_reset_before(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            command = af.plan(self.build(tmp, rows), MOSAICO, "COM3", before="no-reset")["command"]
        self.assertEqual(command[command.index("--before") + 1], "no-reset")
        self.assertEqual(command[command.index("write-flash") + 1], "0x210000")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows)
            with self.assertRaisesRegex(af.PlanError, "--before"):
                af.plan(build, MOSAICO, before="usb-reset")
            with self.assertRaisesRegex(af.PlanError, "--after"):
                af.plan(build, MOSAICO, after="soft-reset")

    def test_p4_layout_writes_only_factory_and_keeps_nvs(self):
        rows = af.read_csv(P4 / "partitions.csv")
        files = {"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin"}
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x10000, chip="esp32p4", files=files)
            with self.assertRaisesRegex(af.PlanError, "protected"):
                af.plan(build, P4)  # the 2 MB default stays until a board opts out
            result = af.plan(build, P4, "COM3", protect_below=0x10000, after="hard-reset")
        self.assertEqual((result["slot"], result["offset"]), ("factory", 0x10000))
        self.assertEqual(result["skipped"], ["0x2000", "0x8000"])
        command = result["command"]
        self.assertEqual(command[command.index("write-flash") + 1:], ["0x10000", str(Path(tmp) / "app.bin")])
        self.assertEqual(command[command.index("--after") + 1], "hard-reset")
        self.assertNotIn("--no-stub", command)
        nvs = next(row for row in rows if row[0] == "nvs")
        self.assertLessEqual(nvs[3] + nvs[4], 0x10000)  # settings sit below the only written offset

    def test_main_accepts_the_new_options(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows)
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertEqual(af.main([str(build), "--project", str(MOSAICO), "--before", "no-reset"]), 0)
                self.assertEqual(af.main([str(build), "--project", str(MOSAICO), "--protect-below", "0x300000"]), 1)
        self.assertIn("--before no-reset", out.getvalue())
        self.assertIn("protected first 0x300000", err.getvalue())

    def test_refuses_unsafe_builds(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            changed = [r if r[0] != "nvs" else (r[0], r[1], r[2], r[3], 0x20000) for r in rows]
            with self.assertRaisesRegex(af.PlanError, "differs from partitions.csv"):
                af.plan(self.build(tmp, changed), MOSAICO)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(af.PlanError, "protected"):
                af.plan(self.build(tmp, rows, app_offset=0x20000), MOSAICO)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(af.PlanError, "holds"):
                af.plan(self.build(tmp, rows, app_size=0xdf0001), MOSAICO)


if __name__ == "__main__":
    unittest.main()
