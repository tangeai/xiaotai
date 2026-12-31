# SPDX-License-Identifier: MIT
"""tools/firmware/app_only_flash.py: the printed command writes only the app slot,
and with --board-partition-table only where the board's own table holds it."""
import ast
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import app_only_flash as af  # noqa: E402
import gen_otadata as go  # noqa: E402
from firmware import product_build  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
MOSAICO = ROOT / "firmware/esp-idf/common/chips/esp32s31"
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


def otadata_bytes(first=None, second=None):
    """Both otadata sectors; an entry is (sequence, state), None is an erased sector."""
    return b"".join((go.otadata_entry(*entry) if entry else b"").ljust(af.SECTOR, b"\xff")
                    for entry in (first, second))


def boot(flash, at, slots):
    """What an ESP-IDF bootloader with rollback does on one start: the offset it runs; updates otadata in flash."""
    entries = [list(go.struct.unpack_from("<I20sII", flash, at + sector * af.SECTOR)) for sector in range(2)]
    for sector, entry in enumerate(entries):
        if entry[2] == go.ESP_OTA_IMG_PENDING_VERIFY:
            entry[2] = go.ESP_OTA_IMG_ABORTED
            go.struct.pack_into("<I20sII", flash, at + sector * af.SECTOR, *entry)
    good = [(entry[0], -sector) for sector, entry in enumerate(entries) if entry[0] != 0xFFFFFFFF
            and entry[2] not in (go.ESP_OTA_IMG_INVALID, go.ESP_OTA_IMG_ABORTED)
            and entry[3] == go.zlib.crc32(go.struct.pack("<I", entry[0]), 0xFFFFFFFF)]
    if not good:
        return slots[0]
    sequence, sector = max(good)
    entry = entries[-sector]
    if entry[2] == go.ESP_OTA_IMG_NEW:
        entry[2] = go.ESP_OTA_IMG_PENDING_VERIFY
        go.struct.pack_into("<I20sII", flash, at - sector * af.SECTOR, *entry)
    return slots[(sequence - 1) % len(slots)]


def replace(rows, label, **fields):
    keys = ("name", "kind", "subtype", "offset", "size")
    return [tuple(fields.get(k, v) for k, v in zip(keys, row)) if row[0] == label else row for row in rows]


