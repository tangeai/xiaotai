from contextlib import redirect_stderr, redirect_stdout
import io
import json
import re
import os
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest import mock
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools"))

from build import build_environment
import build
import build_3_0 as shared
from firmware.firmware_version import FirmwareVersion, read_board_version, reserve_esp_build


SEMVER = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")


class FirmwareVersionTests(unittest.TestCase):
    def test_native_cmake_embeds_counter_and_reconfigures_when_counter_changes(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            counter = project / 'BUILD_NUMBER'
            counter.write_text('7\n')
            helper = REPO_ROOT/'platforms/esp-idf/cmake/xiaotai_build_version.cmake'
            (project/'CMakeLists.txt').write_text(
                'cmake_minimum_required(VERSION 3.16)\nproject(identity NONE)\n'
                'set(PROJECT_VER "1.0.1")\n'
                f'include("{helper}")\n'
                'file(WRITE "${CMAKE_BINARY_DIR}/identity.txt" "${PROJECT_VER}")\n')
            subprocess.run(['cmake', '-G', 'Ninja', '-S', str(project), '-B', str(project/'build')],
                           check=True, capture_output=True)
            self.assertEqual((project/'build/identity.txt').read_text(), '1.0.1+build.7')
            self.assertEqual(counter.read_text(), '7\n')
            # Some CI filesystems round mtimes; make the dependency change
            # unambiguous without waiting for a wall-clock tick.
            os.utime(project/'build/build.ninja', (1, 1))
            counter.write_text('8\n')
            subprocess.run(['cmake', '--build', str(project/'build')],
                           check=True, capture_output=True)
            self.assertEqual((project/'build/identity.txt').read_text(), '1.0.1+build.8')

    def test_concurrent_build_cannot_change_reserved_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            (project/'BUILD_NUMBER').write_text('2\n')
            with reserve_esp_build(project, '1.0.1') as version:
                self.assertEqual(version, '1.0.1+build.3')
                with self.assertRaisesRegex(ValueError, 'another build'):
                    with reserve_esp_build(project, '1.0.1'):
                        self.fail('concurrent build entered')
                self.assertEqual((project/'BUILD_NUMBER').read_text(), '3\n')

    def test_release_version_has_no_automatic_build_suffix(self) -> None:
        self.assertEqual(str(FirmwareVersion.parse("1.2.3")), "1.2.3")
        with self.assertRaises(ValueError):
            FirmwareVersion.parse("1.2.3+build.9")
        with self.assertRaises(ValueError):
            FirmwareVersion.parse("1.2.4-rc.1")

    def test_all_board_firmware_versions_use_user_selected_semver(self) -> None:
        projects = (
            "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/CMakeLists.txt",
        )
        for relative in projects:
            text = (REPO_ROOT / relative).read_text()
            match = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)', text)
            self.assertIsNotNone(match, relative)
            self.assertRegex(match.group(1), rf"^{SEMVER.pattern}$", relative)

        repo_version = (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()
        self.assertEqual(str(read_board_version(REPO_ROOT, "waveshare-esp32p4-touch-lcd-43c-v10")),
                         repo_version)

        from firmware.firmware_version import BK7258_BASELINES
        self.assertEqual(BK7258_BASELINES["lckfb-bk7258"], ("2.1.6", 127))
        self.assertEqual(BK7258_BASELINES["mgkfb-bk7258"], ("2.1.6", 71))

    def test_boards_select_the_expected_product_version(self):
        repo_version = (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()
        for board in build.load_boards(REPO_ROOT):
            if not board.released:
                continue  # Bring-up boards have no product version yet.
            with self.subTest(board=board.id):
                expected = repo_version if board.data.get("schema_version") == 2 else "2.1.6"
                self.assertEqual(str(read_board_version(REPO_ROOT, board.id)), expected)

    def test_v2_beken_board_uses_root_version_distinct_from_migration_baseline(self) -> None:
        from firmware.firmware_version import BK7258_BASELINES
        repo_version = (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()
        for board_id, baseline in (("lckfb-bk7258", ("2.1.6", 127)), ("mgkfb-bk7258", ("2.1.6", 71))):
            with self.subTest(board=board_id):
                self.assertEqual(str(read_board_version(REPO_ROOT, board_id)), repo_version)
                self.assertNotEqual(str(read_board_version(REPO_ROOT, board_id)),
                                    BK7258_BASELINES[board_id][0])
                self.assertEqual(BK7258_BASELINES[board_id], baseline)

    def test_v2_board_ignores_stale_legacy_version_md_in_workspace(self) -> None:
        for vendor, board_id in (("lckfb", "lckfb-bk7258"), ("mgkfb", "mgkfb-bk7258")):
            with self.subTest(board=board_id), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                (root / "VERSION").write_text("3.0.0-dev\n", encoding="utf-8")
                manifest = root / f"boards/{vendor}/bk7258/board.json"
                manifest.parent.mkdir(parents=True)
                manifest.write_text(
                    f'{{"schema_version": 2, "id": "{board_id}", "project_dir": "firmware/beken/app"}}\n',
                    encoding="utf-8",
                )
                stale_legacy = root / f"firmware/beken/bk7258/{board_id}-xiaotai/VERSION.md"
                stale_legacy.parent.mkdir(parents=True)
                stale_legacy.write_text("`2.1.6`\n", encoding="utf-8")
                self.assertEqual(str(read_board_version(root, board_id)), "3.0.0-dev")

    def dispatch(self, *, release=False, dry_run=False, return_code=0):
        args = SimpleNamespace(list_boards=False, validate=False, all=False,
                               board="lckfb-esp32s3", variant=None,
                               release=release, dry_run=dry_run, keep_going=False)
        board = SimpleNamespace(id=args.board, data={"platform": "esp-idf"},
                                default_variant=lambda: "default")
        events = []
        def command(*unused):
            events.append("validate-selection")
            return ["idf.py", "build"], REPO_ROOT
        def read(*unused):
            events.append("read")
            return FirmwareVersion.parse("1.0.0")
        def compile(*unused, **kwargs):
            events.append("compile")
            return SimpleNamespace(returncode=return_code)
        with mock.patch.object(build, "parse_args", return_value=args), \
             mock.patch.object(build, "load_boards", return_value=[board]), \
             mock.patch.object(build, "find_board", return_value=board), \
             mock.patch.object(build, "print_build", side_effect=command), \
             mock.patch.object(build, "read_board_version", side_effect=read), \
             mock.patch.object(build, "prepare_dependency_lock"), \
             mock.patch.object(build, "normalize_dependency_lock", return_value=False), \
             mock.patch.object(build.subprocess, "run", side_effect=compile), \
             mock.patch("builtins.print"):
            result = build.main()
        return result, events

    def test_dispatches_native_build_through_pinned_idf(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            sdk = home / "esp/esp-idf-v6.1.1"
            (sdk / "tools").mkdir(parents=True)
            (sdk / "export.sh").write_text('export IDF_PATH="$HOME/esp/esp-idf-v6.1.1"\n')
            driver = sdk / "tools/idf.py"
            driver.write_text('#!/bin/sh\nprintf "%s\\n" "$@" > selected-arguments\n')
            driver.chmod(0o755)
            args = SimpleNamespace(list_boards=False, validate=False, all=False,
                                   board="m5stack-cores3-lite", variant=None,
                                   release=False, dry_run=False, keep_going=False)
            board = SimpleNamespace(id=args.board, data={"platform": "esp-idf"},
                                    default_variant=lambda: "ili9342c")
            cmd = ["idf.py", "-DXIAOTAI_BOARD_VARIANT=ili9342c", "build"]
            with mock.patch.dict(os.environ, {"HOME": str(home), "IDF_PATH": "/stale"}), \
                 mock.patch.object(build, "parse_args", return_value=args), \
                 mock.patch.object(build, "load_boards", return_value=[board]), \
                 mock.patch.object(build, "find_board", return_value=board), \
                 mock.patch.object(build, "print_build", return_value=(cmd, home)):
                self.assertEqual(build.main(), 0)
            self.assertEqual((home / "selected-arguments").read_text().splitlines(), cmd[1:])

    def test_dispatches_generic_esp_shared_app_via_build_3_0(self):
        with tempfile.TemporaryDirectory() as temporary:
            out_dir = Path(temporary) / "out"
            updater = Path(temporary) / "c6-updater.img"
            updater.write_bytes(b"UPDATER")
            board = next(b for b in build.load_boards(REPO_ROOT)
                         if b.id == "waveshare-esp32p4-touch-lcd-43c-v10")
            args = SimpleNamespace(
                list_boards=False, validate=False, all=False,
                board=board.id, variant=None, product=None,
                out=out_dir, factory_updater=updater,
                release=False, dry_run=False, keep_going=False,
            )
            seen = {}

            def fake_run(cmd, cwd=None, check=False, env=None):
                seen["cmd"] = cmd
                seen["cwd"] = cwd
                return SimpleNamespace(returncode=0)

            with mock.patch.dict(os.environ, {"IDF_PATH": "/opt/esp-idf"}), \
                 mock.patch.object(build, "parse_args", return_value=args), \
                 mock.patch.object(build.subprocess, "run", side_effect=fake_run), \
                 mock.patch("builtins.print"):
                self.assertEqual(build.main(), 0)
            self.assertEqual(seen["cwd"], REPO_ROOT)
            self.assertEqual(seen["cmd"][0], sys.executable)
            self.assertEqual(seen["cmd"][1], "tools/build_3_0.py")
            self.assertIn("--out", seen["cmd"])
            self.assertIn(str(out_dir.resolve()), seen["cmd"])
            self.assertIn("--factory-updater", seen["cmd"])
            self.assertIn(str(updater.resolve()), seen["cmd"])

    def test_release_build_rejects_factory_updater_coprocessor_without_updater_image(self):
        board = next(b for b in build.load_boards(REPO_ROOT)
                     if b.id == "waveshare-esp32p4-touch-lcd-43c-v10")
        args = SimpleNamespace(
            list_boards=False, validate=False, all=False,
            board=board.id, variant=None, product=None,
            out=None, factory_updater=None,
            release=True, dry_run=False, keep_going=False,
        )
        with mock.patch.object(build, "parse_args", return_value=args), \
             mock.patch.object(build.subprocess, "run") as run_mock, \
             mock.patch("sys.stderr"):
            self.assertEqual(build.main(), 2)
        run_mock.assert_not_called()

    def test_release_build_passes_release_flag_with_factory_updater_image(self):
        with tempfile.TemporaryDirectory() as temporary:
            updater = Path(temporary) / "c6-updater.img"
            updater.write_bytes(b"UPDATER")
            tirtc_dir = Path(temporary) / "tirtc-p4"
            (tirtc_dir / "lib").mkdir(parents=True)
            (tirtc_dir / "include/tirtc").mkdir(parents=True)
            (tirtc_dir / "lib/libTiRTC.a").write_bytes(b"!<arch>\n")
            (tirtc_dir / "include/tirtc/tiRTC.h").write_text("/* stub */\n", encoding="ascii")
            (tirtc_dir / "include/tirtc/basedef.h").write_text("/* stub */\n", encoding="ascii")
            board = next(b for b in build.load_boards(REPO_ROOT)
                         if b.id == "waveshare-esp32p4-touch-lcd-43c-v10")
            args = SimpleNamespace(
                list_boards=False, validate=False, all=False,
                board=board.id, variant=None, product=None,
                out=None, factory_updater=updater, tirtc_dir=str(tirtc_dir),
                release=True, dry_run=False, keep_going=False,
            )
            seen = {}

            def fake_run(cmd, cwd=None, check=False, env=None):
                seen["cmd"] = cmd
                seen["env"] = env
                return SimpleNamespace(returncode=0)

            with mock.patch.dict(os.environ, {"IDF_PATH": "/opt/esp-idf"}), \
                 mock.patch.object(build, "parse_args", return_value=args), \
                 mock.patch.object(build.subprocess, "run", side_effect=fake_run), \
                 mock.patch("builtins.print"):
                self.assertEqual(build.main(), 0)
            self.assertIn("--release", seen["cmd"])
            self.assertIn("--factory-updater", seen["cmd"])
            self.assertIn("--tirtc-dir", seen["cmd"])
            self.assertEqual(seen["env"].get("XIAOTAI_BUILD_PROFILE"), "release")

    def test_dispatches_generic_esp_activates_idf_venv_python_when_idf_path_unset(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            sdk = home / "esp/esp-idf-v6.1.1"
            venv_bin = home / "idf-venv/bin"
            sdk.mkdir(parents=True)
            venv_bin.mkdir(parents=True)
            (sdk / "export.sh").write_text(
                'export IDF_PATH="$HOME/esp/esp-idf-v6.1.1"\n'
                'export PATH="$HOME/idf-venv/bin:$PATH"\n',
                encoding="utf-8",
            )
            fake_python = venv_bin / "python3"
            fake_python.write_text(
                '#!/bin/sh\n'
                'printf "IDF_PATH=%s\\n" "$IDF_PATH" > "$HOME/venv-invocation.txt"\n'
                'printf "%s\\n" "$@" >> "$HOME/venv-invocation.txt"\n',
                encoding="utf-8",
            )
            fake_python.chmod(0o755)
            board = next(b for b in build.load_boards(REPO_ROOT)
                         if b.id == "waveshare-esp32p4-touch-lcd-43c-v10")
            args = SimpleNamespace(
                list_boards=False, validate=False, all=False,
                board=board.id, variant=None, product=None,
                out=None, factory_updater=None,
                release=False, dry_run=False, keep_going=False,
            )
            cmd = [sys.executable, "tools/build_3_0.py", "--board", "b.json", "--product", "p.json"]
            clean_env = {k: v for k, v in os.environ.items() if k != "IDF_PATH"}
            clean_env["HOME"] = str(home)
            with mock.patch.dict(os.environ, clean_env, clear=True), \
                 mock.patch.object(build, "parse_args", return_value=args), \
                 mock.patch.object(build, "print_build", return_value=(cmd, home)), \
                 mock.patch("builtins.print"):
                self.assertEqual(build.main(), 0)
            recorded = (home / "venv-invocation.txt").read_text(encoding="utf-8").splitlines()
            self.assertEqual(
                recorded,
                [f"IDF_PATH={sdk}", "tools/build_3_0.py", "--board", "b.json", "--product", "p.json"],
            )

    def test_every_real_build_reads_version_without_changing_it(self) -> None:
        for release in (False, True):
            with self.subTest(release=release):
                self.assertEqual(self.dispatch(release=release),
                                 (0, ["validate-selection", "read", "compile"]))

    def test_dry_run_does_not_change_version(self) -> None:
        self.assertEqual(self.dispatch(dry_run=True), (0, ["validate-selection"]))

    def test_failed_build_does_not_change_version(self) -> None:
        self.assertEqual(self.dispatch(return_code=1),
                         (1, ["validate-selection", "read", "compile"]))

    def test_release_build_exports_release_profile(self) -> None:
        self.assertEqual(
            build_environment(True, {"KEEP": "yes"}),
            {"KEEP": "yes", "XIAOTAI_BUILD_PROFILE": "release"},
        )
        self.assertEqual(
            build_environment(False, {
                "KEEP": "yes", "XIAOTAI_BUILD_PROFILE": "release"
            }),
            {"KEEP": "yes"},
        )

    def test_read_board_version_does_not_edit_project_or_profile(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            project = root / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"
            profile = root / "platforms/esp-idf/components/starter_runtime/src"
            project.mkdir(parents=True)
            profile.mkdir(parents=True)
            (project / "CMakeLists.txt").write_text(
                'set(PROJECT_VER "1.0.0")\n', encoding="utf-8"
            )
            profile_file = profile / "starter_runtime.c"
            profile_file.write_text(
                '"board_model":"waveshare-esp32p4-touch-lcd-43c-v10"},'
                '"firmware_version":"1.0.0"\n'
                '"board_model":"lckfb-esp32s3"},'
                '"firmware_version":"1.0.0"\n',
                encoding="utf-8",
            )

            self.assertEqual(
                str(read_board_version(root, "lckfb-esp32s3")),
                "1.0.0",
            )
            updated = profile_file.read_text(encoding="utf-8")
            self.assertIn(
                '"board_model":"waveshare-esp32p4-touch-lcd-43c-v10"},'
                '"firmware_version":"1.0.0"', updated
            )
            self.assertIn(
                '"board_model":"lckfb-esp32s3"},'
                '"firmware_version":"1.0.0"', updated
            )

    def test_dispatch_allocates_build_identity_even_after_failed_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            counter = project / "BUILD_NUMBER"
            counter.write_text("0\n")
            (project / "CMakeLists.txt").write_text('set(PROJECT_VER "1.0.1")\n')
            args = SimpleNamespace(list_boards=False, validate=False, all=False,
                board="lckfb-esp32s3", variant=None, release=True,
                dry_run=False, keep_going=False)
            board = SimpleNamespace(id=args.board, data={"platform": "esp-idf"},
                                    default_variant=lambda: "default")
            seen = []
            def compile(*unused, **kwargs):
                seen.append(counter.read_text().strip())
                return SimpleNamespace(returncode=1 if len(seen) == 1 else 0)
            with mock.patch.object(build, "parse_args", return_value=args), \
                 mock.patch.object(build, "load_boards", return_value=[board]), \
                 mock.patch.object(build, "find_board", return_value=board), \
                 mock.patch.object(build, "print_build", return_value=(["idf.py", "build"], project)), \
                 mock.patch.object(build, "read_board_version", return_value=FirmwareVersion.parse("1.0.1")), \
                 mock.patch.object(build, "normalize_dependency_lock", return_value=False), \
                 mock.patch.object(build.subprocess, "run", side_effect=compile):
                self.assertEqual(build.main(), 1)
                self.assertEqual(build.main(), 0)
                args.dry_run = True
                args.release = False
                self.assertEqual(build.main(), 0)
            self.assertEqual(seen, ["1", "2"])
            self.assertEqual(counter.read_text(), "2\n")
            self.assertIn('"1.0.1"', (project / "CMakeLists.txt").read_text())


class ValidationReceiptTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve() / "repo"
        self.out = self.root.parent / "build \u5f20"
        self.board = self.root / "boards/vendor/test/board.json"
        self.product = self.root / "products/companion/product.json"
        self.board.parent.mkdir(parents=True)
        self.product.parent.mkdir(parents=True)
        self.board.write_text(json.dumps(dict(id="test", platform="esp-idf", schema_version=2,
            target="esp32c3", project_dir="firmware/esp-idf/app",
            variants=[dict(name="default", default=True)])), encoding="utf-8")
        self.product.write_text('{"id":"companion"}', encoding="utf-8")
        (self.root / "VERSION").write_bytes(b"3.0.1\n")
        self.git("init", "-q")
        self.git("add", ".")
        self.git("commit", "-qm", "fixture")
        self.receipt = self.out / "build/xiaotai_build_receipt.json"

    def git(self, *args):
        return subprocess.check_output(["git", "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                                        *args], cwd=self.root, encoding="utf-8").strip()

    def stage(self, board, product, out, sdk, **kwargs):
        project = out / "project"
        (project / "generated").mkdir(parents=True)
        for name in ("generated/xiaotai_product_config.h", "generated/xiaotai_3_0.cmake",
                     "generated/xiaotai_board_gen.c", "partitions.csv"):
            (project / name).write_bytes(b"fixture")
        return "esp32c3", project

    def compile(self, target, project, out, sdk):
        dest = out / "build"
        (dest / "partition_table").mkdir(parents=True)
        for name in ("xiaotai_app.bin", "xiaotai_app.elf", "flasher_args.json",
                     "partition_table/partition-table.bin"):
            (dest / name).write_bytes(b"fixture")
        (project / "sdkconfig").write_bytes(b"fixture")
        (dest / "project_description.json").write_text(json.dumps({
            "project_path": str(project), "build_dir": str(dest), "git_revision": "v6.1.1",
            "project_name": "xiaotai_app", "project_version": "3.0.1", "target": target,
            "app_bin": "xiaotai_app.bin", "app_elf": "xiaotai_app.elf"}), encoding="utf-8")
        return 0

    def run_build(self, *options, compiler=None, staging=None):
        argv = ["build_3_0.py", "--board", str(self.board), "--product", str(self.product),
                "--out", str(self.out), *options]
        with mock.patch.object(shared.gen, "ROOT", self.root), mock.patch.object(sys, "argv", argv), \
             mock.patch.object(shared, "idf_script"), mock.patch.object(shared, "stage", staging or self.stage), \
             mock.patch.object(shared.tirtc_policy, "resolve_tirtc_dir", return_value=(None, None, None)), \
             mock.patch.object(shared, "compile_project", compiler or self.compile):
            return shared.main()

    def test_complete_clean_build_records_source_and_artifacts(self):
        self.assertEqual(self.run_build(), 0)
        receipt = json.loads(self.receipt.read_text(encoding="utf-8"))
        self.assertEqual(receipt["source_commit"], self.git("rev-parse", "HEAD"))
        self.assertIs(receipt["dirty"], False)
        self.assertEqual(receipt["variant"], "default")
        self.assertEqual(receipt["sdk_version"], "v6.1.1")
        self.assertEqual(receipt["chip"], "esp32c3")
        self.assertEqual(receipt["product"], "companion")
        self.assertEqual(receipt["firmware_version"], "3.0.1")
        self.assertIn("build/xiaotai_app.elf", receipt["files"])
        self.assertIn("project/generated/xiaotai_product_config.h", receipt["files"])
        self.assertNotIn(str(self.root), str(receipt))

    def test_failed_compile_never_leaves_receipt(self):
        self.assertEqual(self.run_build(compiler=lambda *args: 17), 17)
        self.assertFalse(self.receipt.exists())

    def test_modified_stage_and_incomplete_build_are_not_certified(self):
        def corrupt(*args):
            self.compile(*args)
            path = self.out / filename
            if filename.startswith("project/"):
                path.write_bytes(b"changed")
            else:
                path.unlink()
            return 0

        for filename in ("project/partitions.csv", "build/xiaotai_app.elf"):
            self.out = self.root.parent / Path(filename).name
            with self.subTest(filename=filename), self.assertRaises(SystemExit):
                self.run_build(compiler=corrupt)
            self.assertFalse((self.out / "build/xiaotai_build_receipt.json").exists())

    def test_ambiguous_variant_is_refused_before_staging(self):
        board = json.loads(self.board.read_text(encoding="utf-8"))
        board["variants"].append(dict(name="other", default=False))
        self.board.write_text(json.dumps(board), encoding="utf-8")
        self.git("commit", "-qam", "second variant")
        with self.assertRaises(SystemExit):
            self.run_build()
        self.assertFalse(self.out.exists())

    def test_checkout_change_during_build_is_not_certified(self):
        def changed(*args):
            self.compile(*args)
            self.git("commit", "--allow-empty", "-qm", "new head")
            return 0
        log = io.StringIO()
        with self.assertRaises(SystemExit), redirect_stderr(log):
            self.run_build(compiler=changed)
        self.assertIn("HEAD changed", log.getvalue())
        self.assertFalse(self.receipt.exists())

    def test_dirty_before_or_after_is_not_labeled_clean(self):
        marker = self.root / "local-change"
        marker.touch()

        def clean_during(*args):
            marker.unlink()
            return self.compile(*args)

        def dirty_during(*args):
            marker.touch()
            return self.compile(*args)

        for compile_fn in (clean_during, dirty_during):
            self.out = self.root.parent / compile_fn.__name__
            self.assertEqual(self.run_build(compiler=compile_fn), 0)
            receipt = self.out / "build/xiaotai_build_receipt.json"
            self.assertIs(json.loads(receipt.read_bytes())["dirty"], True)

    def test_generate_only_and_dry_run_do_not_publish(self):
        self.assertEqual(self.run_build("--generate-only"), 0)
        self.assertFalse(self.receipt.exists())
        with mock.patch.object(sys, "argv", ["build.py", "--board", "xmini-c3-v3", "--dry-run",
                                           "--tirtc-dir=", "--out", str(self.out)]), \
             mock.patch.dict(os.environ, XIAOTAI_BUILD_PROFILE="dev"):
            self.assertEqual(build.main(), 0)
        self.assertFalse(self.receipt.exists())

    def test_stale_receipt_retired_even_on_early_failure(self):
        for options in ([], ["--generate-only"]):
            self.receipt.parent.mkdir(parents=True, exist_ok=True)
            self.receipt.write_bytes(b"previous")
            staging = mock.Mock(side_effect=shared.gen.ConfigError("nonempty directory"))
            with self.subTest(options=options), self.assertRaises(SystemExit):
                self.run_build(*options, staging=staging)
            self.assertFalse(self.receipt.exists())

    def test_receipt_is_complete_before_atomic_replace(self):
        seen = []

        def fail_publish(src, dest):
            self.assertEqual(Path(dest), self.receipt)
            self.assertFalse(self.receipt.exists())
            self.assertEqual(Path(src).parent, self.receipt.parent)
            seen.append(json.loads(Path(src).read_bytes())["source_commit"])
            raise OSError("publish failure")

        with mock.patch.object(shared.os, "replace", side_effect=fail_publish), self.assertRaises(SystemExit):
            self.run_build()
        self.assertEqual(seen, [self.git("rev-parse", "HEAD")])
        self.assertFalse(self.receipt.exists())


class OtaStagingTests(unittest.TestCase):
    S3 = REPO_ROOT / "boards/lckfb/szpi-esp32s3/board.json"
    P4 = REPO_ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
    ORIGIN = "https://device.example.test:8443"
    OPTIONS = ("--cloud-ota", "--ota-validation", "3.0.12", "42")

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def generate(self, *flags, board=S3, origin=ORIGIN, profile="dev", out=None, reject=None):
        out = out or self.work / "out"
        args = ["build_3_0.py", "--board", str(board), "--product", str(REPO_ROOT / shared.gen.COMPANION),
                "--out", str(out), "--generate-only", "--tirtc-dir", "", *flags]
        env = {"XIAOTAI_OTA_DEVICE_ORIGIN": origin, "XIAOTAI_BUILD_PROFILE": profile}
        log = io.StringIO()
        with mock.patch.object(sys, "argv", args), mock.patch.dict(os.environ, env), \
             redirect_stderr(log), redirect_stdout(log):
            if reject:
                with self.assertRaises(SystemExit) as caught:
                    shared.main()
                self.assertEqual(caught.exception.code, 2)
                self.assertIn(reject, log.getvalue())
                self.assertFalse(out.exists())
            else:
                self.assertEqual(shared.main(), 0)
        if origin:
            self.assertNotIn(origin, log.getvalue())
        return out / "project/generated"

    def test_default_off_and_isolated_identity_on_both_panels(self):
        version = (REPO_ROOT / "VERSION").read_bytes()
        default = self.generate()
        original = shared.gen.render(REPO_ROOT, self.S3, REPO_ROOT / shared.gen.COMPANION)
        for name, data in original.items():
            self.assertEqual((default / name).read_bytes(), data)
        for board, model in ((self.S3, "lckfb-esp32s3"), (self.P4, "waveshare-esp32p4-touch-lcd-43c-v10")):
            staged = self.generate(*self.OPTIONS, board=board, out=self.work / board.parent.name)
            cmake = (staged / shared.gen.CMAKE_NAME).read_text(encoding="utf-8")
            header = (staged / shared.gen.HEADER_NAME).read_text(encoding="utf-8")
            self.assertIn("set(XIAOTAI_CLOUD_OTA ON)", cmake)
            self.assertIn(f'set(XIAOTAI_OTA_DEVICE_ORIGIN "{self.ORIGIN}")', cmake)
            self.assertIn('set(XIAOTAI_FIRMWARE_VERSION "3.0.12")', cmake)
            self.assertIn("set(XIAOTAI_FIRMWARE_BUILD 42)", cmake)
            self.assertIn(f'"{model}"', cmake)
            self.assertRegex(header, r'XIAOTAI_FIRMWARE_VERSION\s+"3\.0\.12"')
            self.assertRegex(header, r'XIAOTAI_FIRMWARE_BUILD\s+42u\b')
        self.assertEqual(version, (REPO_ROOT / "VERSION").read_bytes())

    def test_reject_invalid_origins_before_staging(self):
        for value in ("", "http://device.test", "https://", "https://host:0", "https://host:65536",
                      "https://host:0443", "https://user@host", "https://host/", "https://host?x",
                      "https://host#x", "https://host..test", "https://host\n", "https://-host",
                      "https://host;extra", "https://" + "a" * 64, "https://" + ("a" * 62 + ".") * 3 + "b" * 61):
            with self.subTest(origin=value):
                self.generate(*self.OPTIONS, origin=value, reject="XIAOTAI_OTA_DEVICE_ORIGIN")

    def test_validation_requires_external_output_and_preserves_uint32_build(self):
        for out in (None, REPO_ROOT):
            with self.subTest(out=out), self.assertRaisesRegex(shared.gen.ConfigError, "--out"):
                shared.stage(self.S3, REPO_ROOT / shared.gen.COMPANION, out, None, cloud_ota=True)
        staged = self.generate("--cloud-ota", "--ota-validation", "3.0.99999", "4294967295")
        self.assertIn("set(XIAOTAI_FIRMWARE_BUILD 4294967295)",
                      (staged / shared.gen.CMAKE_NAME).read_text(encoding="utf-8"))

    def test_validation_identity_is_explicit_and_never_a_release(self):
        self.generate(*self.OPTIONS, "--release", reject="--release")
        self.generate(*self.OPTIONS, profile="release", reject="--release")
        self.generate(*self.OPTIONS[1:], reject="--cloud-ota")
        with mock.patch.object(shared.gen, "firmware_version", return_value=("3.0.0-dev", 0)):
            self.generate("--cloud-ota", reject="3.0.x")
        for version, number in (("3.0.01", "1"), ("3.0.1-rc.2", "2"), ("3.0.100000", "1"),
                                ("3.1.0", "1"), ("3.0.1", "0"), ("3.0.1", "01"),
                                ("3.0.1", "4294967296"), ("3.0.1", "+1")):
            with self.subTest(version=version, number=number):
                self.generate("--cloud-ota", "--ota-validation", version, number, reject="3.0.x")
        with mock.patch.object(shared.gen, "firmware_version", return_value=("3.0.2", 1000)):
            staged = self.generate("--cloud-ota")
            text = (staged / shared.gen.CMAKE_NAME).read_text(encoding="utf-8")
            self.assertIn('set(XIAOTAI_FIRMWARE_VERSION "3.0.2")', text)
            self.assertIn("set(XIAOTAI_FIRMWARE_BUILD 1000)", text)

    def test_only_approved_dual_slot_touch_boards(self):
        other = REPO_ROOT / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json"
        self.generate(*self.OPTIONS, board=other, reject="--cloud-ota")
        for field in ("touch", "layout", "id"):
            board, product = shared.gen.validate(REPO_ROOT, self.S3, REPO_ROOT / shared.gen.COMPANION)
            if field == "touch":
                board["capabilities"].remove("touch")
            elif field == "layout":
                del board["wiring"]["s3"]["partition_layout"]
            else:
                board["id"] += "-other"
            with self.subTest(field=field), mock.patch.object(shared.gen, "validate", return_value=(board, product)):
                self.generate(*self.OPTIONS, reject="--cloud-ota")


if __name__ == "__main__":
    unittest.main()
