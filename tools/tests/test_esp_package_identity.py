"""Reject mislabeled ESP packages through the public packaging interface."""
import hashlib
import io
import json
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from firmware.esp_validation_package import package_board
from firmware.esp_image_identity import validate_generated_application
import package_validation_firmware as unified
import build_3_0 as builder
from firmware import app_only_flash, product_build
from merge_esp_firmware import merged_inputs
from firmware.board_registry import Board


def image(elf,version='1.0.0+build.1',chip=9,name='demo',idf=None):
    header=bytearray(24); header[0]=0xe9; header[1]=1; header[23]=1
    struct.pack_into('<H',header,12,chip)
    segment=bytearray(256); struct.pack_into('<I',segment,0,0xabcd5432)
    segment[16:16+len(version)]=version.encode()
    segment[48:48+len(name)]=name.encode(); segment[144:176]=hashlib.sha256(elf).digest()
    if idf is None:
        idf = 'v5.5.5' if version.startswith('1.') else 'v6.1.1'
    segment[112:112+len(idf)] = idf.encode()
    data=header+struct.pack('<II',0x3c000020,len(segment))+segment
    checksum=0xef
    for b in segment: checksum ^= b
    data+=bytes(15-len(data)%16)+bytes([checksum])
    return data+hashlib.sha256(data).digest()


