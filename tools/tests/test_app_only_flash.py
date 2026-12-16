# SPDX-License-Identifier: MIT
"""tools/firmware/app_only_flash.py: the printed command writes only the app slot."""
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


def table_bytes(rows):
    data = b"".join(af.ENTRY.pack(b"\xaa\x50", kind, subtype, offset, size, name.encode(), 0)
                    for name, kind, subtype, offset, size in rows)
    return data + b"\xff" * (0xC00 - len(data))


class AppOnlyFlash(unittest.TestCase):
    def build(self, tmp, rows, app_offset=0x210000, app_size=0x1000):
        build = Path(tmp)
        (build / "partition_table").mkdir()
        (build / "partition_table/partition-table.bin").write_bytes(table_bytes(rows))
        (build / "app.bin").write_bytes(b"\0" * app_size)
        (build / "flasher_args.json").write_text(json.dumps({
            "flash_files": {"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                            "0x9000": "ota_data_initial.bin", hex(app_offset): "app.bin"},
            "app": {"offset": hex(app_offset), "file": "app.bin"},
            "extra_esptool_args": {"chip": "esp32s31", "before": "default-reset", "stub": False}}))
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
