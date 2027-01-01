# SPDX-License-Identifier: MIT
"""Offline Linux builder coverage. Never invoke dependency or model downloads."""
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_linux as linux  # noqa: E402

BASE = ["--board", str(ROOT / "boards/luckfox/pico-ultra-w/board.json"),
        "--product", str(ROOT / "products/companion/product.json")]


class XiaozhiBuild(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.out = Path(stack.enter_context(tempfile.TemporaryDirectory())).resolve()
        stack.enter_context(patch.dict(os.environ, SDK_ROOT=str(self.out), TIRTC=str(self.out)))
        stack.enter_context(patch.object(sys, "platform", "linux"))
        stack.enter_context(patch.object(linux, "prepare_lvgl"))
        stack.enter_context(patch.object(linux, "prepare_tirtc"))
        self.run = stack.enter_context(patch.object(subprocess, "run"))

    def build(self, *args):
        return linux.main([*BASE, "--out", str(self.out), *args])

    def test_model_to_cmake(self):
        for tier in ("tiny", "small"):
            with self.subTest(tier=tier):
                self.run.reset_mock()
                self.assertEqual(self.build("--kws-xiaozhi", tier, "--kws-phrase", "HH EY1"), 0)
                commands = [c.args[0] for c in self.run.call_args_list]
                fetch = commands[0]
                self.assertEqual(Path(fetch[1]), ROOT / "tools/firmware/fetch_xiaozhi_wake_models.py")
                self.assertEqual(fetch[fetch.index("--model") + 1], f"xzwk-v1-{tier}.xzwk")
                self.assertIn("--cache-dir", fetch)
                self.assertIn("-DXT_XIAOZHI_CACHE=" + fetch[fetch.index("--cache-dir") + 1],
                              commands[-2])
                self.assertEqual(Path(fetch[fetch.index("--embed-out") + 1]),
                                 self.out / f"generated/wake/xiaozhi_{tier}.c")
                self.assertTrue(all(c.kwargs["check"] for c in self.run.call_args_list))
                self.assertFalse(any("build-kws-runtime" in str(c) for c in commands))
                configure = commands[-2]
                self.assertEqual(configure[:2], ["cmake", "-S"])
                self.assertIn("-DXT_KWS=OFF", configure)
                self.assertIn(f"-DXT_KWS_XIAOZHI={tier}", configure)
                self.assertIn("-DXT_WAKE_PHRASE=HH EY1", configure)
                self.assertEqual(commands[-1][:2], ["cmake", "--build"])
                profile = json.loads((self.out / "generated/wake/profile.json").read_text())
                self.assertEqual(profile["name"], f"xiaozhi-{tier}")
                runtime = (self.out / "generated/wake/xiaozhi-manifest.txt").read_text()
                self.assertIn(f'model_sha256={profile["model_sha256"]}', runtime)

    def test_exclusive(self):
        for args in (["--kws-xiaozhi", "large"], ["--kws-xiaozhi", "tiny", "--kws"],
                     ["--kws-voice-r2", "--kws-xiaozhi", "small"], ["--kws-phrase", "ni hao"],
                     ["--kws-xiaozhi", "tiny", "--kws-phrase", "  "],
                     ["--kws-xiaozhi", "small", "--package", "test"]):
            with self.subTest(args=args), contextlib.redirect_stderr(io.StringIO()) as errors:
                with self.assertRaises(SystemExit) as failed:
                    self.build(*args)
                self.assertEqual(failed.exception.code, 2)
                self.assertIn("--kws-xiaozhi", errors.getvalue())
        self.run.assert_not_called()

    def test_verify_failure_stops_build(self):
        self.run.side_effect = subprocess.CalledProcessError(2, "model verification")
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.build("--kws-xiaozhi", "small")
        self.run.assert_called_once()

    def test_generate_only_and_default(self):
        self.assertEqual(self.build("--generate-only", "--kws-xiaozhi", "tiny"), 0)
        self.run.assert_called_once()
        self.run.reset_mock()
        self.assertEqual(self.build("--kws-xiaozhi", "tiny"), 0)
        self.assertIn("-DXT_WAKE_PHRASE=ni hao xiao tai", self.run.call_args_list[-2].args[0])
        self.run.reset_mock()
        self.assertEqual(self.build(), 0)
        commands = [c.args[0] for c in self.run.call_args_list]
        self.assertFalse(any("xiaozhi_wake_models" in str(c) for c in commands))
        self.assertIn("-DXT_KWS_XIAOZHI=OFF", commands[-2])
        self.assertIn("-DXT_KWS=OFF", commands[-2])


class LinuxCMake(unittest.TestCase):
    def check_rejection(self, expected, *options):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            linux.stage(Path(BASE[1]), Path(BASE[3]), out)
            result = subprocess.run(["cmake", "-S", str(ROOT / "firmware/linux/app"), "-B", folder,
                                     "-DXT_GENERATED=" + str(out / "generated"), *options],
                                    text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(expected, result.stderr)

    def test_reject_conflict_before_sdk_setup(self):
        self.check_rejection("XT_KWS and XT_KWS_XIAOZHI are mutually exclusive",
                             "-DXT_KWS=ON", "-DXT_KWS_XIAOZHI=tiny")

    def test_reject_unknown_tier_before_sdk_setup(self):
        self.check_rejection("XT_KWS_XIAOZHI must be OFF, tiny or small", "-DXT_KWS_XIAOZHI=large")


if __name__ == "__main__":
    unittest.main()
