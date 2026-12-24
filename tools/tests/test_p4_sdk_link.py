#!/usr/bin/env python3
"""Validate P4 prebuilt TiRTC archives (SHA-256, RISC-V ISA, newlib) and 43C v2 manifest."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402

PACKAGES = ROOT / "platforms/esp-idf/third_party/tirtc/esp32p4"
EXPECTED_ARCHIVES = (
    (
        "rev-lt3-idf6.1.1",
        False,
        "6e3f319e83681be976d3bbb626f3a394878b6161af3a99be8a54f2011059523d",
    ),
    (
        "rev-ge3-idf6.1.1",
        True,
        "a69998af384df2a8037c5b01ab46639ab47def42ca737007444bcfb393cbe68a",
    ),
)


class P4SdkLinkTest(unittest.TestCase):
    def test_p4_tirtc_archives_match_sha256_riscv_isa_and_newlib_contract(self):
        for profile, needs_b, expected_sha in EXPECTED_ARCHIVES:
            with self.subTest(profile=profile):
                sdk = PACKAGES / profile
                archive = sdk / "lib/libTiRTC.a"
                data = archive.read_bytes()
                self.assertEqual(
                    hashlib.sha256(data).hexdigest(),
                    expected_sha,
                    f"P4 SDK candidate mismatch in {profile}",
                )
                attributes = subprocess.check_output(
                    ["readelf", "-A", str(archive)], text=True
                )
                architectures = re.findall(r'Tag_RISCV_arch: "([^"]+)"', attributes)
                self.assertTrue(
                    architectures
                    and all(
                        bool(re.search(r"_(?:b|zba|zbb|zbs)\d", arch)) == needs_b
                        for arch in architectures
                    ),
                    f"wrong instruction set in {profile}",
                )
                self.assertIn(
                    "LIBC=newlib",
                    (sdk / "manifest/build-contract.env").read_text(encoding="utf-8"),
                )
                self.assertIn(b"v2.6.3\x00", data)
                self.assertIn(b'"tirtc":"v2.6.3-', data)
                with tempfile.TemporaryDirectory(prefix="p4-sdk-link-") as directory:
                    member = Path(directory) / "member.o"
                    with member.open("wb") as output:
                        subprocess.run(
                            ["ar", "p", str(archive), "crc32.o"],
                            stdout=output,
                            check=True,
                        )
                    self.assertIn(
                        "RISC-V",
                        subprocess.check_output(["readelf", "-h", str(member)], text=True),
                    )

    def test_43c_p4_revision_min_and_tirtc_package_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board_path = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product_path = ROOT / "products/companion/product.json"
        board = json.loads(board_path.read_text(encoding="utf-8"))
        self.assertEqual(board["wiring"]["p4"]["revision_min"], 100)
        self.assertEqual(board["wiring"]["p4"]["cpu_mhz"], 360)
        files = gen.render(ROOT, board_path, product_path)
        p4_defaults = files["xiaotai_p4.defaults"].decode("ascii")
        self.assertIn("CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP32P4_REV_MIN_100=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y\n", p4_defaults)
        self.assertTrue(
            (PACKAGES / "rev-lt3-idf6.1.1/SHA256SUMS.txt").is_file()
        )


if __name__ == "__main__":
    unittest.main()
