# SPDX-License-Identifier: MIT
"""net/rtc/sources.json: official TiRTC packages only, hashes enforced, no binaries in the tree."""
import copy
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import tirtc_sources as ts  # noqa: E402


class TirtcSources(unittest.TestCase):
    def setUp(self):
        self.data = ts.load()

    def rejected(self, data, message):
        with self.assertRaisesRegex(ts.SourceError, message):
            ts.validate(data)

    def test_manifest_lists_official_packages_and_no_binaries(self):
        self.assertTrue(self.data["packages"])
        for entry in self.data["packages"]:
            self.assertTrue(ts.url(self.data, entry).startswith(ts.RELEASE_ROOT + "/"))
            self.assertTrue(ts.url(self.data, entry).endswith(".tgz"))
        self.assertEqual(ts.tracked_binaries(), [])

    def test_s31_comes_from_the_official_component(self):
        entry, gap = ts.find(self.data, "esp32s31", "6.1")
        self.assertIsNone(gap)
        self.assertEqual(entry["id"], "esp32s31-idf6.1")
        self.assertTrue(ts.is_component(entry))
        self.assertEqual(entry["libc"], "picolibc")
        self.assertEqual(entry["abi"]["static_task"], 100)
        self.assertEqual(entry["commit"], ts.package(self.data, "esp32p4-idf6.1")["commit"])
        entry, gap = ts.find(self.data, "esp32s3", "6.0.3")
        self.assertEqual(entry["id"], "esp32s3-idf6.0")
        self.assertEqual(ts.find(self.data, "esp32c5", "6.0"), (None, None))

    def test_rejects_other_sources(self):
        bad = copy.deepcopy(self.data)
        bad["release"] = "http://example.com/tirtc"
        self.rejected(bad, "release must be the TiRTC release site")
        bad = copy.deepcopy(self.data)
        bad["packages"][0]["origin"] = "local-build"
        self.rejected(bad, "package fields")
        bad = copy.deepcopy(self.data)
        bad["packages"][0]["sha256"] = "0" * 63
        self.rejected(bad, "sha256")
        bad = copy.deepcopy(self.data)
        bad["packages"][0]["path"] = "../outside/pkg"
        self.rejected(bad, "relative path")
        bad = copy.deepcopy(self.data)
        bad["missing"].append({"chip": "esp32s3", "system": "ESP-IDF 6.0", "reason": "x"})
        self.rejected(bad, "listed as missing and as a package")

    def test_verify_accepts_only_the_official_hash(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "pkg.tgz"
            archive.write_bytes(b"official bytes")
            entry = dict(self.data["packages"][0], sha256=hashlib.sha256(b"official bytes").hexdigest())
            ts.verify(entry, archive)
            archive.write_bytes(b"repacked bytes")
            with self.assertRaisesRegex(ts.SourceError, "is not the official"):
                ts.verify(entry, archive)

    def test_component_files_are_pinned_to_one_official_commit(self):
        entry, gap = ts.find(self.data, "esp32p4", "6.1.0")
        self.assertIsNone(gap)
        self.assertEqual(entry["id"], "esp32p4-idf6.1")
        self.assertTrue(ts.is_component(entry))
        self.assertTrue(ts.url(self.data, entry).startswith(ts.COMPONENT_ROOT + "/tree/" + entry["commit"]))
        for item in entry["files"].values():
            self.assertTrue(ts.file_url(entry, item).startswith(f"{ts.COMPONENT_RAW}/{entry['commit']}/tirtc/"))
        self.assertEqual(entry["abi"]["static_semaphore"], 84)
        self.assertEqual((entry["abi"]["freertos_hz"], entry["libc"]), (1000, "newlib"))
        bad = copy.deepcopy(self.data)
        bad["components"][0]["libc"] = "musl"
        self.rejected(bad, "libc must be")
        bad = copy.deepcopy(self.data)
        bad["component"] = "https://github.com/someone/fork"
        self.rejected(bad, "official component repository")
        bad = copy.deepcopy(self.data)
        bad["components"][0]["commit"] = "b17179ae"
        self.rejected(bad, "full 40-digit commit")
        bad = copy.deepcopy(self.data)
        del bad["components"][0]["files"]["lib/libTiRTC.a"]
        self.rejected(bad, "lib/libTiRTC.a")
        bad = copy.deepcopy(self.data)
        bad["components"][0]["files"]["lib/libTiRTC.a"]["path"] = "../elsewhere/libTiRTC.a"
        self.rejected(bad, "relative path")
        bad = copy.deepcopy(self.data)
        bad["components"][0]["origin"] = "local-build"
        self.rejected(bad, "component fields")

    def test_verify_checks_every_component_file(self):
        entry = copy.deepcopy(ts.package(self.data, "esp32p4-idf6.1"))
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name, item in entry["files"].items():
                (folder / name).parent.mkdir(parents=True, exist_ok=True)
                (folder / name).write_bytes(name.encode())
                item["sha256"] = hashlib.sha256(name.encode()).hexdigest()
            ts.verify(entry, folder)
            (folder / "lib/libTiRTC.a").write_bytes(b"repacked")
            with self.assertRaisesRegex(ts.SourceError, "is not the official"):
                ts.verify(entry, folder)
            (folder / "lib/libTiRTC.a").unlink()
            with self.assertRaisesRegex(ts.SourceError, "missing"):
                ts.verify(entry, folder)

    def test_check_command_fails_on_a_binary_in_net_rtc(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "net/rtc/lib").mkdir(parents=True)
            self.assertEqual(ts.tracked_binaries(root), [])
            (root / "net/rtc/lib/libtirtc.a").write_bytes(b"!<arch>\n")
            self.assertEqual(len(ts.tracked_binaries(root)), 1)


if __name__ == "__main__":
    unittest.main()
