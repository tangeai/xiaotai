"""Exercise the same C host through packages in both real source languages."""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from script_package import pack, verify
from script_app import console_commands, USB_APPEND_BYTES
from test_s3_product_regressions import function


class DualScriptHost(unittest.TestCase):
    def test_windows_checkout_preserves_script_packages(self):
        paths = subprocess.check_output(
            ["git", "ls-files", "--", "product/lua_apps/*.lua",
             "product/lua_apps/*.py", "product/python_apps/*.py"],
            cwd=ROOT, text=True,
        ).splitlines()
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(
                ["git", "-c", "core.autocrlf=true", "checkout-index",
                 f"--prefix={Path(tmp).as_posix()}/", "--", *paths],
                cwd=ROOT, check=True,
            )
            for path in paths:
                with self.subTest(path=path):
                    self.assertEqual((Path(tmp) / path).read_bytes().count(b"\r\n"), 0)
            source = (Path(tmp) / "product/lua_apps/aquarium.lua").read_bytes()
            self.assertEqual(len(source), 7215)
            package = pack("lua", "aquarm", 5, source, 1)
            self.assertEqual(hashlib.sha256(package).hexdigest(),
                             "ab0f6b7bcd4a65f4f7d61ac41bcecd75848d681848b8be89c0ea95b935f6b271")

    def test_bundle_permissions_and_versions(self):
        for engine in ("lua", "python"):
            data = pack(engine, "aquarm", 1, b"sample", 1)
            verify(data, hashlib.sha256(data).hexdigest())
            for index in (4, 5, 7, 17):
                wrong = bytearray(data)
                wrong[index] = 255
                with self.assertRaises(ValueError):
                    verify(wrong, hashlib.sha256(wrong).hexdigest())

    def test_real_engines_and_shared_host(self):
        c = shlex.split(os.environ.get("CC", "cc"))
        vendor = ROOT / "product/third_party"
        src = ROOT / "product/src"
        tests = ROOT / "product/tests"
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            flags = ["-std=gnu11", "-O2", "-I" + str(ROOT / "product/include")]
            parser = work / "parser"
            subprocess.run([*c, *flags, str(src / "xiaotai_script_host.c"),
                            str(tests / "test_script_host.c"), "-o", str(parser)], check=True)
            subprocess.run([parser], check=True)
            subprocess.run([*c, *flags, "-DXIAOTAI_SCRIPT_LUA_ONLY", str(src / "xiaotai_script_host.c"),
                            str(tests / "test_script_host.c"), "-o", str(parser)], check=True)
            subprocess.run([parser], check=True)
            lua = vendor / "lua"
            python = vendor / "micropython"
            sources = [*sorted(lua.glob("*.c")), *sorted((python / "py").glob("*.c")),
                       python / "port/mphalport.c", python / "shared/runtime/gchelper_generic.c",
                       *(src / f"xiaotai_{name}_app.c" for name in ("lua", "python")),
                       src / "xiaotai_script_host.c", src / "xiaotai_script_engine.c",
                       tests / "test_script_engine.c"]
            binary = work / "dual"
            checkpoint = work / "checkpoint"
            subprocess.run([*c, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY",
                            "-I" + str(lua), *map(str, sorted(lua.glob("*.c"))),
                            str(src / "xiaotai_lua_app.c"), str(src / "xiaotai_script_host.c"),
                            str(src / "xiaotai_script_engine.c"), str(tests / "test_lua_checkpoint.c"),
                            "-lm", "-o", str(checkpoint)], check=True)
            subprocess.run([checkpoint], check=True, timeout=30)
            subprocess.run([*c, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_LUA_GC_PROFILE", "-DXIAOTAI_SCRIPT_TEST_DIAGNOSTIC",
                           *("-I" + str(path) for path in (lua, python, python / "port")),
                           *map(str, sources), "-pthread", "-lm", "-o", str(binary)], check=True)
            compiler = work / "builtin-compiler"
            subprocess.run([*c, "-std=c99", "-O2", "-DLUAI_MAXCCALLS=24", "-I" + str(lua),
                            str(ROOT / "tools/firmware/lua_builtin_compiler.c"),
                            *map(str, sorted(lua.glob("*.c"))), "-lm", "-o", str(compiler)], check=True)
            built_in = work / "aquarium.luac"
            subprocess.run([compiler, ROOT / "product/lua_apps/aquarium.lua", built_in], check=True)
            files = []
            for engine, extension in (("lua", "lua"), ("python", "py")):
                source = ROOT / f"product/{engine}_apps/aquarium.{extension}"
                file = work / f"aquarium-{engine}.xsa"
                file.write_bytes(pack(engine, "aquarm", 5 if engine == "lua" else 2, source.read_bytes(), 1))
                files.append(file)
            self.replay_aquarium_checkpoint(work, c, flags, lua, src, tests, compiler, files[0])
            subprocess.run([binary, *files, built_in], check=True, timeout=30)
            self.replay_console(work, c, flags, lua, python, sources[:-1], files, built_in)
            lua_sources = [path for path in sources[:-1]
                           if python not in path.parents and path.name != "xiaotai_python_app.c"]
            self.replay_console(work, c, [*flags, "-DXIAOTAI_SCRIPT_LUA_ONLY"], lua, python,
                                lua_sources, files, built_in, lua_only=True)

    def replay_aquarium_checkpoint(self, work, cc, flags, lua, src, tests, compiler, legacy):
        source = ROOT / "product/lua_apps/aquarium_checkpoint.lua"
        package = work / "aquarium-checkpoint.xsa"
        business, render = (work / f"aquarium-{role}.lua" for role in ("business", "render"))
        subprocess.run([sys.executable, ROOT / "tools/firmware/aquarium_checkpoint_package.py",
                        source, package, "--business", business, "--render", render], check=True)
        verify(package.read_bytes(), hashlib.sha256(package.read_bytes()).hexdigest())
        chunks = []
        for module in (business, render):
            chunk = module.with_suffix(".luac")
            subprocess.run([compiler, module, chunk], check=True)
            chunks.append(chunk)
        fixture = work / "aquarium-checkpoint"
        subprocess.run([*cc, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY",
                        "-I" + str(lua), *sorted(lua.glob("*.c")),
                        src / "xiaotai_lua_app.c", src / "xiaotai_script_host.c",
                        src / "xiaotai_script_engine.c", tests / "test_aquarium_checkpoint.c",
                        "-pthread", "-lm", "-o", fixture], check=True)
        subprocess.run([fixture, legacy, package, *chunks], check=True, timeout=30)

        steady = (ROOT / "platforms/esp-idf/components/starter_product/src/starter_script_steady.inc").read_text()
        app = (ROOT / "platforms/esp-idf/components/starter_product/src/starter_script_app.c").read_text()
        (work / "checkpoint-recovery-state.inc").write_text(
            app[app.index("enum {\n    SCRIPT_RECOVERY_ATTEMPTS"):app.index("static EXT_RAM_BSS_ATTR scene_plan_t")])
        (work / "ui-production.inc").write_text("\n".join(function(steady, name) for name in (
            "frame_effects_current", "frame_scope_current", "checkpoint_rtc_scope", "checkpoint_touch_current", "cancel_expired_checkpoint_input",
            "record_cpu_pressure", "record_cpu_sample", "hold_steady_frame", "record_checkpoint_cost",
            "drop_checkpoint_display")) + "\n#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM\n" +
            "\n".join(function(steady, name) for name in (
                "checkpoint_job_layout_current", "checkpoint_job_current", "checkpoint_pending_matches",
                "checkpoint_can_abandon", "checkpoint_disposable_state", "discard_late_checkpoint_observation",
                "checkpoint_stale_display", "drop_stale_checkpoint_display",
                "discard_overtaken_approval_observation", "settle_checkpoint_miss",
                "request_checkpoint_recovery", "schedule_checkpoint_recovery", "finish_checkpoint_recovery")) +
            "\n#endif\n" + "\n".join(function(steady, name) for name in (
                "checkpoint_can_hold_render_cpu", "receive_checkpoint_frame", "service_steady_frame")))
        (work / "checkpoint-consent.inc").write_text(function(app, "starter_script_consent"))
        (work / "checkpoint-publish.inc").write_text("\n".join(function(app, name) for name in (
            "frame_trace_sample", "publish_steady_result")))
        (work / "checkpoint-worker.inc").write_text(
            "#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM\n" +
            "\n".join(function(app, name) for name in (
                "checkpoint_business_can_start", "admit_steady_vm", "left_steady_vm", "recover_checkpoint_worker")) +
            "\n#endif\n" + function(app, "step_checkpoint_worker"))
        startup = ROOT / "platforms/esp-idf/components/starter_product/src/starter_script_checkpoint_startup.inc"
        (work / "checkpoint-startup.inc").write_text(startup.read_text())
        ui_fixture = work / "aquarium-checkpoint-ui"
        subprocess.run([*cc, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY",
                        "-I" + str(lua), "-I" + str(work), *sorted(lua.glob("*.c")),
                        src / "xiaotai_lua_app.c", src / "xiaotai_script_host.c",
                        src / "xiaotai_script_engine.c", ROOT / "tools/tests/test_aquarium_checkpoint_ui.c",
                        "-lm", "-o", ui_fixture], check=True)
        subprocess.run([ui_fixture], check=True, timeout=30)
        scene_ui = work / "aquarium-scene-ui"
        scene_source, scene_chunk = work / "scene.lua", work / "scene.luac"
        subprocess.run([sys.executable, ROOT / "product/lua_apps/aquarium_scene_spec.py",
                        work / "scene-data.inc", "--lua-asset", scene_source], check=True)
        subprocess.run([compiler, scene_source, scene_chunk], check=True)
        subprocess.run([*cc, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_SCRIPT_LUA_ONLY",
                        "-DCONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM", "-DCONFIG_STARTER_SCRIPT_SCENE_AQUARIUM",
                        "-I" + str(lua), "-I" + str(work),
                        *sorted(lua.glob("*.c")), src / "xiaotai_lua_app.c", src / "xiaotai_script_host.c",
                        src / "xiaotai_script_engine.c", src / "xiaotai_script_scene.c",
                        ROOT / "tools/tests/test_aquarium_checkpoint_ui.c", "-lm", "-o", scene_ui], check=True)
        subprocess.run([scene_ui, chunks[0], scene_chunk], check=True, timeout=30)

    def replay_console(self, work, cc, flags, lua, python, sources, files, built_in, lua_only=False):
        components = ROOT / "platforms/esp-idf/components"
        switch = (components / "starter_product/src/starter_script_page.inc").read_text()
        product_src = components / "starter_product/src"
        product = (product_src / "starter_product.c").read_text()
        observation = (product_src / "starter_script_observation.inc").read_text()
        header = (product_src.parent / "include/starter_script_app.h").read_text()
        app_sample = header[header.index("typedef struct {\n    char id[") :
                            header.index("starter_script_observation_t starter_script_observe(")]
        app_sample = app_sample.replace("typedef struct {", "typedef struct starter_script_observation {", 1)
        metrics = product[product.index("enum { SCRIPT_METRIC_BUCKET_MS") :
                          product.index('#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP\n#include "starter_script_observation.inc"')]
        app = (components / "starter_product/src/starter_script_app.c").read_text()
        console = (components / "starter_console/src/starter_console.c").read_text()
        start = switch.index("enum { SCRIPT_UI_WAIT_US")
        end = switch.index("#else\nstatic void script_companion_async", start)
        owner = app[app.index("enum { SCRIPT_PACKAGE_IDLE") : app.index("static uint64_t s_load_queued")]
        app_functions = ("parse", "verify", "load_cached_package", "decode_hex", "starter_script_begin",
                         "starter_script_append", "install_package", "reserve_package_writer",
                         "starter_script_install", "rollback_package", "rollback_with_writer",
                         "starter_script_rollback_rom", "starter_script_set_frame_detail", "starter_script_rollback",
                         "package_available", "starter_script_available", "starter_script_observe",
                         "starter_script_print_observation", "checkpoint", "save_key")
        (work / "script_steady_mailbox.inc").write_text(
            app[app.index("typedef struct {\n    script_frame_scope_t scope;"):
                app.index("static size_t s_worker_memory")])
        (work / "script_startup_mailbox.inc").write_text(
            app[app.index("static uint64_t s_load_queued"):app.index("typedef struct {\n    script_frame_scope_t scope;")])
        (work / "script_steady_production.inc").write_text("\n".join([
            (product_src / "starter_script_compare.inc").read_text() if lua_only else "",
            (product_src / "starter_script_save.inc").read_text(),
            *(function(app, name) for name in (
                "flush_script_saves", "service_script_saves", "sample_startup_input", "submit_startup",
                "finish_startup", "publish_worker_result", "publish_startup", "prepare_first_frame",
                "frame_stamp", "frame_trace_sample", "log_frame_stage", "trace_frame_stage", "admit_steady_vm", "left_steady_vm")),
            "#ifdef XIAOTAI_SCRIPT_LUA_ONLY", function(app, "log_worker_switches"), "#endif",
            *(function(app, name) for name in (
                "publish_steady_result", "prepare_steady_frame", "starter_script_consent", "starter_script_attach")),
            (product_src / "starter_script_steady.inc").read_text().replace(
                '#include "starter_script_damage.inc"', (product_src / "starter_script_damage.inc").read_text()),
        ]))
        generated = work / "script_console_production.inc"
        compare_load = header[header.index("typedef struct {\n    uint64_t sampled_us;"):
                              header.index("esp_err_t starter_script_compare(const char *mode")]
        app_sources = [function(app, name) for name in app_functions]
        if lua_only:
            app_sources.insert(0, function(app, "unsupported_upload"))
        generated.write_text("\n".join([owner, function(app,"is_rom_package"),
            function(app,"select_rom_program"), function(app,"eligible_aquarium_rom"),
            function(app,"match_packed_aquarium_rom"), function(app,"resolve_aquarium_rom"), function(app,"startup_wait_us"),
            (product_src / "starter_script_compiled.inc").read_text(),
            "static script_compiled_key_t s_load_key; static bool s_load_compiled;",
            "static uint32_t s_cold_reopen_generation[SCRIPT_ROUTES];",
            function(app,"allow_cold_reopen"), function(app,"open_startup_app"),
            (product_src / "starter_script_trial.inc").read_text(),
            app_sample, compare_load if lua_only else "", switch[start:end], metrics, observation,
            *app_sources, function(console, "command_script_app")]))
        unpack = work / "fixture_unpack.c"
        host_source = next(path for path in sources if path.name == "xiaotai_script_host.c")
        unpack.write_text("#define script_host_unpack fixture_real_unpack\n" + host_source.read_text())
        sources = [unpack if path == host_source else path for path in sources]
        binary = work / "console-lifecycle"
        lua_source = ROOT / "product/lua_apps/aquarium.lua"
        source_bytes = lua_source.read_bytes()
        generic = work / "aquarium-distinct.xsa"
        assert source_bytes.endswith(b"\n")
        generic.write_bytes(pack("lua", "aquarm", 6, source_bytes[:-1] + b" ", 1))
        subprocess.run([*cc, *flags, "-DLUAI_MAXCCALLS=24", "-DXIAOTAI_LUA_GC_PROFILE",
                       f'-DXIAOTAI_AQUARIUM_SOURCE_SHA256="{hashlib.sha256(source_bytes).hexdigest()}"',
                       f"-DXIAOTAI_AQUARIUM_SOURCE_BYTES={len(source_bytes)}",
                       *(["-DCONFIG_STARTER_SCRIPT_DISPLAY_COMPARE=1"] if lua_only else []),
                       *(f"-I{path}" for path in (work, lua, python, python / "port", product_src.parent / "include")),
                       *map(str, sources), str(ROOT / "product/tests/test_script_console_lifecycle.c"),
                       "-pthread", "-lm", "-o", str(binary)], check=True)
        commands = ["observe missing", "script-app native", "drain", "aquarium-open", "drain",
                    "busy", "script-app companion", "observe ready", "drain", "save-faults", "frame 1 1 1",
                    *(["compare-window"] if lua_only else []),
                    "reattach-pending", "script-app metrics-reset", "drain", "stale", "observe stale",
                    "drain-empty", "observe ready", "script-app native", "drain"]
        identities = []
        for index, file in enumerate(files):
            data = file.read_bytes()
            digest = hashlib.sha256(data).hexdigest()
            identities.extend((file, digest))
            upload = list(console_commands(data, digest, "companion", append_bytes=USB_APPEND_BYTES))
            if lua_only and index:
                commands.extend((*upload[:-1], "reject-install", "observe ready"))
                continue
            if index == 0:
                for gate in ("expire-install", "expire-running-install", "fail-store-install"):
                    commands.extend((*upload[:-1], gate, "drain-empty"))
            commands.extend(("busy", *upload[:-1], "lost-install" if index else upload[-1],
                             "observe ready"))
            if index == 0:
                commands.append("check-compiled-cache")
            commands.extend(("script-app companion", "drain", f"frame {index+1} 0 {index+2}",
                             "script-app native", "drain"))
        installed = "frame 1 0 2" if lua_only else "frame 2 0 3"
        rolled_back = "frame 1 1 3" if lua_only else "frame 1 0 4"
        rollback = "script-app rollback companion rom" if lua_only else "script-app rollback companion"
        commands.extend(("restart", "observe missing", "aquarium-open", "drain",
                         *(["replay-captured-unpack", "reuse-cold-source", "refuse-cold-overruns"] if lua_only else []), installed,
                         "script-app native", "drain", "busy", rollback,
                         rollback,
                         *(["script-app profile all", "script-app profile off", "script-app profile sparse"] if lua_only else []),
                         "script-app companion", "drain", rolled_back,
                         "script-app native", "drain", "restart", "aquarium-open", "drain", rolled_back))
        generic_data = generic.read_bytes()
        generic_digest = hashlib.sha256(generic_data).hexdigest()
        if lua_only:
            commands.extend(("legacy-lua-replay-complete", "script-app native", "drain"))
            for corrupt_index in (16, len(generic_data)-1):
                damaged = bytearray(generic_data)
                damaged[corrupt_index] ^= 0x80
                upload = console_commands(bytes(damaged), generic_digest, "companion", append_bytes=USB_APPEND_BYTES)
                commands.extend((*list(upload)[:-1], "reject-corrupt-custom"))
            commands.extend((*console_commands(generic_data, generic_digest, "companion", append_bytes=USB_APPEND_BYTES),
                             "restart", "aquarium-open", "drain", "generic-cold-source", "reject-damaged-slot"))
        sequence = work / "replay.commands"
        sequence.write_text("\n".join(commands) + "\n")
        rom_bundle=work / "aquarium-default.xsa"
        data=pack("lua","aquarm",1,(ROOT / "product/lua_apps/aquarium.lua").read_bytes(),0x3b)
        rom_bundle.write_bytes(data)
        subprocess.run([binary, *identities, built_in, sequence, rom_bundle,
                        hashlib.sha256(data).hexdigest(), lua_source, generic, generic_digest],check=True,timeout=30)


if __name__ == "__main__":
    unittest.main()
