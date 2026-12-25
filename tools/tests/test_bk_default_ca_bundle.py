#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate the compiled-in BK7258 default Root CA PEM header."""
from __future__ import annotations

import re
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "port/beken/bk_default_ca_pem.h"
TLS_CA = ROOT / "port/beken/tls_ca.c"
CHIP_BK = ROOT / "port/beken/chip_bk.c"

STRING_LITERAL_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
PEM_BLOCK_RE = re.compile(
    r"-----BEGIN CERTIFICATE-----\n[A-Za-z0-9+/=\n]+?\n-----END CERTIFICATE-----\n"
)


def extract_default_ca_pem(header_text: str) -> str:
    define_idx = header_text.find("#define XIAOTAI_BK_DEFAULT_CA_PEM")
    if define_idx < 0:
        raise AssertionError("XIAOTAI_BK_DEFAULT_CA_PEM macro missing")
    body = header_text[define_idx:]
    chunks = []
    for match in STRING_LITERAL_RE.finditer(body):
        raw = match.group(1)
        chunks.append(raw.replace("\\n", "\n").replace("\\r", "\r").replace('\\"', '"'))
    return "".join(chunks)


class TestBekenDefaultCaBundle(unittest.TestCase):
    def test_header_and_wiring_present(self) -> None:
        self.assertTrue(HEADER.is_file(), f"missing {HEADER}")
        self.assertIn("bk_default_ca_pem.h", TLS_CA.read_text(encoding="utf-8"))
        self.assertIn("bk_default_ca_pem.h", CHIP_BK.read_text(encoding="utf-8"))

    def test_bundle_contains_valid_unexpired_root_cas_and_no_private_keys(self) -> None:
        self.assertTrue(HEADER.is_file(), f"missing {HEADER}")
        text = HEADER.read_text(encoding="utf-8")
        self.assertNotIn("PRIVATE KEY", text)

        pem = extract_default_ca_pem(text)
        blocks = PEM_BLOCK_RE.findall(pem)
        self.assertGreaterEqual(len(blocks), 4, "expected at least 4 root CA certificates")
        self.assertEqual("".join(blocks), pem, "unexpected trailing or malformed bytes outside PEM blocks")

        openssl = shutil.which("openssl")
        self.assertIsNotNone(openssl, "openssl CLI required to validate X.509 root certificates")

        subjects: list[str] = []
        for idx, block in enumerate(blocks):
            info = subprocess.run(
                [openssl, "x509", "-noout", "-subject", "-issuer", "-text", "-checkend", "0"],
                input=block,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                info.returncode,
                0,
                msg=f"certificate #{idx} failed openssl validation/expiry check:\n{info.stdout}\n{info.stderr}",
            )
            self.assertIn("CA:TRUE", info.stdout, msg=f"certificate #{idx} is not a CA certificate")
            subj_line = next((ln for ln in info.stdout.splitlines() if ln.startswith("subject=")), "")
            iss_line = next((ln for ln in info.stdout.splitlines() if ln.startswith("issuer=")), "")
            self.assertTrue(subj_line and iss_line)
            self.assertEqual(
                subj_line.removeprefix("subject=").strip(),
                iss_line.removeprefix("issuer=").strip(),
                msg=f"certificate #{idx} is not self-signed root: {subj_line} vs {iss_line}",
            )
            subjects.append(subj_line)

        joined = "\n".join(subjects)
        for required in ("DigiCert Global Root G2", "GlobalSign", "ISRG Root X1"):
            self.assertIn(required, joined, msg=f"missing required root CA '{required}' in {subjects}")


if __name__ == "__main__":
    unittest.main()