class EspPackageIdentity(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory(); self.addCleanup(self.temp.cleanup)
        self.root=Path(self.temp.name); self.project=self.root/'demo'
        self.build=self.project/'build'; self.build.mkdir(parents=True)
        self.output=self.root/'out'; self.output.mkdir()
        self.elf=b'\x7fELF'+bytes(200)
        (self.project/'CMakeLists.txt').write_text('set(PROJECT_VER "1.0.0")\n')
        (self.project/'BUILD_NUMBER').write_text('1\n')
        (self.build/'demo.elf').write_bytes(self.elf)
        (self.build/'demo.bin').write_bytes(image(self.elf))
        (self.build/'flash_args').write_text('0x10000 demo.bin')
        (self.build/'project_description.json').write_text(json.dumps({
            'project_version':'1.0.0+build.1','project_name':'demo','target':'esp32s3','app_elf':'demo.elf'}))
        (self.build/'flasher_args.json').write_text(json.dumps({
            'app':{'file':'demo.bin'},'flash_files':{'0x10000':'demo.bin'},
            'extra_esptool_args':{'chip':'esp32s3'}}))

    def package(self,**kwargs):
        with patch('firmware.esp_validation_package.git_output',return_value='packaging-head'):
            return package_board(self.root,self.project,self.output,'demo-board',**kwargs)

    def test_p4_factory_refuses_rev3_sdk_before_packaging(self):
        version = '2.0.0+build.1'
        (self.project/'CMakeLists.txt').write_text('set(PROJECT_VER "2.0.0")')
        (self.build/'project_description.json').write_text(json.dumps({
            'project_version': version, 'project_name': 'xiaotai_esp32p4',
            'target': 'esp32p4', 'app_elf': 'demo.elf'}))
        (self.build/'demo.bin').write_bytes(image(self.elf, version, chip=18,
                                                name='xiaotai_esp32p4'))
        settings = self.build/'flasher_args.json'
        settings.write_text(settings.read_text().replace('esp32s3', 'esp32p4'))
        attributes = 'Tag_RISCV_arch: "rv32i2p1_m2p0_zbb1p0"'
        with patch('firmware.p4_factory.subprocess.check_output', return_value=attributes):
            with self.assertRaisesRegex(ValueError, 'rev v1.3'):
                self.package()
        self.assertEqual(list(self.output.iterdir()), [])

    def configure_v2_s3(self):
        model = self.project / 'components/starter_runtime/CMakeLists.txt'
        model.parent.mkdir(parents=True, exist_ok=True)
        model.write_text('set(XIAOTAI_BOARD_MODEL "test-s3")')
        table = b''.join(struct.pack('<HBBII16sI', 0x50aa, kind, subtype, start, size, name, 0)
                         for kind, subtype, start, size, name in [
                             (1, 0, 0x10000, 8192, b'otadata'),
                             (0, 16, 0x20000, 0x700000, b'ota_0'),
                             (0, 17, 0x720000, 0x700000, b'ota_1')])
        (self.build/'table.bin').write_bytes(table)
        (self.build/'ota-init.bin').write_bytes(bytes([255]) * 8192)
        flasher = json.loads((self.build/'flasher_args.json').read_text())
        flasher['app']['offset'] = '0x20000'
        flasher['flash_files'] = {'0x8000':'table.bin','0x10000':'ota-init.bin','0x20000':'demo.bin'}
        (self.build/'flasher_args.json').write_text(json.dumps(flasher))

    def test_idf_must_match_product_line(self):
        for version, good, bad in [('1.2.0', 'v5.5.4', 'v6.1.1'),
                                   ('2.0.0', 'v6.1.1', 'v6.0.3'),
                                   ('2.1.0', 'v6.1.1', 'v6.0.3')]:
            (self.project/'CMakeLists.txt').write_text(f'set(PROJECT_VER "{version}")')
            if version.startswith('2.'):
                self.configure_v2_s3()
            version += '+build.1'
            desc = self.build/'project_description.json'
            metadata = json.loads(desc.read_text())
            metadata['project_version'] = version
            desc.write_text(json.dumps(metadata))
            for idf in (bad, good):
                (self.build/'demo.bin').write_bytes(image(self.elf, version=version, idf=idf))
                if idf == bad:
                    with self.assertRaisesRegex(ValueError, 'ESP-IDF'):
                        self.package()
                else:
                    bundle = self.package()
                    if version.startswith('2.'):
                        with zipfile.ZipFile(bundle) as archive:
                            ota = json.loads(archive.read('MANIFEST.json'))['ota']
                        self.assertEqual(ota['board_model'], 'test-s3')
                        self.assertEqual(ota['build_number'], 1)
                        self.assertEqual((self.output / ota['path']).read_bytes(), image(self.elf, version))
                        (self.build/'ota-init.bin').write_bytes(bytes(8192))
                        with self.assertRaisesRegex(ValueError, 'otadata'):
                            self.package()

    def test_package_rejects_native_version_without_build_number(self):
        (self.project/'BUILD_NUMBER').unlink()
        desc = self.build/'project_description.json'
        metadata = json.loads(desc.read_text())
        metadata['project_version'] = '1.0.0'
        desc.write_text(json.dumps(metadata))
        (self.build/'demo.bin').write_bytes(image(self.elf, version='1.0.0'))
        with self.assertRaisesRegex(ValueError, 'build'):
            self.package()

    def test_invalid_image_rejected_before_zip_creation(self):
        (self.build/'demo.bin').write_bytes(b'not an application')
        with self.assertRaises(ValueError): self.package()
        self.assertEqual(list(self.output.iterdir()),[])

    def test_version_chip_elf_and_corruption_are_rejected(self):
        candidates=[image(self.elf,version='0.9.0'),image(self.elf,chip=18),
                    image(b'another ELF'),image(self.elf)[:-1],
                    image(self.elf)[:-1]+b'\xff']
        for data in candidates:
            with self.subTest(digest=hashlib.sha256(data).hexdigest()):
                (self.build/'demo.bin').write_bytes(data)
                with self.assertRaises(ValueError): self.package()

    def test_stale_build_version_rejected(self):
        (self.project/'CMakeLists.txt').write_text('set(PROJECT_VER "2.0.0")\n')
        with self.assertRaises(ValueError): self.package()

    def test_build_number_is_checked_against_actual_image(self):
        (self.project/'BUILD_NUMBER').write_text('7\n')
        version = '1.0.0+build.7'
        desc_path = self.build/'project_description.json'
        desc = json.loads(desc_path.read_text())
        desc['project_version'] = version
        desc_path.write_text(json.dumps(desc))
        (self.build/'demo.bin').write_bytes(image(self.elf, version=version))
        archive = self.package()
        self.assertEqual(archive.name, 'demo-board-1.0.0+build.7-validation.zip')
        with zipfile.ZipFile(archive) as z:
            self.assertEqual(json.loads(z.read('MANIFEST.json'))['image_identity']['version'], version)
        (self.project/'BUILD_NUMBER').write_text('8\n')
        with self.assertRaisesRegex(ValueError, 'stale build'):
            self.package()

    def test_packaging_head_is_not_claimed_as_build_commit(self):
        archive=self.package()
        with zipfile.ZipFile(archive) as z:
            manifest=json.loads(z.read('MANIFEST.json'))
        self.assertIsNone(manifest['source_commit'])
        self.assertEqual(manifest['packaging_source_commit'],'packaging-head')

    def test_unified_cli_forwards_verification_status(self):
        board=Board(self.root/'board.json',{'id':'demo-board',
            'project_dir':'demo','platform':'esp-idf'})
        # This fixture isolates application identity/status forwarding. Full flash
        # inputs and merged delivery are exercised by test_esp_merged_firmware.py.
        merged = self.output/'demo-board-1.0.0+build.1-merged.bin'
        merged.write_bytes(b'merged fixture')
        with patch.object(sys,'argv',['package_validation_firmware.py',
                '--board','demo-board','--output',str(self.output),
                '--verification-status','HIL_VERIFIED']), \
             patch.object(unified,'load_boards',return_value=[board]), \
             patch.object(unified,'__file__',str(self.root/'tools/package_validation_firmware.py')), \
             patch.object(unified,'merge_package',return_value=merged), \
             patch('firmware.esp_validation_package.git_output',return_value='packaging-head'):
            self.assertEqual(unified.main(),0)
        with zipfile.ZipFile(self.output/'demo-board-1.0.0+build.1-validation.zip') as z:
            self.assertEqual(json.loads(z.read('MANIFEST.json'))['verification_status'],
                             'HIL_VERIFIED')

    def test_verification_status_preserved_in_manifest_and_readme(self):
        for status,text in [('BUILD_VERIFIED_HIL_PENDING','still requires HIL'),
                            ('HIL_VERIFIED','hardware-in-the-loop verification passed')]:
            with self.subTest(status=status):
                archive=self.package(verification_status=status)
                with zipfile.ZipFile(archive) as z:
                    self.assertEqual(json.loads(z.read('MANIFEST.json'))['verification_status'],status)
                    self.assertIn(text,z.read('README.txt').decode())
        with self.assertRaises(ValueError): self.package(verification_status='VERIFIED')

class GeneratedEspValidation(unittest.TestCase):
    """Exercise the public package CLI with IDF-shaped, non-flashable test fixtures."""

    BOARDS = {
        "esp32s3": ("m5stack/cores3-lite", 9),
        "esp32p4": ("waveshare/esp32-p4-wifi6-touch-lcd-3-5", 18),
        "esp32c3": ("xmini/c3-v3", 5),
        "esp32c6": ("waveshare/esp32-c6-touch-amoled-1-8-v2", 13),
    }

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                        "-c", "core.autocrlf=false", *args], cwd=self.root, check=True)

    def fixture(self, chip="esp32c3", version="3.0.1", folder=None, *, internal=False, doorbell=False,
                updater=False):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name).resolve()
        self.root = base / "repo"
        self.out = (self.root if internal else base) / "build input \u5f20"
        self.dest = base / "exports"
        self.build = self.out / "build"
        self.project = self.out / "project"
        self.receipt = self.build / builder.RECEIPT
        self.desc = self.build / "project_description.json"
        self.product = self.root / ("products/doorbell/product.json" if doorbell else builder.gen.COMPANION)
        self.header = self.project / "generated/xiaotai_product_config.h"
        self.table = self.build / "partition_table/partition-table.bin"
        self.app = self.build / "xiaotai_app.bin"
        self.elf = self.build / "xiaotai_app.elf"
        self.boot = self.build / "bootloader/bootloader.bin"
        self.boot.parent.mkdir(parents=True)
        self.boot.write_bytes(b"fixture bootloader")
        self.flasher = self.build / "flasher_args.json"
        self.header.parent.mkdir(parents=True)
        self.table.parent.mkdir(parents=True)
        directory, code = self.BOARDS[chip]
        self.board = self.copy(Path("boards") / (folder or directory) / "board.json")
        self.selected = Board(self.board, json.loads(self.board.read_text(encoding="utf-8")))
        self.copy(self.product.relative_to(self.root))
        product = json.loads(self.product.read_bytes())
        (self.root / "VERSION").write_bytes((version + "\n").encode())
        csv = self.project / "partitions.csv"
        if not product_build.write_declared_partitions(self.project, self.selected.data):
            profile = self.copy(Path("firmware/esp-idf") / builder.PROFILES[chip] / "partitions.csv")
            shutil.copyfile(profile, csv)
        self.git("init", "-q")
        self.git("add", "boards", "products", "VERSION")
        if (self.root / "firmware").exists():
            self.git("add", "firmware")
        self.git("commit", "-qm", "fixture")
        _, number = builder.gen.firmware_version(self.root)
        values = dict(BOARD_ID=self.selected.id, PRODUCT_ID=product["id"], BOARD_TARGET=chip,
                      FIRMWARE_VERSION=version, FIRMWARE_BUILD=number)
        self.header.write_text("".join(f"#define XIAOTAI_{k} {json.dumps(v)}" +
                                      ("u" if isinstance(v, int) else "") + "\n" for k, v in values.items()),
                               encoding="utf-8")
        self.header.with_name("xiaotai_3_0.cmake").write_text(
            "".join(f"set(XIAOTAI_{k} {json.dumps(v)})\n" for k, v in values.items()), encoding="utf-8")
        self.header.with_name("xiaotai_board_gen.c").write_bytes(b"fixture")
        config = self.project / "sdkconfig"
        config.write_text(f'CONFIG_IDF_TARGET="{chip}"\n', encoding="utf-8")
        elf = bytearray(b"\x7fELF\x01\x01\x01" + bytes(180))
        struct.pack_into("<HH", elf, 16, 2, 94 if chip == "esp32s3" else 243)
        self.elf.write_bytes(elf)
        self.app.write_bytes(image(elf, version, code, "xiaotai_app"))
        self.desc.write_text(json.dumps(dict(project_path=str(self.project), build_dir=str(self.build),
            project_version=version, target=chip, git_revision="v6.1.1", project_name="xiaotai_app",
            config_file=str(config), app_elf=self.elf.name, app_bin=self.app.name)), encoding="utf-8")
        rows = app_only_flash.read_csv(csv)
        table = b"".join(app_only_flash.ENTRY.pack(app_only_flash.ENTRY_MAGIC, kind, sub, off, size,
                                                   name.encode(), 0) for name, kind, sub, off, size in rows)
        self.table.write_bytes(table + b"\xeb\xeb" + b"\xff"*14 + hashlib.md5(table).digest())
        offset = hex(next(row[3] for row in rows if row[0] == "ota_0") if any(r[0] == "ota_0" for r in rows)
                     else next(row[3] for row in rows if row[0] == "factory"))
        table_name = "partition_table/partition-table.bin"
        boot_offset = "0x2000" if chip == "esp32p4" else "0x0"
        boot_name = "bootloader/bootloader.bin"
        flash = {"app": {"file": self.app.name, "offset": offset},
            "bootloader": {"file": boot_name, "offset": boot_offset},
            "partition-table": {"file": table_name, "offset": "0x8000"},
            "flash_files": {"0x8000": table_name, offset: self.app.name, boot_offset: boot_name},
            "extra_esptool_args": {"chip": chip}}
        slots = {row[0]: hex(row[3]) for row in rows}
        if updater:
            name = "c6-updater.img"
            candidate = base / name
            candidate.write_bytes(b"fixture updater")
            product_build.stage_factory_updater(self.project, self.selected.data, candidate)
            shutil.copyfile(self.project / "factory" / name, self.build / name)
            flash["factory"] = dict(file=name, offset=slots["factory"])
            flash["flash_files"][slots["factory"]] = name
        if "otadata" in slots:
            name = "ota_data_ota0_initial.bin" if "factory" in slots and not updater else "ota_data_initial.bin"
            flash["otadata"] = dict(file=name, offset=slots["otadata"])
            flash["flash_files"][slots["otadata"]] = name
            (self.build / name).write_bytes(b"fixture otadata")
        self.flasher.write_text(json.dumps(flash), encoding="utf-8")
        self.args = self.build / "flash_args"
        self.args.write_text("".join(f"{k} {v}\n" for k, v in flash["flash_files"].items()), encoding="utf-8")
        staged = builder.validation_hashes(self.out, builder._staged_paths(self.out))
        fresh = self.out if internal else None
        source = builder.validation_source(self.root, self.board, self.product, fresh_out=fresh, staged=staged)
        with patch.object(builder.gen, "ROOT", self.root):
            builder.write_receipt(SimpleNamespace(board=self.board, product=self.product), self.out,
                                  source, staged, fresh_out=fresh)

    def copy(self, relative):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(builder.gen.ROOT / relative, path)
        return path

    def cli(self, *extra, omit=False, error=None):
        args = ["package_validation_firmware.py", "--board", self.selected.id, "--output", str(self.dest)]
        if not omit:
            args.extend(["--build-dir", str(self.build)])
        log = io.StringIO()
        with patch.object(sys, "argv", args + list(extra)), patch.object(unified, "load_boards", return_value=[self.selected]), \
             patch.object(unified, "__file__", str(self.root / "tools/package_validation_firmware.py")), \
             patch.object(unified, "merge_package", side_effect=AssertionError("unexpected merged image")), \
             redirect_stderr(log), redirect_stdout(log):
            if error:
                with self.assertRaises(SystemExit) as caught:
                    unified.main()
                self.assertNotEqual(caught.exception.code, 0)
                self.assertIn(error, log.getvalue())
                self.assertFalse(self.dest.exists() and list(self.dest.iterdir()))
            else:
                self.assertEqual(unified.main(), 0, log.getvalue())

    @staticmethod
    def change(path, **kwargs):
        data = json.loads(path.read_text(encoding="utf-8"))
        data.update(kwargs)
        path.write_text(json.dumps(data), encoding="utf-8")

    def rehash(self):
        self.change(self.receipt, files={p.relative_to(self.out).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                                         for p in self.out.rglob("*") if p.is_file() and p != self.receipt})

    def test_four_targets_application_only(self):
        for chip in self.BOARDS:
            with self.subTest(chip=chip):
                self.fixture(chip)
                self.cli("--variant", "default", "--product", builder.gen.COMPANION)
                archive, = self.dest.glob("*-validation.zip")
                self.assertEqual(archive.name, self.selected.id + "-3.0.1+build.1000-validation.zip")
                with zipfile.ZipFile(archive) as bundle:
                    manifest = json.loads(bundle.read("MANIFEST.json"))
                    self.assertEqual(set(bundle.namelist()), {self.app.name, self.elf.name,
                                                             "README.txt", "MANIFEST.json"})
                    self.assertEqual(manifest["source_commit"], json.loads(self.receipt.read_bytes())["source_commit"])
                    self.assertEqual(manifest["image_identity"]["target"], chip)
                    self.assertEqual(manifest["variant"], "default")
                    self.assertEqual(manifest["product_id"], "companion")
                    self.assertNotIn("flash_command", manifest)
                    self.assertNotIn("ota", manifest)
                self.assertFalse(list(self.dest.glob("*merged*")))
                with self.assertRaises(ValueError):
                    merged_inputs(archive)

    def test_s31_image_identity_without_packaging(self):
        # S31 retains its factory system and does not use the packaging receipt.
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp).resolve()
            build = project / "build"
            build.mkdir()
            elf = bytearray(b"\x7fELF\x01\x01\x01" + bytes(45))
            struct.pack_into("<HH", elf, 16, 2, 243)
            (build / "xiaotai_app.elf").write_bytes(elf)
            app = build / "xiaotai_app.bin"
            description = dict(project_path=str(project), build_dir=str(build),
                               config_file=str(project / "sdkconfig"), target="esp32s31",
                               project_version="3.0.1", git_revision="v6.1.1", project_name="xiaotai_app",
                               app_bin=app.name, app_elf="xiaotai_app.elf")
            source = dict(chip="esp32s31", firmware_version="3.0.1")
            with patch("firmware.esp_image_identity.check_generated_identity"):
                app.write_bytes(image(elf, "3.0.1", 0x0020, "xiaotai_app"))
                identity = validate_generated_application(project, build, description, source)
                self.assertEqual(identity["target"], "esp32s31")
                app.write_bytes(image(elf, "3.0.1", 9, "xiaotai_app"))
                with self.assertRaisesRegex(ValueError, "invalid ESP application image header or chip"):
                    validate_generated_application(project, build, description, source)

    def test_factory_updater_is_not_the_application_slot(self):
        self.fixture("esp32p4", folder="waveshare/esp32p4-touch-lcd-43c")
        flasher = json.loads(self.flasher.read_bytes())
        original = self.flasher.read_bytes()
        app = flasher["app"]
        flasher["flash_files"]["0x10000"] = flasher["flash_files"].pop(app["offset"])
        app["offset"] = "0x10000"
        self.flasher.write_text(json.dumps(flasher), encoding="utf-8")
        self.rehash()
        self.cli(error="mismatched flash entry: app")
        self.flasher.write_bytes(original)
        self.rehash()
        self.cli()
        with zipfile.ZipFile(next(self.dest.glob("*.zip"))) as bundle:
            self.assertEqual(json.loads(bundle.read("MANIFEST.json"))["build_slot"], "ota_0")

    def test_board_and_chip_are_not_selected_by_directory_name(self):
        self.fixture("esp32s3")
        for name in ("lckfb/szpi-esp32s3", "espressif/esp-mosaico-v3"):
            self.copy(Path("boards") / name / "board.json")
        self.git("add", ".")
        self.git("commit", "-qm", "other boards")
        self.change(self.receipt, source_commit=subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=self.root, encoding="utf-8").strip())
        for name, error in (("lckfb/szpi-esp32s3", "board_id"),
                            ("espressif/esp-mosaico-v3", "supported ESP")):
            path = self.root / "boards" / name / "board.json"
            self.selected = Board(path, json.loads(path.read_bytes()))
            self.cli(error=error)

    def test_requires_explicit_paired_build_and_receipt(self):
        self.fixture()
        self.cli(omit=True, error="--build-dir")
        self.cli("--variant", "other", error="variant")
        self.cli("--build-dir", str(self.out), omit=True, error="build")
        external = self.out / "product.json"
        shutil.copyfile(self.product, external)
        self.cli("--product", str(external), error="repository product")
        for file in (self.receipt, self.table, self.boot, self.elf, self.app, self.desc, self.header, self.args):
            with self.subTest(absent=file.name):
                content = file.read_bytes()
                file.unlink()
                self.cli(error=file.name)
                file.write_bytes(content)

    def test_batch_preflight_refuses_generated_board_before_creating_delivery(self):
        self.fixture()
        args = SimpleNamespace(build_dir=None)
        with self.assertRaisesRegex(ValueError, "--build-dir"):
            unified.package_candidates(self.root, [self.selected], [self.selected], args)
        self.assertFalse((self.root / ".local").exists())
        self.assertFalse((self.root / "output").exists())
        with patch.object(sys, "argv", ["package_validation_firmware.py"]), \
             patch.object(unified, "load_boards", return_value=[self.selected]), \
             patch.object(unified, "__file__", str(self.root / "tools/package_validation_firmware.py")), \
             redirect_stderr(io.StringIO()) as log, self.assertRaises(SystemExit) as caught:
            unified.main()
        self.assertEqual(caught.exception.code, 2)
        self.assertIn("--build-dir", log.getvalue())

    def test_isolated_output_does_not_mask_new_source(self):
        self.fixture("esp32p4", internal=True, doorbell=True)
        extra = self.project / "local.cmake"
        extra.touch()
        self.cli("--product", str(self.product), error="dirty")
        extra.unlink()
        self.cli("--product", str(self.product))
        with zipfile.ZipFile(next(self.dest.glob("*.zip"))) as bundle:
            self.assertEqual(json.loads(bundle.read("MANIFEST.json"))["product_id"], "doorbell")

    def test_flash_args_and_ota_data_are_receipt_inputs(self):
        self.fixture("esp32s3")
        original = self.args.read_bytes()
        self.args.write_bytes(original + b"\n")
        self.cli(error="artifact")
        self.args.write_bytes(original)
        (self.build / "ota_data_initial.bin").write_bytes(b"replaced")
        self.cli(error="artifact")

    def test_every_p4_flash_file_is_bound_but_only_application_is_delivered(self):
        for updater in (False, True):
            self.fixture("esp32p4", folder="waveshare/esp32p4-touch-lcd-43c", updater=updater)
            flash = json.loads(self.flasher.read_bytes())
            for name in flash["flash_files"].values():
                with self.subTest(updater=updater, image=name):
                    path = self.build / name
                    original = path.read_bytes()
                    path.write_bytes(original + b"x")
                    self.cli(error="factory updater" if name == "c6-updater.img" else "artifact")
                    path.write_bytes(original)
            self.cli()
            with zipfile.ZipFile(next(self.dest.glob("*.zip"))) as bundle:
                self.assertEqual(set(bundle.namelist()), {"MANIFEST.json", "README.txt", self.app.name, self.elf.name})

    def test_stale_artifact_and_commit_mismatch(self):
        self.fixture()
        original = self.boot.read_bytes()
        self.boot.write_bytes(b"replaced")
        self.cli(error="artifact")
        self.boot.write_bytes(original)
        self.app.write_bytes(self.app.read_bytes() + b"x")
        self.cli(error="artifact")
        self.app.write_bytes(self.app.read_bytes()[:-1])
        self.git("commit", "--allow-empty", "-qm", "different source")
        self.cli(error="source_commit")

    def test_wrong_board_and_untrusted_identity(self):
        self.fixture("esp32s3")
        original = self.receipt.read_bytes()
        self.change(self.receipt, ota_validation=True)
        self.cli(error="isolated OTA")
        self.receipt.write_bytes(original)
        for key, value in (("board_id", "lckfb-szpi-esp32s3"), ("variant", "wrong"),
                           ("product", "other"), ("source_commit", None), ("build_number", 0),
                           ("dirty", True), ("dirty", 0), ("chip", "esp32s31")):
            with self.subTest(key=key):
                self.change(self.receipt, **{key: value})
                self.cli(error=key)
                self.receipt.write_bytes(original)
        self.header.write_bytes(self.header.read_bytes().replace(self.selected.id.encode(), b"lckfb-szpi-esp32s3"))
        self.rehash()
        self.cli(error="BOARD_ID")

    def test_dev_and_unallocated_build_refused(self):
        self.fixture(version="3.0.0-dev")
        self.cli(error="allocated +build.N")

    def test_rehashed_application_must_match_elf_sdk_target_and_version(self):
        self.fixture()
        elf = self.elf.read_bytes()
        for version, chip, sdk, message in (
                ("3.0.0", 5, "v6.1.1", "descriptor version"),
                ("3.0.1", 9, "v6.1.1", "header or chip"),
                ("3.0.1", 5, "v6.0.0", "ESP-IDF version")):
            self.app.write_bytes(image(elf, version, chip, "xiaotai_app", sdk))
            self.rehash()
            self.cli(error=message)

    def test_rehashed_inconsistent_inputs_still_fail(self):
        self.fixture()
        for key, value in (("git_revision", "v6.0.0"), ("target", "esp32s3"),
                           ("project_version", "3.0.0"), ("project_path", str(self.out))):
            with self.subTest(key=key):
                original = self.desc.read_bytes()
                self.change(self.desc, **{key: value})
                self.rehash()
                self.cli(error=key)
                self.desc.write_bytes(original)
        for file, message in ((self.table, "partition"), (self.elf, "ELF"), (self.app, "image")):
            with self.subTest(file=file.name):
                original = file.read_bytes()
                file.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
                self.rehash()
                self.cli(error=message)
                file.write_bytes(original)


if __name__=='__main__': unittest.main()
