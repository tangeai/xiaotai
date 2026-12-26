# SPDX-License-Identifier: MIT
"""Offline consistency checks for the embedded Linux source and notice records."""
import hashlib
import io
import os
import sys
import tempfile
import tarfile
from unittest.mock import patch
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import linux_inputs as inputs  # noqa: E402

PANEL = ROOT / "app/companion_ui/large"
PORT = ROOT / "port/linux/rv1106"
WAKE = ROOT / "core/media/sense/third_party/voicute-kws"


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path):
    # Match Git's text blobs on hosts that check out with CRLF.
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


class EmbeddedSourceRecords(unittest.TestCase):
    def test_face_license(self):
        face = load(PANEL / "third_party/xiaotai-face-source.json")
        self.assertEqual((PANEL / face["license_file"]).resolve(), ROOT / "LICENSE")
        self.assertEqual(digest(PANEL / face["license_file"]), face["license_sha256"])
        self.assertTrue((ROOT / "product/assets/fonts/noto-sans-sc/OFL.txt").is_file())

    def test_wake_coefficients_and_license(self):
        src = load(WAKE / "provenance.json")
        self.assertEqual(set(src["files"]), {"mel_filterbank.h", "LICENSE"})
        for name, item in src["files"].items():
            with self.subTest(name=name):
                self.assertIn("/" + src["upstream_commit"] + "/", item["source"])
                path = ROOT / item["repository_path"] if "repository_path" in item else WAKE / name
                self.assertEqual(digest(path), item.get("repository_sha256", item["sha256"]))
        self.assertFalse((WAKE / "mel_filterbank.h").exists())
        entry = src["files"]["mel_filterbank.h"]
        header = (ROOT / entry["repository_path"]).read_text(encoding="utf-8")
        first, body = header.split("\n", 1)
        # Only the first comment's encoding and capitalization differ.
        upstream = first.replace(" exact mel ", " EXACT mel ").encode("gbk") + b"\n" + body.encode("ascii")
        self.assertEqual(hashlib.sha256(upstream).hexdigest(), src["files"]["mel_filterbank.h"]["sha256"])

    def test_source_index_and_external_inputs(self):
        lvgl = load(ROOT / "tools/firmware/lvgl_sources.json")
        self.assertEqual(lvgl["commit"], load(PANEL / "assets/fonts/lvgl-built-in-fonts.json")["lvgl_commit"])
        self.assertEqual(lvgl["url"], "https://codeload.github.com/lvgl/lvgl/tar.gz/" + lvgl["commit"])
        self.assertIn(lvgl["commit"], (ROOT / "THIRD_PARTY.md").read_text(encoding="utf-8"))
        self.assertIn(lvgl["commit"], (ROOT / ".github/workflows/gates-3.0.yml").read_text(encoding="utf-8"))
        self.assertRegex(lvgl["commit"], r"^[a-f0-9]{40}\Z")
        for key in ("archive_sha256", "source_sha256"):
            self.assertRegex(lvgl[key], r"^[a-f0-9]{64}\Z")
        for name in ("/src/a.c", "../lvgl.h", r"src\z.h", "src/../bad.c", "src//bad.h", "src/name.c\n"):
            self.assertFalse(inputs._lvgl_file(name))
        self.assertFalse((PORT / "third_party/lvgl-sources.json").exists())
        self.assertFalse(any((PORT / "third_party").glob("tirtc*.sha256")))

    def test_lvgl_offline_and_tamper(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder)
            target, archive = base / "cache", base / "source.tgz"
            record = "lvgl-" + inputs.LVGL["commit"] + "/"
            content = b"#pragma once\n"
            with tarfile.open(archive, "w:gz") as out:
                for name in ("lvgl.h", "src/../outside.c", "examples/example.c"):
                    member = tarfile.TarInfo(record + name)
                    member.size = len(content)
                    out.addfile(member, io.BytesIO(content))
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                inputs.prepare_lvgl(target, archive)
            self.assertFalse(target.exists())
            line = hashlib.sha256(content).hexdigest() + "  lvgl.h\n"
            with patch.dict(inputs.LVGL, archive_sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                            files=1, source_sha256=hashlib.sha256(line.encode()).hexdigest()):
                inputs.prepare_lvgl(target, archive)
                self.assertEqual(list(target.iterdir()), [target / "lvgl.h"])
                self.assertFalse((base / "outside.c").exists())
                (target / "lvgl.h").write_bytes(content.replace(b"\n", b"\r\n"))
                inputs.prepare_lvgl(base / "copy", target)
                (target / "lvgl.h").write_bytes(b"wrong")
                with self.assertRaisesRegex(ValueError, "source set"):
                    inputs.prepare_lvgl(target)
                self.assertEqual((target / "lvgl.h").read_bytes(), b"wrong")
                with self.assertRaisesRegex(ValueError, "source set"):
                    inputs.prepare_lvgl(base / "bad", target)
                self.assertFalse((base / "bad").exists())
                (base / "copy/unlisted.c").write_bytes(b"")
                with self.assertRaisesRegex(ValueError, "Unexpected"):
                    inputs.prepare_lvgl(base / "copy")

    def test_tirtc_offline_archive_and_cached_input_must_both_match(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder)
            archive = base / "rtc.tgz"
            with tarfile.open(archive, "w:gz") as out:
                for name in (*inputs.RTC_FILES, "not-used", "../escaped"):
                    member = tarfile.TarInfo("fixture/" + name)
                    member.size = 3
                    out.addfile(member, io.BytesIO(b"sdk"))
            entry = {"id": "fixture", "path": "fixture", "sha256": hashlib.sha256(archive.read_bytes()).hexdigest()}
            with patch.dict(os.environ, TIRTC_ARCHIVE=str(archive)), patch.object(inputs.sdk, "package", return_value=entry):
                target = inputs.prepare_tirtc(base)
                self.assertEqual(sorted(p.relative_to(target).as_posix() for p in target.rglob("*") if p.is_file()),
                                 sorted(inputs.RTC_FILES))
                self.assertFalse((base / "escaped").exists())
                self.assertEqual(inputs.prepare_tirtc(base, target), target)
                for f in inputs.RTC_FILES:
                    (target / f).write_bytes(b"bad")
                    with self.assertRaisesRegex(ValueError, "TiRTC input"):
                        inputs.prepare_tirtc(base)
                    (target / f).write_bytes(b"sdk")
                archive.write_bytes(b"bad")
                with self.assertRaises(inputs.sdk.SourceError):
                    inputs.prepare_tirtc(base)

    def test_archives_match_both_license_indexes_and_downloads(self):
        rows = []
        for suffix in ("", ".en"):
            index = (ROOT / ("THIRD_PARTY" + suffix + ".md")).read_text(encoding="utf-8")
            values = re.findall(r"^\| \[.+?\]\((https://[^)]+\.tar\.gz)\).*?([a-f0-9]{64})", index, re.M)
            rows.append([(url, sha) for url, sha in values
                         if any(name in url for name in ("libjpeg-turbo", "mosquitto-", "opus-"))])
        self.assertEqual(len(rows[0]), 3)
        self.assertEqual(rows[0], rows[1])
        scripts = PORT / "scripts"
        audio = (scripts / "build-media-deps.sh").read_text(encoding="utf-8")
        self.assertIn("LICENSE.txt edl-v10", audio)
        self.assertNotIn("epl-v20", audio)
        urls = {base + "/" + name: sha for name, sha, base in re.findall(
            r"^fetch (\S+) ([a-f0-9]{64}) \S+ (\S+)$", audio, re.M)}
        video = (scripts / "build-video-jpeg.sh").read_text(encoding="utf-8")
        kv = dict(re.findall(r"^(VERSION|URL|SHA256)=(\S+)$", video, re.M))
        urls[kv["URL"].replace("$VERSION", kv["VERSION"])] = kv["SHA256"]
        self.assertEqual(urls, dict(rows[0]))
        self.assertFalse((PORT / "config/trust").exists() and any((PORT / "config/trust").iterdir()))


if __name__ == "__main__":
    unittest.main()