class DeclaredPartitions(unittest.TestCase):
    def test_esp_project_text_io_is_explicitly_utf8(self):
        for module in ("esp_image_identity.py", "esp_validation_package.py", "platforms/esp_idf_project.py"):
            source = ROOT / "tools/firmware" / module
            for node in ast.walk(ast.parse(source.read_text(encoding="utf-8"), feature_version=(3, 9))):
                if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr in (
                        "read_text", "write_text"):
                    with self.subTest(module=module, line=node.lineno):
                        encodings = [kw.value.value for kw in node.keywords
                                     if kw.arg == "encoding" and isinstance(kw.value, ast.Constant)]
                        self.assertEqual(encodings, ["utf-8"])

    def test_dual_slot_csv_preserves_exact_lf_bytes(self):
        for section, tables in (("s3", product_build.S3_PARTITIONS), ("p4", product_build.P4_PARTITIONS)):
            for layout, table in tables.items():
                with self.subTest(section=section, layout=layout), tempfile.TemporaryDirectory() as tmp:
                    board = {"wiring": {section: {"partition_layout": layout}}}
                    self.assertTrue(product_build.write_declared_partitions(Path(tmp), board))
                    data = (Path(tmp) / "partitions.csv").read_bytes()
                    self.assertEqual(data, table.encode("ascii"))
                    self.assertNotIn(b"\r", data)
                    self.assertTrue(data.endswith(b"\n"))

    def test_single_slot_table_is_not_replaced(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "partitions.csv"
            original = b"factory,app,factory,0x10000,0x700000\r\n"
            path.write_bytes(original)
            self.assertFalse(product_build.write_declared_partitions(Path(tmp), {"wiring": {}}))
            self.assertEqual(path.read_bytes(), original)

    def test_project_module_python39_compatibility(self):
        source = ROOT / "tools/firmware/platforms/esp_idf_project.py"
        tree = ast.parse(source.read_text(encoding="utf-8"), feature_version=(3, 9))
        postponed = any(isinstance(node, ast.ImportFrom) and node.module == "__future__"
                        and any(name.name == "annotations" for name in node.names) for node in tree.body)
        for node in ast.walk(tree):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "write_text":
                self.assertNotIn("newline", [kw.arg for kw in node.keywords], f"write_text at line {node.lineno}")
            if not postponed:
                annotation = getattr(node, "annotation", None) or getattr(node, "returns", None)
                if annotation:
                    self.assertFalse(any(isinstance(op, ast.BitOr) for op in ast.walk(annotation)),
                                     f"evaluated union at line {node.lineno}")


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
            table, otadata = Path(tmp) / "board_pt.bin", Path(tmp) / "board_otadata.bin"
            guide = ROOT / "docs/boards/lckfb-szpi-esp32s3/README.md"
            command, = [line for line in guide.read_text(encoding="utf-8").splitlines()
                        if line.startswith("python3 tools/firmware/app_only_flash.py ")]
            named = {"<串口>": "PORT", "board_pt.bin": str(table), "board_otadata.bin": str(otadata)}
            args = [named.get(word, word.replace("<构建输出目录>", str(staged))) for word in command.split()[2:]]
            for project, code, message in ((v2, 0, "write-flash 0x720000"), (one_app, 1, "board has no app slot ota_0")):
                with self.subTest(board=project.name):
                    table.write_bytes(board_bytes(rows[project]))
                    otadata.write_bytes(otadata_bytes((1, go.ESP_OTA_IMG_VALID)))
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                        self.assertEqual(af.main(args), code, out.getvalue())
                    self.assertIn(message, out.getvalue())
                    self.assertEqual(out.getvalue().count("write-flash"), 2 * (1 - code))
                    if not code:  # bootloader, table and the build's blank otadata are never written
                        self.assertIn("not written (protected): 0x0, 0x10000, 0x8000", out.getvalue())

    def two_slot_build(self, tmp, app_offset=0x20000):
        project = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"
        rows = af.read_csv(project / "partitions.csv")
        build = Path(tmp) / "build"
        build.mkdir()
        self.build(build, rows, app_offset=app_offset, chip="esp32s3")
        (Path(tmp) / "pt.bin").write_bytes(board_bytes(rows))
        return build, project, Path(tmp) / "pt.bin", Path(tmp) / "otadata.bin"

    def test_spare_must_also_clear_the_app_boundary(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, project, table, otadata = self.two_slot_build(tmp, app_offset=0x720000)
            otadata.write_bytes(otadata_bytes(None, (2, go.ESP_OTA_IMG_VALID)))
            with self.assertRaisesRegex(af.PlanError, "0x20000.*protected"):
                af.plan(build, project, board_table=table, board_otadata=otadata)

    def test_unsafe_app_ranges_with_and_without_readback(self):
        for offset, size in ((0x8000, 1), (0x10001, 1), (0x10000, 0)):
            with self.subTest(offset=offset, size=size), tempfile.TemporaryDirectory() as tmp:
                rows = [("factory", 0, 0, offset, 0x10000)]
                with self.assertRaises(af.PlanError):
                    af.check_board(rows, "factory", offset, size)
                build = self.build(tmp, rows, app_offset=offset, app_size=size)
                (build / "partitions.csv").write_text(f"factory,app,factory,{offset},64K\n", encoding="utf-8")
                with self.assertRaises(af.PlanError):
                    af.plan(build, build, protect_below=0)
        with self.assertRaisesRegex(af.PlanError, "sector erase"):
            af.check_board([("factory", 0, 0, 0x10000, 0x1001)], "factory", 0x10000, 0x1001)

    def test_plan_without_readback_refuses_unaligned_sector_erase(self):
        rows = [("factory", af.TYPES["app"], af.SUBTYPES["app"]["factory"], 0x10000, 0x1001)]
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x10000, app_size=0x1001)
            (build / "partitions.csv").write_text("factory,app,factory,0x10000,0x1001\n", encoding="utf-8")
            with self.assertRaises(af.PlanError) as caught:
                af.plan(build, build, protect_below=0x10000)
        self.assertEqual(str(caught.exception), "sector erase ends at 0x12000 beyond slot factory")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x10000, app_size=0x1000)
            (build / "partitions.csv").write_text("factory,app,factory,0x10000,0x1001\n", encoding="utf-8")
            self.assertEqual(af.plan(build, build, protect_below=0x10000)["slot"], "factory")

    def test_plan_without_readback_refuses_sector_erase_overlap(self):
        # Even without --board-partition-table, a 4 KiB sector-aligned erase must not
        # reach into a neighbouring partition declared in partitions.csv.
        rows = [
            ("factory", af.TYPES["app"], af.SUBTYPES["app"]["factory"], 0x210000, 0x20000),
            ("assets", af.TYPES["data"], af.SUBTYPES["data"]["spiffs"], 0x220000, 0x10000),
        ]
        csv_text = "factory,app,factory,0x210000,0x20000\nassets,data,spiffs,0x220000,0x10000\n"
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x210000, app_size=0x10001)
            (build / "partitions.csv").write_text(csv_text, encoding="utf-8")
            with self.assertRaises(af.PlanError) as caught:
                af.plan(build, build)
        self.assertEqual(str(caught.exception), "overlap: writing 0x210000..0x221000 would overwrite 0x1000 bytes of "
                                                "partition assets @0x220000 (0x10000)")
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, rows, app_offset=0x210000, app_size=0x10000)
            (build / "partitions.csv").write_text(csv_text, encoding="utf-8")
            self.assertEqual(af.plan(build, build)["slot"], "factory")
        # Tail-sector erase past an unaligned slot into a following partition is reported as overlap.
        unaligned_rows = [
            ("factory", af.TYPES["app"], af.SUBTYPES["app"]["factory"], 0x210000, 0x1001),
            ("assets", af.TYPES["data"], af.SUBTYPES["data"]["spiffs"], 0x211800, 0x10000),
        ]
        unaligned_csv = "factory,app,factory,0x210000,0x1001\nassets,data,spiffs,0x211800,0x10000\n"
        with tempfile.TemporaryDirectory() as tmp:
            build = self.build(tmp, unaligned_rows, app_offset=0x210000, app_size=0x1001)
            (build / "partitions.csv").write_text(unaligned_csv, encoding="utf-8")
            with self.assertRaises(af.PlanError) as caught:
                af.plan(build, build)
        self.assertEqual(str(caught.exception), "overlap: writing 0x210000..0x212000 would overwrite 0x800 bytes of "
                                                "partition assets @0x211800 (0x10000)")

    def test_trial_refuses_boot_unaligned_and_shared_otadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, project, table, otadata = self.two_slot_build(tmp)
            rows = af.read_board_table(table)
            otadata.write_bytes(otadata_bytes(None, (2, go.ESP_OTA_IMG_VALID)))
            for offset in (0x8000, 0x10001, 0x9000, 0xf000):
                with self.subTest(offset=offset), self.assertRaises(af.PlanError):
                    table.write_bytes(board_bytes(replace(rows, "otadata", offset=offset)))
                    af.plan(build, project, protect_below=0x20000, board_table=table, board_otadata=otadata)

    def test_p4_trial_quotes_both_commands_and_only_selects_in_otadata(self):
        with tempfile.TemporaryDirectory(prefix="build & test ") as tmp:
            project = Path(tmp)
            (project / "partitions.csv").write_bytes(product_build.P4_PARTITIONS["factory-dual-ota"].encode())
            rows = af.read_csv(project / "partitions.csv")
            build = self.build(tmp, rows, app_offset=0x200000, chip="esp32p4")
            table, otadata = project / "pt.bin", project / "ota.bin"
            table.write_bytes(board_bytes(rows))
            for data, offset in ((otadata_bytes((1, go.ESP_OTA_IMG_VALID)), 0xe000),
                                 (otadata_bytes(None, (2, go.ESP_OTA_IMG_VALID)), 0xd000)):
                otadata.write_bytes(data)
                plan = af.plan(build, project, board_table=table, board_otadata=otadata)
                self.assertEqual(plan["otadata"]["offset"], offset)
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    self.assertEqual(af.main([tmp, "--project", tmp, "--board-partition-table", str(table),
                                              "--board-otadata", str(otadata)]), 0)
                lines = [line for line in out.getvalue().splitlines() if "write-flash" in line]
                commands = [plan["command"], plan["otadata"]["command"]]
                if os.name == "nt":
                    self.assertEqual(lines, [subprocess.list2cmdline(cmd) for cmd in commands])
                else:
                    self.assertEqual([shlex.split(line) for line in lines], commands)

    def test_new_firmware_goes_on_trial_and_the_old_one_comes_back(self):
        """写没在用的槽。没确认就重启要回到旧固件，确认过才留下；两个槽轮着用都一样。"""
        slots = (0x20000, 0x720000)
        valid, undefined, aborted = go.ESP_OTA_IMG_VALID, go.ESP_OTA_IMG_UNDEFINED, go.ESP_OTA_IMG_ABORTED
        for entries, old, new in (
            (((1, valid), None), 0x20000, 0x720000),
            (((1, valid), (2, valid)), 0x720000, 0x20000),
            (((3, undefined), (2, valid)), 0x20000, 0x720000),
            (((3, aborted), (2, valid)), 0x720000, 0x20000),  # after an earlier fallback
        ):
            for confirmed in (False, True):
                with self.subTest(entries=entries, confirmed=confirmed), tempfile.TemporaryDirectory() as tmp:
                    build, project, table, otadata = self.two_slot_build(tmp)
                    otadata.write_bytes(otadata_bytes(*entries))
                    with contextlib.redirect_stdout(io.StringIO()) as out:
                        self.assertEqual(af.main([str(build), "--project", str(project), "--protect-below", "0x20000",
                                                  "--after", "hard-reset", "--board-partition-table", str(table),
                                                  "--board-otadata", str(otadata)]), 0)
                    app, select = [line.split() for line in out.getvalue().splitlines() if "write-flash" in line]
                    self.assertEqual(app[-2:], [hex(new), str(build / "app.bin")])
                    self.assertEqual((app[app.index("--after") + 1], select[select.index("--after") + 1]),
                                     ("no-reset", "hard-reset"))
                    flash = bytearray(b"\xff" * 0x10000) + otadata.read_bytes()
                    self.assertEqual(boot(bytearray(flash), 0x10000, slots), old)  # only the app written: no change
                    at, image = int(select[-2], 0), Path(select[-1]).read_bytes()
                    self.assertTrue(0x10000 <= at and at + len(image) <= 0x12000)
                    flash[at:at + len(image)] = image
                    self.assertEqual(boot(flash, 0x10000, slots), new)
                    if confirmed:
                        go.struct.pack_into("<I", flash, at + 24, valid)
                    self.assertEqual(boot(flash, 0x10000, slots), new if confirmed else old)

    def test_interrupted_selection_and_retry_after_explicit_rollback(self):
        slots = (0x20000, 0x720000)
        for sector in (0, 1):
            with self.subTest(sector=sector), tempfile.TemporaryDirectory() as tmp:
                build, project, table, otadata = self.two_slot_build(tmp)
                # The running slot follows the sequence, not the sector index.
                entries = [None, None]
                entries[sector] = (2, go.ESP_OTA_IMG_VALID)
                flash = bytearray(otadata_bytes(*entries))
                otadata.write_bytes(flash)
                plan = af.plan(build, project, protect_below=slots[0], board_table=table, board_otadata=otadata)
                trial = plan["otadata"]
                at = (1 - sector) * af.SECTOR
                self.assertEqual((plan["offset"], trial["offset"]), (slots[0], 0x10000 + at))
                flash[at:at + 28] = trial["data"][:28]  # power loss before sequence CRC
                self.assertEqual(boot(flash, 0, slots), slots[1])
                flash[at:at + af.SECTOR] = trial["data"]
                self.assertEqual(boot(flash, 0, slots), slots[0])
                otadata.write_bytes(flash)
                with self.assertRaisesRegex(af.PlanError, "has not confirmed"):
                    af.plan(build, project, protect_below=slots[0], board_table=table, board_otadata=otadata)
                struct.pack_into("<I", flash, at + 24, go.ESP_OTA_IMG_INVALID)
                self.assertEqual(boot(flash, 0, slots), slots[1])
                otadata.write_bytes(flash)
                retry = af.plan(build, project, protect_below=slots[0], board_table=table, board_otadata=otadata)
                self.assertEqual(retry, plan)

    def test_two_slots_are_never_written_without_a_way_back(self):
        valid, pending, new = go.ESP_OTA_IMG_VALID, go.ESP_OTA_IMG_PENDING_VERIFY, go.ESP_OTA_IMG_NEW
        damaged = bytearray(otadata_bytes((1, valid)))
        damaged[28] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            build, project, table, otadata = self.two_slot_build(tmp)
            for message, data in {"names no running slot": otadata_bytes(), "names no running": bytes(damaged),
                                  "ota_1 has not confirmed": otadata_bytes((1, valid), (2, pending)),
                                  "ota_0 has not confirmed": otadata_bytes((1, new)),
                                  "0x1000 bytes": otadata_bytes((1, valid))[:af.SECTOR]}.items():
                with self.subTest(message):
                    otadata.write_bytes(data)
                    with self.assertRaisesRegex(af.PlanError, message):
                        af.plan(build, project, protect_below=0x20000, board_table=table, board_otadata=otadata)
            otadata.write_bytes(otadata_bytes((1, valid)))
            for given in ({}, {"board_table": table}, {"board_otadata": otadata}):
                with self.subTest(given=sorted(given)), self.assertRaisesRegex(af.PlanError, "two app slots"):
                    af.plan(build, project, protect_below=0x20000, **given)
            # A board whose second slot is missing: its only slot is the running one.
            table.write_bytes(board_bytes([row for row in af.read_csv(project / "partitions.csv") if row[0] != "ota_1"]))
            with self.assertRaisesRegex(af.PlanError, "no second app slot"):
                af.plan(build, project, protect_below=0x20000, board_table=table, board_otadata=otadata)

    def test_single_slot_build_against_dual_slot_board_requires_trial(self):
        """A single-slot build (ota_0 only) must still enter dual-slot trial when the board has ota_0 + ota_1."""
        project = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"
        board_rows = af.read_csv(project / "partitions.csv")
        single_ota0 = [row for row in board_rows if row[0] != "ota_1"]
        csv_ota0 = "".join(
            f"{name},{'app' if kind == 0 else 'data'},"
            f"{next(k for k, v in af.SUBTYPES['app' if kind == 0 else 'data'].items() if v == subtype)},"
            f"0x{offset:x},0x{size:x}\n"
            for name, kind, subtype, offset, size in single_ota0
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = root / "project"
            proj.mkdir()
            (proj / "partitions.csv").write_text(csv_ota0, encoding="utf-8")
            build = root / "build"
            build.mkdir()
            self.build(build, single_ota0, app_offset=0x20000, chip="esp32s3")
            board_pt = root / "board_pt.bin"
            board_pt.write_bytes(board_bytes(board_rows))
            otadata = root / "otadata.bin"
            otadata.write_bytes(otadata_bytes((1, go.ESP_OTA_IMG_VALID)))

            # Without --board-otadata, refusing prevents overwriting the running ota_0 on a dual-slot board.
            with self.assertRaisesRegex(af.PlanError, "two app slots"):
                af.plan(build, proj, protect_below=0x20000, board_table=board_pt)

            # With --board-otadata, the dual-slot board enters trial() and writes the spare slot (ota_1).
            result = af.plan(build, proj, protect_below=0x20000, board_table=board_pt, board_otadata=otadata)
            self.assertEqual((result["slot"], result["offset"]), ("ota_1", 0x720000))
            self.assertIsNotNone(result["otadata"])
            self.assertEqual(result["otadata"]["running"], "ota_0")
            self.assertEqual(result["command"][result["command"].index("--after") + 1], "no-reset")
            self.assertEqual(result["command"][result["command"].index("write-flash") + 1], "0x720000")

            # Passing --board-otadata for a single-slot build + single-slot board (or without board_table) stays refused.
            single_pt = root / "single_pt.bin"
            single_pt.write_bytes(board_bytes(single_ota0))
            for kwargs in ({"board_otadata": otadata}, {"board_table": single_pt, "board_otadata": otadata}):
                with self.subTest(kwargs=sorted(kwargs)), self.assertRaisesRegex(af.PlanError, "two app slots"):
                    af.plan(build, proj, protect_below=0x20000, **kwargs)

        # Single-slot build targeting ota_1 @ 0x720000 against a dual-slot board running ota_1:
        # trial() picks spare ota_0 @ 0x20000, which must still be checked against protect_below (0x200000).
        single_ota1 = [row for row in board_rows if row[0] != "ota_0"]
        csv_ota1 = "".join(
            f"{name},{'app' if kind == 0 else 'data'},"
            f"{next(k for k, v in af.SUBTYPES['app' if kind == 0 else 'data'].items() if v == subtype)},"
            f"0x{offset:x},0x{size:x}\n"
            for name, kind, subtype, offset, size in single_ota1
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = root / "project"
            proj.mkdir()
            (proj / "partitions.csv").write_text(csv_ota1, encoding="utf-8")
            build = root / "build"
            build.mkdir()
            self.build(build, single_ota1, app_offset=0x720000, chip="esp32s3")
            board_pt = root / "board_pt.bin"
            board_pt.write_bytes(board_bytes(board_rows))
            otadata = root / "otadata.bin"
            otadata.write_bytes(otadata_bytes(None, (2, go.ESP_OTA_IMG_VALID)))
            with self.assertRaisesRegex(af.PlanError, "0x20000.*protected"):
                af.plan(build, proj, board_table=board_pt, board_otadata=otadata)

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
        from build_3_0 import stage

        board = ROOT / "boards/xmini/c3-v3"
        with tempfile.TemporaryDirectory() as tmp:
            staged = Path(tmp) / "out"
            _, project = stage(board / "board.json", ROOT / "products/companion/product.json", staged, None)
            rows = af.read_csv(project / "partitions.csv")
            (staged / "build").mkdir()
            self.build(staged / "build", rows, app_offset=0x10000, chip="esp32c3",
                       files={"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin"})
            table = Path(tmp) / "board_pt.bin"
            for guide in (ROOT / "docs/boards/xmini-c3-v3/README.md", board / "README.md"):
                command, = [line for line in guide.read_text(encoding="utf-8").splitlines()
                            if line.startswith("python3 tools/firmware/app_only_flash.py ")]
                named = {"<串口>": "PORT", "board_pt.bin": str(table)}
                args = [named.get(word, word.replace("<构建输出目录>", str(staged))) for word in command.split()[2:]]
                for layout, code in ((rows, 0), (replace(rows, "factory", offset=0x20000, size=0xfe0000), 1)):
                    with self.subTest(guide=guide.parent.name, code=code):
                        table.write_bytes(board_bytes(layout))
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
