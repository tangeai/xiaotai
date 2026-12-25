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

    def test_live_startup_has_no_parallel_module_registry(self):
        for name in ("common/framework/include/xiaotai/runtime.h",
                     "common/framework/src/runtime.c"):
            self.assertFalse((ROOT / name).exists(), name)
        boot = (ROOT / "core/desk/companion/assembly.c").read_text("utf-8")
        self.assertNotIn("void xiaotai_app_start(", boot)
        self.assertIn("core/cloud/assembly/live_start.c",
                      (ROOT / "firmware/linux/CMakeLists.txt").read_text("utf-8"))
        self.assertIn('#include "xiaotai/app_start.h"', boot)
        self.assertIn("xiaotai_app_start(", boot)
        for name in ("hal/src/integrated_entry.c", "firmware/linux/main.c",
                     "port/include/xiaotai/port/entry.h"):
            body = (ROOT / name).read_text("utf-8")
            self.assertNotRegex(body, r"xiaotai/runtime\.h|xiaotai_runtime_t|xiaotai_entry_module", name)

    def test_ui_contract_is_independent_of_the_wifi_driver(self):
        root = ROOT / "common/framework/include/xiaotai"
        self.assertFalse((root / "terminal_endpoints.h").exists())
        for name in ("companion_assembly.h", "surface.h"):
            self.assertFalse((root / name).exists(), name)
        platform = (ROOT / "app/status_panel/companion/src/ui_platform.c").read_text("utf-8")
        self.assertIn("xiaotai_ui_surface_t", platform)
        self.assertIn(".ops.present(", platform)
        self.assertNotIn("xt_surface_present(", platform)
        self.assertEqual(list(root.glob("terminal_*.h")), [])
        for path in (*root.glob("ui_*.h"), root / "provisioning_types.h", root / "monitor_view.h",
                     root / "video_view.h", *self.ui_sources()):
            body = path.read_text("utf-8")
            self.assertNotRegex(body, r"port/wifi|XtWifi|XtNetworkSnapshot|XT_WIFI_", str(path))
            self.assertNotRegex(body, r"\b(?:app_model_|app_network_|app_wakeword_|app_recognition_|"
                                      r"app_ui_submit\(|app_ui_snapshot\(|vision_monitor_snapshot\()", str(path))

    def ui_sources(self):
        return (ROOT / "app/status_panel/companion/src").glob("*.c")

    def test_shared_impl_and_private_driver_boundary(self):
        for path in ("core/desk/src/live_business.c", "core/desk/companion/ui_contract.c"):
            self.assertIn('#include "live_ui.inc"', (ROOT / path).read_text("utf-8"))
        for path in ("app/status_panel/src/live_screen.c", "app/status_panel/companion/src/app_ui.c"):
            self.assertIn('#include "live_actions.h"', (ROOT / path).read_text("utf-8"))
        for path, body in self.sources("hal/src"):
            self.assertNotRegex(body, r'\b(?:xt_port_av|xt_panel_present)\s*\(', str(path))
        for path in ("hal/src/integrated_av.c", "hal/src/panel.c", "core/desk/companion/model.c"):
            body = (ROOT / path).read_text("utf-8")
            self.assertNotIn("port/kv.h", body)
            self.assertNotIn("av_driver.h", body)
        self.assertFalse((ROOT / "common/framework/src/resource_leases.inc").exists())

    def test_face_metadata_tracks_the_compiled_file(self):
        base = ROOT / "app/status_panel/companion"
        source = json.loads((base / "third_party/xiaotai-face-source.json").read_text("utf-8"))
        for key in ("license", "adapted"):
            payload = (base / source[key + "_file"]).read_bytes().replace(b"\r\n", b"\n")
            self.assertEqual(hashlib.sha256(payload).hexdigest(), source[key + "_sha256"])

    def test_platform_independence(self):
        for path, body in self.sources("port/linux"):
            self.assertNotIn("xiaotai_product_config.h", body, str(path))
        for path, body in self.sources("app/status_panel/companion/src"):
            self.assertNotRegex(body, r"(?i)\b(?:luckfox|rv1106)\b|(?:PAGE_[WH]|width|height)\s*(?:[!=><]=?)?\s*\b720\b", str(path))

    def test_buffers_and_capture_lifetime(self):
        for prefix in ("app/status_panel/companion/src", "net/api/async"):
            for path, body in self.sources(prefix):
                self.assertNotRegex(body, r"\b(?:calloc|malloc|free)\s*\(", str(path))
        av = (ROOT / "port/linux/rv1106/av.c").read_text(encoding="utf-8")
        self.assertNotIn("setenv(", av)
        video = av.split("static int read_video(", 1)[1].split("\n}", 1)[0]
        self.assertLess(video.index("pthread_mutex_trylock(&g.lock)"), video.index("read_video_locked("))
        self.assertLess(video.index("read_video_locked("), video.index("pthread_mutex_unlock(&g.lock)"))

    def test_display(self):
        for path, body in self.sources("app/status_panel/companion"):
            self.assertNotRegex(body, r"/dev/|/sys/|/userdata/|\b(?:pthread_|RK_MPI_|TiRtc|curl_|cJSON|mosquitto_)", str(path))
            self.assertNotRegex(body, r'#include\s*[<"](?:linux/|xiaotai/(?:hal|port/))', str(path))
        profile = ROOT / "port/linux/rv1106"
        panel = (profile / "display.c").read_text(encoding="utf-8")
        self.assertIn("FBIOGET_VSCREENINFO", panel)
        self.assertNotRegex(panel, r"\blv_\w+")
        self.assertIn("xiaotai_hal_display", (ROOT / "hal/src/surface.c").read_text(encoding="utf-8"))

    def test_device_settings(self):
        for path, body in self.sources("app/status_panel/companion"):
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
        state = "\n".join(body for _, body in self.sources("core/desk/companion"))
        for name in ("xiaotai_storage_flush", "xiaotai_lease_request", "xiaotai_lease_snapshot",
                     "xiaotai_lease_cancel", "xiaotai_lease_confirm_return", "xiaotai_lease_confirm_recovery"):
            self.assertIn(name, state)

    def test_minimal_startup_and_public_boundaries(self):
        for path, body in self.sources("firmware/linux"):
            if "xiaotai-linux-sample" in path.parts:
                continue
            self.assertNotRegex(body, r'#include\s*[<"]xiaotai/(?!port/)', str(path))
            self.assertNotRegex(body, r'\b(?:xiaotai_hal_|xiaotai_net_|xt_hal_|xt_link_|app_ui_|xt_cloud_)', str(path))
        headers = ROOT / "common/framework/include/xiaotai"
        self.assertTrue((headers / "ui_contract.h").is_file())
        details = (headers / "ui_details.h").read_text("utf-8")
        self.assertIn("xiaotai_ui_snapshot_t live;", details)
        self.assertIn("xiaotai_ui_settings_view_t settings;", details)
        self.assertNotIn("XT_FOR_EACH_ACTION", details)
        panel = (ROOT / "app/status_panel/companion/src/app_ui.c").read_text("utf-8")
        for command in ("WECHAT_VIDEO_DIAL", "SETTING_SET", "ROOM_JOIN_INVITE",
                        "ROOM_CREATE_OPEN", "ROOM_CREATE_PROTECTED", "CALL_MIC_TOGGLE",
                        "CALL_CAMERA_TOGGLE", "CONTACTS_REFRESH"):
            self.assertIn("XIAOTAI_UI_" + command, panel)
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r'\b(?:xt_endpoints_read|xt_cloud_decode|xt_notice_read|XtLinkConfig|XtEndpoints)\b', str(path))
            self.assertNotRegex(body, r'#include\s*[<"]xiaotai/(?:rtc_backend|api|terminal_wire)\.h', str(path))

    def test_standard_frames_bypass_the_business_owner(self):
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r"\b(?:XtFrameExchange|XtLinkFrame|xt_stream_packet_t|xt_terminal_frame|"
                                      r"xt_stream_(?:pop|peek|receive)|app_video_submit|xiaotai_media_(?:take|submit))\b",
                                str(path))
        for header in ("core/media/include/xiaotai/stream.h",
                       "core/media/include/xiaotai/video_canvas.h",
                       "net/api/include/xiaotai/terminal_runtime.h"):
            self.assertNotRegex((ROOT / header).read_text(encoding="utf-8"),
                                r"\b(?:xt_stream_packet_t|app_video_submit|XtLinkFrame|XtFrameExchange)\b", header)
        link = (ROOT / "net/api/async/link.c").read_text(encoding="utf-8")
        self.assertIn('#include "xiaotai/media_frame.h"', link)
        for api in ("xiaotai_media_take", "xiaotai_media_submit"):
            self.assertRegex(link, rf"\b{api}\s*\(")

    def test_network_uses_the_registered_station_port(self):
        for path, body in self.sources("net/api/async"):
            self.assertNotRegex(body, r'\bxt_hal_wifi_|xiaotai/(?:hal|wifi_manager)\.h', str(path))
        runtime = (ROOT / "net/api/async/runtime.c").read_text(encoding="utf-8")
        self.assertIn('#include "xiaotai/port/wifi.h"', runtime)

    def test_cloud_abi_has_one_owner(self):
        # Opaque session handles must never acquire a second, incompatible layout.
        common = "\n".join(s for _, s in self.sources("net/api/src"))
        terminal = "\n".join(s for _, s in self.sources("net/api/async"))
        signature = re.compile(r"(?m)^\w+\s+(xiaotai_cloud_service_\w+)\s*\([^;{}]*\)\s*\{")
        owners = set(signature.findall(common))
        self.assertIn("xiaotai_cloud_service_session_create", owners)
        self.assertEqual([], sorted(owners.intersection(signature.findall(terminal))))
        self.assertNotRegex(terminal, r"struct\s+xiaotai_cloud_service_session\s*\{")

    def test_call_encoder_in_explicit_firmware_source_lists(self):
        # Beken does not consume net/api/CMakeLists.txt. Resolve local includes
        # starting from the sources each SDK actually compiles.
        for project in ("net/api/CMakeLists.txt", "firmware/beken/app/xiaotai_components.cmake",
                        "firmware/linux/CMakeLists.txt"):
            cmake = (ROOT / project).read_text("utf-8")
            queue = [ROOT / "net/api" / f for f in re.findall(r"\bsrc/\w+\.c\b", cmake)]
            seen = set()
            while queue:
                unit = queue.pop()
                if unit in seen or not unit.is_file():
                    continue
                seen.add(unit)
                for name in re.findall(r'(?m)^#include "([\w.]+)"', unit.read_text("utf-8")):
                    queue.append(unit.parent / name)
            for name in ("xiaotai_api_call_encode", "xiaotai_api_call_path"):
                definition = re.compile(r"\b" + name + r"\s*\([^;{}]*\)\s*\{")
                self.assertEqual(sum(len(definition.findall(p.read_text("utf-8"))) for p in seen),
                                 1, (project, name))

    def test_call_request_codec_is_shared(self):
        api = "\n".join(s for _, s in self.sources("net/api/src"))
        for name in ("net/api/src/cloud_requests.c", "net/api/async/service_actions.c"):
            body = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn("xiaotai_api_call_encode(", body, name)
            self.assertIn("xiaotai_api_call_path(", body, name)
        for route in ("/v1/call/request", "/v1/call/reject", "/v1/call/group/device/join",
                      "/v1/call/group/device/presence"):
            self.assertEqual(api.count('"' + route + '"'), 1, route)
            self.assertNotIn('"' + route + '"', (ROOT / "net/api/async/service_actions.c").read_text(encoding="utf-8"))

    def test_rtc_login_excludes_authentication_fingerprint(self):
        store = (ROOT / "net/api/async/access_store.h").read_text(encoding="utf-8")
        link = (ROOT / "net/api/async/link.c").read_text(encoding="utf-8")
        self.assertNotIn("xiaotai_cloud_service_login_fields", store)
        self.assertNotIn("fingerprint", link)

    def test_transport_secrets_stay_in_network(self):
        path = ROOT / "net/api/include/xiaotai/terminal_service.h"
        contract = path.read_text(encoding="utf-8")
        self.assertNotRegex(contract, r"\b(?:token|server|payload|endpoint|rtc)\[")
        self.assertIn("xiaotai_cloud_service_access", contract)
        for path, body in self.sources("core/desk/companion"):
            self.assertNotRegex(body, r"\b(?:XtTransportSecret|xt_wire_reject|XT_C_CREDENTIAL)\b", str(path))

    def test_integration(self):
        for path, body in self.sources("net/api/async"):
            self.assertNotRegex(body, r"\b(?:TiRtc|lv_|RK_MPI|opus_(?:en|de)code)", str(path))
        cmake = (ROOT / "firmware/linux/CMakeLists.txt").read_text(encoding="utf-8")
        target = (ROOT / "port/linux/rv1106/target.cmake").read_text(encoding="utf-8")
        self.assertNotRegex(cmake + target, r"vendor/device-core|platforms/rk/|firmware/rk/")
        self.assertNotRegex(target, r"(?<!port/)(?:app|core|hal|net|common)/|\bxt_(?:core|net|media|hal|ui|common)\b")
        self.assertIn("xt_peripherals", target)
        self.assertIn("xt_device", target)
        self.assertIn("target.cmake", cmake)
        for name in ("net/rtc/tirtc", "common/framework", "hal/src", "core/desk/companion", "app/status_panel/companion"):
            self.assertIn(name, cmake)


if __name__ == "__main__":
    unittest.main()
