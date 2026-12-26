# SPDX-License-Identifier: MIT
"""Exercise the ACE86S draft without installing a build manifest."""
import copy
from importlib.metadata import version
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "boards/byle/ace86s-baseboard-v3"
SAMPLE = BOARD / "board.sample.json"


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def build(*args):
    return subprocess.run([sys.executable, "tools/build.py", *args], cwd=ROOT, capture_output=True)


class Ace86sSample(unittest.TestCase):
    def test_identity_and_sources(self):
        board = read(SAMPLE)
        self.assertEqual(BOARD, ROOT / "boards" / board["vendor"] / board["id"])
        self.assertEqual(board["status"], "bring-up")
        self.assertEqual(board["keys"], [{"name": "boot", "role": "system", "software_readable": True, "as": "main"}])
        for part in ("display", "touch", "camera"):
            self.assertEqual(board["peripherals"][part]["presence"], "absent")

        draft = read(ROOT / "boards/schema/fixtures/ace86s-br28.json")
        for field in ("id", "model", "revision", "sdk", "sdk_managed", "tier", "resources"):
            self.assertEqual(board[field], draft[field], field)
        evidence = ROOT / board["evidence"]["hardware_ir"]
        self.assertEqual(evidence, BOARD / "hardware-ir.json")
        ir = read(evidence)
        for field in ("id", "vendor", "model"):
            self.assertEqual(ir["board"][field], board[field], field)
        self.assertEqual(ir["board"]["hardware_revision"], board["revision"])
        self.assertEqual(ir["soc"]["target"], board["target"])
        chip = read(ROOT / "boards/schema/chips.json")["sdk_managed"][board["target"]]
        self.assertEqual(ir["soc"]["model"], chip["model"])
        self.assertEqual(board["platform"], chip["platform"])
        self.assertIn(board["sdk_managed"]["buttons"]["pin"], chip["documented_boot_pins"][board["id"]])
        pins = read(ROOT / "third_party/byle-sdk.pin")
        sources = {s["id"]: s for s in ir["sources"]}
        self.assertEqual(len(sources), len(ir["sources"]))
        self.assertEqual({k: s["revision"] for k, s in sources.items()},
                         {"sdk": pins["commit"], "build31": pins["build31"]})
        self.assertEqual(sources["sdk"]["location"], pins["repo"])
        self.assertEqual(board["sdk"]["version"], pins["commit"])
        for field in ("flash_bytes", "psram_bytes"):
            self.assertIsNone(board["resources"][field])
            self.assertIsNone(ir["memory"][field])
        print(f"{self.id()} verified {board['id']} / {chip['model']} / {board['target']}")

    def test_validate_only(self):
        schema_version = version("jsonschema")
        self.assertGreaterEqual(tuple(map(int, schema_version.split(".")[:2])), (4, 10))
        board = read(SAMPLE)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / BOARD.relative_to(ROOT) / "board.json"
            path.parent.mkdir(parents=True)
            path.write_bytes(SAMPLE.read_bytes())
            for source in (SAMPLE, path):
                result = build("--validate-only", str(source), "--json")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(json.loads(result.stdout), [])

            cases = (("/sdk_managed/buttons/pin", "PB2"), ("/target", "bk7258"),
                     ("/sdk_managed/buttons/active_low", False), ("/platform", "esp-idf"))
            for pointer, value in cases:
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

        print(f"{self.id()} jsonschema {schema_version}, both sample paths and {len(cases)} negative cases")

    def test_not_registered(self):
        self.assertFalse((BOARD / "board.json").exists())
        result = build("--list-boards")
        self.assertEqual(result.returncode, 0, result.stderr)
        ids = {line.split()[0] for line in result.stdout.splitlines() if line.strip()}
        self.assertTrue(ids)
        self.assertNotIn(BOARD.name.encode(), ids)
        print(f"{self.id()} checked {len(ids)} registered board IDs")


if __name__ == "__main__":
    unittest.main()
