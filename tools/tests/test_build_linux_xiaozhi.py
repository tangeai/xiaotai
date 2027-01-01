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

    def test_product_words_and_override(self):
        product = self.out / "companion" / "product.json"
        product.parent.mkdir()
        data = json.loads(Path(BASE[3]).read_bytes())
        for words in ([], ["ni hao"], ["ni hao", "HH EY1"]):
            data["interaction"]["voice"]["local"] = {"wake_words": words}
            product.write_text(json.dumps(data), encoding="utf-8")
            for override in ("xiao zhi", ""):
                with self.subTest(words=words, override=override):
                    extra = ["--kws-phrase", override] if override else []
                    self.assertEqual(self.build("--product", str(product), "--kws-xiaozhi", "tiny", *extra), 0)
                    configure = self.run.call_args_list[-2].args[0]
                    self.assertIn("-DXT_WAKE_PHRASE=" + override, configure)
                    cmake = (self.out / "generated" / linux.gen.CMAKE_NAME).read_text()
                    self.assertIn(f'set(XIAOTAI_WAKE_WORDS "{";".join(words)}")', cmake)

    def test_product_does_not_select_a_backend(self):
        product = self.out / "companion" / "product.json"
        product.parent.mkdir()
        data = json.loads(Path(BASE[3]).read_bytes())
        data["interaction"]["voice"]["local"] = {"wake_words": ["ni hao"]}
        product.write_text(json.dumps(data), encoding="utf-8")
        for args, profile in (([], ""), (["--kws"], "legacy"), (["--kws-voice-r2"], "voice-r2")):
            self.run.reset_mock()
            self.assertEqual(self.build("--product", str(product), *args), 0)
            commands = [call.args[0] for call in self.run.call_args_list]
            self.assertFalse(any("xiaozhi_wake_models" in str(cmd) for cmd in commands))
            self.assertIn("-DXT_KWS_XIAOZHI=OFF", commands[-2])
            self.assertIn("-DXT_WAKE_PROFILE=" + profile, commands[-2])
            self.assertIn("-DXT_KWS=" + ("ON" if args else "OFF"), commands[-2])

    def test_exclusive(self):
        for args in (["--kws-xiaozhi", "large"], ["--kws-xiaozhi", "tiny", "--kws"],
                     ["--kws-voice-r2", "--kws-xiaozhi", "small"], ["--kws-phrase", "ni hao"],
                     ["--kws-xiaozhi", "tiny", "--kws-phrase", "  "],
                     ["--kws-xiaozhi", "tiny", "--kws-phrase", "ni3 hao"],
                     ["--kws-xiaozhi", "tiny", "--kws-phrase", "HH XX"],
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
        data = json.loads(Path(BASE[3]).read_bytes())
        local = data["interaction"]["voice"].get("local", {})
        fallback = "ni hao xiao tai"
        expected = "" if "wake_words" in local else fallback
        local.pop("wake_words", None)
        product = self.out / "companion" / "product.json"
        product.parent.mkdir()
        product.write_text(json.dumps(data), encoding="utf-8")
        for path, phrase in ((BASE[3], expected), (str(product), fallback)):
            with self.subTest(product=path):
                self.run.reset_mock()
                self.assertEqual(self.build("--product", path, "--kws-xiaozhi", "tiny"), 0)
                configure = self.run.call_args_list[-2].args[0]
                self.assertEqual([arg for arg in configure if arg.startswith("-DXT_WAKE_PHRASE=")],
                                 ["-DXT_WAKE_PHRASE=" + phrase])
        self.run.reset_mock()
        self.assertEqual(self.build(), 0)
        commands = [c.args[0] for c in self.run.call_args_list]
        self.assertFalse(any("xiaozhi_wake_models" in str(c) for c in commands))
        self.assertIn("-DXT_KWS_XIAOZHI=OFF", commands[-2])
        self.assertIn("-DXT_KWS=OFF", commands[-2])


class LinuxCMake(unittest.TestCase):
    def test_generated_product_reaches_private_definitions(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            data = json.loads(Path(BASE[3]).read_bytes())
            product = root / "companion" / "product.json"
            product.parent.mkdir()
            (root / "model.c").touch()
            (root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.16)
project(wake_config C)
include("${CMAKE_CURRENT_SOURCE_DIR}/generated/xiaotai_3_0.cmake")
include("${ROOT}/core/media/sense/xiaozhi.cmake")
add_library(media STATIC)
xt_add_xiaozhi(media model.c "${XT_WAKE_PHRASE}")
get_target_property(defs media COMPILE_DEFINITIONS)
file(WRITE "${CMAKE_BINARY_DIR}/defs" "${defs}")
""", encoding="utf-8")
            for words, override in (([], ""), (["ni hao"], ""), (["ni hao", "HH EY1"], ""),
                                    ([], "xiao zhi"), (["ni hao"], "xiao zhi")):
                data["interaction"]["voice"]["local"] = {"wake_words": words}
                product.write_text(json.dumps(data), encoding="utf-8")
                linux.stage(Path(BASE[1]), product, root)
                subprocess.run(["cmake", "-S", folder, "-B", str(root / "build"),
                                f"-DROOT={ROOT}", f"-DXT_WAKE_PHRASE={override}"],
                               capture_output=True, check=True)
                definitions = (root / "build/defs").read_text().split(";")
                phrases = "" if override else "".join(f'"{word}",' for word in words)
                self.assertIn("XT_WAKE_WORDS=" + phrases, definitions)
                self.assertIn("XT_WAKE_PHRASE=" + (f'"{override}"' if override else "NULL"), definitions)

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
