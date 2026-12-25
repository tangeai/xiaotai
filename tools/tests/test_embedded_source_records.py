# SPDX-License-Identifier: MIT
"""Offline consistency checks for the embedded Linux source and notice records."""
import hashlib
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
PANEL = ROOT / "app/status_panel/companion"
PORT = ROOT / "port/linux/rv1106"
WAKE = ROOT / "core/media/sense/third_party/voicute-kws"


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path):
    # Match Git's text blobs on hosts that check out with CRLF.
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


class EmbeddedSourceRecords(unittest.TestCase):
    def test_notice_copies_and_upstream_hashes(self):
        fonts = PANEL / "assets/fonts"
        seen = set()
        for name in ("manifest.json", "lvgl-built-in-fonts.json"):
            manifest = load(fonts / name)
            for source, upstream in manifest["sha256"].items():
                filename = Path(source).name
                if not filename.startswith("OFL-"):
                    continue
                self.assertRegex(upstream, r"^[0-9a-f]{64}\Z")
                self.assertEqual(digest(fonts / filename), manifest["repository_sha256"][filename])
                seen.add(filename)
        self.assertEqual(seen, {p.name for p in fonts.glob("OFL-*.txt")})
        self.assertEqual(len(seen), 3)
        face = load(PANEL / "third_party/xiaotai-face-source.json")
        self.assertEqual(digest(PANEL / face["license_file"]), face["license_sha256"])

    def test_wake_coefficients_and_license(self):
        src = load(WAKE / "provenance.json")
        self.assertEqual(set(src["files"]), {"mel_filterbank.h", "LICENSE"})
        for name, item in src["files"].items():
            with self.subTest(name=name):
                self.assertIn("/" + src["upstream_commit"] + "/", item["source"])
                self.assertEqual(digest(WAKE / name), item.get("repository_sha256", item["sha256"]))
        # The only local change is the first comment's character encoding.
        header = (WAKE / "mel_filterbank.h").read_text(encoding="utf-8")
        first, body = header.split("\n", 1)
        upstream = first.encode("gbk") + b"\n" + body.encode("ascii")
        self.assertEqual(hashlib.sha256(upstream).hexdigest(), src["files"]["mel_filterbank.h"]["sha256"])

    def test_source_index_and_external_inputs(self):
        listing = PORT / "third_party/lvgl-sources.json"
        index = (ROOT / "THIRD_PARTY.md").read_text(encoding="utf-8").split("## RV1106 ", 1)[1]
        self.assertIn(digest(listing), index)
        lvgl = load(listing)
        self.assertEqual(lvgl["commit"], load(PANEL / "assets/fonts/lvgl-built-in-fonts.json")["lvgl_commit"])
        self.assertEqual(len(lvgl["files"]), len({row["path"] for row in lvgl["files"]}))
        for row in lvgl["files"]:
            path = Path(row["path"])
            self.assertFalse(path.is_absolute() or ".." in path.parts)
            self.assertRegex(row["sha"], r"^[a-f0-9]{40}\Z")
        ca = load(PORT / "config/trust/provenance.json")
        self.assertEqual((PORT / "config/trust/cacert.pem.sha256").read_text().split(),
                         [ca["sha256"], "cacert.pem"])
        self.assertIn(ca["sha256"], index)
        self.assertFalse((PORT / "config/trust/cacert.pem").exists())
        for suffix in ("", ".en"):
            index = (ROOT / ("THIRD_PARTY" + suffix + ".md")).read_text(encoding="utf-8")
            section = index.split("## RV1106 ", 1)[1]
            for url in re.findall(r"\]\(([^)#]+)(?:#[^)]*)?\)", section):
                if not url.startswith("https://"):
                    self.assertTrue((ROOT / url).exists(), url)


if __name__ == "__main__":
    unittest.main()
