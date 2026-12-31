# SPDX-License-Identifier: MIT
"""net/rtc/sources.json: publisher sources, pinned digests and no binaries in the tree."""
import copy
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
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

    def test_linux_package_requires_typed_unique_records(self):
        entry = self.data["linux_packages"][0]
        missing = dict(entry)
        del missing["path"]
        cases = (
            (entry, "linux_packages must be a list"),
            ([None], "Linux package fields"),
            ([missing], "Linux package fields"),
            ([dict(entry, idf_versions=["6.1"])], "Linux package fields"),
            ([dict(entry, version=230)], "Linux package fields"),
            ([entry, dict(entry)], "duplicate package"),
        )
        for bad, expected in cases:
            with self.subTest(invalid=bad), self.assertRaisesRegex(ts.SourceError, expected):
                ts.validate(dict(self.data, linux_packages=bad))

    def test_linux_offline_package_verification(self):
        content = b"local archive fixture"
        entry = dict(ts.package(self.data, "rockchip-rv1103-linux"),
                     sha256=hashlib.sha256(content).hexdigest())
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "archive.tgz"
            archive.write_bytes(content)
            ts.verify(entry, archive)
            archive.write_bytes(content + b"extra")
            with self.assertRaisesRegex(ts.SourceError, "SHA-256 .* is not the official"):
                ts.verify(entry, archive)

    def test_linux_is_an_explicit_release_only(self):
        data = self.data
        entry = ts.package(data, "rockchip-rv1103-linux")
        self.assertEqual(entry["abi"], "armv7-uclibc-hard-float")
        self.assertIn(entry, ts.entries(data))
        self.assertTrue(ts.url(data, entry).startswith(ts.RELEASE_ROOT + "/rockchip-rv1103/"))
        self.assertTrue(ts.url(data, entry).endswith("__v2.7.1__standard.tgz"))
        url = subprocess.check_output(
            [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"), "url", entry["id"]],
            text=True, cwd=ts.ROOT)
        self.assertEqual(url.strip(), ts.url(data, entry))
        self.assertEqual(ts.find(data, "rv1103", "5.5"), (None, None))
        previous = copy.deepcopy(data)
        del previous["linux_packages"]
        ts.validate(previous)
        for chip, version in (("esp32s3", "5.5"), ("esp32p4", "5.5")):
            self.assertEqual(ts.find(data, chip, version), ts.find(previous, chip, version))
        for other in data["development"] + data["vendored"]:
            self.assertNotIn(other, ts.entries(data))
            self.assertEqual(ts.package(data, other["id"]), other)
        for field, value in (("chip", "esp32p4"), ("toolchain", "gcc"),
                             ("sha256", "short"), ("path", "../bad"),
                             ("abi", "arm-linux-gnueabihf"), ("version", "latest"),
                             ("system", "Linux"), ("path", entry["path"] + "\n"),
                             ("id", data["development"][0]["id"])):
            bad = copy.deepcopy(data)
            bad["linux_packages"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ts.SourceError):
                ts.validate(bad)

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

    def test_chips_without_external_ram_come_from_the_same_component_commit(self):
        """两颗没有外部内存的芯片：C 库不同，任务结构尺寸也不同，不能互换。"""
        p4 = ts.package(self.data, "esp32p4-idf6.1")
        for chip, libc, static_task, digest in (
            ("esp32c3", "picolibc", 96, "0b4edae643d0cd0f5d8e7789b345f2b8473b8ad26008a7e84e93d5fde8645ded"),
            ("esp32c6", "newlib", 336, "a659d6064e546e92fd57232d9a23f870cd4f82b1930d8465df20fff6d2fe3d3f"),
        ):
            for idf in ("6.1", "6.1.0", "6.1.1"):
                with self.subTest(chip=chip, idf=idf):
                    entry, gap = ts.find(self.data, chip, idf)
                    self.assertIsNone(gap)
                    self.assertEqual(entry["id"], f"{chip}-idf6.1")
            self.assertEqual((entry["libc"], entry["abi"]["static_task"]), (libc, static_task))
            self.assertEqual(entry["files"]["lib/libTiRTC.a"],
                             {"path": f"tirtc/lib/6.1/{chip}/libTiRTC.a", "sha256": digest})
            self.assertEqual(entry["contract"], f"tirtc/contracts/6.1/{chip}.json")
            self.assertIn(f"espressif_{chip}_idf6_1_0", entry["package"])
            for key in ("version", "system", "toolchain", "idf_versions", "commit"):
                self.assertEqual(entry[key], p4[key], key)
            # 组件仓只有 6.1 这一条线，不能拿去配别的 ESP-IDF。
            for idf in ("6.0.3", "5.5.5"):
                self.assertEqual(ts.find(self.data, chip, idf), (None, None))

    def test_every_component_archive_is_its_own(self):
        """照抄条目最容易漏改芯片名或哈希：每颗芯片的库、契约、原包都只属于自己。"""
        entries = self.data["components"]
        for field in ("chip", "contract", "package", "package_sha256"):
            values = [entry[field] for entry in entries]
            self.assertEqual(len(values), len(set(values)), field)
        archives = [entry["files"]["lib/libTiRTC.a"]["sha256"] for entry in entries]
        self.assertEqual(len(archives), len(set(archives)))
        for entry in entries:
            self.assertEqual(entry["id"], f"{entry['chip']}-idf6.1")
            for text in (entry["contract"], entry["package"], entry["files"]["lib/libTiRTC.a"]["path"]):
                self.assertRegex(text, rf"(?<![a-z0-9]){entry['chip']}(?![a-z0-9])")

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


class VendoredEspIdfSources(unittest.TestCase):
    def test_esp_idf_windows_checkout_preserves_pinned_bytes(self):
        root = "platforms/esp-idf/third_party/tirtc"
        paths = subprocess.check_output(
            ["git", "ls-files", "--", root], cwd=ts.ROOT, text=True,
        ).splitlines()
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(
                ["git", "-c", "core.autocrlf=true", "checkout-index",
                 f"--prefix={Path(tmp).as_posix()}/", "--", *paths],
                cwd=ts.ROOT, check=True,
            )
            sdk = Path(tmp) / root
            sums = sorted(sdk.rglob("SHA256SUMS.txt"))
            self.assertEqual([p.parent.relative_to(sdk).as_posix() for p in sums], [
                "esp32p4/rev-ge3-idf6.1.1", "esp32p4/rev-lt3-idf6.1.1", "esp32s3",
            ])
            for manifest in sums:
                contents = manifest.read_bytes()
                with self.subTest(path=manifest.relative_to(sdk)):
                    self.assertTrue(contents)
                    self.assertNotIn(b"\r", contents)
                for line in contents.decode("ascii").splitlines():
                    digest, name = line.split(maxsplit=1)
                    path = manifest.parent / name
                    with self.subTest(path=path.relative_to(sdk)):
                        self.assertEqual(ts.sha256(path), digest)


class VendoredBekenSources(unittest.TestCase):
    BK7258_ID = "bk7258-avdk3.1.1.10-mini"
    BK7258_LIB_SHA256 = "77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478"

    def setUp(self):
        self.data = ts.load()
        self.entry = ts.package(self.data, self.BK7258_ID)

    def test_existing_esp_and_jl701n_entries_preserved(self):
        self.assertEqual(len(self.data["packages"]), 4)
        self.assertEqual([entry["id"] for entry in self.data["components"]],
                         [f"{chip}-idf6.1" for chip in ("esp32p4", "esp32s31", "esp32s3", "esp32c3", "esp32c6")])
        self.assertEqual(len(self.data["development"]), 1)
        self.assertEqual(self.data["development"][0]["id"], "jl701n-nano-mini-ci")

    def test_bk7258_vendored_entry_metadata_and_isolation(self):
        self.assertIn(self.entry, self.data["vendored"])
        self.assertTrue(ts.is_vendored(self.entry))
        self.assertFalse(ts.is_component(self.entry))
        self.assertFalse(ts.is_development(self.entry))
        self.assertEqual(self.entry["status"], "vendored-migration")
        self.assertEqual(self.entry["chip"], "bk7258")
        self.assertEqual(self.entry["platform"], "beken")
        self.assertEqual(self.entry["version"], "2.6.3")
        self.assertEqual(self.entry["sdk_version"], "release/v3.1.1.10")
        self.assertEqual(self.entry["toolchain"], "gcc-arm-none-eabi-10.3-2021.10")
        self.assertEqual(self.entry["origin_path"], "platforms/beken/third_party/tirtc")
        self.assertIsNone(self.entry["upstream_archive_url"])
        self.assertIsNone(self.entry["upstream_archive_sha256"])
        self.assertEqual(self.entry["abi"]["cpu"], "cortex-m33")
        self.assertEqual(self.entry["abi"]["float_abi"], "hard")
        self.assertFalse(self.entry["capabilities"]["jitter_buffer"])
        self.assertEqual(self.entry["files"]["lib/libTiRTC.a"], self.BK7258_LIB_SHA256)
        self.assertEqual(ts.find(self.data, "bk7258", "6.1"), (None, None))
        with self.assertRaisesRegex(ts.SourceError, "vendored"):
            ts.url(self.data, self.entry)
        with self.assertRaisesRegex(ts.SourceError, "vendored"):
            ts.fetch(self.data, self.entry, None)

    def test_bk7258_windows_checkout_preserves_pinned_bytes(self):
        paths = [f"{self.entry['origin_path']}/{name}" for name in self.entry["files"]]
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(
                ["git", "-c", "core.autocrlf=true", "checkout-index",
                 f"--prefix={Path(tmp).as_posix()}/", "--", *paths],
                cwd=ts.ROOT, check=True,
            )
            ts.verify(self.entry, Path(tmp) / self.entry["origin_path"])

    def test_bk7258_vendored_real_tree_and_cli_check_pass(self):
        ts.check_vendored(self.data, root=ts.ROOT)
        ts.verify(self.entry, ts.ROOT / self.entry["origin_path"])
        out = io.StringIO()
        result = subprocess.run(
            [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"), "check"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("vendored", result.stdout)
        loc = subprocess.run(
            [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"), "locate", self.BK7258_ID, "--json"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(loc.returncode, 0, loc.stderr)
        info = json.loads(loc.stdout)
        self.assertEqual(info["id"], self.BK7258_ID)
        self.assertEqual(info["origin_path"], "platforms/beken/third_party/tirtc")
        self.assertFalse(info["capabilities"]["jitter_buffer"])
        _ = out

    def test_bk7258_verify_and_check_fail_on_tamper_or_missing_file(self):
        src_dir = ts.ROOT / self.entry["origin_path"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            copied = root / self.entry["origin_path"]
            shutil.copytree(src_dir, copied)
            (root / "net/rtc").mkdir(parents=True)
            manifest = root / "net/rtc/sources.json"
            shutil.copyfile(ts.MANIFEST, manifest)

            ts.check_vendored(self.data, root=root)
            ok = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest), "--root", str(root), "check"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)

            # Tamper libTiRTC.a
            (copied / "lib/libTiRTC.a").write_bytes(b"tampered")
            with self.assertRaisesRegex(ts.SourceError, "SHA-256"):
                ts.verify(self.entry, copied)
            bad = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest), "--root", str(root), "check"],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("SHA-256", bad.stderr)

            # Restore libTiRTC.a, remove a header
            shutil.copyfile(src_dir / "lib/libTiRTC.a", copied / "lib/libTiRTC.a")
            (copied / "include/tirtc/tiRTC.h").unlink()
            with self.assertRaisesRegex(ts.SourceError, "missing"):
                ts.verify(self.entry, copied)
            missing = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest), "--root", str(root), "check"],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn("missing", missing.stderr)

    def test_vendored_schema_rejects_unverified_urls_and_bad_abi(self):
        cases = (
            ("upstream_archive_url", "https://example.invalid/fake.tgz"),
            ("upstream_archive_sha256", self.BK7258_LIB_SHA256),
            ("origin_path", "net/rtc/tirtc"),
            ("origin_path", "../outside/tirtc"),
            ("status", "official"),
            ("sdk_commit", "398cab28"),
        )
        for key, value in cases:
            with self.subTest(key=key, value=value), self.assertRaises(ts.SourceError):
                bad = copy.deepcopy(self.data)
                bad["vendored"][0][key] = value
                ts.validate(bad)
        bad = copy.deepcopy(self.data)
        bad["vendored"][0]["abi"]["float_abi"] = "softfp"
        with self.assertRaises(ts.SourceError):
            ts.validate(bad)
        bad = copy.deepcopy(self.data)
        del bad["vendored"][0]["files"]["lib/libTiRTC.a"]
        with self.assertRaises(ts.SourceError):
            ts.validate(bad)

    @unittest.skipUnless(shutil.which("cmake"), "cmake not installed")
    def test_beken_cmake_branch_verifies_source_chip_sha256_and_abi(self):
        tirtc_dir = ts.ROOT / "net/rtc/tirtc"

        def run_configure(extra_args, sdk_override=None):
            with tempfile.TemporaryDirectory() as tmp:
                base = Path(tmp)
                src = base / "src"
                bld = base / "bld"
                src.mkdir()
                (src / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.16)\n"
                    "project(beken_tirtc_test C)\n"
                    "add_library(xiaotai_port INTERFACE)\n"
                    "add_library(xiaotai_rtc INTERFACE)\n"
                    f'add_subdirectory("{tirtc_dir.as_posix()}" tirtc_out)\n',
                    encoding="utf-8",
                )
                cmd = [
                    "cmake", "-S", str(src), "-B", str(bld),
                    "-DXIAOTAI_PLATFORM=beken",
                    *extra_args,
                ]
                if sdk_override is not None:
                    cmd.append(f"-DXIAOTAI_TIRTC_DIR={sdk_override}")
                return subprocess.run(cmd, capture_output=True, text=True, check=False)

        valid_abi = "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=hard"
        ok = run_configure(["-DXIAOTAI_BEKEN_TARGET=bk7258", valid_abi])
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertIn("XIAOTAI_TIRTC_HAS_JITTER=0", ok.stdout)

        # Matching ARMINO_SOC without manual override succeeds
        ok_armino = run_configure(["-DARMINO_SOC=bk7258", valid_abi])
        self.assertEqual(ok_armino.returncode, 0, ok_armino.stdout + ok_armino.stderr)

        # Wrong chip
        bad_chip = run_configure(["-DXIAOTAI_BEKEN_TARGET=bk7236", valid_abi])
        self.assertNotEqual(bad_chip.returncode, 0)
        self.assertIn("bk7258", bad_chip.stderr)

        # Conflicting ARMINO_SOC must be rejected even when XIAOTAI_BEKEN_TARGET=bk7258 is set
        bad_conflict = run_configure(["-DARMINO_SOC=bk7256", "-DXIAOTAI_BEKEN_TARGET=bk7258", valid_abi])
        self.assertNotEqual(bad_conflict.returncode, 0)
        self.assertIn("ARMINO_SOC", bad_conflict.stderr)

        # Wrong ABI (softfp / soft / missing hard-float / wrong CPU / fpv5-d16 / missing fpv5-sp-d16)
        for bad_flags in (
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=softfp",
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=soft",
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m4 -mfpu=fpv5-sp-d16 -mfloat-abi=hard",
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfpu=fpv5-sp-d16",
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfpu=fpv5-d16 -mfloat-abi=hard",
            "-DXIAOTAI_BEKEN_ABI_FLAGS=-mcpu=cortex-m33 -mfloat-abi=hard",
        ):
            with self.subTest(bad_flags=bad_flags):
                res = run_configure(["-DXIAOTAI_BEKEN_TARGET=bk7258", bad_flags])
                self.assertNotEqual(res.returncode, 0)

        # Compile-time ABI guard enforces single-precision FPU (__ARM_FP 0x4 only, no 0x8)
        if shutil.which("cc"):
            with tempfile.TemporaryDirectory() as tmp:
                base = Path(tmp)
                src = base / "src"
                bld = base / "bld"
                src.mkdir()
                (src / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.16)\n"
                    "project(beken_tirtc_guard_test C)\n"
                    "add_library(xiaotai_port INTERFACE)\n"
                    "add_library(xiaotai_rtc INTERFACE)\n"
                    f'add_subdirectory("{tirtc_dir.as_posix()}" tirtc_out)\n',
                    encoding="utf-8",
                )
                cfg = subprocess.run(
                    ["cmake", "-S", str(src), "-B", str(bld),
                     "-DXIAOTAI_PLATFORM=beken", "-DXIAOTAI_BEKEN_TARGET=bk7258", valid_abi],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(cfg.returncode, 0, cfg.stdout + cfg.stderr)
                guard = bld / "tirtc_out" / "tirtc_beken_abi_guard.c"
                self.assertTrue(guard.is_file())
                # fpv5-sp-d16: __ARM_FP=0x4 -> passes
                undefs = ["-U__arm__", "-U__ARM_ARCH_8M_MAIN__", "-U__ARM_PCS_VFP", "-U__SOFTFP__", "-U__ARM_FP"]
                ok_sp = subprocess.run(
                    ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *undefs,
                     "-D__arm__=1", "-D__ARM_ARCH_8M_MAIN__=1", "-D__ARM_PCS_VFP=1", "-D__ARM_FP=0x4",
                     "-c", str(guard), "-o", str(base / "ok_sp.o")],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(ok_sp.returncode, 0, ok_sp.stderr)
                # fpv5-d16: __ARM_FP=0xc (0x4|0x8) -> must fail
                bad_dp = subprocess.run(
                    ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *undefs,
                     "-D__arm__=1", "-D__ARM_ARCH_8M_MAIN__=1", "-D__ARM_PCS_VFP=1", "-D__ARM_FP=0xc",
                     "-c", str(guard), "-o", str(base / "bad_dp.o")],
                    capture_output=True, text=True, check=False,
                )
                self.assertNotEqual(bad_dp.returncode, 0)
                self.assertIn("fpv5-sp-d16", bad_dp.stderr)

        # Unknown package
        bad_pkg = run_configure(["-DXIAOTAI_BEKEN_TARGET=bk7258", valid_abi, "-DXIAOTAI_TIRTC_PACKAGE=unknown-pkg"])
        self.assertNotEqual(bad_pkg.returncode, 0)

        # Tampered libTiRTC.a SHA-256
        with tempfile.TemporaryDirectory() as tmp_sdk:
            copied = Path(tmp_sdk) / "tirtc"
            shutil.copytree(ts.ROOT / self.entry["origin_path"], copied)
            (copied / "lib/libTiRTC.a").write_bytes(b"corrupted")
            bad_sha = run_configure(["-DXIAOTAI_BEKEN_TARGET=bk7258", valid_abi], sdk_override=copied.as_posix())
            self.assertNotEqual(bad_sha.returncode, 0)
            self.assertIn("SHA-256", bad_sha.stderr)

    def test_vendored_rejects_path_traversal_and_symlink_escape(self):
        src_dir = ts.ROOT / self.entry["origin_path"]
        with tempfile.TemporaryDirectory() as tmp:
            workspace = Path(tmp)
            outside = workspace / "outside_tirtc"
            shutil.copytree(src_dir, outside)

            # 1) '..' traversal in origin_path must be rejected even if check_vendored is called directly
            repo_a = workspace / "repo_a"
            (repo_a / "net/rtc").mkdir(parents=True)
            trav_data = copy.deepcopy(self.data)
            trav_data["vendored"][0]["origin_path"] = "../outside_tirtc"
            with self.assertRaisesRegex(ts.SourceError, "outside|invalid"):
                ts.check_vendored(trav_data, root=repo_a)

            # 2) '..' traversal in entry['files'] key must be rejected by verify_vendored
            bad_file_entry = copy.deepcopy(self.entry)
            bad_file_entry["files"]["../outside_tirtc/lib/libTiRTC.a"] = self.BK7258_LIB_SHA256
            with self.assertRaisesRegex(ts.SourceError, "outside|invalid"):
                ts.verify(bad_file_entry, outside)

            # 3) Symlinked vendored directory pointing outside repo root must be rejected by check and locate
            repo_b = workspace / "repo_b"
            (repo_b / "net/rtc").mkdir(parents=True)
            manifest_b = repo_b / "net/rtc/sources.json"
            shutil.copyfile(ts.MANIFEST, manifest_b)
            link_dir = repo_b / self.entry["origin_path"]
            link_dir.parent.mkdir(parents=True)
            link_dir.symlink_to(outside)
            with self.assertRaisesRegex(ts.SourceError, "outside"):
                ts.check_vendored(self.data, root=repo_b)
            chk_b = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest_b), "--root", str(repo_b), "check"],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(chk_b.returncode, 0)
            self.assertIn("outside", chk_b.stderr)
            loc_b = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest_b), "--root", str(repo_b), "locate", self.BK7258_ID],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(loc_b.returncode, 0)
            self.assertIn("outside", loc_b.stderr)

            # 4) Symlinked file inside vendored directory pointing outside repo root must be rejected
            repo_c = workspace / "repo_c"
            (repo_c / "net/rtc").mkdir(parents=True)
            manifest_c = repo_c / "net/rtc/sources.json"
            shutil.copyfile(ts.MANIFEST, manifest_c)
            copied_c = repo_c / self.entry["origin_path"]
            shutil.copytree(src_dir, copied_c)
            lib_c = copied_c / "lib/libTiRTC.a"
            lib_c.unlink()
            lib_c.symlink_to(outside / "lib/libTiRTC.a")
            with self.assertRaisesRegex(ts.SourceError, "outside"):
                ts.verify(self.entry, copied_c)
            with self.assertRaisesRegex(ts.SourceError, "outside"):
                ts.check_vendored(self.data, root=repo_c)
            chk_c = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest_c), "--root", str(repo_c), "check"],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(chk_c.returncode, 0)
            self.assertIn("outside", chk_c.stderr)

            # 5) CLI verify pointing to a directory outside --root must be rejected
            ver_out = subprocess.run(
                [sys.executable, str(ts.ROOT / "tools/tirtc_sources.py"),
                 "--manifest", str(manifest_c), "--root", str(repo_c),
                 "verify", self.BK7258_ID, str(outside)],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(ver_out.returncode, 0)
            self.assertIn("outside", ver_out.stderr)

    @unittest.skipUnless(shutil.which("cc"), "C compiler not installed")
    def test_invalid_jitter_macro_value_fails_compile(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "rtc_tirtc.o"
            cmd = [
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-DXIAOTAI_TIRTC_HAS_JITTER=2",
                f"-I{(ts.ROOT / 'net/rtc/tirtc/include').as_posix()}",
                f"-I{(ts.ROOT / 'net/rtc/tirtc/tests/fake').as_posix()}",
                f"-I{(ts.ROOT / 'net/rtc/include').as_posix()}",
                f"-I{(ts.ROOT / 'port/include').as_posix()}",
                f"-I{(ts.ROOT / 'port/host/include').as_posix()}",
                "-c", str(ts.ROOT / "net/rtc/tirtc/src/rtc_tirtc.c"),
                "-o", str(out),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("XIAOTAI_TIRTC_HAS_JITTER must be 0 or 1", res.stderr)


if __name__ == "__main__":
    unittest.main()
