#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline checks for the vendored engine and the XZWK build tool."""
import hashlib
import io
import json
import os
import runpy
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
VENDOR = ROOT / "core/media/sense/third_party/xiaozhi-wake"
TOOL = ROOT / "tools/firmware/fetch_xiaozhi_wake_models.py"
TINY = "xzwk-v1-tiny.xzwk"
SMALL = "xzwk-v1-small.xzwk"
DATA = b"XZWK\x01\x00\x00\x00" + bytes(range(256))


def digest(data):
    return hashlib.sha256(data).hexdigest()


class AdmissionTests(unittest.TestCase):
    def test_pinned_files_and_models(self):
        provenance = json.loads((VENDOR / "provenance.json").read_text())
        commit = provenance["upstream_commit"]
        self.assertRegex(commit, r"^[0-9a-f]{40}$")
        self.assertEqual(provenance["upstream_repository"], "https://github.com/78/xiaozhi-wake")
        base = f"https://raw.githubusercontent.com/78/xiaozhi-wake/{commit}/"
        stems = ["xz_wake" + suffix for suffix in ("", "_decoder", "_fbank", "_net", "_vocab")]
        expected = {"LICENSE", "src/xz_wake_fbank_tables.h", "include/xz_wake_format.h"}
        expected.update(f"src/{stem}.c" for stem in stems)
        expected.update(f"include/{stem}.h" for stem in stems)
        self.assertEqual(set(provenance["files"]), expected)
        for name, record in provenance["files"].items():
            self.assertEqual(record["source"], base + name)
            self.assertEqual(record["sha256"], digest((VENDOR / name).read_bytes()))
        manifest = json.loads((VENDOR / "models_manifest.json").read_text())
        self.assertEqual(manifest["upstream_commit"], commit)
        self.assertEqual(set(manifest["models"]), {TINY, SMALL})
        for name, size in [(TINY, 164304), (SMALL, 510784)]:
            record = manifest["models"][name]
            self.assertEqual(record["url"], base + "models/" + name)
            self.assertEqual(record["size_bytes"], size)
            self.assertEqual((record["magic"], record["version"]), ("XZWK", 1))
            self.assertRegex(record["sha256"], r"^[0-9a-f]{64}$")


class ModelTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        opener = patch("urllib.request.urlopen")
        self.urlopen = opener.start()
        self.addCleanup(opener.stop)
        self.response = self.urlopen.return_value.__enter__.return_value
        self.response.url = "https://cdn.example.com/model"
        self.response.read.return_value = DATA
        self.cache = self.root / "cache"
        self.cache.mkdir()
        self.output = self.root / "model.c"
        self.manifest = self.root / "manifest.json"
        self.record = dict(url="https://example.com/model", size_bytes=len(DATA),
                           magic="XZWK", version=1, sha256=digest(DATA))
        self.models = {TINY: self.record, SMALL: self.record.copy()}

    def invoke(self, *args, success=True, existing=()):
        self.manifest.write_text(json.dumps({"models": self.models}))
        argv = [str(TOOL), "--manifest", str(self.manifest), "--cache-dir", str(self.cache), *args]
        error = io.StringIO()
        with patch.object(sys, "argv", argv), redirect_stderr(error), redirect_stdout(io.StringIO()):
            if success:
                runpy.run_path(str(TOOL), run_name="__main__")
            else:
                with self.assertRaises(SystemExit) as exit_info:
                    runpy.run_path(str(TOOL), run_name="__main__")
                self.assertNotEqual(exit_info.exception.code, 0)
                self.assertNotIn("Traceback", error.getvalue())
                self.assertCountEqual(self.cache.iterdir(), existing)
                self.assertFalse(self.output.exists())
        return error.getvalue()

    def test_invalid_url_before_open(self):
        for url in ("file:///tmp/model", "http://example.com", "https:///foo", "https://:443",
                    " ", "https://bad host/", 42, None, True):
            (self.cache / TINY).unlink(missing_ok=True)
            with self.subTest(url=url):
                self.record["url"] = url
                self.assertIn("HTTPS", self.invoke("--model", TINY, success=False))
                self.urlopen.assert_not_called()

    def test_redirect_before_read(self):
        for url in ("http://example.com", "file:///tmp/model", "https:///foo", None):
            (self.cache / TINY).unlink(missing_ok=True)
            with self.subTest(url=url):
                self.response.url = url
                self.assertIn("HTTPS", self.invoke("--model", TINY, success=False))
                self.response.read.assert_not_called()

    def test_boolean_metadata(self):
        for field in ("version", "size_bytes"):
            (self.cache / TINY).unlink(missing_ok=True)
            with self.subTest(field=field):
                self.models[TINY] = dict(self.record, **{field: True})
                self.invoke("--model", TINY, success=False)

    def test_cache_and_output_symlinks(self):
        target = self.root / "target"
        target.write_bytes(DATA)
        link = self.cache / TINY
        link.symlink_to(target)
        self.invoke("--model", TINY, success=False, existing=[link])
        self.assertTrue(link.is_symlink())
        link.unlink()
        self.output.symlink_to(target)
        self.invoke("--model", TINY, "--embed-out", str(self.output))
        self.assertFalse(self.output.is_symlink())
        self.assertIn(TINY, self.output.read_text())
        self.assertEqual(target.read_bytes(), DATA)

    def test_non_c_destination(self):
        other = self.root / "model.h"
        self.invoke("--model", TINY, "--embed-out", str(other), success=False)
        self.assertFalse(other.exists())
        self.urlopen.assert_not_called()

    def test_all_then_cached_without_source(self):
        self.invoke()
        self.urlopen.side_effect = OSError("source unavailable")
        self.invoke()
        self.assertEqual({p.name: p.read_bytes() for p in self.cache.iterdir()},
                         {TINY: DATA, SMALL: DATA})

    def test_bad_download_and_cache(self):
        for reason, data in [("size", DATA[:-1]), ("size", DATA + b"!"),
                             ("magic", b"!" + DATA[1:]), ("version", DATA[:5] + b"\1" + DATA[6:]),
                             ("sha256", DATA[:-1] + b"!")]:
            with self.subTest(reason=reason):
                self.response.read.return_value = data
                self.record["sha256"] = digest(DATA if reason == "sha256" else data)
                for cached in (False, True):
                    if cached:
                        (self.cache / TINY).write_bytes(data)
                    error = self.invoke("--model", TINY, "--embed-out", str(self.output),
                                        success=False)
                    self.assertIn(reason, error.lower())

    def test_missing_source_or_offline_cache(self):
        self.invoke("--model", TINY, "--offline", success=False)
        self.urlopen.side_effect = OSError("source unavailable")
        self.invoke("--model", TINY, success=False)

    def test_invalid_names_and_ambiguous_output(self):
        for name in ("../escape", "/invalid", "unknown.xzwk", "a\\b"):
            self.invoke("--model", name, success=False)
        self.models = {"../escape": self.record}
        self.invoke(success=False)
        self.assertFalse((self.root / "escape").exists())
        self.models = {TINY: self.record, SMALL: self.record}
        self.invoke("--embed-out", str(self.output), success=False)

    def test_embed_and_link(self):
        self.invoke("--model", TINY)
        self.urlopen.side_effect = OSError("source unavailable")
        self.invoke("--model", TINY, "--offline", "--embed-out", str(self.output))
        self.assertIn(TINY, self.output.read_text())
        self.assertIn(digest(DATA), self.output.read_text())
        probe = self.root / "probe.c"
        probe.write_text("""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
extern const unsigned char xiaozhi_wake_model[];
extern const size_t xiaozhi_wake_model_size;
int main(void) {
    const unsigned char expected[] = {""" + ",".join(map(str, DATA)) + """};
    return ((uintptr_t)xiaozhi_wake_model % 16U) != 0U ||
           xiaozhi_wake_model_size != sizeof expected ||
           memcmp(xiaozhi_wake_model, expected, sizeof expected) != 0;
}
""")
        for standard in ("c99", "c11"):
            exe = self.root / standard
            subprocess.run([os.environ.get("CC", "cc"), "-std=" + standard, "-pedantic-errors", "-Wall", "-Wextra",
                            "-Werror", str(self.output), str(probe), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
