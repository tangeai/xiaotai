# SPDX-License-Identifier: MIT
"""tools/firmware/app_only_flash.py: the printed command writes only the app slot,
and with --board-partition-table only where the board's own table holds it."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import app_only_flash as af  # noqa: E402
from firmware import product_build  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
MOSAICO = ROOT / "firmware/esp-idf/esp32s31/mosaico-s31-xiaotai"
P4 = ROOT / "firmware/esp-idf/common/chips/esp32p4"


def table_bytes(rows):
    data = b"".join(af.ENTRY.pack(b"\xaa\x50", kind, subtype, offset, size, name.encode(), 0)
                    for name, kind, subtype, offset, size in rows)
    return data + b"\xff" * (0xC00 - len(data))


def board_bytes(rows, md5=True):
    """A table as a board holds it at 0x8000: entries, the MD5 row, 0xFF."""
    data = b"".join(af.ENTRY.pack(b"\xaa\x50", kind, subtype, offset, size, name.encode(), 0)
                    for name, kind, subtype, offset, size in rows)
    if md5:
        data += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(data).digest()
    return data + b"\xff" * (0xC00 - len(data))


def replace(rows, label, **fields):
    keys = ("name", "kind", "subtype", "offset", "size")
    return [tuple(fields.get(k, v) for k, v in zip(keys, row)) if row[0] == label else row for row in rows]


class AppOnlyFlash(unittest.TestCase):
    def test_s3_numeric_scratch_subtype(self):
        project = ROOT / "firmware/esp-idf/common/chips/esp32s3"
        rows = af.read_csv(project / "partitions.csv")
        self.assertIn(("xt_scratch", 1, 0x40, 0xd10000, 0x2f0000), rows)
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x10000, chip="esp32s3",
                               files={"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin"})
            result = af.plan(build, project, protect_below=0x10000)
            self.assertEqual((result["slot"], result["offset"]), ("factory", 0x10000))
            csv = build / "bad.csv"
            csv.write_text("bad,data,0x100,0x10000,4K\n", encoding="utf-8")
            with self.assertRaises(af.PlanError):
                af.read_csv(csv)

    def test_szpi_documented_command_takes_the_2x_layout_only(self):
        """实战派的 3.0 和 2.x 用同一张双槽表，早期 3.0 的单应用表要拒绝：照文档原命令执行。"""
        one_app = ROOT / "firmware/esp-idf/common/chips/esp32s3"
        v2 = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"
        rows = {project: af.read_csv(project / "partitions.csv") for project in (one_app, v2)}
        files = {"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                 "0x10000": "ota_data_initial.bin"}
        with tempfile.TemporaryDirectory() as tmp:
            # The guide names the output directory of tools/build.py: project/ and build/ inside it.
            staged = Path(tmp) / "out"
            (staged / "project").mkdir(parents=True)
            (staged / "build").mkdir()
            board = json.loads((ROOT / "boards/lckfb/szpi-esp32s3/board.json").read_text(encoding="utf-8"))
            self.assertTrue(product_build.write_declared_partitions(staged / "project", board))
            table_3_0 = af.read_csv(staged / "project/partitions.csv")
            self.build(staged / "build", table_3_0, app_offset=0x20000, chip="esp32s3", files=files)
            table = Path(tmp) / "board_pt.bin"
            guide = ROOT / "docs/boards/lckfb-szpi-esp32s3/README.md"
            command, = [line for line in guide.read_text(encoding="utf-8").splitlines()
                        if line.startswith("python3 tools/firmware/app_only_flash.py ")]
            named = {"<串口>": "PORT", "board_pt.bin": str(table)}
            args = [named.get(word, word.replace("<构建输出目录>", str(staged))) for word in command.split()[2:]]
            for project, code, message in ((v2, 0, "write-flash 0x20000"), (one_app, 1, "board has no app slot ota_0")):
                with self.subTest(board=project.name):
                    table.write_bytes(board_bytes(rows[project]))
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                        self.assertEqual(af.main(args), code, out.getvalue())
                    self.assertIn(message, out.getvalue())
                    self.assertEqual(out.getvalue().count("write-flash"), 1 - code)
                    if not code:  # otadata, bootloader and table stay the board's own
                        self.assertIn("not written (protected): 0x0, 0x10000, 0x8000", out.getvalue())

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

    def test_p4_documented_command_runs(self):
        """3.5 寸板走共享工程：文档命令指向构建输出目录里的工程，照原命令执行要能过，换了布局的板要拦下。"""
        rows = af.read_csv(P4 / "partitions.csv")
        guide = ROOT / "docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md"
        lines = guide.read_text(encoding="utf-8").replace("\\\n", " ").splitlines()
        command, = [line for line in lines if line.startswith("python3 tools/firmware/app_only_flash.py ")]
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "out"
            (out_dir / "project").mkdir(parents=True)
            (out_dir / "project/partitions.csv").write_bytes((P4 / "partitions.csv").read_bytes())
            (out_dir / "build").mkdir()
            self.build(out_dir / "build", rows, app_offset=0x10000, chip="esp32p4",
                       files={"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin"})
            table = Path(tmp) / "board_pt.bin"
            named = {"<串口>": "PORT", "board_pt.bin": str(table)}
            args = [named.get(word, word.replace("<构建输出目录>", str(out_dir))) for word in command.split()[2:]]
            for board, code in ((rows, 0), (replace(rows, "factory", offset=0x20000, size=0xfe0000), 1)):
                with self.subTest(code=code):
                    table.write_bytes(board_bytes(board))
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                        self.assertEqual(af.main(args), code, out.getvalue())
                    self.assertEqual(out.getvalue().count("write-flash 0x10000"), 1 - code)

    def test_xmini_documented_command_runs(self):
        """应用槽在 0x10000，低于工具默认的 2 MB 保护线，文档命令必须自带参数才跑得通。"""
        project = ROOT / "firmware/esp-idf/esp32c3/xmini-c3-xiaotai"
        rows = af.read_csv(project / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x10000, chip="esp32c3",
                               files={"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin"})
            table = Path(tmp) / "board_pt.bin"
            for guide in (ROOT / "docs/boards/xmini-c3-v3/README.md", project / "README.md"):
                command, = [line for line in guide.read_text(encoding="utf-8").splitlines()
                            if line.startswith("python3 tools/firmware/app_only_flash.py ")]
                named = {"<构建目录>": str(build), "<串口>": "PORT", "board_pt.bin": str(table),
                         project.relative_to(ROOT).as_posix(): str(project)}
                args = [named.get(word, word) for word in command.split()[2:]]
                for board, code in ((rows, 0), (replace(rows, "factory", offset=0x20000, size=0xfe0000), 1)):
                    with self.subTest(guide=guide.parent.name, code=code):
                        table.write_bytes(board_bytes(board))
                        out = io.StringIO()
                        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                            self.assertEqual(af.main(args), code, out.getvalue())
                        self.assertEqual(out.getvalue().count("write-flash 0x10000"), 1 - code)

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

    # ---------------------------------------------- --board-partition-table

    def board_plan(self, tmp, board, app_size=0x1000, project=MOSAICO, **kwargs):
        rows = af.read_csv(project / "partitions.csv")
        build = Path(tmp) / "build"
        build.mkdir()
        if project == P4:
            kwargs.setdefault("protect_below", 0x10000)
            build = self.build(build, rows, app_offset=0x10000, app_size=app_size, chip="esp32p4",
                               files={"0x2000": "bootloader/bootloader.bin"})
        else:
            build = self.build(build, rows, app_size=app_size)
        table = Path(tmp) / "board_pt.bin"
        table.write_bytes(board if isinstance(board, bytes) else board_bytes(board))
        return af.plan(build, project, "PORT", board_table=table, **kwargs)

    def test_board_table_round_trip(self):
        for project in (MOSAICO, P4):
            rows = af.read_csv(project / "partitions.csv")
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "pt.bin"
                path.write_bytes(board_bytes(rows))
                self.assertEqual(af.read_board_table(path), rows)

    def test_board_that_holds_the_app(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            result = self.board_plan(tmp, rows, app_size=0x936677)
        self.assertEqual((result["slot"], result["board_size"]), ("main_app", 0xdf0000))
        self.assertEqual(result["command"][result["command"].index("write-flash") + 1], "0x210000")
        # The P4: the 3.0 image as built, into factory above the settings.
        p4 = af.read_csv(P4 / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            result = self.board_plan(tmp, p4, app_size=1553312, project=P4)
        self.assertEqual((result["slot"], result["offset"], result["board_size"]), ("factory", 0x10000, 0xff0000))

    def test_board_slot_too_small(self):
        rows = replace(af.read_csv(MOSAICO / "partitions.csv"), "main_app", size=0x770000)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(af.PlanError) as caught:
                self.board_plan(tmp, rows, app_size=0x936677)
        self.assertEqual(str(caught.exception), "image does not fit: 0x936677 bytes into board slot main_app of "
                                                "0x770000 (0x1c6677 bytes over)")
        with tempfile.TemporaryDirectory() as tmp:  # exactly full still fits
            self.assertEqual(self.board_plan(tmp, rows, app_size=0x770000)["board_size"], 0x770000)

    def test_board_offset_mismatch(self):
        rows = replace(af.read_csv(MOSAICO / "partitions.csv"), "main_app", offset=0x220000, size=0xde0000)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(af.PlanError) as caught:
                self.board_plan(tmp, rows)
        self.assertEqual(str(caught.exception), "offset mismatch: board slot main_app starts at 0x220000, the build "
                                                "writes at 0x210000 (0x10000 bytes apart)")
        p4 = replace(af.read_csv(P4 / "partitions.csv"), "factory", name="ota_0")
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(af.PlanError, r"board has no app slot factory; its app slots: "
                                                      r"ota_0 @0x10000 \(0xff0000\)"):
                self.board_plan(tmp, p4, project=P4)

    def test_board_overlap_with_a_neighbour(self):
        # A board whose app slot runs into its assets: what fits the slot may
        # still reach the assets, counted in the 4 KiB sectors esptool erases.
        rows = replace(af.read_csv(MOSAICO / "partitions.csv"), "main_app", size=0x770000)
        rows.append(("assets", af.TYPES["data"], af.SUBTYPES["data"]["spiffs"], 0x780000, 0x200000))
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(af.PlanError) as caught:
                self.board_plan(tmp, rows, app_size=0x570001)
        self.assertEqual(str(caught.exception), "overlap: writing 0x210000..0x781000 would overwrite 0x1000 bytes of "
                                                "board partition assets @0x780000 (0x200000)")
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(self.board_plan(tmp, rows, app_size=0x570000)["slot"], "main_app")

    def test_board_table_damaged(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        good = board_bytes(rows)
        cases = {
            "bad magic 0000 at entry 2 \\(0x40\\)": good[:0x40] + b"\0\0" + good[0x42:],
            "MD5 mismatch at 0xe0": good[:0x2c] + b"\x01" + good[0x2d:],
            "no MD5 row": board_bytes(rows, md5=False),
            "no partition entries": b"\xff" * 0xC00,
            "bad magic 1234 at entry 8 \\(0x100\\) after the end": good[:0x100] + b"\x12\x34" + good[0x102:],
            "malformed MD5 row": good[:0xe2] + b"\0" + good[0xe3:],
        }
        for message, data in cases.items():
            with self.subTest(message), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaisesRegex(af.PlanError, message):
                    self.board_plan(tmp, data)

    def test_main_checks_the_board_table(self):
        rows = af.read_csv(MOSAICO / "partitions.csv")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_size=0x936677)
            good, small = Path(tmp) / "good.bin", Path(tmp) / "small.bin"
            good.write_bytes(board_bytes(rows))
            small.write_bytes(board_bytes(replace(rows, "main_app", size=0x770000)))
            out, err = io.StringIO(), io.StringIO()
            base = [str(build), "--project", str(MOSAICO), "--board-partition-table"]
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertEqual(af.main(base + [str(good)]), 0)
                self.assertEqual(af.main(base + [str(small)]), 1)
        self.assertIn("OK: board partition table holds it: main_app @ 0x210000 (0xdf0000, 0x4b9989 bytes left)",
                      out.getvalue())
        self.assertIn("FAIL: image does not fit: 0x936677 bytes into board slot main_app of 0x770000 "
                      "(0x1c6677 bytes over)", err.getvalue())
        self.assertEqual(out.getvalue().count("write-flash"), 1)  # no command for the refused one


if __name__ == "__main__":
    unittest.main()
