"""Exercise the timed checkpoint and effect ledger with two real Lua workers."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest
from test_s3_product_regressions import function

ROOT = Path(__file__).resolve().parents[2]
LUA = ROOT / "product/third_party/lua"
SOURCE = ROOT / "product/src"
TOOLS = ROOT / "tools"

class AquariumLease(unittest.TestCase):
    def test_production_lease_and_target_accounting_gate(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            cc = [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-O2",
                  "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY", "-I" + str(LUA),
                  "-I" + str(ROOT / "product/include")]
            lua = sorted(LUA.glob("*.c"))
            compiler = work / "luac"
            subprocess.run([*cc, *lua, TOOLS / "firmware/lua_builtin_compiler.c",
                            "-lm", "-o", compiler], check=True)
            subprocess.run([sys.executable, TOOLS / "firmware/aquarium_checkpoint_package.py",
                            ROOT / "product/lua_apps/aquarium_checkpoint.lua", work / "app.xsa",
                            "--business", work / "business.lua", "--render", work / "render.lua"], check=True)
            subprocess.run([compiler, work / "business.lua", work / "business.luac"], check=True)
            runtime = [SOURCE / f"xiaotai_{part}.c" for part in ("lua_app", "script_host", "script_engine", "script_lease")]
            adapter = ROOT / "platforms/esp-idf/components/starter_product/src/starter_script_profile.c"
            profile = adapter.read_text()
            state = profile[profile.index("typedef struct {"):
                            profile.index("/* Published media/network/UI workers")]
            (work / "profile-owner.inc").write_text(
                state + function(profile, "find_profile_slot") +
                function(profile, "starter_script_profile_begin") +
                function(profile, "starter_script_profile_end"))
            test = work / "leases"
            subprocess.run([*cc, *lua, *runtime, Path(__file__).with_suffix(".c"),
                            "-pthread", "-lm", "-o", test], check=True)
            subprocess.run([test, work / "business.luac"], check=True, timeout=20)
            guard = work / "owner"
            subprocess.run([*cc, "-I" + str(work), Path(__file__).with_name("test_aquarium_lease_profile.c"),
                            "-pthread", "-o", guard], check=True)
            subprocess.run([guard], check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()
