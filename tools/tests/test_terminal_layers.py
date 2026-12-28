# SPDX-License-Identifier: MIT
"""Ownership checks for the terminal profile, in addition to the global rules."""
import hashlib
import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class TerminalLayers(unittest.TestCase):
    def sources(self, prefix):
        files = sorted(p for p in (ROOT / prefix).rglob("*")
                       if p.suffix in {".h", ".c", ".cpp", ".inc"} and
                       not ({"tests", ".deps", "third_party"} & set(p.parts)))
        self.assertTrue(files, prefix)
        return [(p.relative_to(ROOT), p.read_text(encoding="utf-8")) for p in files]

    def test_linux_launcher_uses_public_process_entry(self):
        main = (ROOT / "firmware/linux/app/main.c").read_text("utf-8")
        boot = (ROOT / "core/cloud/assembly/live_process.c").read_text("utf-8")
        self.assertIn('#include "xiaotai/app_start.h"', main)
        self.assertIn("xiaotai_app_process_t hooks", main)
        self.assertIn("return xiaotai_app_run_process(&hooks);", main)
        self.assertNotRegex(main + boot, r"live_process\.h|xt_live_process|xt_process_t")
        self.assertFalse((ROOT / "core/cloud/assembly/live_process.h").exists())

    def test_live_startup_has_no_parallel_module_registry(self):
        for name in ("common/framework/include/xiaotai/runtime.h",
                     "common/framework/src/runtime.c"):
            self.assertFalse((ROOT / name).exists(), name)
        boot = (ROOT / "core/cloud/assembly/live_process.c").read_text("utf-8")
        start = (ROOT / "assembly/live_start.c").read_text("utf-8")
        project = (ROOT / "firmware/linux/app/CMakeLists.txt").read_text("utf-8")
        self.assertEqual(project.split().count("assembly/live_start.c"), 1)
        for filename in ("live_start.c", "live_process.c"):
            self.assertEqual(project.count("core/cloud/assembly/" + filename), 1)
        fg = (ROOT / "app/companion_ui/terminal/foreground.c").read_text("utf-8")
        self.assertIn("hooks->listen(xt_console_request)", fg)
        self.assertIn("xt_live_present()", fg)
        self.assertNotRegex(boot, r"xt_console_request|xt_live_present|xt_live_ui_")
        self.assertIn(".shutdown = live_local_shutdown", boot)
        self.assertIn("xiaotai_app_run_process(", boot)
        self.assertNotRegex(boot, r"xiaotai/\w+_assembly\.h")
        self.assertLess(boot.index("ui.shutdown()"), boot.index("xiaotai_framework_reset()"))
        self.assertNotIn("void xiaotai_app_start(", boot)
        self.assertIn("xiaotai_app_start(", boot)
        self.assertIn('#include "xiaotai/app_start.h"', start)
        self.assertIn("void xiaotai_app_start(", start)
        self.assertIn("xiaotai_live_business_install(xiaotai_net_live_snapshot, &pump)", start)
        for name in ("hal/src/integrated_entry.c", "firmware/linux/app/main.c",
                     "port/linux/launch.h"):
            body = (ROOT / name).read_text("utf-8")
            self.assertNotRegex(body, r"xiaotai/runtime\.h|xiaotai_runtime_t|xiaotai_entry_module", name)

    def test_ui_contract_is_independent_of_the_wifi_driver(self):
        root = ROOT / "common/framework/include/xiaotai"
        self.assertFalse((root / "terminal_endpoints.h").exists())
        for name in ("companion_assembly.h", "surface.h", "monitor_view.h",
                     "provisioning_types.h", "ui_details.h"):
            self.assertFalse((root / name).exists(), name)
        platform = (ROOT / "app/ui_core/src/lvgl/ui_lvgl_port.c").read_text("utf-8")
        self.assertIn("xiaotai_ui_surface_t", platform)
        self.assertIn("->ops.present(", platform)
        self.assertNotIn("xt_surface_present(", platform)
        self.assertEqual(list(root.glob("terminal_*.h")), [])
        self.assertFalse((root / "video_view.h").exists())
        for path in self.ui_sources():
            self.assertNotRegex(path.read_text("utf-8"),
                                r"media_(?:async|analysis)\.h|video_canvas\.h|AppVideoFrameInfo|xiaotai_media_view_copy|app_video_copy_latest|xiaotai_video_copy_latest")
        for path in (*root.glob("ui_*.h"), *self.ui_sources(),
                     *(ROOT / "app/companion_ui/terminal").glob("panel*.h")):
            body = path.read_text("utf-8")
            self.assertNotRegex(body, r"port/wifi|XtWifi|XtNetworkSnapshot|XT_WIFI_", str(path))
            self.assertNotRegex(body, r"\b(?:app_model_|app_network_|app_wakeword_|app_recognition_|"
                                      r"app_ui_submit\(|app_ui_snapshot\(|vision_monitor_snapshot\()", str(path))

    def ui_sources(self):
        return (ROOT / path for path, _ in self.sources("app/companion_ui") if path.suffix == ".c")

    def test_shared_impl_and_private_driver_boundary(self):
        owner = ROOT / "core/live/src/live_business.c"
        for entry in ("xiaotai_ui_post", "xiaotai_ui_snapshot", "xiaotai_ui_post_wifi_local"):
            definition = re.compile(rf"\bxiaotai_err_t\s+{entry}\s*\([^;{{}}]*\)\s*\{{")
            self.assertEqual([p for p, body in self.sources("core/live") if definition.search(body)],
                             [owner.relative_to(ROOT)], entry)
        for path in ("app/companion_ui/src/companion_ui.c", "app/companion_ui/terminal/snapshot.c"):
            ui = (ROOT / path).read_text("utf-8")
            self.assertIn("companion_post_action(", ui)
            self.assertNotIn("xiaotai_ui_post(", ui)
        actions = (ROOT / "app/companion_ui/src/companion_actions.c").read_text("utf-8")
        self.assertIn("xiaotai_ui_post(&req)", actions)
        self.assertIn("companion_wipe(&req.invite", actions)
        for path, body in self.sources("hal/src"):
            self.assertNotRegex(body, r'\b(?:xt_port_av|xt_panel_present)\s*\(', str(path))
        for path in ("hal/src/integrated_av.c", "hal/src/panel.c", "core/live/src/live_business.c",
                     "core/live/src/live_session_local.c"):
            body = (ROOT / path).read_text("utf-8")
            self.assertNotIn("port/kv.h", body)
            self.assertNotIn("av_driver.h", body)
        self.assertFalse((ROOT / "common/framework/src/resource_leases.inc").exists())

    def test_persisted_face_keys_match_the_packaged_source_record(self):
        base = ROOT / "app/companion_ui"
        source = json.loads((base / "large/third_party/xiaotai-face-source.json").read_text("utf-8"))
        payload = (base / "large" / source["license_file"]).read_bytes().replace(b"\r\n", b"\n")
        self.assertEqual(hashlib.sha256(payload).hexdigest(), source["license_sha256"])
        self.assertFalse((base / "large" / source["adapted_file"]).exists())
        # The final two animation states were never selectable home settings.
        keys = re.findall(r'\{"([a-z]+)",', (base / "src/companion_faces.h").read_text("utf-8"))
        self.assertTrue(keys)
        self.assertEqual(keys + ["listening", "ambient"], source["expression_keys"])

    def test_platform_independence(self):
        for path, body in self.sources("port/linux"):
            self.assertNotIn("xiaotai_product_config.h", body, str(path))
        for path, body in self.sources("app/companion_ui"):
            self.assertNotRegex(body, r"(?i)\b(?:luckfox|rv1106)\b|(?:PAGE_[WH]|width|height)\s*(?:[!=><]=?)?\s*\b720\b", str(path))

    def test_pcm_lock_is_scoped_to_pcm_lifecycle(self):
        source = (ROOT / "port/linux/rv1106/av.c").read_text("utf-8")
        for name in ("open_device", "close_device", "take_from_oem", "return_to_oem"):
            body = source.split(f"static int {name}(", 1)[1].split("\n}", 1)[0]
            self.assertNotIn("pthread_rwlock_wrlock(&g.pcm)", body, name)
        for name in ("start_pipeline", "stop_pipeline"):
            body = source.split(f" {name}(", 1)[1].split("\n}", 1)[0]
            self.assertIn("pthread_rwlock_wrlock(&g.pcm)", body, name)
            self.assertIn("pthread_rwlock_unlock(&g.pcm)", body, name)

    def test_buffers_and_capture_lifetime(self):
        for prefix in ("app/companion_ui", "net/api/src"):
            for path, body in self.sources(prefix):
                self.assertNotRegex(body, r"\b(?:calloc|malloc|free)\s*\(", str(path))
        av = (ROOT / "port/linux/rv1106/av.c").read_text(encoding="utf-8")
        self.assertNotIn("setenv(", av)
        video = av.split("static int read_video(", 1)[1].split("\n}", 1)[0]
        self.assertLess(video.index("pthread_mutex_trylock(&g.lock)"), video.index("read_video_locked("))
        self.assertLess(video.index("read_video_locked("), video.index("pthread_mutex_unlock(&g.lock)"))

    def test_display(self):
        for path, body in self.sources("app/companion_ui"):
            self.assertNotRegex(body, r"/dev/|/sys/|/userdata/|\b(?:pthread_|RK_MPI_|TiRtc|curl_|cJSON|mosquitto_)", str(path))
            self.assertNotRegex(body, r'#include\s*[<"](?:linux/|xiaotai/hal)', str(path))
            for header in re.findall(r'#include\s*[<"]xiaotai/port/([^">]+)', body):
                self.assertIn(header, {"atomic.h", "err.h", "mem.h", "os.h", "log.h"}, str(path))
                if "terminal" in path.parts:
                    self.assertEqual((path.name, header), ("projector.c", "os.h"))
        profile = ROOT / "port/linux/rv1106"
        panel = (profile / "display.c").read_text(encoding="utf-8")
        self.assertIn("FBIOGET_VSCREENINFO", panel)
        self.assertNotRegex(panel, r"\blv_\w+")
        self.assertIn("xiaotai_hal_display", (ROOT / "hal/src/surface.c").read_text(encoding="utf-8"))

    def test_device_settings(self):
        for path, body in self.sources("app/companion_ui"):
            self.assertNotRegex(body, r"\b(?:xt_surface_brightness|ui_platform_brightness|set_backlight)\b", str(path))
        capture = (ROOT / "core/media/sense/capture.c").read_text(encoding="utf-8")
        self.assertNotRegex(capture, r"\b(?:calloc|malloc|free)\s*\(")
        self.assertIn("XIAOTAI_MEM_BULK", capture)

    def test_media(self):
        for path, body in self.sources("core/media/stream"):
            self.assertNotRegex(body, r"\b(?:RK_MPI|TiRtc|mosquitto_|curl_|rk_aiq|pthread_|cJSON)", str(path))
        av = (ROOT / "port/linux/rv1106/av.c").read_text(encoding="utf-8")
        self.assertIn("RK_MPI_VENC_GetStream", av)
        self.assertNotRegex(av, r"\b(?:opus_|TiRtc|cJSON|DEVICE_BUSINESS_|app_ui_|lv_)")

    def test_owner(self):
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r'#include\s*[<"]xiaotai/(?:panel|hal|integrated_av|wifi_manager|port/kv)\.h', str(path))
            self.assertNotRegex(body, r"/v1/|/userdata/|/dev/|\b(?:pthread_|TiRtc|mosquitto_|curl_|cJSON|RK_MPI|lv_)", str(path))
            self.assertNotRegex(body, r'\b(?:xiaotai_kv_|xiaotai_activity_)', str(path))
        state = "\n".join(body for path, body in self.sources("core/live/src")
                          if (path.name.startswith("live_session") or path.name == "session_lease.c")
                          and not path.name.endswith("_test.c"))
        start = (ROOT / "assembly/live_start.c").read_text("utf-8")
        stop = (ROOT / "core/cloud/assembly/live_process.c").read_text("utf-8")
        settings = (ROOT / "common/framework/src/settings.c").read_text("utf-8")
        self.assertIn(".flush = kv_flush", settings)
        self.assertIn("return xiaotai_kv_flush(timeout_ms);", settings)
        main = (ROOT / "firmware/linux/app/main.c").read_text("utf-8")
        self.assertIn("xt_station_open(o->fingerprint, o->station,", main)
        self.assertIn("xt_managed_station_configure(mac)", (ROOT / "net/linux/station.c").read_text("utf-8"))
        cloud = (ROOT / "core/cloud/assembly/live_start.c").read_text("utf-8")
        self.assertLess(cloud.index("xiaotai_preferences_flush("), cloud.index("xiaotai_preferences_reset("))
        self.assertIn(".uninstall = xiaotai_live_ui_surface_uninstall", start)
        self.assertIn(".close = xiaotai_live_surface_close", start)
        self.assertIn("uninstall_surface = io->uninstall", stop)
        self.assertIn("close_surface = io->close", stop)
        self.assertLess(stop.index("ui.shutdown()"), stop.index("uninstall_surface()"))
        self.assertLess(stop.index("uninstall_surface()"), stop.index("close_surface()"))
        self.assertLess(stop.index("xiaotai_framework_reset("), stop.index("xiaotai_live_start_reset("))
        state += start + cloud
        for name in ("xiaotai_preferences_flush", "xiaotai_lease_request", "xiaotai_lease_snapshot",
                     "xiaotai_lease_cancel", "xiaotai_lease_confirm_return", "xiaotai_lease_confirm_recovery"):
            self.assertIn(name, state)

    def test_minimal_startup_and_public_boundaries(self):
        for path, body in self.sources("firmware/linux"):
            if "xiaotai-linux-sample" in path.parts:
                continue
            for header in re.findall(r'#\s*include\s*[<"](xiaotai/[^">]+)[">]', body):
                if path == Path("firmware/linux/app/main.c") and header == "xiaotai/app_start.h":
                    continue
                self.assertTrue(header.startswith("xiaotai/port/"), (path, header))
            self.assertNotRegex(body, r'\b(?:xiaotai_hal_|xiaotai_net_|xt_hal_|xt_link_|app_ui_|xt_cloud_)', str(path))
        headers = ROOT / "common/framework/include/xiaotai"
        self.assertTrue((headers / "ui_contract.h").is_file())
        details = (ROOT / "app/companion_ui/terminal/panel_state.h").read_text("utf-8")
        self.assertIn("xiaotai_ui_snapshot_t live;", details)
        self.assertIn("xiaotai_ui_settings_view_t settings;", details)
        self.assertNotIn("XT_FOR_EACH_ACTION", details)
        panel = "\n".join((ROOT / "app/companion_ui/src" / name).read_text("utf-8")
                          for name in ("companion_ui.c", "companion_modes.h"))
        for command in ("WECHAT_VIDEO_DIAL", "SETTING_SET", "ROOM_JOIN_INVITE",
                        "ROOM_CREATE_OPEN", "ROOM_CREATE_PROTECTED", "CALL_MIC_TOGGLE",
                        "CALL_CAMERA_TOGGLE", "CONTACTS_REFRESH"):
            self.assertIn("XIAOTAI_UI_" + command, panel)
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r'\b(?:xt_endpoints_read|xt_cloud_decode|xt_notice_read|XtLinkConfig|XtEndpoints)\b', str(path))
            self.assertNotRegex(body, r'#include\s*[<"]xiaotai/(?:rtc_backend|api|terminal_wire)\.h', str(path))

    def test_local_panel_does_not_publish_another_command_bus(self):
        headers = ROOT / "common/framework/include/xiaotai"
        for path in [headers / "ui_contract.h", *self.ui_sources(),
                     *(ROOT / "app/companion_ui/terminal").glob("*.h")]:
            text = path.read_text("utf-8")
            for token in ("AppUiRequest", "AppUiAction", "APP_UI_ACT_", "xiaotai_ui_companion_post"):
                self.assertNotIn(token, text, f"{token} must remain private to the owner: {path}")
        for file in ("src/companion_ui.c", "terminal/console.c"):
            text = (ROOT / "app/companion_ui" / file).read_text("utf-8")
            for name in ("AI_START", "HANGUP", "ROOM_TALK", "BIND_CONFIRM",
                         "ANSWER", "REJECT", "CONTACTS_REFRESH", "ROOM_SYNC"):
                self.assertIn("XIAOTAI_UI_" + name, text)

    def test_standard_frames_bypass_the_business_owner(self):
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r"\b(?:XtFrameExchange|XtLinkFrame|xt_stream_packet_t|xt_terminal_frame|"
                                      r"xt_stream_(?:pop|peek|receive)|app_video_submit|xiaotai_media_(?:take|submit))\b",
                                str(path))
        for header in ("core/media/include/xiaotai/media_async.h",
                       "net/api/include/xiaotai/terminal_runtime.h"):
            self.assertFalse((ROOT / header).exists(), header)
        for header in ("core/media/include/xiaotai/media_frame.h",
                       "core/media/include/xiaotai/media_control.h",
                       "core/media/include/xiaotai/media_analysis.h",
                       "net/api/include/xiaotai/cloud_service.h"):
            self.assertNotRegex((ROOT / header).read_text(encoding="utf-8"),
                                r"\b(?:xt_stream_packet_t|app_video_submit|XtLinkFrame|XtFrameExchange)\b", header)
        analysis = (ROOT / "core/media/include/xiaotai/media_analysis.h").read_text(encoding="utf-8")
        self.assertIn("xiaotai_media_analyzer_t", analysis)
        self.assertNotRegex(analysis, r"\b(?:xiaotai_media_(?:take|submit|frame_t)|xt_stream_(?:pop|peek|receive))\b")
        for path, body in self.sources("core/desk/companion"):
            self.assertNotIn("xiaotai/media_analysis.h", body, str(path))
        link = (ROOT / "net/api/src/live_pump.c").read_text(encoding="utf-8")
        self.assertIn('#include "xiaotai/media_frame.h"', link)
        for api in ("xiaotai_media_take", "xiaotai_media_submit"):
            self.assertRegex(link, rf"\b{api}\s*\(")

    def test_network_uses_the_registered_station_port(self):
        for path, body in self.sources("net/api/src"):
            self.assertNotRegex(body, r'\bxt_hal_wifi_|xiaotai/(?:hal|wifi_manager)\.h', str(path))
            self.assertNotIn("xiaotai/port/wifi", body, str(path))
        runtime = (ROOT / "core/cloud/station/live_station.c").read_text(encoding="utf-8")
        self.assertNotRegex(runtime, r'xiaotai/(?:port/|net\.h|hal\.h)|xiaotai_entry_options_t|xiaotai_product_config')
        adapter = (ROOT / "net/src/live_profiles.c").read_text(encoding="utf-8")
        start = (ROOT / "assembly/live_start.c").read_text("utf-8")
        self.assertNotRegex(runtime, r"xiaotai_net_live_|xiaotai/(?:\w+_assembly|net_live)\.h")
        self.assertIn("xiaotai_live_station_bind(", runtime)
        for entry in ("profiles", "profile_submit", "profile_row", "retry"):
            self.assertIn("station." + entry.removeprefix("profile_"), runtime)
            self.assertIn("xiaotai_net_live_" + entry, start)
            self.assertIn("xiaotai_net_live_" + entry, adapter)
        for entry in ("profiles", "profile_submit", "profile_row"):
            self.assertIn("xiaotai_net_" + entry + "(", adapter)
        self.assertNotIn("xiaotai/port/wifi", adapter)

    def test_cloud_abi_has_one_owner(self):
        # Opaque session handles must never acquire a second, incompatible layout.
        common = "\n".join(s for _, s in self.sources("net/api/src"))
        self.assertFalse((ROOT / "net/api/async").exists())
        signature = re.compile(r"(?m)^\w+\s+(xiaotai_cloud_service_\w+)\s*\([^;{}]*\)\s*\{")
        owners = signature.findall(common)
        self.assertIn("xiaotai_cloud_service_session_create", owners)
        self.assertEqual(len(owners), len(set(owners)))
        layout = re.compile(r"struct\s+xiaotai_cloud_service_session\s*\{")
        self.assertEqual([str(p.as_posix()) for p, body in self.sources("net/api") if layout.search(body)],
                         ["net/api/src/cloud_internal.h"])

    def test_embedded_project_loads_its_platform_from_the_repository_root(self):
        project = ROOT / "firmware/linux/app"
        cmake = (project / "CMakeLists.txt").read_text("utf-8")
        base = re.search(r'get_filename_component\(XT_ROOT "\$\{CMAKE_CURRENT_LIST_DIR\}/([^"]+)"', cmake)
        self.assertIsNotNone(base)
        self.assertEqual((project / base.group(1)).resolve(), ROOT)
        self.assertIn('include("${XT_ROOT}/port/linux/${XIAOTAI_BOARD_TARGET}/target.cmake")', cmake)

    def test_call_encoder_in_explicit_firmware_source_lists(self):
        # Beken does not consume net/api/CMakeLists.txt. Resolve local includes
        # starting from the sources each SDK actually compiles.
        for project in ("net/api/CMakeLists.txt", "firmware/beken/app/xiaotai_components.cmake",
                        "firmware/linux/app/CMakeLists.txt"):
            cmake = (ROOT / project).read_text("utf-8")
            queue = [ROOT / "net/api" / f for f in re.findall(r"\b(?:src|async)/\w+\.c\b", cmake)]
            seen = set()
            while queue:
                unit = queue.pop()
                if unit in seen or not unit.is_file():
                    continue
                seen.add(unit)
                for name in re.findall(r'(?m)^#include "((?:\.\./src/)?[\w.]+)"', unit.read_text("utf-8")):
                    queue.append((unit.parent / name).resolve())
            for name in ("xiaotai_cloud_service_call_request", "xiaotai_cloud_service_call_reject"):
                definition = re.compile(r"\b" + name + r"\s*\([^;{}]*\)\s*\{")
                self.assertEqual(sum(len(definition.findall(p.read_text("utf-8"))) for p in seen),
                                 1, (project, name))

    def test_call_request_codec_is_shared(self):
        api = "\n".join(s for _, s in self.sources("net/api/src"))
        body = (ROOT / "net/api/src/cloud_requests.c").read_text(encoding="utf-8")
        for entry in ("request", "reject", "cancel", "hangup"):
            self.assertIn("xiaotai_cloud_service_call_" + entry + "(", body)
        for route in ("/v1/call/request", "/v1/call/reject", "/v1/call/group/device/join",
                      "/v1/call/group/device/presence"):
            self.assertEqual(api.count('"' + route + '"'), 1, route)
            self.assertIn('"' + route + '"', body, route)

    def test_rtc_login_excludes_authentication_fingerprint(self):
        link = (ROOT / "net/api/src/cloud_rtc.c").read_text(encoding="utf-8")
        self.assertNotIn("xiaotai_cloud_service_login_fields", link)
        self.assertNotIn("fingerprint", link)

    def test_transport_secrets_stay_in_network(self):
        contract = (ROOT / "net/api/include/xiaotai/cloud_service.h").read_text(encoding="utf-8")
        for name in ("xiaotai_cloud_service_access_ref", "xiaotai_cloud_service_access"):
            # A public type can have a matching tag for forward declarations.
            ident = re.escape(name)
            structure = re.search(r"typedef\s+struct(?:\s+" + ident + r")?\s*\{([^{}]+)\}\s*" +
                                  ident + r"\s*;", contract)
            self.assertIsNotNone(structure, name)
            self.assertNotRegex(structure.group(1), r"\b(?:token|server|payload|endpoint|rtc|fingerprint)\b")
        self.assertIn("xiaotai_cloud_service_access_ref ref", contract)
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r"\b(?:XtTransportSecret|xt_wire_reject|XT_C_CREDENTIAL)\b", str(path))

    def test_integration(self):
        for path, body in self.sources("net/api/src"):
            self.assertNotRegex(body, r"\b(?:TiRtc|lv_|RK_MPI|opus_(?:en|de)code)", str(path))
        cmake = (ROOT / "firmware/linux/app/CMakeLists.txt").read_text(encoding="utf-8")
        target = (ROOT / "port/linux/rv1106/target.cmake").read_text(encoding="utf-8")
        self.assertNotRegex(cmake + target, r"vendor/device-core|platforms/rk/|firmware/rk/")
        self.assertNotRegex(target, r"(?<!port/)(?:app|core|hal|net|common)/|\bxt_(?:core|net|media|hal|ui|common)\b")
        self.assertIn("xt_peripherals", target)
        self.assertIn("xt_device", target)
        self.assertIn("target.cmake", cmake)
        for name in ("net/rtc/tirtc", "common/framework", "hal/src", "core/desk/companion", "app/companion_ui"):
            self.assertIn(name, cmake)
        self.assertNotIn("app/companion_ui/large", cmake)
        self.assertNotIn("app/companion_ui/terminal", cmake)
        assembly = (ROOT / "app/companion_ui/CMakeLists.txt").read_text("utf-8")
        for source in ("foreground", "console", "snapshot", "panel_local", "entry", "projector", "panel_state"):
            self.assertIn(f"terminal/{source}.c", assembly)
        self.assertNotRegex(assembly, r"(?s)target_include_directories\([^)]*(?:PUBLIC|INTERFACE)[^)]*terminal")


if __name__ == "__main__":
    unittest.main()
