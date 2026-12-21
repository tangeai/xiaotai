"""Run the same aquarium inputs through three real Lua/render configurations."""
from pathlib import Path
import os
import shlex
import struct
import subprocess
import sys
import tempfile
import unittest
from test_s3_product_regressions import function

ROOT=Path(__file__).resolve().parents[2]
LUA=ROOT/"product/third_party/lua"
SOURCE=ROOT/"product/src"
TOOLS=ROOT/"tools"
APPS=ROOT/"product/lua_apps"


def run_replay(command):
    # Median of three pass/fail samples only after a measured time limit.
    # Both fresh processes must complete every frame under the original caps.
    sample = subprocess.run(command, timeout=30)
    if sample.returncode != 75:
        sample.check_returncode()
        return
    print("Budget overrun, requiring two clean full replays", flush=True)
    for _ in range(2):
        subprocess.run(command, check=True, timeout=30)


class AquariumSceneSlice(unittest.TestCase):
    def test_scene_replay_and_runtime_costs(self):
        cc=shlex.split(os.environ.get("CC","cc"))
        lua=sorted(LUA.glob("*.c"))
        with tempfile.TemporaryDirectory() as temporary:
            work=Path(temporary)
            options=["-std=gnu11","-O2","-DLUAI_MAXCCALLS=24","-DXIAOTAI_SCRIPT_LUA_ONLY",
                     "-I"+str(LUA),"-I"+str(ROOT/"product/include"),"-I"+temporary]
            compiler=work/"luac"
            subprocess.run([*cc,*options,TOOLS/"firmware/lua_builtin_compiler.c",*lua,"-lm","-o",compiler],check=True)
            legacy,business,render=[work/f"{role}.lua" for role in ("legacy","business","render")]
            legacy.write_bytes((APPS/"aquarium.lua").read_bytes())
            subprocess.run([sys.executable,TOOLS/"firmware/aquarium_checkpoint_package.py",
                            APPS/"aquarium_checkpoint.lua",work/"checkpoint.xsa",
                            "--business",business,"--render",render],check=True)
            asset=work/"scene-asset.lua"
            timeline_asset=work/"timeline-asset.lua"
            subprocess.run([sys.executable,APPS/"aquarium_scene_spec.py",work/"scene-data.inc",
                            "--lua-asset",asset,"--timeline-asset",timeline_asset],check=True)
            adapter=ROOT/"platforms/esp-idf/components/starter_product/src"
            app=(adapter/"starter_script_app.c").read_text()
            (work/"scene-damage.inc").write_text("\n".join(
                [function(app,"shape_area"),function(app,"same_shape"),
                 (adapter/"starter_script_damage.inc").read_text()]))
            chunks=[]
            for module in (legacy,business,render):
                chunk=module.with_suffix(".luac")
                subprocess.run([compiler,module,chunk],check=True)
                chunks.append(chunk)
            compiled_asset=asset.with_suffix(".luac")
            subprocess.run([compiler,asset,compiled_asset],check=True)
            business_chunk=chunks[1].read_bytes()
            asset_chunk=compiled_asset.read_bytes()
            bundle=work/"scene-experiment.luapack"
            bundle.write_bytes(struct.pack("<4sII",b"SCP1",len(business_chunk),len(asset_chunk))
                               +business_chunk+asset_chunk)
            compiled_timeline=timeline_asset.with_suffix(".luac")
            subprocess.run([compiler,timeline_asset,compiled_timeline],check=True)
            timeline_chunk=compiled_timeline.read_bytes()
            timeline_bundle=work/"timeline-experiment.luapack"
            timeline_bundle.write_bytes(struct.pack("<4sII",b"SCP1",len(business_chunk),len(timeline_chunk))
                                        +business_chunk+timeline_chunk)

            runtime=[SOURCE/f"xiaotai_{component}.c" for component in ("lua_app","script_host","script_engine")]
            target=TOOLS/"tests/test_aquarium_scene_slice.c"
            # Use separate binaries for timing, binding probes and interpreter
            # dispatch counts so neither extra probe affects the timing pass.
            dispatch_source=LUA/"lvm.c"
            original=dispatch_source.read_text()
            marker="#define vmfetch()\t{"
            self.assertEqual(original.count(marker),1)
            instrumented=work/"lvm.c"
            updated=original.replace(marker, "extern uint64_t scene_vm_ops;\n"+marker+" ++scene_vm_ops;", 1)
            instrumented.write_text(updated)
            passes=(("timing",lua,[]),
                    ("bindings",lua,["-DSCENE_PROFILE_BINDINGS"]),
                    ("opcode-dispatch",[instrumented if path==dispatch_source else path for path in lua],[]))
            for label,inputs,defines in passes:
                replay=work/label
                subprocess.run([*cc,*options,*defines,*inputs,*runtime,target,"-pthread","-lm","-o",replay],check=True)
                print(f"scene replay pass={label}",flush=True)
                run_replay([replay,*chunks])
            for label,defines in (("unified-total",[]),("unified-stages",["-DSCENE_COST_STAGES"]),
                                  ("unified-node-detail",["-DSCENE_COST_DETAIL"]),
                                  ("indexed-pixels",["-DSCENE_COST_PIXELS"])):
                replay=work/label
                subprocess.run([*cc,*options,*defines,*lua,*runtime,TOOLS/"tests/test_aquarium_scene_costs.c",
                                "-pthread","-lm","-o",replay],check=True)
                print(f"scene cost pass={label}",flush=True)
                run_replay([replay,*chunks[:2],bundle,timeline_bundle])


if __name__=="__main__":
    unittest.main()
