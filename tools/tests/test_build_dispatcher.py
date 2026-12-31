from importlib.util import find_spec
import json
import os
from pathlib import Path, PurePosixPath
import sys
import tempfile
import types
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import build  # noqa: E402
from build import contract_errors, normalize_dependency_lock, prepare_dependency_lock  # noqa: E402


class BuildDispatcherTest(unittest.TestCase):
    def test_prepares_portable_local_paths_for_component_manager(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / "firmware" / "board"
            project.mkdir(parents=True)
            lock = project / "dependencies.lock"
            lock.write_bytes(b"source:\n  type: local\n  path: $PWD/components/codec\n")

            self.assertTrue(prepare_dependency_lock(project))
            raw = lock.read_bytes()
            self.assertNotIn(b"\r", raw)
            self.assertIn(
                f"path: {project.resolve().as_posix()}/components/codec\n",
                raw.decode("utf-8"),
            )

    def test_normalizes_project_local_component_paths(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / "firmware" / "board"
            project.mkdir(parents=True)
            resolved = project.resolve()
            cases = [
                ("posix", f"{resolved.as_posix()}/components/codec"),
                ("native_mixed", f"{resolved}/components/codec"),
            ]
            if os.sep == "\\":
                cases.append(("native_backslash", f"{resolved}\\components\\codec"))
            for label, written in cases:
                with self.subTest(label=label):
                    lock = project / "dependencies.lock"
                    lock.write_bytes(
                        f"source:\n  type: local\n  path: {written}\n".encode("utf-8")
                    )
                    self.assertTrue(normalize_dependency_lock(project))
                    raw = lock.read_bytes()
                    self.assertNotIn(b"\r", raw)
                    self.assertEqual(
                        raw,
                        b"source:\n  type: local\n  path: $PWD/components/codec\n",
                    )
                    self.assertFalse(normalize_dependency_lock(project))

    def test_does_not_rewrite_unrelated_absolute_paths(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / "project"
            project.mkdir()
            lock = project / "dependencies.lock"
            lock.write_text("source:\n  path: /opt/vendor/component\n", encoding="utf-8")

            self.assertFalse(normalize_dependency_lock(project))
            self.assertIn("/opt/vendor/component", lock.read_text(encoding="utf-8"))

    def test_contract_errors_normalizes_single_backslash_linux_project_dir(self) -> None:
        linux_board = ROOT / "boards/luckfox/pico-ultra-w/board.json"
        data = json.loads(linux_board.read_text(encoding="utf-8"))
        data["project_dir"] = "firmware\\linux\\app"
        seen: list[str] = []

        class RecordingValidator:
            def __init__(self, schema):
                self.schema = schema

            def iter_errors(self, instance):
                seen.append(instance["project_dir"])
                return []

        fake_jsonschema = types.SimpleNamespace(Draft202012Validator=RecordingValidator)
        with tempfile.TemporaryDirectory() as temp:
            manifest = Path(temp) / "board.json"
            manifest.write_text(json.dumps(data), encoding="utf-8")
            with mock.patch.dict(sys.modules, {"jsonschema": fake_jsonschema}), \
                    mock.patch.object(build, "Path", PurePosixPath):
                errors = contract_errors(ROOT, manifest)
            self.assertEqual(errors, [])
            self.assertEqual(seen, ["firmware/linux/app"])

    @unittest.skipUnless(find_spec("jsonschema"), "strict contract tests require jsonschema >= 4.10")
    def test_contract_errors_accepts_single_backslash_linux_project_dir_with_schema(self) -> None:
        linux_board = ROOT / "boards/luckfox/pico-ultra-w/board.json"
        data = json.loads(linux_board.read_text(encoding="utf-8"))
        data["project_dir"] = "firmware\\linux\\app"
        with tempfile.TemporaryDirectory() as temp:
            manifest = Path(temp) / "board.json"
            manifest.write_text(json.dumps(data), encoding="utf-8")
            self.assertEqual(contract_errors(ROOT, manifest), [])
            with mock.patch.object(build, "Path", PurePosixPath):
                self.assertEqual(contract_errors(ROOT, manifest), [])


if __name__ == "__main__":
    unittest.main()
