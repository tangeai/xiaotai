"""Reject mislabeled ESP packages through the public packaging interface."""
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from firmware.esp_validation_package import package_board
import package_validation_firmware as unified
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

if __name__=='__main__': unittest.main()
