"""Verify the generic 2D scene runtime with a Lua car demo and the bundled aquarium."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
LUA = ROOT / "product/third_party/lua"
SOURCE = ROOT / "product/src"
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
from lua_app import unpack
from script_package import HEADER


class Scene2DRuntimeTest(unittest.TestCase):
    def test_car_demo_and_aquarium_hybrid_runtime(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            cc = [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-O2",
                  "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY",
                  "-I" + str(LUA), "-I" + str(ROOT / "product/include")]
            lua = sorted(LUA.glob("*.c"))
            compiler = work / "luac"
            subprocess.run([*cc, *lua, TOOLS / "firmware/lua_builtin_compiler.c",
                            "-lm", "-o", compiler], check=True)
            subprocess.run([sys.executable, TOOLS / "firmware/aquarium_checkpoint_package.py",
                            ROOT / "product/lua_apps/aquarium_checkpoint.lua", work / "app.xsa",
                            "--business", work / "business.lua", "--render", work / "render.lua"], check=True)
            subprocess.run([compiler, work / "business.lua", work / "business.luac"], check=True)
            bundle = (work / "app.xsa").read_bytes()
            payload = bundle[HEADER.size:]
            (work / "bundled.lua").write_bytes(unpack(payload) if bundle[6] else payload)
            subprocess.run([compiler, work / "bundled.lua", work / "bundled.luac"], check=True)
            subprocess.run([sys.executable, ROOT / "product/lua_apps/aquarium_scene_spec.py",
                            work / "scene-data.inc", "--lua-asset", work / "scene.lua"], check=True)
            subprocess.run([compiler, work / "scene.lua", work / "scene.luac"], check=True)
            subprocess.run([sys.executable, ROOT / "product/lua_apps/aquarium_sprite_pack.py",
                            "--raw", work / "sprites.bin"], check=True)

            runtime = [SOURCE / f"xiaotai_{p}.c" for p in ("lua_app", "script_host", "script_engine", "script_scene", "scene2d")]
            binary = work / "scene2d_test"
            subprocess.run([*cc, *lua, *runtime, Path(__file__).with_suffix(".c"),
                            "-lm", "-o", binary], check=True)
            subprocess.run([binary, ROOT / "product/lua_apps/car_demo.lua",
                            work / "business.luac", work / "scene.luac", work / "sprites.bin",
                            work / "bundled.luac"],
                           check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
