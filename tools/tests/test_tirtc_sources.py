# SPDX-License-Identifier: MIT
"""net/rtc/sources.json: publisher sources, pinned digests and no binaries in the tree."""
import copy
import hashlib
import io
from pathlib import Path
import sys
import tarfile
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


class DevelopmentSources(unittest.TestCase):
    def setUp(self):
        self.data = ts.load()
        self.entry = ts.package(self.data, "jl701n-nano-mini-ci")

    def test_ci_is_separate_from_esp_and_release_downloads(self):
        self.assertIn(self.entry, self.data["development"])
        self.assertNotIn("idf_versions", self.entry)
        self.assertEqual(ts.find(self.data, "jl701n", "6.1"), (None, None))
        self.assertEqual(ts.url(self.data, self.entry), self.entry["url"])
        self.assertIn("/ci/byle-jl701n-ace86s/", self.entry["url"])
        with self.assertRaisesRegex(ts.SourceError, "development"):
            ts.fetch(self.data, self.entry, None)
        del self.data["development"]
        ts.validate(self.data)
        with self.assertRaises(ts.SourceError):
            ts.package(self.data, "jl701n-nano-mini-ci")

    def test_rejects_missing_fields_and_mixed_origins(self):
        for key in self.entry:
            with self.subTest(missing=key), self.assertRaises(ts.SourceError):
                data = copy.deepcopy(self.data)
                del data["development"][0][key]
                ts.validate(data)
        url = self.entry["url"]
        for key, value in (
            ("id", self.data["packages"][0]["id"]), ("chip", "esp32s3"), ("variant", "standard"),
            ("idf_versions", ["6.1.0"]), ("version", "2.6.3"), ("toolchain", "other"),
            ("system", "linux"), ("abi", "pi32v2"), ("commit", "26243aa"),
            ("commit", "a" * 40), ("sdk_commit", "e7d78bb0"), ("sha256", "a" * 63),
            ("url", url.replace("/ci/", "/releases/")), ("url", url.replace(".com/", ".com.example/")),
            ("url", url + "?token=x"), ("url", url.replace("/ci/", "/ci/../")),
        ):
            with self.subTest(key=key, value=value), self.assertRaises(ts.SourceError):
                data = copy.deepcopy(self.data)
                data["development"][0][key] = value
                ts.validate(data)
        for name in self.entry["members"]:
            with self.subTest(member=name), self.assertRaises(ts.SourceError):
                data = copy.deepcopy(self.data)
                del data["development"][0]["members"][name]
                ts.validate(data)
        duplicate = copy.deepcopy(self.data)
        duplicate["development"].append(self.entry)
        with self.assertRaisesRegex(ts.SourceError, "duplicate package"):
            ts.validate(duplicate)
        self.entry["members"]["lib/libTiRTC.a"] = None
        with self.assertRaises(ts.SourceError):
            ts.validate(self.data)

    def make_archive(self, path, *, omit=None, extra=None, abi="pi32v2-r3"):
        # The fixture contains only test strings and metadata. Never download an SDK in CI.
        files = [(name, name.encode()) for name in self.entry["members"] if name != omit]
        info = (f"SDK_NAME=TiRTC-Nano\nSDK_VERSION={self.entry['build']}\nTARGET=byle-jl701n-ace86s\n"
                f"VARIANT=mini\nABI={abi}\nTARGET_OS=ucos2\nBUILD_TOOLCHAIN=Clang\n"
                f"BUILD_TOOLCHAIN_VERSION=4.0.1\nBUILD_PLATFORM_SDK=Byle-JL701N\n"
                f"BUILD_PLATFORM_SDK_VERSION={self.entry['sdk_commit'][:8]}\n")
        if omit != "manifest/build-info.env":
            files.append(("manifest/build-info.env", info.encode()))
        if extra:
            files.append((extra, b"unexpected"))
        prefix = self.entry["url"].split("/")[-2]
        with tarfile.open(path, "w:gz") as archive:
            for name, content in files:
                item = tarfile.TarInfo(f"{prefix}/{name}")
                item.size = len(content)
                archive.addfile(item, io.BytesIO(content))
                if name in self.entry["members"]:
                    self.entry["members"][name] = hashlib.sha256(content).hexdigest()
        self.entry["sha256"] = ts.sha256(path)

    def test_verify_checks_package_library_and_every_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "sample.tgz"
            self.make_archive(path)
            ts.validate(self.data)
            ts.verify(self.entry, path)
            for member in self.entry["members"]:
                with self.subTest(member=member), self.assertRaisesRegex(ts.SourceError, "SHA-256"):
                    bad = copy.deepcopy(self.entry)
                    bad["members"][member] = "a" * 64
                    ts.verify(bad, path)
            path.write_bytes(b"untrusted")
            with self.assertRaisesRegex(ts.SourceError, "SHA-256"):
                ts.verify(self.entry, path)

    def test_matching_outer_hash_is_not_enough(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "sample.tgz"
            for changes in ({"omit": "lib/libTiRTC.a"}, {"omit": "manifest/build-info.env"},
                            {"extra": "lib/libTiRTC.a"},
                            {"extra": "../outside"}, {"abi": "wrong"}):
                with self.subTest(changes=changes), self.assertRaises(ts.SourceError):
                    self.make_archive(path, **changes)
                    ts.verify(self.entry, path)
            path.write_bytes(b"invalid tar")
            self.entry["sha256"] = ts.sha256(path)
            with self.assertRaises(ts.SourceError):
                ts.verify(self.entry, path)


if __name__ == "__main__":
    unittest.main()
