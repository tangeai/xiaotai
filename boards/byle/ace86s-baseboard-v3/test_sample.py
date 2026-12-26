# SPDX-License-Identifier: MIT
"""Exercise the ACE86S draft without installing a build manifest."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SAMPLE = HERE / "board.sample.json"


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def build(*args):
    return subprocess.run([sys.executable, "tools/build.py", *args], cwd=ROOT, capture_output=True)


class Ace86sSample(unittest.TestCase):
    def test_identity_and_sources(self):
        board = read(SAMPLE)
        self.assertEqual(HERE, ROOT / "boards" / board["vendor"] / board["id"])
        self.assertEqual(board["status"], "bring-up")
        self.assertEqual(board["keys"], [{"name": "boot", "role": "system", "software_readable": True, "as": "main"}])
        for part in ("display", "touch", "camera"):
            self.assertEqual(board["peripherals"][part]["presence"], "absent")

        draft = read(ROOT / "boards/schema/fixtures/ace86s-br28.json")
        for field in ("id", "model", "revision", "sdk", "sdk_managed", "tier", "resources"):
            self.assertEqual(board[field], draft[field], field)
        evidence = ROOT / board["evidence"]["hardware_ir"]
        self.assertEqual(evidence, HERE / "hardware-ir.json")
        ir = read(evidence)
        self.assertEqual(ir["board"]["id"], board["id"])
        pins = read(ROOT / "third_party/byle-sdk.pin")
        sources = {s["id"]: s["revision"] for s in ir["sources"]}
        self.assertEqual(sources, {"sdk": pins["commit"], "build31": pins["build31"]})
        self.assertEqual(board["sdk"]["version"], pins["commit"])
        for field in ("flash_bytes", "psram_bytes"):
            self.assertIsNone(board["resources"][field])
            self.assertIsNone(ir["memory"][field])

    def test_validate_only(self):
        board = read(SAMPLE)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / HERE.relative_to(ROOT) / "board.json"
            path.parent.mkdir(parents=True)
            path.write_bytes(SAMPLE.read_bytes())
            for source in (SAMPLE, path):
                result = build("--validate-only", str(source), "--json")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(json.loads(result.stdout), [])

            for pointer, value in (("/sdk_managed/buttons/pin", "PB2"), ("/target", "bk7258"),
                                   ("/sdk_managed/buttons/active_low", False), ("/platform", "esp-idf")):
                with self.subTest(pointer=pointer):
                    invalid = copy.deepcopy(board)
                    part = invalid
                    *parents, field = pointer[1:].split("/")
                    for parent in parents:
                        part = part[parent]
                    part[field] = value
                    path.write_text(json.dumps(invalid), encoding="utf-8")
                    result = build("--validate-only", str(path), "--json")
                    self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                    errors = json.loads(result.stdout)
                    expected = "/target" if pointer == "/platform" else pointer
                    self.assertIn(("SCHEMA", expected), [(e["code"], e["path"]) for e in errors])

    def test_not_registered(self):
        self.assertFalse((HERE / "board.json").exists())
        result = build("--list-boards")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(HERE.name.encode(), result.stdout)


if __name__ == "__main__":
    unittest.main()
