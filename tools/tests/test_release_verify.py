# SPDX-License-Identifier: MIT
"""Offline release CLI tests. All images and nested archives are synthetic."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import stat
import struct
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from firmware import app_only_flash, board_registry, irisfw_package, product_build, release_payloads, release_verify
from firmware.esp_image_identity import VALIDATION_CHIPS

EXCLUDED = {"lckfb-esp32s3", "ace86s-baseboard-v3", "lckfb-szpi-esp32s31"}


def esp_image(target, version, extra=b""):
    header = bytearray(24)
    header[:2] = b"\xe9\x01"
    header[23] = 1
    struct.pack_into("<H", header, 12, VALIDATION_CHIPS[target])
    segment = struct.pack("<I12x32s208x", 0xABCD5432, version.encode()) + extra
    image = header + struct.pack("<II", 0x3C000020, len(segment)) + segment
    check = 0xEF
    for byte in segment:
        check ^= byte
    image += bytes(15 - len(image) % 16) + bytes([check])
    return image + hashlib.sha256(image).digest()


def esp_files(board, version):
    target = board.data["target"]
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        single = board.manifest_path.with_name("sdkconfig.single-slot.defaults").is_file()
        if not product_build.write_declared_partitions(folder, board.data, s31_single_slot=single):
            folder = ROOT / "firmware/esp-idf/common/chips" / target
        rows = app_only_flash.read_csv(folder / "partitions.csv")
    table = b"".join(struct.pack("<2sBBII16sI", b"\xaa\x50", kind, sub, off, size, name.encode(), 0)
                     for name, kind, sub, off, size in rows)
    table += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table).digest()
    app = esp_image(target, version)
    offsets = {name: off for name, _, _, off, _ in rows}
    if "main_app" in offsets:
        return {"_app.bin": app, ".irisfw": irisfw_package.package(
            table, app, label="main_app", release=version,
            minimum_recovery_version="0.2.0", flash_size=board.data["resources"]["flash_bytes"])}
    image = bytearray(b"\xff" * offsets.get("ota_0", offsets.get("factory")))
    boot = 0x2000 if target in ("esp32p4", "esp32s31") else 0
    loader = esp_image(target, "1.0.0")
    image[boot:boot + len(loader)] = loader
    image[0x8000:0x8000 + len(table)] = table
    if "ota_0" in offsets and "factory" in offsets:
        image[0x10000:0x10000 + len(loader)] = loader
    return {"_merged.bin": image + app}


def bk_block(data):
    payload = data.ljust(32, b"\0")
    crc = 0xFFFF
    for byte in payload:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ (0x8005 if crc & 0x8000 else 0)) & 0xFFFF
    return payload + struct.pack(">H", crc)


def beken(version):
    return (bk_block(b"boot").ljust(0x11000, b"\xff") + bk_block(b"cp")).ljust(
        0x165000, b"\xff") + bk_block(version.encode())


def elf(machine=40, flags=0x05000400):
    return struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, machine, 1,
                       0, 0, 0, flags, 52, 0, 0, 0, 0, 0)


def sums(files):
    return "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                   for name, data in sorted(files.items())).encode()


def member(name, kind=tarfile.DIRTYPE, target=""):
    info = tarfile.TarInfo(name)
    info.type = kind
    info.linkname = target
    return info


def usb(version, *, guide=b"USB", extra=b"notice", library=None, omit=None,
        additions=(), file_name=None, zip_type=None, guide_name="flash.md", alias="luckfox-tirtc"):
    archive = io.BytesIO()
    files = {"bin/luckfox-tirtc": elf() + version.encode() + b"\0", "licenses/notice": extra,
             "lib/libtest.so": elf() if library is None else library}
    if file_name:
        files[file_name] = b"data"
    files["SHA256SUMS"] = sums(files)
    with tarfile.open(fileobj=archive, mode="w") as tar:
        for name in ("kit", "kit/bin", "kit/licenses", "kit/lib"):
            tar.addfile(member(name))
        tar.addfile(member("kit/bin/tirtcctl", tarfile.SYMTYPE, alias))
        for name, data in files.items():
            info = tarfile.TarInfo("kit/" + name)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
        for info in additions:
            tar.addfile(info)
    kit = {"app.tar": archive.getvalue(), "install-stock.sh": b"install", "stock.sha256": b"stock"}
    kit.update({"SHA256SUMS.txt": sums(kit), "install.cmd": b"install", "sources.txt": b"source",
                guide_name: guide, "flash.en.md": b"USB"})
    result = io.BytesIO()
    with zipfile.ZipFile(result, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in kit.items():
            if name == "flash.md" and zip_type:
                entry = zipfile.ZipInfo(name)
                entry.external_attr = (zip_type | 0o644) << 16
                z.writestr(entry, data)
            elif name != omit:
                z.writestr(name, data)
    return result.getvalue()


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.assets = self.folder / "assets"
        self.assets.mkdir()
        self.boards = board_registry.load_boards(ROOT)
        self.version = "3.0.0"

    def cli(self, command, *args, error=None):
        argv = [command, "--version", self.version, *args]
        if command != "matrix":
            argv += ["--assets-dir", str(self.assets)]
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = release_verify.main(argv)
        text = out.getvalue()
        if error is None:
            self.assertEqual(code, 0, text)
        else:
            self.assertNotEqual(code, 0, text)
            self.assertIn("FAIL", text)
            self.assertIn(error, text)
        return text

    def matrix(self):
        return json.loads(self.cli("matrix", "--json"))

    def test_registry_and_exclusions(self):
        report = self.matrix()
        rows = [item for group in report["matrix"].values() for item in group["include"]]
        self.assertEqual(set(report["excluded"]), EXCLUDED)
        self.assertEqual({row["board_id"] for row in rows}, {b.id for b in self.boards} - EXCLUDED)
        self.assertEqual([r["board_id"] for r in rows if r["needs_factory_updater"]],
                         ["waveshare-esp32p4-touch-lcd-43c-v10"])
        self.assertNotIn("v3.0.0_espressif-esp-mosaico-v3_merged.bin", report["expected_assets"])
        self.assertIn("v3.0.0_espressif-esp-mosaico-v3.irisfw", report["expected_assets"])
        self.assertEqual(self.matrix(), report)
        self.assertIn("esp_idf", self.cli("matrix", "--markdown"))

    def test_future_board_and_unsupported_target(self):
        sample = next(b for b in self.boards if b.data["target"] == "esp32c3")
        data = dict(sample.data, id="future-board")
        future = board_registry.Board(sample.manifest_path, data)
        with patch.object(board_registry, "load_boards", return_value=self.boards + [future]):
            self.assertIn("v3.0.0_future-board_merged.bin", self.matrix()["expected_assets"])
            data["target"] = "unknown"
            self.cli("matrix", error="future-board")

    def prepare(self):
        for b in self.boards:
            if b.id in EXCLUDED:
                continue
            if b.data["platform"] == "esp-idf":
                files = esp_files(b, self.version)
            elif b.data["platform"] == "beken":
                files = {"_all-app.bin": beken(self.version)}
            else:
                files = {"_usb.zip": usb(self.version)}
            for suffix, data in files.items():
                (self.assets / f"v{self.version}_{b.id}{suffix}").write_bytes(data)
        self.cli("checksums")
        self.manifest = next(self.assets.glob("*SHA256SUMS.txt"))

    def test_round_trip(self):
        self.prepare()
        self.assertEqual(self.manifest.read_bytes(), sums({
            p.name: p.read_bytes() for p in self.assets.iterdir() if p != self.manifest}))
        self.assertIn("PASS", self.cli("checksums", "--markdown"))
        summary = self.folder / "summary.md"
        report = self.cli("verify", "--json", "--summary-out", str(summary))
        self.assertEqual(json.loads(report)["status"], "PASS")
        self.assertEqual(self.cli("verify", "--json"), report)
        self.assertEqual(self.cli("verify", "--markdown"), summary.read_text())

    def test_prerelease(self):
        self.version = "3.1.0-rc.1"
        self.prepare()
        self.cli("verify", "--release-title", "v" + self.version, "--tag", "v" + self.version)
        path = next(self.assets.glob("*usb.zip"))
        for bad in (b"3.0.0-dev", b"3.1.0-dev", b"3.1.0-dirty", b"3.1.0-rc.10",
                    b"3.1.0-rc.1-dirty", b"3.1.0-beta.1", b"3.1.0-alpha.1"):
            with self.subTest(marker=bad):
                self.reject(path, usb(self.version, guide=bad), "forbidden version")

    def test_ga_version_markers(self):
        path = self.prepare_usb()
        for bad in (b"3.0.0-alpha.1", b"3.0.0-beta.1", b"3.0.0-dirty", b"2.9.1-dev",
                    b"3.0.0-dev20260706\0"):
            with self.subTest(marker=bad):
                self.reject(path, usb(self.version, extra=bad), "forbidden version")
        model_version = b"2.22.0-dev20260706"
        metadata = struct.pack("<I", len(model_version)) + model_version + b"\0"
        release_payloads.scan(b"\x000.0.0-dev\0" + metadata, self.version, "binary")

    def test_path_boundaries(self):
        for data in (b"https://example.org/users/1", b"https://example.org/home/help",
                     b"docs/home/page", b"example.org/root/guide"):
            self.assertFalse(release_payloads.has_user_path(data), data)
        for data in (b"/" + b"Users/", b"\0/home/runner/work/", b"dir=C:\\Users\\",
                     b"log: /root/build", b'"/home/build"'):
            self.assertTrue(release_payloads.has_user_path(data), data)

    def test_summary_cannot_overwrite_inputs(self):
        self.prepare()
        original = self.manifest.read_bytes()
        self.cli("verify", "--summary-out", str(self.manifest), error="summary")
        self.assertEqual(self.manifest.read_bytes(), original)
        notes = self.folder / "notes.md"
        notes.write_text("release notes")
        self.cli("verify", "--summary-out", str(notes), "--notes-file", str(notes), error="summary")
        self.assertEqual(notes.read_text(), "release notes")

    def test_inventory(self):
        self.prepare()
        for name in ("debug.elf", "debug.map", "debug.sym", "v3.0.0_espressif-esp-mosaico-v3_merged.bin"):
            path = self.assets / name
            path.touch()
            for command in ("checksums", "verify"):
                self.cli(command, error=name)
            path.unlink()
        lost = next(self.assets.glob("*all-app.bin"))
        lost.unlink()
        for command in ("checksums", "verify"):
            self.cli(command, error=lost.name)

    def test_manifest(self):
        self.prepare()
        lines = self.manifest.read_bytes().splitlines(keepends=True)
        for content in (lines[1:], lines + lines[:1], lines + [lines[0][:66] + b"extra\n"],
                        [b"0" * 64 + lines[0][64:]] + lines[1:]):
            self.manifest.write_bytes(b"".join(content))
            self.cli("verify", error="SHA256SUMS")

    def reject(self, path, data, reason):
        path.write_bytes(data)
        self.cli("checksums")
        self.cli("verify", error=reason)

    def test_esp(self):
        self.prepare()
        path = next(self.assets.glob("*xmini*merged.bin"))
        clean = path.read_bytes()
        for offset, reason in ((0x8000, "partition"), (0x8070, "MD5"), (0x9800, "padding"),
                               (0x10020, "description"), (-33, "checksum"), (-1, "SHA-256")):
            image = bytearray(clean)
            image[offset] ^= 1
            self.reject(path, image, reason)
        self.reject(path, clean[:0x10000] + esp_image("esp32c3", "4.0.0"), "version")

    def test_s31_single_slot_bootloader(self):
        board = next(b for b in self.boards if b.id == "lckfb-szpi-esp32s31")
        candidate = board_registry.Board(board.manifest_path, dict(board.data, status="released"))
        image = esp_files(candidate, self.version)["_merged.bin"]
        self.assertEqual(image[0x2000], 0xE9)
        path = self.assets / f"v{self.version}_{board.id}_merged.bin"
        with patch.object(board_registry, "load_boards", return_value=[candidate]):
            path.write_bytes(image)
            self.cli("checksums")
            self.cli("verify")
            image[0] = 0xE9
            self.reject(path, image, "padding")

    def test_p4_factory_updater_and_otadata(self):
        self.prepare()
        path = next(self.assets.glob("*43c*merged.bin"))
        clean = path.read_bytes()
        for name, start, end, reason in (("missing updater", 0x10000, 0x200000, "ESP image"),
                                         ("damaged updater", 0x10020, 0x10021, "checksum"),
                                         ("otadata", 0xD000, 0xD001, "padding")):
            with self.subTest(name=name):
                image = bytearray(clean)
                image[start:end] = b"\xff" * (end - start) if end - start > 1 else bytes([image[start] ^ 1])
                self.reject(path, image, reason)

    def test_irisfw_pair(self):
        self.prepare()
        self.reject(next(self.assets.glob("*_app.bin")), esp_image("esp32s31", self.version, b"test"),
                    "main_app")

    def test_irisfw_component_digest(self):
        self.prepare()
        path = next(self.assets.glob("*.irisfw"))
        copy = io.BytesIO()
        with zipfile.ZipFile(path) as src, zipfile.ZipFile(copy, "w") as dest:
            for name in src.namelist():
                body = src.read(name)
                dest.writestr(name, body + b"x" if name == irisfw_package.APPLICATION_FILE else body)
        self.reject(path, copy.getvalue(), "does not match the manifest")

    def test_raw_and_decoded_leaks(self):
        self.prepare()
        path = next(self.assets.glob("*all-app.bin"))
        self.reject(path, beken(self.version) + bk_block(b"3.0.0-dev"), "forbidden version")
        # The two CRC bytes interrupt the path in the wire image.
        split = bk_block(b"x" * 28 + b"\0/Us") + bk_block(b"ers/")
        self.reject(path, beken(self.version) + split, "BK7258 payload: local user path")

    def test_beken(self):
        self.prepare()
        path = next(self.assets.glob("*all-app.bin"))
        data = bytearray(path.read_bytes())
        padded = data + b"\xff" * (34 + (-(len(data) + 34) % 32))
        path.write_bytes(padded)
        self.cli("checksums")
        self.cli("verify")
        self.reject(path, data + b"\xff", "alignment")
        at_limit = data + b"\xff" * (81918 * 34) + bk_block(b"end")
        path.write_bytes(at_limit)
        self.cli("checksums")
        self.cli("verify")
        self.reject(path, at_limit + bk_block(b"end"), "AP")
        self.reject(path, beken("13.0.0"), "version")
        for pos in (32, 0x11000 + 32, -1):
            broken = data.copy()
            broken[pos] ^= 1
            self.reject(path, broken, "CRC16")

    def prepare_usb(self):
        # Isolate archive cases so each mutation need not recheck unrelated images.
        self.boards = [b for b in self.boards if b.data["target"] == "rv1106"]
        loader = patch.object(board_registry, "load_boards", return_value=self.boards)
        loader.start()
        self.addCleanup(loader.stop)
        self.prepare()
        return next(self.assets.glob("*usb.zip"))

    def test_usb_and_leaks(self):
        path = self.prepare_usb()
        for args, reason in (({"guide": b"3.0.0-rc.4"}, "flash.md"), ({"extra": b"3.0.0-dev"}, "notice"),
                             ({"extra": b"/" + b"Users/"}, "notice"), ({"guide": b"C:\\Users\\"}, "flash.md"),
                             ({"extra": b"/home/runner/work/"}, "notice"), ({"omit": "install.cmd"}, "install.cmd"),
                             ({"library": elf(flags=0x5000200)}, "libtest.so"),
                             ({"library": elf(machine=62)}, "libtest.so"), ({"library": b"bad"}, "libtest.so")):
            self.reject(path, usb(self.version, **args), reason)
        self.reject(path, usb("3.0.01"), "version")
        self.reject(path, b"corrupt", "zip")

    def test_usb_member_paths(self):
        path = self.prepare_usb()
        for name in ("../../etc/init.d/S99evil", "lib/./file", "lib//file", "lib\\file", "lib/\tfile",
                     "lib/\x7ffile", "bin/tirtcctl/child"):
            with self.subTest(name=name):
                self.reject(path, usb(self.version, file_name=name), "unsafe")
        for name in ("/absolute", "other", "kit/../outside", "kit/bin", "kit/bin/luckfox-tirtc"):
            with self.subTest(name=name):
                reason = "duplicate" if name.startswith("kit/bin") else "unsafe"
                self.reject(path, usb(self.version, additions=[member(name)]), reason)
        for name in ("../flash.md", "/flash.md", "kit\\flash.md", "kit\nflash.md"):
            with self.subTest(zip_name=name):
                self.reject(path, usb(self.version, guide_name=name), "unsafe")

    def test_usb_member_types(self):
        path = self.prepare_usb()
        self.reject(path, usb(self.version, alias="../luckfox-tirtc"), "unsafe")
        for info in (member("kit/pwn_link", tarfile.SYMTYPE, "/etc/shadow"),
                     member("kit/alias", tarfile.SYMTYPE, "luckfox-tirtc"),
                     member("kit/hard", tarfile.LNKTYPE, "kit/bin/luckfox-tirtc"),
                     member("kit/fifo", tarfile.FIFOTYPE), member("kit/dev", tarfile.CHRTYPE),
                     member("kit/disk", tarfile.BLKTYPE)):
            with self.subTest(name=info.name):
                self.reject(path, usb(self.version, additions=[info]), "unsafe")
        for kind in (stat.S_IFLNK, stat.S_IFCHR, stat.S_IFIFO, stat.S_IFDIR):
            with self.subTest(kind=kind):
                self.reject(path, usb(self.version, zip_type=kind), "unsafe")

    def test_optional_display_name(self):
        self.prepare()
        notes = self.folder / "notes.md"
        notes.write_text("伴侣")
        product = self.folder / "product.json"
        with patch.object(board_registry, "default_product", return_value=product):
            for branding in ({}, {"display_name": None}, {"display_name": 1}, {"display_name": ""}):
                with self.subTest(branding=branding):
                    product.write_text(json.dumps({"branding": branding}))
                    self.cli("verify", "--notes-file", str(notes))

    def test_metadata(self):
        self.prepare()
        self.cli("verify", "--tag", "v3.0.0", "--release-title", "XiaoTai v3.0.0", error="title")
        self.cli("verify", "--tag", "v4.0.0", error="tag")
        notes = self.folder / "notes.md"
        for text in ("blob/3.0/a", "tree/3.0", "raw.githubusercontent.com/tangeai/xiaotai/3.0/a",
                     "小钛" + "伴侣", "/" + "Users/"):
            notes.write_text(text)
            self.cli("verify", "--notes-file", str(notes), error="notes")
        notes.write_text("XiaoTai blob/3.1/a tree/3.0.0")
        self.cli("verify", "--notes-file", str(notes))


if __name__ == "__main__":
    unittest.main()
