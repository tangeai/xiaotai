"""Verify the shipped ACE86S SDK without the three private source checkouts."""
import hashlib
import importlib.util
import re
import sys
import tempfile
from unittest import mock
from pathlib import Path
import shutil
import subprocess
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "firmware/byle/br28/ace86s-xiaotai"
LIB = ROOT / "platforms/byle/third_party/tirtc/lib"


class ByleArchive(unittest.TestCase):
    def test_distribution_and_link_input(self):
        pin = tomllib.loads((ROOT / "third_party/tirtc.release.pin").read_text(encoding="utf8"))
        self.assertEqual([item["name"] for item in pin["libs"]], ["libTiRTC.a"])
        recipe = pin["recipe"]
        self.assertEqual(recipe["profile"], "standalone")
        self.assertNotIn("port_header", recipe)
        entry = pin["libs"][0]
        self.assertIn("br28_", entry["forbidden_import_prefixes"])
        self.assertIn("xiaotai_", entry["forbidden_import_prefixes"])
        self.assertEqual(set(entry["forbidden_imports"]),
                         {"tgtrp_stats_begin", "tgtrp_stats_end", "strndup", "_malloc_r"})
        self.assertEqual(ROOT / entry["path"], LIB)
        self.assertEqual(list(LIB.glob("*.a")), [LIB / entry["name"]])
        self.assertEqual(hashlib.sha256((LIB / entry["name"]).read_bytes()).hexdigest(),
                         entry["sha256"])
        inputs = (BOARD / "app/include_lib.inc").read_text().split()
        self.assertEqual([arg for arg in inputs if arg.endswith("libTiRTC.a")],
                         [f"apps/bylesdk/xiaotai_app/{entry['path']}/{entry['name']}"])
        script = (BOARD / "tools/build.sh").read_text()
        self.assertNotIn("patch_whip_trace", script)
        self.assertNotIn("libTiRTC.a", script)

    def test_public_headers_match_release(self):
        pin = tomllib.loads((ROOT / "third_party/tirtc.release.pin").read_text(encoding="utf8"))
        include = LIB.parent / "include/tirtc"
        text = (include / "tiRTC.h").read_text(encoding="utf8")
        components = dict(re.findall(r"#define\s+TIRTC_VERSION_(\w+)\s+(\d+)", text))
        version = ".".join(components[k] for k in ("MAJOR", "MINOR", "PATCH"))
        self.assertEqual(pin["version"].split("-")[0], version)
        for name in ("basedef.h", "tiRTC.h", "tirtc_jl701n.h"):
            self.assertEqual(hashlib.sha256((include / name).read_bytes()).hexdigest(),
                             pin["headers"][name])

    def test_stale_header_rejected_even_with_valid_archive(self):
        gate = self.load_gate()
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp) / LIB.parent.relative_to(ROOT)
            shutil.copytree(LIB.parent / "include", base / "include")
            shutil.copytree(LIB, base / "lib")
            with (base / "include/tirtc/tiRTC.h").open("ab") as f:
                f.write(b"/* stale */")
            with mock.patch.object(sys, "argv", ["gate", "--repo", tmp, "--nm", "nm"]), \
                    mock.patch.object(gate, "check_symbols", return_value=[]):
                with self.assertRaisesRegex(SystemExit, "tiRTC.h"):
                    gate.main()

    @staticmethod
    def load_gate():
        spec = importlib.util.spec_from_file_location(
            "gate", ROOT / "third_party/tools/check_tirtc_release.py")
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)
        return gate

    def test_rtc_wait_and_forbidden_imports(self):
        gate = self.load_gate()
        entry = dict(gate.parse_pin()["libs"][0], symbols=["jl701n_rtc_select"])
        good = ("rtc_port.o:\n-------- T jl701n_rtc_select\n U jl701n_select\n"
                " U jl701n_thread_reap_finished\nrtc_thread.o:\n U jl701n_rtc_select\n")
        with mock.patch.object(gate.subprocess, "run") as run:
            run.return_value.returncode = 0
            for output, valid in ((good, True), (good.replace(" T ", " U "), False),
                                  (good.replace("rtc_thread.o", "sock.o"), False),
                                  (good + " U br28_wx197_wait\n", False),
                                  (good + " w xiaotai_foo\n", False),
                                  (good + " U tgtrp_stats_end\n", False),
                                  (good + " U strndup\n", False),
                                  (good + " U _malloc_r\n", False)):
                run.return_value.stdout = output
                self.assertEqual(not gate.check_symbols("nm", LIB / "libTiRTC.a", entry), valid)

    def test_linker_rejects_stale_copies_or_modified_archives(self):
        spec = importlib.util.spec_from_file_location("link", BOARD / "tools/progress141_link.py")
        link = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(link)
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp).resolve()
            (repo / "third_party").mkdir()
            shutil.copyfile(ROOT / "third_party/tirtc.release.pin", repo / "third_party/tirtc.release.pin")
            target = repo / LIB.relative_to(ROOT) / "libTiRTC.a"
            target.parent.mkdir(parents=True)
            shutil.copyfile(LIB / target.name, target)
            self.assertEqual(link.check_tirtc(target, repo), link.sha(target))
            copy = repo / target.name
            shutil.copyfile(target, copy)
            with self.assertRaises(ValueError):
                link.check_tirtc(copy, repo)
            target.write_bytes(b"repacked")
            with self.assertRaises(ValueError):
                link.check_tirtc(target, repo)

    def test_diagnostics_only_transform_vendor_objects(self):
        for script in ("start209_link", "xbb7_link"):
            spec = importlib.util.spec_from_file_location(script, BOARD / f"tools/{script}.py")
            probe = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(probe)
            self.assertFalse(any(n.startswith(("rtc_", "tgtrp_", "ice_", "TiRtc", "Http", "do_http"))
                                 for n in probe.TARGETS))
            if script == "start209_link":
                self.assertEqual(set(probe.PINS), {"tcp.c.o", "tcp_in.c.o", "tcp_out.c.o"})

    def test_public_platform_settings_follow_init_contract(self):
        source = (ROOT / "platforms/byle/runtime/src/xiaotai_tirtc.c").read_text(encoding="utf8")
        self.assertLess(source.index("tgtrp_set_thread_stack_size(12 * 1024)"),
                        source.index("rc = TiRtcInit();"))
        self.assertIn("byle_thread_reap_finished();", source)
        threshold = "TiRtcSetAudioRedundancyLossThreshold(100)"
        self.assertEqual(source.count(threshold), 1)
        init = source.index("rc = TiRtcInit();")
        ready = source.index("s_initialized = true;", init)
        worker = source.index("rc = start_media_worker();", init)
        self.assertRegex(source[ready:worker], r"if \(TiRtcSetAudioRedundancyLossThreshold\(100\) != 100\)"
                         r"\s*\{\s*rc = -1;\s*goto rollback;\s*\}")

    def test_flat_archive_keeps_both_crc_implementations(self):
        ar = shutil.which("llvm-ar") or shutil.which("ar")
        if not ar:
            self.skipTest("requires ar or llvm-ar")
        names = subprocess.check_output([ar, "t", LIB / "libTiRTC.a"], text=True).splitlines()
        self.assertEqual(len(names), 110)
        # BR28 LTO resolves symbols in archive order.
        self.assertLess(names.index("svc.o"), names.index("taskq.o"))
        self.assertLess(names.index("rtc_crc32.o"), names.index("darray.o"))
        self.assertFalse(any(name.startswith("ts_") for name in names))
        self.assertTrue({"tiRTC.o", "taskq.o", "net_basic.o", "rtc_port.o"}.issubset(names))
        self.assertEqual(len({name.casefold() for name in names}), len(names))
        self.assertTrue(all(name.endswith(".o") for name in names))
        self.assertTrue({"crc32.o", "rtc_crc32.o", "platforms.o", "tiRTC.o",
                         "tgtrp.o", "tgtrp_session.o"}.issubset(names))


if __name__ == "__main__":
    unittest.main()
