import ast
import contextlib
import io
import subprocess
from pathlib import Path
import sys
import unittest
from unittest import mock
import hashlib
import json
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware.board_registry import Board
import package_validation_firmware as packaging
from package_validation_firmware import beken_build_root, package_beken, verification_readme_status


class Python39ScriptTests(unittest.TestCase):
    release = ROOT / "tools/release_firmware.py"
    renderer = ROOT / "firmware/beken/app/tools/render_kconfig.py"

    def test_release_import(self):
        result = subprocess.run(
            [sys.executable, "-c", "from release_firmware import release_plan"],
            cwd=self.release.parent, capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_render_kconfig_writes_lf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "board.json").write_text("{}", encoding="utf-8")
            (root / "base").write_bytes(b"CONFIG_TEST=y\r\n")
            result = subprocess.run(
                [sys.executable, str(self.renderer), "--board", "board.json",
                 "--base-ap", "base", "--base-cp", "base", "--out-ap", "ap", "--out-cp", "cp"],
                cwd=root, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            for name in ("ap", "cp"):
                data = (root / name).read_bytes()
                self.assertIn(b"CONFIG_TEST=y\n", data)
                self.assertIn(b"CONFIG_BSSID_CONNECT=y\n", data)
                self.assertNotIn(b"\r", data)

    def test_python39_syntax_and_apis(self):
        for path in (self.release, self.renderer):
            with self.subTest(script=path.name):
                tree = ast.parse(path.read_text(encoding="utf-8"), feature_version=(3, 9))
                deferred = any(
                    isinstance(node, ast.ImportFrom) and node.module == "__future__"
                    and any(alias.name == "annotations" for alias in node.names)
                    for node in tree.body
                )
                for node in ast.walk(tree):
                    if isinstance(node, ast.Call):
                        keywords = {kw.arg for kw in node.keywords}
                        if isinstance(node.func, ast.Attribute) and node.func.attr == "write_text":
                            self.assertNotIn("newline", keywords, node.lineno)
                        if isinstance(node.func, ast.Name) and node.func.id == "zip":
                            self.assertNotIn("strict", keywords, node.lineno)
                    if not deferred:
                        for field, value in ast.iter_fields(node):
                            if field in ("annotation", "returns") and value is not None:
                                for expr in ast.walk(value):
                                    if isinstance(expr, ast.BinOp) and isinstance(expr.op, ast.BitOr):
                                        self.fail(f"eager union annotation at line {expr.lineno}")


class DiagnosticSelectionTests(unittest.TestCase):
    def setUp(self):
        self.boards = packaging.load_boards(ROOT)
        self.board = packaging.find_board(self.boards, "ace86s-baseboard-v3")

    def test_explicit_byle_rejected_before_dispatch(self):
        for flags in ([], ["--output", "unused"]):
            argv = ["package_validation_firmware.py", "--board", self.board.id, *flags]
            with self.subTest(flags=flags), contextlib.ExitStack() as stack:
                stack.enter_context(mock.patch.object(sys, "argv", argv))
                dispatch = [stack.enter_context(mock.patch.object(packaging, name, return_value=[]))
                            for name in ("package_boards", "package_candidates")]
                err = stack.enter_context(contextlib.redirect_stderr(io.StringIO()))
                with self.assertRaises(SystemExit) as error:
                    packaging.main()
                self.assertEqual(error.exception.code, 2)
                self.assertIn(self.board.id, err.getvalue())
                self.assertIn("diagnostic", err.getvalue())
                for handler in dispatch:
                    handler.assert_not_called()

    def test_helpers_reject_whole_selection_before_writes(self):
        beken = packaging.find_board(self.boards, "lckfb-bk7258")
        args = packaging.argparse.Namespace(variant=None, beken_build_profile="development",
                                            verification_status="BUILD_VERIFIED_HIL_PENDING")
        with tempfile.TemporaryDirectory() as folder, contextlib.ExitStack() as stack:
            root = Path(folder)
            forbidden = [stack.enter_context(mock.patch.object(obj, name, side_effect=AssertionError(name)))
                         for obj, name in ((Path, "mkdir"), (tempfile, "TemporaryDirectory"),
                                           (packaging, "package_beken"), (packaging, "package_board"),
                                           (packaging, "package_generated"))]
            for selected in ([self.board], [beken, self.board]):
                destinations = [(board, root / board.id) for board in selected]
                for helper, params in ((packaging.package_boards, (destinations,)),
                                       (packaging.package_candidates, (self.boards, selected))):
                    with self.subTest(helper=helper.__name__, count=len(selected)), \
                            self.assertRaisesRegex(packaging.PackageSelectionError, self.board.id):
                        helper(root, *params, args)
            for operation in forbidden:
                operation.assert_not_called()
            self.assertEqual(list(root.iterdir()), [])


class ValidationPackagingTests(unittest.TestCase):
    def test_default_repackage_archives_old_delivery_only_after_success(self):
        self._repackage(windows=False)

    def test_windows_repackage_and_rollback(self):
        self._repackage(windows=True)

    def _repackage(self, *, windows):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board = Board(root / 'bk.json', {
                'id': 'lckfb-bk7258', 'project_dir': 'firmware/beken/bk7258/lckfb-bk7258-xiaotai',
                'platform': 'beken',
            })
            other = Board(root / 'esp.json', {'id': 'lckfb-esp32s3', 'platform': 'esp-idf'})
            project = board.project_path(root)
            project.mkdir(parents=True)
            (project / 'VERSION.md').write_text('`2.0.0`\n')
            candidate = root / 'output/validation/2.0.0-candidate'
            previous = candidate / board.id / f'{board.id}-2.0.0+build.12-ota.bin'
            previous.parent.mkdir(parents=True)
            previous.write_bytes(b'previous')
            notes = candidate / 'MANIFEST.json'
            notes.write_text('previous delivery')
            (candidate / 'public').mkdir()
            (candidate / 'public/previous.bin').write_bytes(b'old flash image')
            other_image = candidate / other.id / 'keep.bin'
            other_image.parent.mkdir()
            other_image.write_bytes(b'other board')
            identity = f'{board.id}-2.0.0+build.13'
            ota = f'{identity}-ota.bin'
            flash = f'{identity}-all-app.bin'
            history = root / '.local/firmware-history'
            ota_bytes = b'new ota'

            def write_package(_root, _board, output, *_args, **_kwargs):
                (output / ota).write_bytes(ota_bytes)
                (output / flash).write_bytes(b'new flash')
                archive = output / f'{identity}-validation.zip'
                with zipfile.ZipFile(archive, 'w') as bundle:
                    bundle.writestr('MANIFEST.json', json.dumps({
                        'ota': {'path': ota}, 'application': {'path': flash},
                    }))
                return archive

            def fail_after_writing(*args, **kwargs):
                write_package(*args, **kwargs)
                raise ValueError('packaging failed')

            with mock.patch.object(sys, 'argv', ['package_validation_firmware.py', '--board', board.id]), \
                 mock.patch.object(packaging, '__file__', str(root / 'tools/package_validation_firmware.py')), \
                 mock.patch.object(packaging, 'load_boards', return_value=[board, other]), \
                 mock.patch.object(packaging, 'package_beken', side_effect=fail_after_writing) as build:
                with self.assertRaisesRegex(ValueError, 'packaging failed'):
                    packaging.main()
                self.assertTrue(previous.is_file())
                self.assertTrue(notes.is_file())
                self.assertFalse((previous.parent / ota).exists())
                build.side_effect = write_package
                fail_move = True
                rename = Path.rename

                def move(source, target):
                    if windows and target.exists():
                        raise FileExistsError(17, "Cannot create a file when that file already exists",
                                              str(target), 183)
                    if fail_move and target.name == source.name == candidate.name:
                        raise PermissionError("staged move failed")
                    return rename(source, target)

                with mock.patch.object(Path, "rename", move):
                    with self.assertRaisesRegex(PermissionError, "staged move failed"):
                        packaging.main()
                    self.assertEqual(previous.read_bytes(), b'previous')
                    self.assertEqual(notes.read_text(encoding="utf-8"), 'previous delivery')
                    self.assertEqual(other_image.read_bytes(), b'other board')
                    self.assertEqual(list(history.iterdir()), [])
                    self.assertFalse((previous.parent / ota).exists())
                    fail_move = False
                    self.assertEqual(packaging.main(), 0)
                self.assertFalse(list((root / ".local").glob("2.0.0-candidate-*")))
                ota_bytes = b'different bytes for the same build'
                with self.assertRaisesRegex(ValueError, 'identity already exists'):
                    packaging.main()

            self.assertFalse(previous.exists())
            self.assertFalse(notes.exists())
            self.assertFalse((candidate / 'public').exists())
            self.assertEqual(other_image.read_bytes(), b'other board')
            self.assertEqual((previous.parent / ota).read_bytes(), b'new ota')
            self.assertIn(flash, (previous.parent / 'SHA256SUMS').read_text())
            archived, = history.iterdir()
            self.assertEqual((archived / previous.relative_to(candidate)).read_bytes(), b'previous')
            self.assertEqual((archived / 'MANIFEST.json').read_text(), 'previous delivery')
            self.assertEqual((archived / 'public/previous.bin').read_bytes(), b'old flash image')

    def test_default_packages_use_versioned_board_directories(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            bk_project = 'firmware/beken/bk7258/lckfb-bk7258-xiaotai'
            esp_project = 'firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai'
            boards = [
                Board(root / 'bk.json', {
                    'id': 'lckfb-bk7258', 'project_dir': bk_project, 'platform': 'beken',
                    'target': 'bk7258', 'variants': [{'name': 'default', 'default': True}],
                }),
                Board(root / 'esp.json', {
                    'id': 'lckfb-esp32s3', 'project_dir': esp_project, 'platform': 'esp-idf',
                }),
            ]
            for project, name, version in (
                (bk_project, 'VERSION.md', '`2.0.0`\n'),
                (esp_project, 'CMakeLists.txt', 'set(PROJECT_VER "2.1.0")\n'),
            ):
                source = root / project / name
                source.parent.mkdir(parents=True)
                source.write_text(version)

            def write_package(_root, _project, output, *_args, **_kwargs):
                archive = output / 'test-validation.zip'
                with zipfile.ZipFile(archive, 'w') as bundle:
                    bundle.writestr('MANIFEST.json', '{}')
                return archive

            def merge_package(archive):
                image = archive.with_name('test-merged.bin')
                image.write_bytes(b'merged')
                return image

            with mock.patch.object(sys, 'argv', ['package_validation_firmware.py']), \
                 mock.patch.object(packaging, '__file__', str(root / 'tools/package_validation_firmware.py')), \
                 mock.patch.object(packaging, 'load_boards', return_value=boards), \
                 mock.patch.object(packaging, 'package_beken', side_effect=write_package), \
                 mock.patch.object(packaging, 'package_board', side_effect=write_package), \
                 mock.patch.object(packaging, 'merge_package', side_effect=merge_package):
                self.assertEqual(packaging.main(), 0)

            for version, board in zip(('2.0.0', '2.1.0'), boards):
                output = root / 'output' / 'validation' / f'{version}-candidate' / board.id
                self.assertTrue((output / 'test-validation.zip').is_file())
                self.assertTrue((output / 'SHA256SUMS').is_file())
                self.assertFalse((board.project_path(root) / 'build').exists())

    def test_beken_single_firmware_delivery_rejects_obsolete_variants(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            project = root / 'firmware/mgkfb-bk7258-xiaotai'
            project.mkdir(parents=True)
            (project/'VERSION.md').write_text('`1.0.1`\n')
            board = Board(root/'board.json', {
                'id': 'mgkfb-bk7258', 'project_dir': 'firmware/mgkfb-bk7258-xiaotai',
                'target': 'bk7258', 'vendor': 'MGKFB', 'model': 'BK7258',
                'sdk': {'name': 'bk_avdk_smp', 'version': 'release/v3.1.1.10'},
                'variants': [{'name': 'default', 'default': True}],
            })
            for variant, number in [('default', 12)]:
                build = project/'build/bk7258'/project.name
                image = variant.encode()
                for relative in ('package/app_pack.rbl', 'package/build_summary.txt',
                                 'bk7258/app.elf', 'partitions/bk_package.json',
                                 'partitions/partitions.json', 'package/all-app.bin'):
                    path = build/relative
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(image)
                (build/'bk7258_ap').mkdir(exist_ok=True)
                (build/'bk7258_ap/app.elf').write_bytes(f'1.0.1+build.{number}'.encode())
                (build/'build_identity.json').write_text(json.dumps({
                    'version': '1.0.1', 'build_id': str(number),
                    'build_version': f'1.0.1+build.{number}', 'build_profile': 'release', 'variant': variant,
                    'all_app_sha256': hashlib.sha256(image).hexdigest(),
                }))
                for requested in (None, variant):
                    output = root/f'{variant}-{requested}'
                    output.mkdir()
                    with mock.patch('package_validation_firmware.git_output', return_value=''):
                        if requested is None and variant != 'default':
                            with self.assertRaisesRegex(ValueError, 'variant'):
                                package_beken(root, board, output, 'release', variant=requested)
                            continue
                        archive = package_beken(root, board, output, 'release', variant=requested)
                    with zipfile.ZipFile(archive) as zipped:
                        manifest = json.loads(zipped.read('MANIFEST.json'))
                        self.assertEqual(manifest['variant'], variant)
                        self.assertEqual(zipped.read(manifest['application']['path']), variant.encode())
                with mock.patch('package_validation_firmware.git_output', return_value=''):
                    wrong = 'headless'
                    with self.assertRaisesRegex(ValueError, 'variant'):
                        package_beken(root, board, root, 'release', variant=wrong)
            with self.assertRaises(ValueError):
                package_beken(root, board, root, 'release', variant='other')

    def test_beken_delivery_uses_full_version_and_rejects_wrong_profile(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            project = root / 'firmware/demo'
            build_root = project / 'build/bk7258/demo'
            package = build_root / 'package'
            package.mkdir(parents=True)
            version = '1.2.3+build.40'
            image = b'flash image'
            digest = hashlib.sha256(image).hexdigest()
            for relative in ('package/app_pack.rbl', 'package/build_summary.txt',
                             'bk7258/app.elf', 'partitions/bk_package.json',
                             'partitions/partitions.json'):
                path = build_root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'fixture')
            (package / 'all-app.bin').write_bytes(image)
            (project / 'VERSION.md').write_text('`1.2.3`\n')
            (build_root / 'bk7258_ap').mkdir()
            (build_root / 'bk7258_ap/app.elf').write_bytes(version.encode())
            (build_root / 'build_identity.json').write_text(json.dumps({
                'version': '1.2.3', 'build_id': '40', 'build_version': version,
                'build_profile': 'development', 'purpose': '8-second heartbeat candidate',
                'all_app_sha256': digest,
            }))
            board = Board(root / 'board.json', {
                'id': 'lckfb-bk7258', 'project_dir': 'firmware/demo',
                'target': 'bk7258', 'vendor': 'LCKFB', 'model': 'BK7258',
                'sdk': {'name': 'bk_avdk_smp', 'version': 'release/v3.1.1.10'},
            })
            output = root / 'output'
            output.mkdir()
            with mock.patch('package_validation_firmware.git_output', return_value=''):
                archive = package_beken(root, board, output)
            name = f'lckfb-bk7258-{version}-all-app.bin'
            self.assertEqual(archive.name, f'lckfb-bk7258-{version}-validation.zip')
            self.assertEqual((output / name).read_bytes(), image)
            self.assertIn(digest, (output / 'README.md').read_text())
            with zipfile.ZipFile(archive) as zipped:
                manifest = json.loads(zipped.read('MANIFEST.json'))
                self.assertEqual(manifest['project_version'], version)
                self.assertEqual(manifest['application']['path'], name)
                self.assertEqual(zipped.read(name), image)
            identity_path = build_root / 'build_identity.json'
            identity = json.loads(identity_path.read_text())
            identity['build_profile'] = 'release'
            identity_path.write_text(json.dumps(identity))
            with self.assertRaisesRegex(ValueError, 'profile'):
                package_beken(root, board, output)

            # A 2.x package must match the RBL admitted by native finalize.
            identity.update(version='2.0.0', build_version='2.0.0+build.40',
                            board_id=board.id, ota_sha256=hashlib.sha256(b'fixture').hexdigest())
            identity_path.write_text(json.dumps(identity))
            (project / 'VERSION.md').write_text('`2.0.0`')
            (project / 'ap').mkdir()
            (project / 'ap/CMakeLists.txt').write_text('set(XIAOTAI_BOARD_MODEL "lckfb-bk7258")')
            (build_root / 'bk7258_ap/app.elf').write_bytes(identity['build_version'].encode())
            with mock.patch('package_validation_firmware.git_output', return_value=''):
                archive = package_beken(root, board, output, 'release')
                with zipfile.ZipFile(archive) as zipped:
                    ota = json.loads(zipped.read('MANIFEST.json'))['ota']
                    self.assertEqual(ota, dict(path='lckfb-bk7258-2.0.0+build.40-ota.bin',
                        size=7, sha256=identity['ota_sha256'], firmware_version='2.0.0',
                        build_number=40, board_model=board.id, chip_model='BK7258',
                        firmware_family='xiaotai'))
                    self.assertEqual((output / ota['path']).read_bytes(), zipped.read(ota['path']))
                (package / 'app_pack.rbl').write_bytes(b'old firmware')
                with self.assertRaisesRegex(ValueError, 'OTA'):
                    package_beken(root, board, output, 'release')

    def test_verification_status_has_matching_human_readable_text(self) -> None:
        self.assertEqual(
            verification_readme_status("BUILD_VERIFIED_HIL_PENDING"),
            "build verified; this exact artifact still requires HIL.",
        )
        self.assertEqual(
            verification_readme_status("HIL_VERIFIED"),
            "build and hardware-in-the-loop verification passed.",
        )
        with self.assertRaisesRegex(ValueError, "unsupported verification status"):
            verification_readme_status("VERIFIED")

    def test_beken_packaging_selects_the_requested_build_profile(self) -> None:
        project = Path("/workspace/firmware/beken/demo")
        self.assertEqual(
            beken_build_root(project, "bk7258", "release"),
            project / "build" / "bk7258" / "demo",
        )
        self.assertEqual(
            beken_build_root(project, "bk7258", "development"),
            project / "build" / "bk7258" / "demo",
        )
        with self.assertRaisesRegex(ValueError, "unsupported Beken build profile"):
            beken_build_root(project, "bk7258", "debug")

    def test_unified_packager_discovers_registered_projects(self) -> None:
        source = (ROOT / "tools" / "package_validation_firmware.py").read_text()
        self.assertIn("load_boards(root)", source)
        self.assertIn("find_board(boards, args.board)", source)
        self.assertIn("board.project_path(root)", source)
        self.assertNotIn("ESP_PROJECTS", source)
        self.assertNotIn("BEKEN_PROJECT", source)

    def _seed_beken_v2_workspace(self, root: Path, *, board_id: str = "lckfb-bk7258",
                                 version: str = "3.0.0-dev", build_number: int = 0) -> tuple[Board, Path, Path]:
        (root / "VERSION").write_text(f"{version}\n", encoding="utf-8")
        board_path = root / "boards/lckfb/bk7258/board.json"
        board_path.parent.mkdir(parents=True, exist_ok=True)
        board_data = {
            "schema_version": 2,
            "id": board_id,
            "project_dir": "firmware/beken/app",
            "platform": "beken",
            "target": "bk7258",
            "vendor": "LCKFB",
            "model": "立创·实战派 BK7258",
            "sdk": {"name": "bk_avdk_smp", "version": "release/v3.1.1.10"},
            "variants": [{"name": "default", "default": True}],
        }
        board_path.write_text(json.dumps(board_data), encoding="utf-8")
        board = Board(board_path, board_data)
        work = root / "firmware/beken/app/build" / board_id / "companion/default"
        out = work / "out"
        gen = work / "generated"
        pkg = out / ".build/bk7258/app/package"
        ap_build = out / ".build/bk7258/app/bk7258_ap"
        cp_build = out / ".build/bk7258/app/bk7258"
        for directory in (out, gen, pkg, ap_build, cp_build):
            directory.mkdir(parents=True, exist_ok=True)
        flash_bytes = b"bk7258-v2-all-app"
        ota_bytes = b"bk7258-v2-ota"
        ap_bytes = f"ELF {board_id} companion {version}\0".encode()
        cp_bytes = b"ELF cp\0"
        sig = "a" * 64
        (out / "all-app.bin").write_bytes(flash_bytes)
        (pkg / "all-app.bin").write_bytes(flash_bytes)
        (out / "app_pack.rbl").write_bytes(ota_bytes)
        (pkg / "app_pack.rbl").write_bytes(ota_bytes)
        (out / "ap.elf").write_bytes(ap_bytes)
        (ap_build / "app.elf").write_bytes(ap_bytes)
        (out / "cp.elf").write_bytes(cp_bytes)
        (cp_build / "app.elf").write_bytes(cp_bytes)
        (out / ".xiaotai_build_sig").write_text(sig + "\n", encoding="utf-8")
        (gen / ".xiaotai_build_sig").write_text(sig + "\n", encoding="utf-8")
        (gen / "xiaotai_product_config.h").write_text(
            f'#define XIAOTAI_PRODUCT_ID             "companion"\n'
            f'#define XIAOTAI_BOARD_ID               "{board_id}"\n'
            f'#define XIAOTAI_FIRMWARE_VERSION       "{version}"\n'
            f'#define XIAOTAI_FIRMWARE_BUILD         {build_number}u\n',
            encoding="utf-8",
        )
        (gen / "xiaotai_sdk_managed.h").write_text(
            "#define XIAOTAI_SDK_CAMERA_ROTATION 1\n", encoding="utf-8"
        )
        return board, out, gen

    def test_beken_v2_shared_project_packages_from_out_dir_and_root_version(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            flash_bytes = (out / "all-app.bin").read_bytes()
            ota_bytes = (out / "app_pack.rbl").read_bytes()
            with mock.patch.object(sys, "argv", ["package_validation_firmware.py", "--board", "lckfb-bk7258"]), \
                 mock.patch.object(packaging, "__file__", str(root / "tools/package_validation_firmware.py")), \
                 mock.patch.object(packaging, "load_boards", return_value=[board]), \
                 mock.patch("package_validation_firmware.git_output", return_value=""):
                self.assertEqual(packaging.main(), 0)
            delivery = root / "output/validation/3.0.0-dev-candidate/lckfb-bk7258"
            archive = delivery / "lckfb-bk7258-3.0.0-dev-validation.zip"
            self.assertTrue(archive.is_file())
            self.assertEqual((delivery / "lckfb-bk7258-3.0.0-dev-all-app.bin").read_bytes(), flash_bytes)
            self.assertEqual((delivery / "lckfb-bk7258-3.0.0-dev-ota.bin").read_bytes(), ota_bytes)
            with zipfile.ZipFile(archive) as zipped:
                manifest = json.loads(zipped.read("MANIFEST.json"))
                self.assertEqual(manifest["board_schema_version"], 2)
                self.assertEqual(manifest["project_version"], "3.0.0-dev")
                self.assertEqual(manifest["firmware_version"], "3.0.0-dev")
                self.assertEqual(manifest["build_sig"], "a" * 64)
                self.assertEqual(manifest["migration_baseline"], {"version": "2.1.6", "build_number": 127})
                self.assertEqual(manifest["ota"]["firmware_version"], "3.0.0-dev")
                self.assertEqual(manifest["ota"]["board_model"], "lckfb-bk7258")
                self.assertIn("symbols/bk7258_ap.elf", zipped.namelist())
                self.assertIn("symbols/bk7258_cp.elf", zipped.namelist())
                self.assertIn("generated/xiaotai_sdk_managed.h", zipped.namelist())

    def test_beken_v2_rejects_mismatched_board_ota_signature_or_profile(self) -> None:
        # 1) Mismatched board ID in generated product config header.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, _out, gen = self._seed_beken_v2_workspace(root)
            (gen / "xiaotai_product_config.h").write_text(
                '#define XIAOTAI_PRODUCT_ID "companion"\n'
                '#define XIAOTAI_BOARD_ID "mgkfb-bk7258"\n'
                '#define XIAOTAI_FIRMWARE_VERSION "3.0.0-dev"\n'
                '#define XIAOTAI_FIRMWARE_BUILD 0u\n',
                encoding="utf-8",
            )
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "board|configuration"):
                    package_beken(root, board, root / "out")

        # 2) Swapped/mixed OTA artifact from another build or board.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            (out / "app_pack.rbl").write_bytes(b"other-board-ota-bytes")
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "OTA|app_pack.rbl"):
                    package_beken(root, board, root / "out")

        # 3) Missing build signature file.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            (out / ".xiaotai_build_sig").unlink()
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(FileNotFoundError, "xiaotai_build_sig"):
                    package_beken(root, board, root / "out")

        # 4) Mismatched build signature between out/ and generated/.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            (out / ".xiaotai_build_sig").write_text("b" * 64 + "\n", encoding="utf-8")
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "signature"):
                    package_beken(root, board, root / "out")

        # 5) Missing staged package provenance (.build/.../package) and no build_identity.json.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            import shutil
            shutil.rmtree(out / ".build")
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "provenance|package"):
                    package_beken(root, board, root / "out")

        # 6) Mismatched AP ELF version.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, out, _gen = self._seed_beken_v2_workspace(root)
            bad_ap = b"ELF lckfb-bk7258 companion 2.1.6\0"
            (out / "ap.elf").write_bytes(bad_ap)
            (out / ".build/bk7258/app/bk7258_ap/app.elf").write_bytes(bad_ap)
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "3.0 firmware version"):
                    package_beken(root, board, root / "out")

        # 7) Refusing to tag a -dev build as release profile.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, _out, _gen = self._seed_beken_v2_workspace(root)
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "release"):
                    package_beken(root, board, root / "out", build_profile="release")

        # 8) Recomputed render_kconfig signature mismatch (other board/config build).
        with tempfile.TemporaryDirectory() as temp:
            import shutil
            root = Path(temp)
            board, out, gen = self._seed_beken_v2_workspace(root)
            for rel in (
                "boards/lckfb/bk7258/board.json",
                "products/companion/product.json",
                "firmware/beken/app/tools/render_kconfig.py",
                "firmware/beken/app/ap/config/bk7258_ap/config",
                "firmware/beken/app/cp/config/bk7258/config",
            ):
                dst = root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / rel, dst)
            board = Board(root / "boards/lckfb/bk7258/board.json",
                          json.loads((ROOT / "boards/lckfb/bk7258/board.json").read_text(encoding="utf-8")))
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "signature does not match"):
                    package_beken(root, board, root / "out")
                expected = packaging._expected_beken_v2_sig(
                    root / "firmware/beken/app",
                    board.manifest_path,
                    root / "products/companion/product.json",
                    "default",
                )
                self.assertIsNotNone(expected)
                (out / ".xiaotai_build_sig").write_text(expected + "\n", encoding="utf-8")
                (gen / ".xiaotai_build_sig").write_text(expected + "\n", encoding="utf-8")
                archive = package_beken(root, board, root / "out")
                self.assertTrue(archive.is_file())

    def test_beken_delivery_keeps_full_flash_ota_and_symbols_distinct(self) -> None:
        source = (ROOT / "tools" / "package_validation_firmware.py").read_text()
        self.assertIn('application = package_dir / "all-app.bin"', source)
        self.assertIn('ota_image = package_dir / "app_pack.rbl"', source)
        self.assertIn('f"symbols/{target}_ap.elf"', source)
        self.assertIn('f"symbols/{target}_cp.elf"', source)
        self.assertIn('"BUILD_VERIFIED_HIL_PENDING"', source)
        self.assertIn('project_dir / "VERSION.md"', source)
        self.assertNotIn('version = "V1.0.0"', source)

    def test_beken_v2_rejects_missing_product_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            board, _out, _gen = self._seed_beken_v2_workspace(root)
            missing_rel = Path("products/nonexistent/product.json")
            with mock.patch("package_validation_firmware.git_output", return_value=""):
                with self.assertRaisesRegex(FileNotFoundError, "product"):
                    package_beken(root, board, root / "out", product=missing_rel)
            with mock.patch.object(
                sys,
                "argv",
                ["package_validation_firmware.py", "--board", "lckfb-bk7258", "--product", str(missing_rel)],
            ), mock.patch.object(packaging, "__file__", str(root / "tools/package_validation_firmware.py")), \
               mock.patch.object(packaging, "load_boards", return_value=[board]):
                with self.assertRaises(SystemExit) as exited:
                    packaging.main()
                self.assertNotEqual(exited.exception.code, 0)

    def test_beken_v2_packages_mgkfb_shared_project_with_signature_and_baseline(self) -> None:
        import shutil

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "VERSION").write_text("3.0.0-dev\n", encoding="utf-8")
            for rel in (
                "boards/mgkfb/bk7258/board.json",
                "products/companion/product.json",
                "firmware/beken/app/tools/render_kconfig.py",
                "firmware/beken/app/ap/config/bk7258_ap/config",
                "firmware/beken/app/cp/config/bk7258/config",
            ):
                dst = root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / rel, dst)

            board_path = root / "boards/mgkfb/bk7258/board.json"
            board_data = json.loads(board_path.read_text(encoding="utf-8"))
            board = Board(board_path, board_data)
            expected_sig = packaging._expected_beken_v2_sig(
                root / "firmware/beken/app",
                board_path,
                root / "products/companion/product.json",
                "default",
            )
            self.assertIsNotNone(expected_sig)

            work = root / "firmware/beken/app/build/mgkfb-bk7258/companion/default"
            out = work / "out"
            gen = work / "generated"
            pkg = out / ".build/bk7258/app/package"
            ap_build = out / ".build/bk7258/app/bk7258_ap"
            cp_build = out / ".build/bk7258/app/bk7258"
            for directory in (out, gen, pkg, ap_build, cp_build):
                directory.mkdir(parents=True, exist_ok=True)
            flash_bytes = b"mgkfb-v2-all-app"
            ota_bytes = b"mgkfb-v2-ota"
            ap_bytes = b"ELF mgkfb-bk7258 companion 3.0.0-dev\0"
            cp_bytes = b"ELF cp\0"
            (out / "all-app.bin").write_bytes(flash_bytes)
            (pkg / "all-app.bin").write_bytes(flash_bytes)
            (out / "app_pack.rbl").write_bytes(ota_bytes)
            (pkg / "app_pack.rbl").write_bytes(ota_bytes)
            (out / "ap.elf").write_bytes(ap_bytes)
            (ap_build / "app.elf").write_bytes(ap_bytes)
            (out / "cp.elf").write_bytes(cp_bytes)
            (cp_build / "app.elf").write_bytes(cp_bytes)
            (out / ".xiaotai_build_sig").write_text(expected_sig + "\n", encoding="utf-8")
            (gen / ".xiaotai_build_sig").write_text(expected_sig + "\n", encoding="utf-8")
            (gen / "xiaotai_product_config.h").write_text(
                '#define XIAOTAI_PRODUCT_ID             "companion"\n'
                '#define XIAOTAI_BOARD_ID               "mgkfb-bk7258"\n'
                '#define XIAOTAI_FIRMWARE_VERSION       "3.0.0-dev"\n'
                '#define XIAOTAI_FIRMWARE_BUILD         0u\n',
                encoding="utf-8",
            )
            (gen / "xiaotai_sdk_managed.h").write_text(
                "#define XIAOTAI_SDK_DISPLAY_LEFT_BUS 1\n"
                "#define XIAOTAI_SDK_DISPLAY_RIGHT_BUS 0\n",
                encoding="utf-8",
            )

            with mock.patch.object(
                sys,
                "argv",
                [
                    "package_validation_firmware.py",
                    "--board",
                    "mgkfb-bk7258",
                    "--product",
                    "products/companion/product.json",
                ],
            ), mock.patch.object(packaging, "__file__", str(root / "tools/package_validation_firmware.py")), \
               mock.patch.object(packaging, "load_boards", return_value=[board]), \
               mock.patch("package_validation_firmware.git_output", return_value=""):
                self.assertEqual(packaging.main(), 0)

            delivery = root / "output/validation/3.0.0-dev-candidate/mgkfb-bk7258"
            archive = delivery / "mgkfb-bk7258-3.0.0-dev-validation.zip"
            self.assertTrue(archive.is_file())
            self.assertEqual((delivery / "mgkfb-bk7258-3.0.0-dev-all-app.bin").read_bytes(), flash_bytes)
            self.assertEqual((delivery / "mgkfb-bk7258-3.0.0-dev-ota.bin").read_bytes(), ota_bytes)
            with zipfile.ZipFile(archive) as zipped:
                manifest = json.loads(zipped.read("MANIFEST.json"))
                self.assertEqual(manifest["board_schema_version"], 2)
                self.assertEqual(manifest["board_id"], "mgkfb-bk7258")
                self.assertEqual(manifest["project_version"], "3.0.0-dev")
                self.assertEqual(manifest["build_sig"], expected_sig)
                self.assertEqual(manifest["migration_baseline"], {"version": "2.1.6", "build_number": 71})
                self.assertEqual(manifest["ota"]["board_model"], "mgkfb-bk7258")
                self.assertIn("generated/xiaotai_sdk_managed.h", zipped.namelist())
                self.assertIn("symbols/bk7258_ap.elf", zipped.namelist())
                self.assertIn("symbols/bk7258_cp.elf", zipped.namelist())


if __name__ == "__main__":
    unittest.main()
