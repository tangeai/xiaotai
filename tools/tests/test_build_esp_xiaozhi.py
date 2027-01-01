# SPDX-License-Identifier: MIT
"""Shared device assembly, with the model fetch and SDK both offline."""
import contextlib
import io
import json
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build  # noqa: E402
import build_3_0 as idf  # noqa: E402

BOARD = ROOT / "boards/lckfb/szpi-esp32s3/board.json"
PRODUCT = ROOT / "products/companion/product.json"


class DeviceWake(unittest.TestCase):
    def dispatch(self, *options, board="lckfb-szpi-esp32s3"):
        out = io.StringIO()
        with patch.object(sys, "argv", ["build", "--board", board, "--dry-run", *options]), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            try:
                return build.main(), out.getvalue()
            except SystemExit as exc:
                return exc.code, out.getvalue()

    def test_dispatch(self):
        status, text = self.dispatch()
        self.assertEqual(status, 0)
        self.assertNotIn("--kws", text)
        for tier in ("tiny", "small"):
            status, text = self.dispatch("--kws-xiaozhi", tier, "--kws-phrase", " HH  EY1 ")
            self.assertEqual(status, 0)
            self.assertIn(f"--kws-xiaozhi {tier} --kws-phrase 'HH EY1'", text)

    def test_invalid(self):
        for options in (["--kws-xiaozhi", "large"], ["--kws-phrase", "ni hao"],
                        ["--kws-xiaozhi", "tiny", "--kws"],
                        ["--kws-voice-r2", "--kws-xiaozhi", "tiny"],
                        ["--kws-xiaozhi", "tiny", "--kws-phrase", "ni"],
                        ["--kws-xiaozhi", "tiny", "--kws-phrase", "ni;hao"]):
            with self.subTest(options=options):
                self.assertEqual(self.dispatch(*options)[0], 2)
        self.assertEqual(self.dispatch("--kws-xiaozhi", "tiny", board="lckfb-bk7258")[0], 2)

    def test_verification_failure_stops_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "out"
            args = ["build_3_0", "--board", str(BOARD), "--product", str(PRODUCT),
                    "--out", str(out), "--generate-only", "--tirtc-dir", "", "--kws-xiaozhi", "tiny"]
            with patch.object(sys, "argv", args), contextlib.redirect_stderr(io.StringIO()), \
                    patch.object(subprocess, "run", side_effect=subprocess.CalledProcessError(2, "fetch")), \
                    self.assertRaises(SystemExit) as err:
                idf.main()
            self.assertEqual(err.exception.code, 2)
            self.assertFalse((out / "project").exists())

    def test_implicit_output_removed_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "automatic"
            out.mkdir()
            with patch.object(tempfile, "mkdtemp", return_value=str(out)), \
                    patch.object(subprocess, "run", side_effect=subprocess.CalledProcessError(1, "fetch")), \
                    self.assertRaises(ValueError):
                idf.stage(BOARD, PRODUCT, None, None, kws_xiaozhi="tiny")
            self.assertFalse(out.exists())

    def test_no_ai_no_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            with patch.object(subprocess, "run") as fetch:
                self.assertFalse(idf.esp_idf_project.stage_wake(
                    Path(tmp), {"features": ["call"]}, "small", "ni hao"))
                fetch.assert_not_called()

    def test_reconfigure(self):
        # Configure the actual staged application and media component twice
        # with the same cache. Only the SDK component registry is replaced.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = root / "project"
            generated = project / "generated"
            generated.mkdir(parents=True)
            shutil.copy(idf.IDF / "app/CMakeLists.txt", project)
            stub = root / "tools/cmake"
            stub.mkdir(parents=True)
            (stub / "project.cmake").write_text("""
set(ESP_PLATFORM ON)
set(COMPONENT_LIB media)
function(idf_component_register)
    add_library(media STATIC ${media_sources})
endfunction()
include("${XIAOTAI_ROOT}/core/media/CMakeLists.txt")
get_target_property(src media SOURCES)
get_target_property(defs media COMPILE_DEFINITIONS)
file(WRITE "${CMAKE_BINARY_DIR}/selection" "${src}\n${defs}")
""")
            (generated / "xiaozhi_tiny.c").write_text("const int model = 1;")
            for tier, phrase, words, ai, expected in (
                    ("tiny", "ni hao", "xiao zhi", 1, "ni hao"),
                    ("tiny", "", "xiao zhi", 1, "xiao zhi"),
                    ("tiny", "", "", 1, None),
                    ("tiny", "ni hao", "", 0, None),
                    ("", "", "", 1, None)):
                with self.subTest(tier=tier, phrase=phrase, words=words, ai=ai):
                    config = f'set(XIAOTAI_FEATURE_AI_TALK {ai})\n'
                    if tier:
                        config += (f'set(XT_KWS_XIAOZHI {tier})\nset(XT_WAKE_PHRASE "{phrase}")\n'
                                   f'set(XIAOTAI_WAKE_WORDS "{words}")\n')
                    (generated / idf.gen.CMAKE_NAME).write_text(config)
                    cmd = ["cmake", "-S", str(project), "-B", str(root / "build"),
                           f"-DXIAOTAI_ROOT={ROOT}", "-DXT_KWS_XIAOZHI=small", "-DXT_WAKE_PHRASE=stale"]
                    run = subprocess.run(cmd, env=dict(os.environ, IDF_PATH=tmp, XIAOTAI_TIRTC_DIR=""),
                                         capture_output=True, text=True)
                    self.assertEqual(run.returncode, 0, run.stderr)
                    result = (root / "build/selection").read_text()
                    self.assertNotIn("stale", result)
                    self.assertEqual("wake_xiaozhi.c" in result, bool(expected))
                    self.assertEqual("XT_DEVICE_WAKE" in result, bool(expected))
                    if expected:
                        self.assertIn("project/generated/xiaozhi_tiny.c", result)
                        self.assertIn(expected, result)
                        if not phrase:
                            self.assertNotIn("ni hao", result)

    def test_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            product = root / "companion/product.json"
            product.parent.mkdir()
            data = json.loads(PRODUCT.read_bytes())
            voice = data["interaction"]["voice"]
            for words in (None, [], ["ni hao", "HH EY1"]):
                if words is None:
                    voice.pop("local", None)
                else:
                    voice["local"] = {"wake_words": words}
                product.write_text(json.dumps(data), encoding="utf-8")
                for tier, phrase in (("tiny", "xiao zhi"), ("small", None), (None, None)):
                    with self.subTest(words=words, tier=tier):
                        out = root / f"stage-{words}-{tier}"
                        args = ["build_3_0", "--board", str(BOARD), "--product", str(product),
                                "--out", str(out), "--generate-only", "--tirtc-dir", ""]
                        if tier:
                            args += ["--kws-xiaozhi", tier]
                        if phrase:
                            args += ["--kws-phrase", phrase]
                        def embed(command, check):
                            self.assertTrue(check)
                            source = Path(command[command.index("--embed-out") + 1])
                            source.parent.mkdir(parents=True, exist_ok=True)
                            source.write_text("_Alignas(16) const unsigned char xiaozhi_wake_model[16] = {0};")

                        with patch.object(sys, "argv", args), contextlib.redirect_stderr(io.StringIO()), \
                                patch.object(subprocess, "run", side_effect=embed) as run:
                            self.assertEqual(idf.main(), 0)
                        config = (out / "project/generated" / idf.gen.CMAKE_NAME).read_text()
                        if words is None:
                            self.assertNotIn("XIAOTAI_WAKE_WORDS", config)
                        else:
                            self.assertIn(f'set(XIAOTAI_WAKE_WORDS "{";".join(words)}")', config)
                        if not tier or (words == [] and not phrase):
                            run.assert_not_called()
                            self.assertNotIn("XT_KWS", config)
                            self.assertNotIn("XT_WAKE_PHRASE", config)
                            continue
                        cmd = run.call_args.args[0]
                        self.assertTrue(run.call_args.kwargs["check"])
                        self.assertEqual(Path(cmd[1]), ROOT / "tools/firmware/fetch_xiaozhi_wake_models.py")
                        self.assertEqual(cmd[cmd.index("--model") + 1], f"xzwk-v1-{tier}.xzwk")
                        name = f"project/generated/xiaozhi_{tier}.c"
                        self.assertEqual(Path(cmd[cmd.index("--embed-out") + 1]), out / name)
                        staged = idf._staged_paths(out)
                        self.assertIn(name, staged)
                        self.assertTrue(idf._generated_file(name, staged))
                        self.assertFalse(idf._generated_file("build/xiaozhi/rogue.c", staged))
                        if (out / "build").exists():
                            shutil.rmtree(out / "build")
                        self.assertTrue((out / name).is_file())
                        self.assertIn(f'set(XT_KWS_XIAOZHI "{tier}")', config)
                        default = "ni hao xiao tai" if words is None else ""
                        self.assertIn(f'set(XT_WAKE_PHRASE "{phrase or default}")', config)


if __name__ == "__main__":
    unittest.main()
