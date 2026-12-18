# SPDX-License-Identifier: MIT
"""tools/firmware/irisfw_package.py: the ESP-Mosaico System Update package
(app.irisfw) carries the layout-5 table sector and the main_app image, the
same build gives the same bytes, a tampered member or another board's layout
is refused."""
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
import app_only_flash as af  # noqa: E402
import irisfw_package as iris  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
MOSAICO = ROOT / "firmware/esp-idf/esp32s31/mosaico-s31-xiaotai"
P4 = ROOT / "firmware/esp-idf/esp32p4/waveshare-p4-xiaotai"


def image(version=b"3.0.0-dev", size=0x3000, chip=32):
    """An ESP image header with chip id and an application description."""
    data = bytearray(size)
    data[0] = 0xE9
    struct.pack_into("<H", data, 12, chip)
    struct.pack_into("<I", data, 0x20, 0xABCD5432)
    data[0x30:0x30 + len(version)] = version
    return bytes(data)


def build_dir(tmp, project, app_offset=0x210000, app=None):
    rows = af.read_csv(project / "partitions.csv")
    table = b"".join(af.ENTRY.pack(b"\xaa\x50", k, s, o, z, n.encode(), 0) for n, k, s, o, z in rows)
    build = Path(tmp)
    (build / "partition_table").mkdir()
    (build / "partition_table/partition-table.bin").write_bytes(table + b"\xff" * (0xC00 - len(table)))
    (build / "mosaico_s31_xiaotai.bin").write_bytes(app or image())
    (build / "flasher_args.json").write_text(json.dumps({
        "flash_settings": {"flash_mode": "dio", "flash_size": "16MB", "flash_freq": "80m"},
        "flash_files": {"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                        hex(app_offset): "mosaico_s31_xiaotai.bin"},
        "partition-table": {"offset": "0x8000", "file": "partition_table/partition-table.bin"},
        "app": {"offset": hex(app_offset), "file": "mosaico_s31_xiaotai.bin"},
        "extra_esptool_args": {"chip": "esp32s31", "before": "default-reset", "stub": False}}))
    return build


class IrisfwPackage(unittest.TestCase):
    def test_mosaico_build_packs_table_and_main_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = iris.build(build_dir(tmp, MOSAICO), MOSAICO)
            data = Path(result["file"]).read_bytes()
            again = iris.build(Path(tmp), MOSAICO, output=Path(tmp) / "again.irisfw")
            self.assertEqual(Path(again["file"]).read_bytes(), data)  # same build, same bytes
        manifest = iris.read(data)
        self.assertEqual(result["release"], "3.0.0-dev")
        self.assertEqual((manifest["schema"], manifest["minimum_recovery_version"]),
                         ("esp-iris-system-update/0.2", "0.2.0"))
        self.assertEqual(manifest["target"], {"chip_id": 32, "flash_size": 16 * 1024 * 1024})
        table, app = manifest["components"]
        self.assertEqual((table["kind"], table["target_offset"], table["size"]), ("partition_table", 0x8000, 0x1000))
        self.assertEqual((app["kind"], app["target_offset"], app["size"]), ("application", 0x210000, 0x3000))
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            self.assertEqual(archive.namelist(), ["manifest.json", "ota_0.bin", "partition-table.bin"])
            self.assertTrue(all(i.date_time == (1980, 1, 1, 0, 0, 0) for i in archive.infolist()))
            sector = archive.read("partition-table.bin")
        self.assertEqual(iris.application_partition(sector, "main_app"), (0x210000, 0xDF0000))

    def test_tampered_member_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(iris.build(build_dir(tmp, MOSAICO), MOSAICO)["file"]).read_bytes()
        out = io.BytesIO()
        with zipfile.ZipFile(io.BytesIO(data)) as src, zipfile.ZipFile(out, "w") as dst:
            for info in src.infolist():
                body = src.read(info)
                dst.writestr(info, body[:-1] + b"\x01" if info.filename == "ota_0.bin" else body)
        with self.assertRaises(iris.PackageError):
            iris.read(out.getvalue())

    def test_other_layouts_and_images_are_refused(self):
        with tempfile.TemporaryDirectory() as tmp:  # P4: its app slot sits below 2 MB
            with self.assertRaises(iris.PackageError):
                iris.build(build_dir(tmp, P4, app_offset=0x10000), P4)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(iris.PackageError):
                iris.build(build_dir(tmp, MOSAICO), MOSAICO, release="bad release")
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(iris.PackageError):
                iris.build(build_dir(tmp, MOSAICO, app=b"\0" * 0x100), MOSAICO)  # not an ESP image


if __name__ == "__main__":
    unittest.main()
