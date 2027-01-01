# SPDX-License-Identifier: MIT
"""Generated product -> host components -> linked symbols -> public entry points.

Set XT_FEATURE_MATRIX=1 to also link the default, single-feature and boundary builds.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT / "tests/host/feature_pruning"
BOARD = ROOT / "boards/lckfb/szpi-esp32s3/board.json"
COMPANION = ROOT / "products/companion/product.json"
DOORBELL = ROOT / "products/doorbell/product.json"
ELDERLY_CARE = ROOT / "products/elderly-care/product.json"
C3_BOARD = ROOT / "boards/xmini/c3-v3/board.json"
FEATURES = ("call", "wechat", "ai_talk", "room", "live_view", "video_call")
SMOKE = ("111111", "001000")
MATRIX = (*SMOKE, "100010", "111100", "100000", "010000", "000100", "000010", "000001", "000000")
FULL = os.environ.get("XT_FEATURE_MATRIX") == "1"


def run(*args, success=True):
    result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=120)
    if (result.returncode == 0) != success:
        raise AssertionError(f"{args} returned {result.returncode}\n{result.stdout[-4000:]}\n{result.stderr[-4000:]}")
    return result.stdout if success else result.stdout + result.stderr


def generate(out, product, board=BOARD, *, success=True):
    return run(sys.executable, "-B", "tools/generate_3_0_config.py", "--board", board,
               "--product", product, "--out", out, success=success)


def enabled_features(bits):
    return [name for name, bit in zip(FEATURES, bits) if bit == "1"]


def nm(path):
    """Default GNU and Apple nm both delimit archive members with 'name.c.o:'."""
    member = ""
    definitions, imports = set(), set()
    for line in run("nm", path).splitlines():
        if line.endswith(".c.o:"):
            member = line[:-len(".c.o:")]
            continue
        fields = line.split()
        if len(fields) < 2 or fields[-2] not in ("t", "T", "U"):
            continue
        name = fields[-1].split("@")[0]
        if sys.platform == "darwin":
            if not name.startswith("_"):  # Mach-O local section labels
                continue
            name = name[1:]
        (imports if fields[-2] == "U" else definitions).add((member, name))
    return definitions, imports


class FeaturePruning(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def config(self, out, expected_features, board_id="lckfb-szpi-esp32s3"):
        header = (out / "xiaotai_product_config.h").read_text(encoding="utf-8")
        cmake = (out / "xiaotai_3_0.cmake").read_text(encoding="utf-8")
        macros = dict(re.findall(r"^#define XIAOTAI_(\w+)[ \t]+(.+)$", header, re.M))
        variables = dict(re.findall(r"^set\(XIAOTAI_(\w+)\s+([^)]*)\)", cmake, re.M))
        for name in FEATURES:
            bit = str(int(name in expected_features))
            for prefix in ("FEATURE_", "ENABLE_"):
                key = prefix + name.upper()
                self.assertEqual((macros[key], variables[key]), (bit, bit), key)
        remote = str(int("remote_control" in expected_features))
        self.assertEqual((macros["FEATURE_REMOTE_CONTROL"], variables["FEATURE_REMOTE_CONTROL"]), (remote, remote))
        listed = json.loads(macros["PRODUCT_FEATURES"])
        self.assertCountEqual(listed.split(",") if listed else [], expected_features)
        self.assertEqual(macros["PRODUCT_ID"], variables["PRODUCT_ID"])
        self.assertEqual(macros["UI_STACK"], variables["UI_STACK"])
        self.assertEqual(json.loads(variables["BOARD_ID"]), board_id)
        return macros, variables, set(variables["COMPONENTS"].split())

    def test_same_board_products(self):
        components = {}
        for product, stack in ((COMPANION, "lvgl"), (DOORBELL, "lvgl")):
            name = product.parent.name
            out = self.root / name
            generate(out, product)
            manifest = json.loads(product.read_text(encoding="utf-8"))
            features = manifest["required_features"] + manifest["optional_features"]
            macros, variables, components[name] = self.config(out, features)
            self.assertEqual(json.loads(macros["PRODUCT_HOME"]), name)
            self.assertEqual(json.loads(macros["PRODUCT_ID"]), name)
            self.assertEqual(json.loads(variables["UI_STACK"]), stack)
            self.assertIn("xiaotai_hal_camera", components[name])
            self.assertTrue((out / "xiaotai_dvp_route.h").exists())
            self.assertFalse((out / "xiaotai_home.c").exists())
            self.assertNotIn("SHARED_COMPONENTS", variables)
            self.assertLessEqual({"xiaotai_net", "xiaotai_cloud", "xiaotai_api", "xiaotai_media",
                                  "xiaotai_call", "xiaotai_esp_app"}, components[name])
        self.assertEqual(components["companion"], components["doorbell"])

        # An external copy still exercises the generated standalone home.
        external = self.root / "product.json"
        external.write_bytes(DOORBELL.read_bytes())
        out = self.root / "external"
        generate(out, external)
        manifest = json.loads(external.read_text(encoding="utf-8"))
        macros, variables, selected = self.config(out, manifest["required_features"] + manifest["optional_features"])
        self.assertEqual(re.findall(r'"([^"]+)"', macros["PRODUCT_APPS"]), manifest["applications"])
        self.assertEqual(json.loads(variables["UI_STACK"]), "status")
        self.assertTrue((out / "xiaotai_home.c").exists())
        self.assertNotIn("xiaotai_esp_app", selected)

    def test_required_audio(self):
        board = json.loads(BOARD.read_text(encoding="utf-8"))
        board["capabilities"].remove("audio")
        board["capabilities"].remove("aec")
        del board["peripherals"]["microphone"], board["peripherals"]["speaker"]
        # The generic wiring schema requires an audio device before P4 runs.
        # Use the registered non-generic S3 project for this unwired copy.
        del board["wiring"]
        native = BOARD.parents[1] / "esp32s3/board.json"
        board["project_dir"] = json.loads(native.read_text(encoding="utf-8"))["project_dir"]
        path = self.root / "board.json"
        path.write_text(json.dumps(board), encoding="utf-8")
        path.with_name("README.md").touch()
        out = self.root / "generated"
        error = generate(out, COMPANION, path, success=False)
        self.assertRegex(error, r"P4 .*ai_talk.*\baudio\b")
        self.assertFalse((out / "xiaotai_3_0.cmake").exists())

    def test_reference_products_without_camera(self):
        for product in (COMPANION, DOORBELL, ELDERLY_CARE):
            with self.subTest(product=product.parent.name):
                out = self.root / product.parent.name
                generate(out, product, C3_BOARD)
                expected = ["call", "wechat", "ai_talk", "room"]
                if product != COMPANION:
                    expected.append("remote_control")
                _, variables, components = self.config(out, expected, board_id="xmini-c3-v3")
                self.assertNotIn("xiaotai_hal_camera", components)
                self.assertNotIn("CAMERA", variables["PRODUCT_NEEDS"].split())

    def test_optional_camera(self):
        board = json.loads(BOARD.read_text(encoding="utf-8"))
        board["capabilities"].remove("camera-mjpeg")
        del board["peripherals"]["camera"]
        devices = board["wiring"]["devices"]
        power = devices.pop("camera")["power_pin"]
        devices["gpio_expander"]["outputs"] &= ~(1 << power["line"])
        path = self.root / "board.json"
        path.write_text(json.dumps(board), encoding="utf-8")
        out = self.root / "generated"
        generate(out, COMPANION, path)
        _, variables, components = self.config(out, enabled_features("111100"))
        self.assertIn("xiaotai_call", components)
        self.assertNotIn("xiaotai_hal_camera", components)
        self.assertNotIn("CAMERA", variables["PRODUCT_NEEDS"].split())
        self.assertNotIn("XIAOTAI_NEED_CAMERA", (out / "xiaotai_product_config.h").read_text())
        self.assertNotIn("APP_MJPEG", variables)
        self.assertFalse((out / "xiaotai_dvp_route.h").exists())
        for source in out.glob("*.c"):
            self.assertNotIn("camera", source.read_text(encoding="utf-8").lower(), source.name)

    def check_symbols(self, build, bits):
        call, wechat, ai, room, view, video = (bit == "1" for bit in bits)
        device = call or video
        phone = device or wechat
        camera = video or view
        rtc = phone or room or ai or view
        archives = {p.stem.removeprefix("libxiaotai_"): p for p in (build / "components").rglob("libxiaotai_*.a")}
        tables = {}
        probe_defs, probe_refs = nm(build / "feature_probe")
        api_defs, _ = nm(build / "disabled_api")

        def check(module, obj, enabled, names, *, imports=False):
            if module not in tables:
                tables[module] = nm(archives[module])
            definitions, references = tables[module]
            symbols = references if imports else definitions
            for name in names.split():
                self.assertEqual((obj, name) in symbols, enabled, f"{module}/{obj}.c: {name}")

        check("cloud", "live_binding", True, "xiaotai_live_first_bind_start")
        check("live_start", "live_start", True, "xiaotai_live_start_reset xiaotai_cloud_live_reset")
        check("live_start", "live_services", rtc, "cloud_on_rtc_event")
        check("live_start", "live_services", ai, "cloud_on_rtc_command_event")
        check("live_start", "live_services", camera, "cloud_on_rtc_key_event")
        check("live_start", "live_services", device, "xiaotai_live_feed_call_signal", imports=True)
        check("live_start", "live_services", wechat, "live_voip_signal", imports=True)
        check("live_start", "live_services", room, "live_room_signal", imports=True)
        check("live_start", "live_services", ai, "xiaotai_live_feed_rtc_command", imports=True)
        check("live_start", "live_services", rtc, "xiaotai_live_feed_rtc_event", imports=True)
        check("desk", "production", True, "xiaotai_live_cloud_ops_production xiaotai_live_media_ops_production")
        check("desk", "production", ai, "live_ai_access")
        check("desk", "production", device, "live_call_request live_call_info live_call_cancel "
              "live_call_reject live_call_hangup")
        check("desk", "production", wechat, "live_voip_call live_voip_call_by_ref live_reject_invitation")
        check("desk", "production", room, "live_room_assignment live_room_join live_room_create live_room_connect "
              "live_room_presence live_room_leave")
        check("desk", "live_session", device, "call_signal_job")
        check("desk", "live_session", ai, "rtc_command_job")
        check("desk", "live_session", rtc, "rtc_event_job")
        check("desk", "call_signal", device, "device_incoming_locked live_session_on_call_signal_impl")
        check("desk", "call_signal", wechat, "voip_incoming_locked")
        check("desk", "call_dial", phone, "live_sess_queue_dial_owner live_sess_call_mic_toggle_action_owner")
        check("desk", "call_dial", video, "live_sess_call_camera_toggle_action_owner "
              "live_sess_call_video_rotate_action_owner")
        check("desk", "live_session_call", phone, "live_sess_call_exec_io_op live_sess_call_on_rtc_event_locked")
        check("desk", "live_session_ai", ai, "handle_ai_tool_command_owner send_ai_tool_error_owner "
              "handle_caption_locked")
        check("desk", "room_io", room, "live_sess_room_exec_io_op live_sess_room_on_rtc_event_locked")
        check("desk", "view_io", view, "live_sess_view_exec_io_op view_io_done_job")
        check("desk", "live_session_view", view, "request_view_lease owner_reconcile_passive_view_job")
        check("call", "call", device, "new_session connect_link dial")
        check("intercom", "intercom", room, "link_room unlink_room find_member")
        check("ai_chat", "ai_chat", ai, "pause_name take_audio")
        check("companion_ui", "companion_pages_room", room, "companion_project_room_menu companion_project_room_active")
        check("companion_ui", "companion_pages_live_view", view, "companion_project_live_view")
        check("companion_ui", "companion_pages_comms", phone, "companion_project_call")
        check("companion_ui", "companion_ui", wechat, "companion_open_wechat_guide")
        check("companion_ui", "companion_video", camera, "companion_video_paint")
        check("status_panel", "live_screen", phone, "press_call")
        check("api", "cloud_ai_wire", ai, "parse_method_tool accepted_audio caption")
        check("api", "cloud_ai_wire", ai and room, "parse_join_room_tool")
        check("api", "cloud_ai_wire", ai and phone, "parse_call_tool")
        check("api", "cloud_notices", phone, "emit_contacts cloud_notice_video")
        check("api", "cloud_voip", wechat, "wx_notice emit_wx voip_call_entered reject_http cloud_notice_wechat")
        check("api", "cloud_requests", wechat, "cloud_request_wx_call_id")
        check("api", "cloud_notices", room, "room_notice")
        check("api", "cloud_requests", room, "cloud_repeat_room")
        check("api", "cloud_rtc_control", room, "room_control room_signal decode_members prepare_members")
        check("api", "cloud_rtc_control", device or room, "domain_control")
        check("api", "cloud_rtc_control", phone, "call_signal")
        check("api", "cloud_rtc_bridge", camera, "valid_video video_result")

        # A public name in the provider can be a stub. Check the actual
        # consumer imports independently, including the final production link.
        check("desk", "production", rtc, "xiaotai_cloud_service_rtc_start", imports=True)
        for enabled, names in (
            (device, "call_request call_info call_cancel call_hangup call_reject"),
            (wechat, "voip_call voip_call_by_ref voip_access voip_cancel reject_invitation wechat_contact_get match_peer"),
            (ai, "ai_access ai_role_id rtc_send_command"),
            (room, "room_join room_create room_assignment room_leave room_connect room_presence room_member_read"),
            (phone, "contacts"),
            (camera, "rtc_subscribe_video"),
            (rtc, "rtc_connect rtc_subscribe_audio"),
            (phone or room, "rtc_send"),
            (True, "online_generation"),
            # Only the legacy transport or the independent ABI test uses these.
            (False, "room_rtc_join room_rtc_mic room_rtc_leave rtc_request_key voip_reject"),
        ):
            for suffix in names.split():
                name = "xiaotai_cloud_service_" + suffix
                if suffix == "contacts":
                    check("live_start", "contact_sync", enabled, name, imports=True)
                else:
                    check("desk", "production", enabled, name, imports=True)
                self.assertEqual(("", name) in probe_refs, enabled, name)
                self.assertNotIn(("", name), probe_defs)
                self.assertIn(("", name), api_defs)
        for suffix in ("start", "submit", "end", "is_command", "read", "tool_reply"):
            name = "xiaotai_cloud_ai_" + suffix
            self.assertEqual(("", name) in probe_refs, ai, name)
            self.assertNotIn(("", name), probe_defs)
            self.assertIn(("", name), api_defs)
        for name in ("xiaotai_live_register", "xiaotai_live_reset", "xiaotai_live_cloud_ops_production",
                     "xiaotai_live_start_reset", "xiaotai_ui_post", "xiaotai_ui_post_external"):
            self.assertIn(("", name), probe_defs)
        return tables, probe_defs, probe_refs, api_defs

    def build(self, name, config=None):
        build = self.root / name / "build"
        args = ["cmake", "-S", PROJECT, "-B", build]
        if shutil.which("ninja"):
            args += ["-G", "Ninja"]
        if config:
            args.append(f"-DXT_CONFIG={config}")
        run(*args)
        run("cmake", "--build", build, "--parallel", str(min(8, os.cpu_count() or 2)),
            "--target", "feature_probe", "disabled_api")
        symbols = self.check_symbols(build, "111111" if name == "default" else name)
        output = run(build / "feature_probe")
        run(build / "disabled_api")
        return symbols, next(line for line in output.splitlines() if line.startswith("actions="))

    def test_product_matrix(self):
        for bits in MATRIX:
            with self.subTest(bits=bits):
                out = self.root / bits / "generated"
                product = json.loads(COMPANION.read_text(encoding="utf-8"))
                features = enabled_features(bits)
                product.update(required_features=features, optional_features=[])
                if {"call", "wechat", "ai_talk", "room", "video_call"}.isdisjoint(features):
                    product["interaction"]["voice"].pop("local", None)
                path = out.parent / "product.json"
                path.parent.mkdir()
                path.write_text(json.dumps(product), encoding="utf-8")
                generate(out, path)
                _, variables, components = self.config(out, features)
                expected = {"xiaotai_framework"}
                for module, flags in (("call", "call wechat video_call"), ("contacts", "wechat"),
                                      ("ai_chat", "ai_talk"), ("intercom", "room")):
                    if set(flags.split()).intersection(features):
                        expected.add("xiaotai_" + module)
                self.assertEqual(set(variables["SHARED_COMPONENTS"].split()), expected)
                self.assertTrue(expected <= components)
                self.assertEqual("xiaotai_hal_camera" in components, "1" in bits[4:])
                if FULL or bits in SMOKE:
                    result = self.build(bits, out / "xiaotai_3_0.cmake")
                    if FULL and bits == "111111":
                        self.assertEqual(self.build("default"), result)


if __name__ == "__main__":
    unittest.main()
