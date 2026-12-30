"""Cross-platform checks for the XAP1 package verifier."""
from hashlib import sha256
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from script_app import build, verify


class ScriptAppVerifyTest(unittest.TestCase):
    def test_accepts_instruction_count_boundaries(self):
        for count in (1, 192):
            with self.subTest(count=count):
                data = build({"id": "blocks", "scene": [["set", "r0", 1]] * count})
                verify(data, sha256(data).hexdigest())

    def test_rejects_malformed_packages_even_with_matching_digest(self):
        data = build({"id": "blocks", "scene": [["set", "r0", 1]]})
        cases = {
            "short header": data[:11],
            "wrong magic": b"XAP2" + data[4:],
            "invalid ID": b"XAP1Block1" + data[10:],
            "zero count": struct.pack("<4s6sH", b"XAP1", b"blocks", 0),
            "count above limit": struct.pack("<4s6sH", b"XAP1", b"blocks", 193) + data[12:] * 192,
            "trailing byte": data + b"\x00",
            "truncated instruction": data[:-1],
        }
        for case, package in cases.items():
            with self.subTest(case=case), self.assertRaises(ValueError):
                verify(package, sha256(package).hexdigest())


if __name__ == "__main__":
    unittest.main()
