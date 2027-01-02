"""tools/generate_3_0_config.py：仓库里登记的目标生成结果与提交一致，生成结果不随系统变；
必需能力不足和硬件字段必须拒绝，可选功能、插件与交互按能力裁剪。"""

import contextlib
import copy
import csv
import io
from importlib.util import find_spec
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import build as dispatcher  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
from firmware import board_smoke, platforms  # noqa: E402
from firmware.platforms import config  # noqa: E402
import build_3_0 as build  # noqa: E402
from build_3_0 import stage  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
P4_BOARD = REPO / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json"
P4_PRODUCT = REPO / "products/companion/product.json"
SZPI_BOARD = REPO / "boards/lckfb/szpi-esp32s3/board.json"
MOSAICO_BOARD = REPO / "boards/espressif/esp-mosaico-v3/board.json"
C3_BOARD = REPO / "boards/xmini/c3-v3/board.json"
C3_NATIVE = "firmware/esp-idf/esp32c3/xmini-c3-xiaotai"

HOST_BOARD = {
    "schema_version": 2, "id": "test-host-v3", "vendor": "Test", "model": "Host desk",
    "platform": "host", "target": "linux", "project_dir": "sample", "tier": "T1",
    "capabilities": ["audio", "buttons", "display", "touch"],
    "peripherals": {
        "display": {"presence": "required", "kind": "color-lcd", "width": 320, "height": 480},
        "touch": {"presence": "required"},
        "microphone": {"presence": "required"},
        "speaker": {"presence": "required"},
        "buttons": {"presence": "optional", "count": 1},
    },
    "variants": [{"name": "default", "default": True}],
}
HOST_PRODUCT = {
    "schema_version": 2, "id": "test-desk",
    "applications": ["companion"], "home": "companion", "required_features": ["ai_talk"], "optional_features": [],
    "interaction": {"profile": "touch-full", "layout": "compact", "voice_control": True},
    "arbitration": {"policy": "phone", "ring_timeout_s": 20}, "plugins": [],
}


def legacy_product(*, voice, ring):
    return dict(schema_version=2, id="doorbell", home="doorbell", applications=["doorbell"],
                required_features=["call"], optional_features=[],
                interaction=dict(profile="touch-full", layout="compact", voice_control=voice),
                arbitration=dict(policy="phone", ring_timeout_s=ring))


class PolicyGenerationTest(unittest.TestCase):
    def test_wake_words_cmake(self):
        data = gen.read_json(P4_PRODUCT)
        local = data["interaction"]["voice"].get("local", {})
        cmake = gen.render(REPO, SZPI_BOARD, P4_PRODUCT)[gen.CMAKE_NAME].decode()
        expected = []
        if "wake_words" in local:
            phrases = ";".join(" ".join(word.split()) for word in local["wake_words"])
            expected = [f'set(XIAOTAI_WAKE_WORDS "{phrases}")']
        self.assertEqual([line for line in cmake.splitlines() if "XIAOTAI_WAKE_WORDS" in line], expected)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "product.json"
            local.pop("wake_words", None)
            path.write_text(json.dumps(data), encoding="utf-8")
            self.assertNotIn(b"XIAOTAI_WAKE_WORDS", gen.render(REPO, SZPI_BOARD, path)[gen.CMAKE_NAME])
            for words, expected in (([], ""), ([" ni   hao "], "ni hao"),
                                    (["ni hao", "HH EY1"], "ni hao;HH EY1")):
                data["interaction"]["voice"]["local"] = {"wake_words": words}
                path.write_text(json.dumps(data), encoding="utf-8")
                files = gen.render(REPO, SZPI_BOARD, path)
                self.assertIn(f'set(XIAOTAI_WAKE_WORDS "{expected}")', files[gen.CMAKE_NAME].decode())

    def test_ap_guide_opt_in(self):
        enabled = gen.render(REPO, SZPI_BOARD, P4_PRODUCT)
        self.assertRegex(enabled[gen.HEADER_NAME], rb'#define XIAOTAI_AP_GUIDE_PROMPT +"ap_provisioning_guide_8k.wav"')
        data = gen.read_json(P4_PRODUCT)
        data.pop("ap_guide_prompt")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "product.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            disabled = gen.render(REPO, SZPI_BOARD, path)
        self.assertRegex(disabled[gen.HEADER_NAME], rb'#define XIAOTAI_AP_GUIDE_PROMPT +""')
        self.assertEqual(enabled[gen.POLICY_NAME], disabled[gen.POLICY_NAME])
        self.assertNotIn(b"AP_GUIDE_PROMPT", enabled[gen.CMAKE_NAME])

    @unittest.skipUnless(shutil.which("cmake"), "requires CMake")
    def test_ap_guide_cmake_include_scope(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            module = Path("core/cloud/assembly/local_guide.cmake")
            (root / module).parent.mkdir(parents=True)
            shutil.copyfile(REPO / module, root / module)
            wav = root / "product/assets/audio/prompts/test.wav"
            wav.parent.mkdir(parents=True)
            wav.write_bytes(b"RIFF")
            (root / gen.HEADER_NAME).write_text(
                '#define XIAOTAI_AP_GUIDE_PROMPT "test.wav"\n', encoding="utf-8")
            (root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.16)
project(guide C)
function(import_guide)
    include(core/cloud/assembly/local_guide.cmake)
endfunction()
import_guide()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/probe.c" "")
add_library(probe OBJECT "${CMAKE_CURRENT_BINARY_DIR}/probe.c")
xiaotai_target_local_guide(probe "${CMAKE_CURRENT_SOURCE_DIR}")
""", encoding="utf-8")
            command = ["cmake", "-S", str(root), "-B", str(root / "build")]
            result = subprocess.run(command, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            header = root / "build/probe_prompts/ap_guide_data.h"
            self.assertIn(b"0x52,0x49,0x46,0x46,", header.read_bytes())
            wav.unlink()
            wav.mkdir()
            result = subprocess.run(command, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"invalid local guide recording", result.stderr)

    def test_generated_policy_checkout_keeps_lf(self):
        for _, _, directory in gen.TARGETS:
            path = (Path(directory) / gen.POLICY_NAME).as_posix()
            with self.subTest(path=path):
                attr = subprocess.check_output(["git", "check-attr", "eol", "--", path], cwd=REPO, text=True)
                self.assertEqual(attr.strip(), f"{path}: eol: lf")
                self.assertNotIn(b"\r", (REPO / path).read_bytes())

    def test_camera_free_control(self):
        data = dict(HOST_PRODUCT, schema_version=3, required_features=["remote_control"],
                    optional_features=["live_view"], interaction={"display_content": "none"}, arbitration={})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "product.json"
            path.write_text(json.dumps(data))
            files = gen.render(REPO, C3_BOARD, path)
            header = files[gen.HEADER_NAME].decode()
            self.assertRegex(header, r"XIAOTAI_FEATURE_REMOTE_CONTROL\s+1\b")
            self.assertRegex(header, r"XIAOTAI_FEATURE_LIVE_VIEW\s+0\b")
            self.assertNotIn("XIAOTAI_NEED_CAMERA", header)
            self.assertIn("XIAOTAI_NEED_NETWORK", header)
            self.assertNotIn("ENABLE_REMOTE_CONTROL", header)
            self.assertIn(b"set(XIAOTAI_FEATURE_REMOTE_CONTROL 1)", files[gen.CMAKE_NAME])
            self.assertIn("remote_control", json.loads(files["budget.json"])["components"])

    def test_policy_c_and_cpp(self):
        shared = dict(schema_version=3, required_features=["call"], optional_features=[])
        automatic = dict(video_mismatch="fallback_audio", busy_policy="preempt_by_priority")
        door = dict(shared, id="doorbell", home="doorbell", applications=["doorbell"],
                    call_policy=dict(automatic, answer_mode="always_auto", camera_permit="auto", ring_timeout_s=60),
                    arbitration=dict(policy="doorbell", priorities=["alarm", "live_view", "call"]),
                    interaction=dict(display_content="status", layout="compact", voice={"enabled": False},
                                     key_bindings={"idle.aux1.short": "custom:unlock_door",
                                                   "idle.aux2.short": "custom:trigger_alarm", "idle.main.double": None}),
                    branding=dict(display_name="门铃", ap_ssid_prefix="Doorbell-", bind_base_url="https://bell.example",
                                  discovery_url="https://service.example/tenant/services",
                                  portal=dict(title='Door "A"', subtitle="Please ring", footer="Thanks"),
                                  network_defaults=dict(timezone_offset_min=0, dns_servers=["1.1.1.1"], ntp_servers=[])),
                    binding=dict(headless_min_volume_pct=0, require_local_confirm=True))
        care = dict(shared, id="elderly-care", home="elderly-care", applications=["elderly-care"],
                    call_policy=dict(automatic, answer_mode="whitelist_auto", camera_permit="whitelist_auto",
                                     auto_answer_delay_s=3, ring_timeout_s=45, resume_room_after_call=True),
                    arbitration=dict(policy="care", priorities=["emergency", "call", "room", "ai_talk"]),
                    interaction=dict(display_content="eyes", key_timings=dict(long_ms=800, debounce_ms=25),
                                     rescue_key=dict(enabled=False, combo_enabled=True, hold_ms=15000),
                                     voice=dict(enabled=True, force_wake_headless=False, custom_skills_passthrough=True,
                                                allowed_intents=["call_hangup", "volume"], forbidden_intents=["factory_reset"])),
                    binding=dict(headless_min_volume_pct=90), ota=dict(headless_policy="auto_idle"),
                    branding=dict(ap_ssid_prefix="CareHub-", discovery_url="http://localhost:8080/discover"))
        checks = [
            (dict(shared, id="neutral", home="neutral", applications=["neutral"], interaction={}), """
                assert(!c.has_ring_timeout_s && c.ring_timeout_s == XIAOTAI_DEFAULT_RING_TIMEOUT_S);
                assert(!i.key_binding_count && !i.key_bindings);
                assert(!b.display_name && !b.ap_ssid_prefix && !b.bind_base_url);
                assert(b.discovery_url == NULL);
                assert(!b.portal.title && !b.portal.subtitle && !b.portal.footer);
                assert(!n.has_timezone_offset && !n.timezone_offset_min);
                assert(!n.dns_servers && !n.dns_server_count && !n.ntp_servers && !n.ntp_server_count);
            """),
            (dict(care, arbitration=dict(policy="custom", priorities=["room", "alarm", "emergency"]),
                  interaction=dict(layout="auto", key_bindings={"incoming.main.short": "answer"}),
                  branding=dict(discovery_url=None,
                                network_defaults=dict(dns_servers=[], ntp_servers=["time.example"]))), """
                assert(b.discovery_url == NULL);
                assert(p.arbitration.policy == XIAOTAI_ARB_POLICY_CUSTOM && c.ring_timeout_s == 45);
                assert(p.layout == XIAOTAI_LAYOUT_AUTO);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_ROOM] == 3);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_ALARM] == 2);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_EMERGENCY] == 1);
                assert(!p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_AI_TALK]);
                assert(!strcmp(i.key_bindings[0].state, "incoming") && !strcmp(i.key_bindings[0].action, "answer"));
                assert(n.dns_servers && n.dns_server_count == 0 && n.ntp_server_count == 1);
                assert(!strcmp(n.ntp_servers[0], "time.example"));
            """),
            (legacy_product(voice=True, ring=30), """
                assert(c.answer_mode == XIAOTAI_ANSWER_MANUAL && c.camera_permit == XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM);
                assert(c.video_mismatch == XIAOTAI_VIDEO_MISMATCH_REJECT && c.busy_policy == XIAOTAI_BUSY_REJECT);
                assert(!c.resume_room_after_call && c.ring_timeout_s == 30 && !c.auto_answer_delay_s);
                assert(p.arbitration.policy == XIAOTAI_ARB_POLICY_PHONE && !p.arbitration.priority_rank[0]);
                assert(!p.binding.require_local_confirm && p.binding.headless_min_volume_pct == 35);
                assert(p.ota.headless_policy == XIAOTAI_OTA_HEADLESS_CLOUD_CONFIRMED);
                assert(c.has_ring_timeout_s && !b.display_name && !b.ap_ssid_prefix && !b.bind_base_url);
                assert(b.discovery_url == NULL);
                assert(!b.portal.title && !b.portal.subtitle && !b.portal.footer);
                assert(!n.has_timezone_offset && !n.timezone_offset_min);
                assert(!n.dns_servers && !n.dns_server_count && !n.ntp_servers && !n.ntp_server_count);
                assert(!i.key_bindings && !i.key_binding_count && i.rescue_key.hold_ms == 10000);
                assert(i.voice.enabled_mode == XIAOTAI_POLICY_ENABLED && !i.voice.allowed_intents_mask);
                assert(i.key_timings.long_ms == 700 && i.key_timings.double_window_ms == 320);
                assert(i.key_timings.room_ptt_ms == 250 && i.key_timings.reprovision_ms == 3000);
            """),
            (door, r"""
                assert(c.answer_mode == XIAOTAI_ANSWER_ALWAYS_AUTO && c.camera_permit == XIAOTAI_CAMERA_PERMIT_AUTO);
                assert(c.ring_timeout_s == 60 && c.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO);
                assert(p.display_content == XIAOTAI_DISPLAY_CONTENT_STATUS && p.layout == XIAOTAI_LAYOUT_COMPACT);
                assert(p.arbitration.policy == XIAOTAI_ARB_POLICY_DOORBELL);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_LIVE_VIEW] == 2);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_CALL] == 1);
                assert(i.voice.enabled_mode == XIAOTAI_POLICY_DISABLED && i.key_binding_count == 3);
                assert(!strcmp(i.key_bindings[0].key, "aux1") && !strcmp(i.key_bindings[0].action, "custom:unlock_door"));
                assert(!strcmp(i.key_bindings[1].action, "custom:trigger_alarm") && !i.key_bindings[2].action);
                assert(p.binding.require_local_confirm && p.binding.has_headless_min_volume_pct && !p.binding.headless_min_volume_pct);
                assert(!strcmp(b.ap_ssid_prefix, "Doorbell-") && !strcmp(b.portal.title, "Door \"A\""));
                assert(!strcmp(b.display_name, "门铃") && !strcmp(b.bind_base_url, "https://bell.example"));
                assert(b.discovery_url && !strcmp(b.discovery_url, "https://service.example/tenant/services"));
                assert(!strcmp(b.portal.subtitle, "Please ring") && !strcmp(b.portal.footer, "Thanks"));
                assert(n.has_timezone_offset && !n.timezone_offset_min && n.ntp_servers && !n.ntp_server_count);
                assert(n.dns_server_count == 1 && !strcmp(n.dns_servers[0], "1.1.1.1"));
            """),
            (care, """
                assert(c.answer_mode == XIAOTAI_ANSWER_WHITELIST_AUTO && c.auto_answer_delay_s == 3);
                assert(c.camera_permit == XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO && c.ring_timeout_s == 45);
                assert(c.resume_room_after_call && c.busy_policy == XIAOTAI_BUSY_PREEMPT_BY_PRIORITY);
                assert(p.arbitration.policy == XIAOTAI_ARB_POLICY_CARE);
                assert(p.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_EMERGENCY] == 4);
                assert(i.key_timings.long_ms == 800 && i.key_timings.debounce_ms == 25);
                assert(i.rescue_key.mode == XIAOTAI_POLICY_DISABLED && i.rescue_key.hold_ms == 15000);
                assert(i.rescue_key.combo_mode == XIAOTAI_POLICY_ENABLED && i.voice.custom_skills_passthrough);
                assert(i.voice.force_wake_headless_mode == XIAOTAI_POLICY_DISABLED);
                assert(i.voice.allowed_intents_mask == (XIAOTAI_VOICE_INTENT_CALL_HANGUP | XIAOTAI_VOICE_INTENT_VOLUME));
                assert(i.voice.forbidden_intents_mask == XIAOTAI_VOICE_INTENT_FACTORY_RESET);
                assert(p.binding.headless_min_volume_pct == 90 && p.ota.headless_policy == XIAOTAI_OTA_HEADLESS_AUTO_IDLE);
                assert(!strcmp(b.ap_ssid_prefix, "CareHub-") && !n.has_timezone_offset);
                assert(b.discovery_url && !strcmp(b.discovery_url, "http://localhost:8080/discover"));
                assert(!b.bind_base_url && !b.display_name && !n.ntp_servers && !n.ntp_server_count);
            """),
        ]
        for data, assertions in checks:
            with self.subTest(product=data["id"]), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp)
                with mock.patch.object(gen, "read_json", side_effect=[gen.read_json(P4_BOARD), data]):
                    files = gen.render(REPO, P4_BOARD, REPO / "products" / data["id"] / "product.json")
                self.check_policy(out, files, data, assertions)

    def test_policy_zero_initializes_future_branding_field(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            header = Path("xiaotai/product_policy.h")
            contract = (REPO / "common/framework/include" / header).read_text(encoding="utf-8")
            end = "} xiaotai_branding_policy_t;"
            (out / header).parent.mkdir()
            (out / header).write_text(contract.replace(end, "    const char *future_optional;\n" + end),
                                      encoding="utf-8")
            files = gen.render(REPO, P4_BOARD, P4_PRODUCT)
            self.check_policy(out, files, gen.read_json(P4_PRODUCT), """
                (void)i;
                (void)n;
                assert(b.future_optional == NULL);
            """)

    def test_reference_product_policies(self):
        checks = {
            "companion": """
                assert(c.answer_mode == XIAOTAI_ANSWER_MANUAL && c.ring_timeout_s == 30);
                assert(c.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO);
                assert(i.voice.enabled_mode == XIAOTAI_POLICY_ENABLED && XIAOTAI_PRODUCT_VOICE_CONTROL);
                assert(i.rescue_key.mode == XIAOTAI_POLICY_ENABLED && i.key_binding_count == 9);
                const xiaotai_key_binding_rule_t expected[] = {
                    {"idle", "main", "double", "call_first_audio"},
                    {"idle", "call", "short", "call_first_audio"},
                    {"idle", "ptt", "short", NULL},
                    {"ai", "main", "short", "ai_interrupt"},
                    {"ai", "main", "double", "call_first_audio"},
                    {"room_active", "main", "double", NULL},
                    {"room_connecting", "main", "double", NULL},
                    {"room_active", "main", "hold", "room_ptt"},
                    {"room_active", "ptt", "hold", "room_ptt"},
                };
                for (size_t j = 0; j < i.key_binding_count; ++j) {
                    const xiaotai_key_binding_rule_t *a = &i.key_bindings[j], *e = &expected[j];
                    assert(!strcmp(a->state, e->state) && !strcmp(a->key, e->key));
                    assert(!strcmp(a->gesture, e->gesture));
                    assert(e->action ? a->action && !strcmp(a->action, e->action) : !a->action);
                }
                assert(!strcmp(b.display_name, "小钛") && !strcmp(b.ap_ssid_prefix, "XiaoTai-"));
            """,
            "doorbell": """
                assert(c.answer_mode == XIAOTAI_ANSWER_ALWAYS_AUTO && c.ring_timeout_s == 60);
                assert(c.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO);
                assert(i.voice.enabled_mode == XIAOTAI_POLICY_DISABLED && !XIAOTAI_PRODUCT_VOICE_CONTROL);
                assert(i.rescue_key.mode == XIAOTAI_POLICY_ENABLED && i.key_binding_count == 3);
                assert(!strcmp(b.display_name, "智能门铃") && !strcmp(b.ap_ssid_prefix, "Doorbell-"));
                CHECK_KEY(0, "idle", "aux1", "custom:unlock_door");
                CHECK_KEY(1, "in_call", "aux1", "custom:unlock_door");
                CHECK_KEY(2, "idle", "aux2", "custom:trigger_alarm");
            """,
            "elderly-care": """
                assert(c.answer_mode == XIAOTAI_ANSWER_WHITELIST_AUTO && c.auto_answer_delay_s == 3);
                assert(c.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO && c.ring_timeout_s == 45);
                assert(i.voice.enabled_mode == XIAOTAI_POLICY_ENABLED && XIAOTAI_PRODUCT_VOICE_CONTROL);
                assert(i.rescue_key.mode == XIAOTAI_POLICY_DISABLED && i.key_binding_count == 2);
                assert(!strcmp(b.display_name, "暖心看护") && !strcmp(b.ap_ssid_prefix, "CareHub-"));
                CHECK_KEY(0, "idle", "aux1", "custom:emergency_call");
                CHECK_KEY(1, "idle", "aux2", "custom:care_assist");
            """,
        }
        common = r"""
            assert(b.discovery_url && !strcmp(b.discovery_url, "http://ep-open.tangeopen.com/services"));
            assert(c.has_ring_timeout_s && !n.dns_servers && !n.dns_server_count);
            assert(i.rescue_key.hold_ms == 10000);
            #define CHECK_KEY(idx, s, k, a) do { \
                const xiaotai_key_binding_rule_t rule = i.key_bindings[idx]; \
                assert(!strcmp(rule.state, s) && !strcmp(rule.key, k)); \
                assert(!strcmp(rule.gesture, "short") && !strcmp(rule.action, a)); \
            } while (0)
        """
        for board in (P4_BOARD, C3_BOARD):
            for name, assertions in checks.items():
                with self.subTest(board=board.parent.name, product=name), tempfile.TemporaryDirectory() as tmp:
                    path = REPO / "products" / name / "product.json"
                    files = gen.render(REPO, board, path)
                    self.check_policy(Path(tmp), files, gen.read_json(path), common + assertions)

    def check_policy(self, out, files, data, assertions):
        for name in (gen.HEADER_NAME, gen.POLICY_NAME):
            (out / name).write_bytes(files[name])
        probe = """
            #undef NDEBUG
            #include <assert.h>
            #include <string.h>
            #include "xiaotai/product_policy.h"
            #include "xiaotai_product_policy_gen.h"
            int main(void) {
                const xiaotai_product_policy_t p = g_xiaotai_product_policy;
                const xiaotai_call_policy_t c = p.call_policy;
                const xiaotai_interaction_policy_t i = p.interaction;
                const xiaotai_branding_policy_t b = p.branding;
                const xiaotai_network_defaults_t n = b.network_defaults;
                assert(p.struct_size == sizeof(p) && p.policy_version == 1);
                assert(c.has_ring_timeout_s == %d);
                assert(!strcmp(p.product_id, "%s") && !strcmp(p.home_app, p.product_id));
                assert(p.application_count == 1 && !strcmp(p.applications[0], p.product_id));
                %s
                return 0;
            }
        """ % (int("ring_timeout_s" in data.get("call_policy", data.get("arbitration", {}))),
               data["id"], assertions)
        for compiler, std, ext in (("cc", "c11", "c"), ("c++", "c++17", "cpp")):
            with self.subTest(std=std):
                source = out / ("policy." + ext)
                source.write_text(probe, encoding="utf-8")
                subprocess.run([compiler, "-std=" + std, "-Wall", "-Wextra", "-Werror", "-Wpedantic",
                                "-I", REPO / "common/framework/include", source, "-o", out / "probe"], check=True)
                subprocess.run([out / "probe"], check=True)


def quiet_main(argv):
    with contextlib.redirect_stdout(io.StringIO()) as out:
        code = gen.main(argv)
    return code, out.getvalue()


class PlatformConfigTests(unittest.TestCase):
    def test_unspecified_stack_does_not_prefer_a_missing_stack(self):
        board = {"coprocessors": {"a": {"firmware": {"stack": "custom-rpc"}}, "b": {}}}
        self.assertEqual(gen._select_primary_coprocessor(board, None)[0], "a")

    def test_component_catalog_matches_shared_build_and_follows_plugin(self):
        # first-use lists components by evaluating the public table against BoardFacts.
        def catalog():
            facts = gen.BoardFacts(gen.read_json(P4_BOARD))
            return [name for name, wanted in gen.COMPONENTS if wanted(facts)]

        cmake = gen.render(REPO, P4_BOARD, P4_PRODUCT)[gen.CMAKE_NAME].decode()
        components = re.search(r"set\(XIAOTAI_COMPONENTS\n([^)]*)\)", cmake).group(1).split()
        self.assertIn("xiaotai_esp_app", components)
        self.assertEqual(catalog(), components)
        replacement = config.ConfigPlugin(mock.Mock(return_value=gen.PlatformConfig()),
                                          shared_components=lambda caps, network: ("xiaotai_fixture",))
        with mock.patch.dict(gen.CONFIG_PLUGINS, {"esp-idf": replacement}):
            self.assertNotIn("xiaotai_esp_app", catalog())
            cmake = gen.render(REPO, P4_BOARD, P4_PRODUCT)[gen.CMAKE_NAME]
            self.assertNotIn(b"xiaotai_esp_app", cmake)
            self.assertIn(b"xiaotai_fixture", cmake)

    def test_new_mcu_uses_only_registry_entries_for_standalone_generation(self):
        # A new SDK need not describe IDF buses, use its app directory or link its components.
        with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
            root = Path(tmp).resolve()
            for name in ("product/interaction/profiles.json", gen.NEEDS_HEADER, gen.VERSION_FILE):
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO / name, root / name)
            project = root / "firmware/acme/app"
            project.mkdir(parents=True)
            (project / "CMakeLists.txt").touch()
            path = root / "board.json"
            (root / "README.md").touch()
            board = dict(HOST_BOARD, id="acme-demo", platform="acme", target="m33", revision=None,
                         sdk={"name": "Acme", "version": "1"}, project_dir="firmware/acme/app",
                         resources={"flash_bytes": 4 << 20, "ram_bytes": 512 << 10, "psram_bytes": 0},
                         migration={"stage": "board-adapter"},
                         keys=[{"name": "main", "role": "user", "software_readable": True}],
                         wiring={"devices": {"audio": {}, "display": {}}})
            path.write_text(json.dumps(board))
            product = root / "product.json"
            ui = {"profile": "headless-key", "layout": "none"}
            product.write_text(json.dumps(dict(HOST_PRODUCT, interaction=ui)))

            def validate_drivers(physical):
                self.assertEqual(physical["project_dir"], "firmware/acme/app")
                self.assertIn("display", physical["wiring"]["devices"])

            def prune_wiring(wiring, disabled):
                for role in disabled:
                    wiring["devices"].pop(role, None)

            def configure(directory, selected):
                (directory / "routes.txt").write_text(",".join(selected["wiring"]["devices"]))

            def adjust_costs(selected, costs):
                self.assertNotIn("display", selected["wiring"]["devices"])
                costs["acme"] = {"ram_bytes": 4096}

            def render(selected, quote):
                routes = ",".join(selected["wiring"]["devices"])
                return gen.PlatformConfig(files={
                    "acme.defaults": b"ACME_AUDIO=y\n",
                    "xiaotai_board_gen.c": f"const char routes[] = {quote(routes)};\n".encode(),
                })

            # Count the real registry owners, including target admission. No dispatcher is patched.
            drivers = mock.Mock(side_effect=validate_drivers)
            capacity = mock.Mock(return_value=1)
            registrations = (
                (gen.board_registry, "PLATFORM_TARGETS", {"m33"}),
                (platforms, "WIRING_PLUGINS", SimpleNamespace(validate_drivers=drivers, button_capacity=capacity)),
                (platforms, "PROJECT_PLUGINS", SimpleNamespace(prune_wiring=prune_wiring, configure=configure)),
                (platforms, "BUDGET_PLUGINS", adjust_costs),
                (config, "CONFIG_PLUGINS", config.ConfigPlugin(render)),
            )
            self.assertLessEqual(len({owner.__file__ for owner, _, _ in registrations}), 6)
            for owner, registry, entry in registrations:
                stack.enter_context(mock.patch.dict(getattr(owner, registry), {"acme": entry}))
            files = gen.render(root, path, product)
            drivers.assert_called_once()
            capacity.assert_called_once()
            self.assertRegex(files[gen.HEADER_NAME], rb'XIAOTAI_BOARD_TITLE\s+"Test M33"')
            self.assertEqual(files["acme.defaults"], b"ACME_AUDIO=y\n")
            self.assertEqual(files["xiaotai_board_gen.c"], b'const char routes[] = "audio";\n')
            self.assertNotIn(b"xiaotai_esp_app", files[gen.CMAKE_NAME])
            self.assertNotIn(b"xiaotai_hal_drivers", files[gen.CMAKE_NAME])
            report = json.loads(files["budget.json"])
            costs = report["components"]
            self.assertEqual(costs["acme"], {"ram_bytes": 4096})
            self.assertNotIn("display", costs)
            physical, resolved = gen.validate(root, path, product)
            gen.product_build.configure(project, gen.product_build.select(physical, resolved))
            self.assertEqual((project / "routes.txt").read_text(), "audio")
            self.assertIn("display", physical["wiring"]["devices"])
            board["resources"]["ram_bytes"] = report["total"]["ram_bytes"] - 1
            path.write_text(json.dumps(board))
            with self.assertRaises(gen.BudgetError):
                gen.run(root, path, product, root / "out", check=False)
            self.assertFalse((root / "out").exists())

    def test_registered_board_requires_a_config_plugin(self):
        with mock.patch.dict(gen.CONFIG_PLUGINS, clear=True):
            for entry in (gen.validate, gen.render):
                with self.subTest(entry=entry.__name__), self.assertRaisesRegex(gen.ConfigError, "esp-idf"):
                    entry(REPO, P4_BOARD, P4_PRODUCT)

    def test_plugin_validates_physical_board_and_renders_only_selected_devices(self):
        plugin = config.ConfigPlugin(render=mock.Mock(), validate=mock.Mock())
        plugin.render.return_value = gen.PlatformConfig(
            files={"fixture.defaults": b"CONFIG_FIXTURE=y\n"},
            board_cmake=["set(FIXTURE_BOARD ON)"],
            sdk_cmake=["set(FIXTURE_SDK ON)"],
        )
        product = gen.read_json(REPO / "products/doorbell/product.json")
        product["optional_features"] = []
        with mock.patch.dict(gen.CONFIG_PLUGINS, {"esp-idf": plugin}), \
                mock.patch.object(gen, "read_json", side_effect=[gen.read_json(P4_BOARD), product]):
            files = gen.render(REPO, P4_BOARD, REPO / "external/doorbell/product.json")
        plugin.validate.assert_called_once()
        plugin.render.assert_called_once()
        self.assertIn("camera", plugin.validate.call_args.args[1]["wiring"]["devices"])
        self.assertNotIn("camera", plugin.render.call_args.args[0]["wiring"]["devices"])
        self.assertEqual(files["fixture.defaults"], b"CONFIG_FIXTURE=y\n")
        self.assertNotIn("xiaotai_p4.defaults", files)
        self.assertNotIn("xiaotai_hosted.defaults", files)
        self.assertIn(b"set(FIXTURE_BOARD ON)\n", files[gen.CMAKE_NAME])
        self.assertIn(b"set(FIXTURE_SDK ON)\n", files[gen.CMAKE_NAME])

    def test_plugin_rejection_stops_generation_before_any_write(self):
        plugin = config.ConfigPlugin(render=mock.Mock(), validate=mock.Mock())
        plugin.validate.side_effect = gen.ConfigError("fixture rejected")
        with mock.patch.dict(gen.CONFIG_PLUGINS, {"esp-idf": plugin}), \
                tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            with self.assertRaisesRegex(gen.ConfigError, "fixture rejected"):
                gen.run(REPO, P4_BOARD, P4_PRODUCT, out, check=False)
            self.assertFalse(out.exists())
            plugin.render.assert_not_called()


class PlatformProjectTests(unittest.TestCase):
    def test_szpi_s31_board_profile_does_not_change_mosaico(self):
        board = REPO / "boards/lckfb/szpi-esp32s31/board.json"
        profile = build.IDF / build.PROFILES["esp32s31"]
        with tempfile.TemporaryDirectory() as tmp:
            _, single = stage(board, P4_PRODUCT, Path(tmp) / "single", None)
            defaults = (single / "sdkconfig.defaults").read_text().splitlines()
            self.assertIn("CONFIG_ESP_CONSOLE_UART_DEFAULT=y", defaults)
            self.assertIn("CONFIG_TINYUSB_CDC_ENABLED=n", defaults)
            self.assertEqual((single / "main/idf_component.yml").read_bytes(),
                             board.with_name("idf_component.yml").read_bytes())
            self.assertIn("factory, app, factory, 0x10000, 0xf00000", (single / "partitions.csv").read_text())
            source = single / "generated/xiaotai_board_gen.c"
            board_smoke.compile_board(REPO, source, single)
            code = source.read_text()
            self.assertIn('#include "xiaotai/drivers/audio_es8389.h"', code)
            self.assertIn("xiaotai_board_hook_init(s_i2c)", code)
            self.assertIn(".mic_gain_db = 24,", code)
            self.assertIn("xiaotai_audio_es8389_create", code)
            self.assertIn("xiaotai_board_hook_amp_power", code)
            _, original = stage(MOSAICO_BOARD, P4_PRODUCT, Path(tmp) / "original", None)
            for name in ("sdkconfig.defaults", "partitions.csv"):
                self.assertEqual((original / name).read_bytes(), (profile / name).read_bytes())

    def test_szpi_s31_power_sequence(self):
        board = REPO / "boards/lckfb/szpi-esp32s31"
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "power.exe"
            subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Ihal/drivers/include", "-Ihal/include",
                            "-Iport/include", board / "board_hooks.c", board / "tests/power.c",
                            "-o", exe], cwd=REPO, check=True)
            subprocess.run([exe], check=True)

    def s31_probe(self, tmp, **resources):
        board = gen.read_json(MOSAICO_BOARD)
        board["id"] = "probe-s31"
        del board["wiring"]["launcher_wifi"]
        board["resources"]["reserved_bytes"] = {"flash_bytes": 1}
        board["resources"].update(resources)
        board["wiring"]["buses"]["i2s"]["bclk_pin"] = 5
        del board["wiring"]["hooks"]
        path = Path(tmp) / "board.json"
        path.write_text(json.dumps(board), encoding="utf-8")
        return path

    def test_s31_single_slot_requires_target(self):
        self.assertFalse(gen.product_build.supports_s31_single_slot({"wiring": {"buses": {}}}))

    def test_s31_single_slot_rejects_isolated_before_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.s31_probe(tmp)
            out = Path(tmp) / "out"
            self.assertTrue(gen.standalone(gen.read_json(path), path, P4_PRODUCT, gen.ROOT))
            with self.assertRaisesRegex(gen.ConfigError, "s31-single-slot requires a registered"):
                stage(path, P4_PRODUCT, out, None, s31_single_slot=True)
            self.assertFalse(out.exists())

    def test_registered_s31_single_slot_rejects_invalid_flash_before_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.s31_probe(tmp, flash_bytes=12 << 20)
            out = Path(tmp) / "out"
            with mock.patch.object(gen, "standalone", return_value=False):
                with self.assertRaisesRegex(gen.ConfigError, "flash_bytes: unsupported flash capacity"):
                    stage(path, P4_PRODUCT, out, None, s31_single_slot=True)
            self.assertFalse(out.exists())

    def test_s31_single_slot_cli_applies_memory_and_partition_together(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.s31_probe(tmp, flash_bytes=8 << 20, psram_bytes=8 << 20, octal_memory=False)
            out = Path(tmp) / "out"
            argv = ["build_3_0.py", "--board", str(path), "--product", str(P4_PRODUCT),
                    "--out", str(out), "--s31-single-slot", "--generate-only"]
            with mock.patch.object(gen, "standalone", return_value=False), mock.patch.object(sys, "argv", argv):
                self.assertEqual(build.main(), 0)
            project = out / "project"
            defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
            self.assertEqual([line for line in defaults if line.startswith("CONFIG_ESPTOOLPY_FLASHSIZE")],
                             ["CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y", 'CONFIG_ESPTOOLPY_FLASHSIZE="8MB"'])
            self.assertIn("CONFIG_SPIRAM_MODE_QUAD=y", defaults)
            self.assertNotIn("CONFIG_SPIRAM_MODE_OCT=y", defaults)
            table = (project / "partitions.csv").read_bytes()
            self.assertNotIn(b"\r", table)
            self.assertIn(b"factory, app, factory, 0x10000, 0x7ef000\n", table)

    def test_registered_s31_single_slot_is_explicit(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.s31_probe(tmp)
            # Exercise registered staging without installing the synthetic board in boards/.
            profile = build.IDF / build.PROFILES["esp32s31"] / "partitions.csv"
            expected = profile.read_bytes()
            with mock.patch.object(gen, "standalone", return_value=False):
                _, project = stage(path, P4_PRODUCT, Path(tmp) / "single", None,
                                   s31_single_slot=True)
                _, fallback = stage(path, P4_PRODUCT, Path(tmp) / "fallback", None)
                self.assertEqual((fallback / "partitions.csv").read_bytes(), expected)
            rows = csv.reader((project / "partitions.csv").read_text().splitlines(), skipinitialspace=True)
            self.assertEqual([(r[0], r[1], r[2], int(r[3], 0), int(r[4], 0))
                              for r in rows if r and not r[0].startswith("#")], [
                ("nvs", "data", "nvs", 0x9000, 0x6000),
                ("phy_init", "data", "phy", 0xf000, 0x1000),
                ("factory", "app", "factory", 0x10000, 0xfef000),
            ])
            _, default = stage(MOSAICO_BOARD, P4_PRODUCT, Path(tmp) / "default", None)
            self.assertEqual((default / "partitions.csv").read_bytes(), expected)

    def test_s31_single_slot_rejects_mosaico_and_other_chips_before_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "out"
            for board in (MOSAICO_BOARD, P4_BOARD):
                with self.subTest(board=board), self.assertRaisesRegex(gen.ConfigError, "s31-single-slot"):
                    stage(board, P4_PRODUCT, out, None, s31_single_slot=True)
                self.assertFalse(out.exists())

    def test_foreign_platform_cannot_prune_esp_wiring_or_write_an_idf_project(self):
        physical, product = gen.validate(REPO, P4_BOARD, P4_PRODUCT)
        for platform in ("beken", "linux", "unknown", None, [], {}):
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as tmp:
                board = dict(physical, platform=platform)
                project = Path(tmp)
                (project / "main").mkdir()
                inputs = {"sdkconfig.defaults": b"CONFIG_SPIRAM=y\n", "main/idf_component.yml": b"dependencies:\n",
                          "dependencies.lock": b"keep\n"}
                for name, content in inputs.items():
                    (project / name).write_bytes(content)
                with self.assertRaisesRegex(gen.ConfigError, "工程"):
                    gen.product_build.configure(project, board)
                self.assertEqual({f.relative_to(project).as_posix(): f.read_bytes()
                                  for f in project.rglob("*") if f.is_file()}, inputs)
                with self.assertRaisesRegex(gen.ConfigError, "工程"):
                    gen.product_build.select(board, product)

    def test_missing_project_plugin_fails_before_staging(self):
        with mock.patch.dict(platforms.PROJECT_PLUGINS, clear=True), tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "out"
            with self.assertRaisesRegex(gen.ConfigError, "esp-idf"):
                product = Path(tmp) / "product.json"
                product.write_bytes((REPO / "products/doorbell/product.json").read_bytes())
                stage(P4_BOARD, product, out, None)
            self.assertFalse(out.exists())
            # The shared application does not use standalone device pruning.
            self.assertIn("xiaotai_board_gen.c", gen.render(REPO, P4_BOARD, P4_PRODUCT))

    def test_plugin_prunes_a_copy_before_project_configuration(self):
        physical = gen.read_json(P4_BOARD)
        board = dict(physical, platform="fixture", wiring={"routes": ["display", "audio"]})
        product = dict(features=["call"], interaction=dict(profile="headless-key", voice_control=False))

        def prune(wiring, disabled):
            self.assertEqual(disabled, {"display", "touch", "camera"})
            wiring["routes"].remove("display")

        plugin = mock.Mock()
        plugin.prune_wiring.side_effect = prune
        with mock.patch.dict(platforms.PROJECT_PLUGINS, {"fixture": plugin}), tempfile.TemporaryDirectory() as tmp:
            selected = gen.product_build.select(board, product)
            self.assertEqual(board["wiring"]["routes"], ["display", "audio"])
            self.assertIn("display", board["peripherals"])
            self.assertEqual(selected["wiring"]["routes"], ["audio"])
            self.assertNotIn("display", selected["peripherals"])
            self.assertNotIn("display", selected["capabilities"])
            gen.product_build.configure(Path(tmp), selected)
            plugin.configure.assert_called_once_with(Path(tmp), selected)


class PlatformBudgetTests(unittest.TestCase):
    def test_wiring_alone_does_not_select_an_esp_budget(self):
        board, product = gen.validate(REPO, C3_BOARD, P4_PRODUCT)
        for platform in ("linux", "beken", "unknown", None, [], {}):
            with self.subTest(platform=platform), self.assertRaisesRegex(gen.ConfigError, "预算"):
                gen.product_build.budget(dict(board, platform=platform), product, True)

    def test_missing_budget_plugin_blocks_validation_and_output(self):
        with mock.patch.dict(platforms.BUDGET_PLUGINS, clear=True), tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            with self.assertRaisesRegex(gen.ConfigError, "esp-idf"):
                gen.validate(REPO, P4_BOARD, P4_PRODUCT)
            with self.assertRaisesRegex(gen.ConfigError, "esp-idf"):
                gen.run(REPO, C3_BOARD, P4_PRODUCT, out, check=False)
            self.assertFalse(out.exists())

    def test_platform_costs_apply_after_selection_and_before_capacity_check(self):
        def charge(board, costs):
            self.assertNotIn("camera", board["wiring"]["devices"])
            self.assertNotIn("camera", costs)
            self.assertIn("tirtc", costs)
            costs["fixture"] = {"flash_bytes": board["resources"]["flash_bytes"]}

        product_path = REPO / "products/doorbell/product.json"
        product = dict(gen.read_json(product_path), optional_features=[])
        with mock.patch.dict(platforms.BUDGET_PLUGINS, {"esp-idf": charge}), \
                mock.patch.object(gen, "read_json", side_effect=[gen.read_json(P4_BOARD), product]), \
                self.assertRaises(gen.BudgetError) as failure:
            gen.render(REPO, P4_BOARD, REPO / "external/doorbell/product.json", tirtc=True)
        error, = failure.exception.errors
        self.assertEqual(error["path"], "/resources/flash_bytes")
        self.assertIn("fixture=", error["message"])

    def test_factory_partition_and_budget_agree_at_sector_boundaries(self):
        board = gen.read_json(C3_BOARD)
        for reserved in (4095, 4096, 4097):
            with self.subTest(reserved=reserved), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "board.json"
                board["resources"]["reserved_bytes"] = {"flash_bytes": reserved}
                path.write_text(json.dumps(board), encoding="utf-8")
                _, project = stage(path, P4_PRODUCT, Path(tmp) / "out", None)
                report = gen.read_json(project / "generated/budget.json")
                rows = csv.reader((project / "partitions.csv").read_text().splitlines(), skipinitialspace=True)
                factory, = (row for row in rows if row and row[0] == "factory")
                size = int(factory[4], 0)
                self.assertEqual(size, board["resources"]["flash_bytes"] - 0x10000
                                 - (4096 if reserved <= 4096 else 8192))
                overhead = report["components"]["partitions"]["flash_bytes"]
                self.assertEqual(size + overhead + reserved, report["capacity"]["flash_bytes"])


class UiRoutingTests(unittest.TestCase):
    def build_companion_fixture(self, fixture, tmp, compile_sources):
        configure = ["cmake", "-S", fixture, "-B", tmp]
        # Keep explicit toolchain choices. On Windows prefer Ninja + clang
        # when installed, otherwise let CMake discover Visual Studio.
        if not os.getenv("CC") and not os.getenv("CMAKE_GENERATOR"):
            if os.name == "nt":
                if shutil.which("ninja") and (cc := shutil.which("clang")):
                    configure.extend(["-G", "Ninja", f"-DCMAKE_C_COMPILER={cc}"])
            elif cc := shutil.which("cc") or shutil.which("gcc") or shutil.which("clang"):
                configure.append(f"-DCMAKE_C_COMPILER={cc}")
        commands = [configure]
        if compile_sources:
            commands.append(["cmake", "--build", tmp, "--verbose"])
        for command in commands:
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, f"{command!r}\n{result.stdout}")

    def test_companion_optional_sources_follow_resolved_product(self):
        component = REPO / "app/companion_ui/CMakeLists.txt"
        camera_less = REPO / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json"
        full = ["room", "live_view", "wechat", "video_call"]
        for board, features in ((SZPI_BOARD, []), (SZPI_BOARD, ["room"]), (SZPI_BOARD, ["live_view"]),
                                (SZPI_BOARD, full), (camera_less, full)):
            expected = ["room", "wechat"] if board == camera_less else features
            with self.subTest(board=board, features=features), tempfile.TemporaryDirectory() as tmp:
                data = gen.read_json(P4_PRODUCT)
                data["optional_features"] = features
                with mock.patch.object(gen, "read_json", side_effect=[gen.read_json(board), data]):
                    config = gen.render(REPO, board, P4_PRODUCT)[gen.CMAKE_NAME].decode()
                self.assertIn('set(XIAOTAI_UI_STACK "lvgl")', config)
                generated = Path(tmp) / "generated"
                generated.mkdir()
                (generated / gen.CMAKE_NAME).write_text(config)
                fixture = component.parent / "tests/feature_build"
                self.build_companion_fixture(fixture, tmp, not features)
                sources = [Path(name).name for name in (Path(tmp) / "sources.txt").read_text().split(";")]
                definitions = (Path(tmp) / "definitions.txt").read_text().split(";")
                for key in ("room", "live_view", "wechat", "video_call"):
                    self.assertIn(f"COMP_HAS_{key.upper()}={int(key in expected)}", definitions)
                self.assertIn("companion_pages_comms.c", sources)
                for feature in ("room", "live_view"):
                    self.assertEqual(f"companion_pages_{feature}.c" in sources, feature in expected)

    def test_companion_theme_switches_prune_sources_and_dependencies(self):
        fixture = REPO / "app/companion_ui/tests/feature_build"
        themes = ("LCD320", "LCD480", "COMPACT", "DUAL_EYE")
        for bits in (None, "0001", "0000", "0010", "1000", "0100"):
            with self.subTest(bits=bits), tempfile.TemporaryDirectory() as tmp:
                build = Path(tmp)
                generated = build / "generated"
                generated.mkdir()
                config = "set(CONFIG_XIAOTAI_UI_LVGL ON)\n"
                if bits:
                    config += "".join(f"set(XIAOTAI_UI_THEME_{key} {bit})\n" for key, bit in zip(themes, bits))
                (generated / gen.CMAKE_NAME).write_text(config)
                self.build_companion_fixture(fixture, tmp, False)
                sources = {Path(name).name for name in (build / "sources.txt").read_text().split(";")}
                deps = (build / "private_deps.txt").read_text().split(";")
                includes = {Path(name).resolve() for name in (build / "private_includes.txt").read_text().split(";")}
                enabled = {key for key, bit in zip(themes, bits or "1111") if bit == "1"}
                self.assertEqual((REPO / "app/ui_themes/compact/include") in includes, "COMPACT" in enabled)
                self.assertEqual("dual_eye.c" in sources, "DUAL_EYE" in enabled)
                self.assertEqual("compact_theme.c" in sources, "COMPACT" in enabled)
                self.assertEqual("xiaotai_theme_lcd_kit" in deps, bool(enabled - {"DUAL_EYE"}))
                for key in ("LCD320", "LCD480"):
                    self.assertEqual(f"xiaotai_theme_{key.lower()}" in deps, key in enabled)
                if bits:
                    definitions = (build / "definitions.txt").read_text().split(";")
                    for key, bit in zip(themes, bits):
                        self.assertIn(f"XIAOTAI_UI_THEME_{key}={bit}", definitions)

    def test_capabilities_drive_stack_and_resolved_feature_flags(self):
        for board, stack, video in (
            (SZPI_BOARD, "lvgl", 1), (P4_BOARD, "lvgl", 1),
            (REPO / "boards/m5stack/cores3-lite/board.json", "lvgl", 1),
            (REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json", "lvgl", 1),
            (REPO / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json", "lvgl", 0),
            (C3_BOARD, "status", 0), (MOSAICO_BOARD, "lvgl", 1),
        ):
            with self.subTest(board=board):
                files = gen.render(REPO, board, P4_PRODUCT)
                cmake = files[gen.CMAKE_NAME].decode()
                header = files[gen.HEADER_NAME].decode()
                for key, expected in (("UI_STACK", f'"{stack}"'), ("FEATURE_VIDEO_CALL", video),
                                      ("FEATURE_AI_TALK", 1), ("FEATURE_CALL", 1)):
                    self.assertIn(f"set(XIAOTAI_{key} {expected})", cmake)
                    self.assertRegex(header, rf"(?m)^#define XIAOTAI_{key}\s+{expected}$")

    def test_receive_only_video_needs_display_without_camera(self):
        files = gen.render(REPO, MOSAICO_BOARD, P4_PRODUCT)
        header = files[gen.HEADER_NAME].decode()
        cmake = files[gen.CMAKE_NAME].decode()
        for feature, value in (("VIDEO_CALL", 1), ("LIVE_VIEW", 0)):
            self.assertRegex(header, rf"XIAOTAI_FEATURE_{feature}\s+{value}\b")
            self.assertIn(f"set(XIAOTAI_FEATURE_{feature} {value})", cmake)
        self.assertIn("XIAOTAI_NEED_DISPLAY", header)
        self.assertNotIn("XIAOTAI_NEED_CAMERA", header)
        self.assertNotIn("xiaotai_hal_camera", cmake)
        self.assertNotRegex(cmake, r"set\(XIAOTAI_PRODUCT_NEEDS [^)]*\bCAMERA\b")

    def test_companion_stages_animated_face_only_with_external_memory(self):
        # A missing bool is off in the target project, unlike the host replay.
        small = REPO / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json"
        p4_43c = REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        cores3 = REPO / "boards/m5stack/cores3-lite/board.json"
        for board, animated in ((MOSAICO_BOARD, True), (P4_BOARD, True), (p4_43c, True),
                                (SZPI_BOARD, True), (cores3, True), (small, False)):
            with self.subTest(board=board), tempfile.TemporaryDirectory() as tmp:
                _, project = stage(board, P4_PRODUCT, Path(tmp) / "out", None)
                defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
                self.assertEqual("CONFIG_XIAOTAI_THEME_LCD_FACE=y" in defaults, animated)
                if animated:
                    self.assertIn("CONFIG_SPIRAM=y", defaults)

    def test_non_touch_lvgl_requires_exact_dual_eye_surface(self):
        path = REPO / "boards/mgkfb/bk7258/board.json"
        for capable, content, bits, expected in (
            (True, None, 16, "lvgl"), (True, "eyes", 16, "lvgl"), (True, "custom", 16, "lvgl"),
            (True, "status", 16, "status"), (False, "eyes", 16, "status"), (True, "eyes", 24, "status"),
        ):
            with self.subTest(capable=capable, content=content, bits=bits):
                board = gen.read_json(path)
                board["peripherals"]["display"].update(full_ui_capable=capable, color_bits=bits)
                product = gen.read_json(P4_PRODUCT)
                if content is not None:
                    product["interaction"]["display_content"] = content
                with mock.patch.object(gen, "read_json", side_effect=[board, product]):
                    files = gen.render(REPO, path, P4_PRODUCT)
                header = files[gen.HEADER_NAME].decode()
                self.assertRegex(header, r'XIAOTAI_PRODUCT_INTERACTION\s+"display-key"')
                self.assertRegex(header, rf'XIAOTAI_UI_STACK\s+"{expected}"')
                self.assertIn(f'set(XIAOTAI_UI_STACK "{expected}")', files[gen.CMAKE_NAME].decode())

    def test_non_touch_landscape_keeps_status_panel(self):
        # The dual-panel driver fixes its logical size. Use a valid 320x240
        # display with touch removed from both the capability and wiring tables.
        path = REPO / "boards/lckfb/bk7258/board.json"
        board = gen.read_json(path)
        board["capabilities"].remove("touch")
        del board["sdk_managed"]["touch"]
        board["peripherals"]["touch"] = {"presence": "absent"}
        board["peripherals"]["display"]["full_ui_capable"] = True
        with mock.patch.object(gen, "read_json", side_effect=[board, gen.read_json(P4_PRODUCT)]):
            files = gen.render(REPO, path, P4_PRODUCT)
        self.assertRegex(files[gen.HEADER_NAME].decode(), r'XIAOTAI_PRODUCT_INTERACTION\s+"display-key"')
        self.assertIn('set(XIAOTAI_UI_STACK "status")', files[gen.CMAKE_NAME].decode())

    def test_compact_route_respects_surface_limits_and_full_ui_capability(self):
        product = {"interaction": {"profile": "touch-full"}, "features": ["ai_talk", "call"]}
        board = gen.read_json(MOSAICO_BOARD)
        display = board["peripherals"]["display"]
        for width, height, capable, expected in (
            (300, 300, True, "lvgl"), (368, 480, True, "lvgl"), (480, 480, True, "lvgl"),
            (299, 300, True, "status"), (480, 481, True, "status"), (480, 480, False, "status"),
        ):
            with self.subTest(width=width, height=height, capable=capable):
                display.update(width=width, height=height, full_ui_capable=capable)
                self.assertEqual(gen.ui_stack(board, product, isolated=False), expected)
                self.assertEqual(gen.ui_stack(board, product, isolated=True), "status")
        display.update(width=480, height=480, full_ui_capable=True, color_bits=24)
        self.assertEqual(gen.ui_stack(board, product, isolated=False), "status")

    def test_registered_headless_board_keeps_live_dependencies(self):
        board = gen.read_json(C3_BOARD)
        board["capabilities"].remove("display")
        del board["peripherals"]["display"], board["wiring"]["devices"]["display"]
        for product in (P4_PRODUCT, REPO / "products/doorbell/product.json"):
            with self.subTest(product=product), mock.patch.object(
                    gen, "read_json", side_effect=[board, gen.read_json(product)]):
                files = gen.render(REPO, C3_BOARD, product)
                cmake = files[gen.CMAKE_NAME].decode()
                self.assertIn('set(XIAOTAI_UI_STACK "none")', cmake)
                self.assertNotIn("XIAOTAI_SHARED_COMPONENTS", cmake)
                components = re.search(r"set\(XIAOTAI_COMPONENTS\n([^)]*)\)", cmake).group(1).split()
                # The shared entry links the status provider even without a display sink.
                self.assertLessEqual({"xiaotai_esp_app", "xiaotai_status_panel", "xiaotai_net",
                                      "xiaotai_cloud", "xiaotai_api", "xiaotai_media", "xiaotai_call",
                                      "xiaotai_ai_chat", "xiaotai_intercom"}, set(components))
                self.assertNotIn("xiaotai_home.c", files)

    @unittest.skipUnless(os.name == "posix", "host assembly tests require POSIX")
    def test_product_defaults_reach_compiled_sources(self):
        doorbell = REPO / "products/doorbell/product.json"
        # The linked cloud service tests also exercise AI and room requests.
        legacy = legacy_product(voice=False, ring=60)
        legacy["optional_features"] = ["wechat", "ai_talk", "room", "live_view", "video_call"]
        modern = dict(legacy, schema_version=3, interaction=dict(voice=dict(enabled=True)),
                      arbitration=dict(policy="doorbell"), call_policy=dict(ring_timeout_s=45))
        for path, product, voice, ring in (
            (P4_PRODUCT, gen.read_json(P4_PRODUCT), True, 30),
            (doorbell, legacy, False, 60),
            (doorbell, modern, True, 45),
        ):
            with self.subTest(product=path, version=product["schema_version"]), tempfile.TemporaryDirectory() as tmp:
                with mock.patch.object(gen, "read_json", side_effect=[gen.read_json(SZPI_BOARD), product]):
                    files = gen.render(REPO, SZPI_BOARD, path)
                config = Path(tmp) / gen.CMAKE_NAME
                config.write_bytes(files[gen.CMAKE_NAME])
                for key, value in (("VOICE_CONTROL", int(voice)), ("RING_TIMEOUT_S", ring)):
                    self.assertIn(f"XIAOTAI_PRODUCT_{key}={value}", config.read_text())
                    self.assertRegex(files[gen.HEADER_NAME].decode(), rf"XIAOTAI_PRODUCT_{key}\s+{value}\b")
                build_dir = Path(tmp) / "build"
                generator = ["-G", "Ninja"] if shutil.which("ninja") and not os.getenv("CMAKE_GENERATOR") else []
                for command in (
                    ["cmake", "-S", REPO / "tests/host", "-B", build_dir, *generator,
                     f"-DCMAKE_PROJECT_INCLUDE={config}", "-DXIAOTAI_HOST_SANITIZE=ON"],
                    ["cmake", "--build", build_dir, "--parallel", "4", "--target",
                     "cloud_live_start_ota_profile", "core_call", "cloud_service"],
                    ["ctest", "--test-dir", build_dir, "--output-on-failure", "--no-tests=error",
                     "-R", "^(cloud_live_start_panel_caps|core_call|cloud_service)$"],
                ):
                    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                    self.assertEqual(result.returncode, 0, result.stdout[-4000:])

    def test_product_can_disable_full_ui_on_the_same_display(self):
        # Keep the live project path. External product paths select the standalone home.
        for content, features, stack in (("full", ["call", "ai_talk"], "lvgl"),
                                         ("status", ["call", "ai_talk"], "status"),
                                         ("full", ["call"], "status")):
            data = gen.read_json(P4_PRODUCT)
            data["interaction"]["display_content"] = content
            data["required_features"] = features
            with mock.patch.object(gen, "read_json", side_effect=[gen.read_json(SZPI_BOARD), data]):
                cmake = gen.render(REPO, SZPI_BOARD, P4_PRODUCT)[gen.CMAKE_NAME].decode()
            self.assertIn(f'set(XIAOTAI_UI_STACK "{stack}")', cmake)
            self.assertIn(f"set(XIAOTAI_FEATURE_AI_TALK {int('ai_talk' in features)})", cmake)


class BuilderOutputTests(unittest.TestCase):
    def test_environment_release_reaches_command_and_child(self):
        with mock.patch.object(sys, "argv", ["build.py", "--board", "lckfb-szpi-esp32s3"]), \
             mock.patch.dict(os.environ, {"XIAOTAI_BUILD_PROFILE": "release", "IDF_PATH": "idf"}), \
             mock.patch.object(dispatcher.tirtc_policy, "resolve_tirtc_dir",
                               return_value=(None, None, "unsupported")), \
             mock.patch.object(subprocess, "run", return_value=SimpleNamespace(returncode=0)) as run, \
             contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(dispatcher.main(), 0)
        self.assertEqual(run.call_args.kwargs["env"].get("XIAOTAI_BUILD_PROFILE"), "release")
        self.assertIn("--release", run.call_args.args[0])

    def test_external_product_directory_is_not_an_esp_product_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            product = Path(tmp) / "custom-folder" / "product.json"
            product.parent.mkdir()
            shutil.copyfile(P4_PRODUCT, product)
            for board, expected in (("lckfb-szpi-esp32s3", 0), ("lckfb-bk7258", 2)):
                argv = ["build.py", "--board", board, "--product", str(product), "--dry-run"]
                with self.subTest(board=board), mock.patch.object(sys, "argv", argv), \
                     mock.patch.dict(os.environ, {"XIAOTAI_BUILD_PROFILE": "", "XIAOTAI_TIRTC_DIR": ""}), \
                     contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()) as err:
                    self.assertEqual(dispatcher.main(), expected, err.getvalue())
                    if expected == 0:
                        self.assertIn(product.as_posix(), out.getvalue())
                    else:
                        self.assertIn("directory must match", err.getvalue())

    def test_redirected_output_preserves_unicode_paths(self):
        # GBK can represent Chinese, but not every valid Windows filename.
        with tempfile.TemporaryDirectory() as tmp:
            for encoding in ("gbk", "cp1252"):
                path = Path(tmp) / encoding / "工程 \u2713"
                path.mkdir(parents=True)
                product = path / "product.json"
                shutil.copyfile(P4_PRODUCT, product)
                pair = ["--board", C3_BOARD, "--product", product]
                env = dict(os.environ, PYTHONIOENCODING=encoding, XIAOTAI_BUILD_PROFILE="dev")
                for script, args, out in (
                    ("build.py", ["--board", "xmini-c3-v3", "--dry-run", "--tirtc-dir="], path / "dry"),
                    ("build_3_0.py", [*pair, "--generate-only", "--tirtc-dir="], path / "stage"),
                    ("generate_3_0_config.py", pair, path / "generated"),
                ):
                    with self.subTest(encoding=encoding, script=script):
                        result = subprocess.run([sys.executable, REPO / "tools" / script, *args, "--out", out],
                                                cwd=REPO, env=env, capture_output=True)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertIn(path.name, result.stdout.decode("utf-8"))
                        self.assertNotIn("Traceback", result.stderr.decode("utf-8"))
                self.assertFalse((path / "dry").exists())


class BoardCapabilityTests(unittest.TestCase):
    def setUp(self):
        self.path = MOSAICO_BOARD
        self.board = gen.read_json(self.path)

    def use_unwired_fixture(self, directory=None):
        # The registered S31 now has one physical screen and one routed input.
        # Capacity-only tests need a draft without a concrete wiring limit.
        tmp = tempfile.TemporaryDirectory(dir=directory)
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "board.json"
        self.path.with_name("README.md").touch()
        del self.board["wiring"]
        self.board.update(id="fixture-unwired", project_dir="tools/firmware/project")

    def test_shared_unwired_esp_does_not_require_board_source(self):
        self.use_unwired_fixture(REPO)
        self.path.write_text(json.dumps(self.board), encoding="utf-8")
        self.assertEqual(gen.check_shared(REPO, self.path, P4_PRODUCT), [])

    def test_shared_generated_board_source_must_not_be_empty(self):
        for board in (SZPI_BOARD, REPO / "boards/lckfb/bk7258/board.json"):
            with self.subTest(board=board):
                files = gen.render(REPO, board, P4_PRODUCT)
                files["xiaotai_board_gen.c"] = b""
                with mock.patch.object(gen, "render", return_value=files):
                    self.assertIn("xiaotai_board_gen.c", " ".join(gen.check_shared(REPO, board, P4_PRODUCT)))

    def validate(self, data):
        gen.board_registry.validate_manifest(REPO, self.path, data, {}, {})

    def assertRejected(self, data, message):
        with self.assertRaisesRegex(gen.board_registry.ManifestError, message):
            self.validate(data)

    def native_c3_fixture(self):
        # No registered schema 2 IDF board needs its own project any more.
        # Exercise the former owner and its allowlist in an isolated catalog.
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        path = root / C3_BOARD.relative_to(REPO)
        legacy = dict(gen.read_json(C3_BOARD), project_dir=C3_NATIVE)
        (root / "tools").mkdir()
        allowlist = Path("tools/firmware_layout_allowlist.txt")
        (root / allowlist).write_text((REPO / allowlist).read_text(encoding="utf-8") + "\n" + C3_NATIVE + "\n",
                                      encoding="utf-8")
        owner = (2, path.relative_to(root).as_posix(), C3_NATIVE)
        patch = mock.patch.dict(gen.board_registry.LEGACY_BOARDS, {legacy["id"]: owner})
        patch.start()
        self.addCleanup(patch.stop)
        return root, path, legacy

    def test_repository_project_is_bound_to_the_original_board_and_chip(self):
        root, path, legacy = self.native_c3_fixture()
        (root / "product/interaction").mkdir(parents=True)
        shutil.copy(REPO / "product/interaction/profiles.json", root / "product/interaction")
        self.assertEqual(gen.board_registry.validate_board_facts(root, path, legacy)["project_dir"], C3_NATIVE)
        new = root / "boards/new/design/board.json"
        for location, board in (
            (new, legacy), (path, dict(legacy, id="copy")),
            (path, dict(legacy, target="esp32c6")),
            (root / self.path.relative_to(REPO), dict(self.board, project_dir=C3_NATIVE)),
        ):
            with self.subTest(path=location, target=board["target"], id=board["id"]):
                with self.assertRaisesRegex(gen.board_registry.ManifestError, "project_dir.*firmware/esp-idf/app"):
                    gen.board_registry.validate_manifest(root, location, board, {}, {}, check_project=False)
                with mock.patch.object(gen, "read_json", side_effect=[board, gen.read_json(P4_PRODUCT)]):
                    with self.assertRaisesRegex(gen.ConfigError, "project_dir.*firmware/esp-idf/app"):
                        gen.render(root, location, P4_PRODUCT)

    @unittest.skipUnless(find_spec("jsonschema"), "strict contract tests require jsonschema >= 4.10")
    def test_single_file_validation_checks_registered_project_owner(self):
        root, _, c3 = self.native_c3_fixture()
        shutil.copytree(REPO / "boards/schema", root / "boards/schema")
        for source in (P4_BOARD, MOSAICO_BOARD, REPO / "boards/lckfb/szpi-esp32s3/board.json"):
            with self.subTest(manifest=source):
                path = root / source.relative_to(REPO)
                path.parent.mkdir(parents=True)
                data = gen.read_json(source)
                path.write_text(json.dumps(data))
                self.assertEqual(dispatcher.contract_errors(root, path), [])
                data["project_dir"] = c3["project_dir"] + "/."
                path.write_text(json.dumps(data))
                errors = dispatcher.contract_errors(root, path)
                self.assertEqual([e["path"] for e in errors], ["/project_dir"])

    @unittest.skipUnless(find_spec("jsonschema"), "strict contract tests require jsonschema >= 4.10")
    def test_single_file_copy_of_registered_board_cannot_claim_another_project(self):
        root, _, board = self.native_c3_fixture()
        shutil.copytree(REPO / "boards/schema", root / "boards/schema")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "board.json"
            path.write_text(json.dumps(board))
            self.assertEqual(dispatcher.contract_errors(root, path), [])
            board["project_dir"] = "firmware/esp-idf/esp32c3/other-project"
            path.write_text(json.dumps(board))
            self.assertEqual([e["path"] for e in dispatcher.contract_errors(root, path)], ["/project_dir"])

    def test_native_project_aliases_cannot_borrow_another_board(self):
        path = REPO / "boards/lckfb/szpi-esp32s3/board.json"
        original = gen.read_json(path)
        profiles = gen.board_registry.load_interaction_profiles(REPO)
        layouts = gen.board_registry.load_layout_profiles(REPO)

        def validate(project):
            return gen.board_registry.validate_manifest(REPO, path, dict(original, project_dir=project),
                                                        profiles, layouts)

        for project in ("firmware/esp-idf/esp32c3/xmini-c3-xiaotai/.",
                        "firmware/esp-idf/esp32s3/../esp32s3/m5stack-cores3-lite",
                        "firmware//esp-idf/esp32c3/xmini-c3-xiaotai/"):
            with self.subTest(project=project), self.assertRaisesRegex(gen.board_registry.ManifestError, "project_dir"):
                validate(project)
        self.assertEqual(validate(original["project_dir"] + "/.").project_dir, original["project_dir"])

    def test_catalog_uniqueness_compares_normalized_project_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "product/interaction").mkdir(parents=True)
            shutil.copy(REPO / "product/interaction/profiles.json", root / "product/interaction")
            (root / "native").mkdir()
            (root / "native/CMakeLists.txt").touch()
            for name, project in (("first", "native"), ("second", "./native/.")):
                directory = root / "boards/vendor" / name
                directory.mkdir(parents=True)
                (directory / "README.md").touch()
                data = gen.read_json(C3_BOARD)
                data.update(id=name, project_dir=project)
                (directory / "board.json").write_text(json.dumps(data))
            with self.assertRaisesRegex(gen.board_registry.ManifestError, "registered by multiple boards"):
                gen.board_registry.load_boards(root)

    def test_removed_legacy_project_cannot_be_reused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = REPO / "boards/xmini/c3-v3/board.json"
            board = dict(gen.read_json(source), project_dir=C3_NATIVE)
            path = root / source.relative_to(REPO)
            path.parent.mkdir(parents=True)
            (root / board["project_dir"]).mkdir(parents=True)
            (root / "tools").mkdir()
            (root / "tools/firmware_layout_allowlist.txt").write_text("")
            with self.assertRaisesRegex(gen.board_registry.ManifestError, "project_dir.*firmware/esp-idf/app"):
                gen.board_registry.validate_manifest(root, path, board, {}, {}, check_project=False)

    @unittest.skipUnless(find_spec("jsonschema"), "strict contract tests require jsonschema >= 4.10")
    def test_strict_validation_uses_declared_target_ram_limit(self):
        # Exercise a target policy through the strict entry without extending the chip schema.
        board = gen.read_json(REPO / "boards/xmini/c3-v3/board.json")
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(gen.board_registry.RAM_LIMITS, esp32c3=524288):
            path = Path(tmp) / "board.json"
            for ram, reserved in ((524289, 0), (524288, 524287), (524288, 0)):
                with self.subTest(ram=ram, reserved=reserved):
                    board["resources"].update(ram_bytes=ram, reserved_bytes={"ram_bytes": reserved})
                    path.write_text(json.dumps(board))
                    errors = dispatcher.contract_errors(REPO, path)
                    if ram == 524288 and not reserved:
                        self.assertEqual(errors, [])
                    else:
                        self.assertEqual([(e["code"], e["path"]) for e in errors],
                                         [("HARDWARE", "/resources/ram_bytes")])
                        if reserved:
                            self.assertIn("OVER_BUDGET", errors[0]["message"])

    def test_constrained_target_precedes_platform_dispatch(self):
        board = dict(self.board, target="esp32c6", project_dir="firmware/esp-idf/app")
        for ram in (None, 524289):
            with self.subTest(ram=ram):
                if ram is not None:
                    board["resources"]["ram_bytes"] = ram
                with self.assertRaisesRegex(gen.board_registry.ManifestError, "ram_bytes.*524288"):
                    self.validate(board)

    def test_readable_keys_require_physical_inputs(self):
        self.use_unwired_fixture()
        boot = {"name": "boot", "role": "system", "software_readable": True, "as": "main"}
        power = {"name": "power", "role": "system", "software_readable": True}
        reset = {"name": "reset", "role": "system", "software_readable": False}
        user = {"name": "ptt", "role": "user", "software_readable": True}
        data = dict(self.board, keys=[boot, reset, power])
        buttons = data["peripherals"]["buttons"]
        buttons["count"] = 2
        self.validate(data)
        data["keys"].append(user)
        self.assertRejected(data, "3.*peripherals.buttons.count.*2")
        del buttons["count"]
        self.assertRejected(data, "buttons.count")
        buttons["count"] = 3
        data["capabilities"].remove("buttons")
        self.assertRejected(data, "keys.*buttons")
        data["capabilities"].append("buttons")
        data["peripherals"]["buttons"] = {"presence": "absent"}
        self.assertRejected(data, "keys.*buttons")
        data["capabilities"].remove("buttons")
        data["keys"] = [reset, dict(power, software_readable=False)]
        self.validate(data)

    def test_direct_registry_enforces_key_schema(self):
        user = {"name": "main", "role": "user", "software_readable": True}
        boot = {"name": "boot", "role": "system", "software_readable": True}
        for keys in (None, {}, [None], [{}], [dict(user, name=[])], [dict(user, name="volume_up")],
                     [dict(user, role="system")], [dict(user, extra=0)], [dict(user, software_readable=1)],
                     [dict(user, software_readable=False)], [dict(boot, name="reset")],
                     [dict(boot, software_readable=False, **{"as": "main"})], [dict(user, **{"as": "main"})],
                     [boot, dict(boot, software_readable=False)], [user, dict(boot, **{"as": "main"})]):
            with self.subTest(keys=keys):
                self.assertRejected(dict(self.board, keys=keys), "/keys")
        self.assertRejected(dict(self.board, schema_version=1, keys=[]), "unknown fields: .*keys")

    def test_display_capacity_bounds_without_schema_dependency(self):
        self.use_unwired_fixture()
        data = self.board
        display = data["peripherals"]["display"]
        for field, value in (("count", 0), ("count", True), ("count", 65537),
                             ("full_ui_capable", 1), ("full_ui_capable", None)):
            with self.subTest(field=field, value=value):
                display[field] = value
                self.assertRejected(data, "peripherals.display." + field)
                del display[field]
        display.update(count=65536, full_ui_capable=True)
        self.validate(data)

    def test_readable_keys_must_fit_every_unwired_variant(self):
        self.use_unwired_fixture()
        self.board["keys"] = [{"name": name, "role": "user", "software_readable": True}
                              for name in ("main", "ptt")]
        self.board["peripherals"]["buttons"]["count"] = 2
        variant = {"name": "small", "default": False, "peripherals": {}}
        self.board["variants"].append(variant)
        for buttons in ({"presence": "absent"}, {"presence": "optional", "count": 1}):
            with self.subTest(buttons=buttons):
                variant["peripherals"]["buttons"] = buttons
                with self.assertRaisesRegex(gen.board_registry.ManifestError, "small.*keys") as caught:
                    self.validate(self.board)
                self.assertEqual(caught.exception.path, "/variants/1/peripherals/buttons")
        variant["peripherals"]["buttons"] = {"presence": "required", "count": 2}
        self.validate(self.board)

    def test_readable_key_overflow_has_json_pointer(self):
        if find_spec("jsonschema") is None:
            self.skipTest("strict contract tests require jsonschema >= 4.10")

        def diagnostics(data):
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "board.json"
                path.write_text(json.dumps(data))
                return {(e["code"], e["path"]) for e in dispatcher.contract_errors(REPO, path)}

        board = gen.read_json(REPO / "boards/schema/fixtures/mgkfb-bk7258-v3.json")
        board["keys"] = [{"name": name, "role": "user", "software_readable": True}
                         for name in ("main", "vol_up", "vol_down")]
        board["keys"].append({"name": "reset", "role": "system", "software_readable": False})
        self.assertEqual(diagnostics(board), set())
        board["keys"].append({"name": "power", "role": "system", "software_readable": True})
        self.assertIn(("HARDWARE", "/keys"), diagnostics(board))
        board["peripherals"]["buttons"]["count"] = 4
        self.assertIn(("HARDWARE", "/keys"), diagnostics(board))
        self.board = gen.read_json(REPO / "boards/xmini/c3-v3/board.json")
        self.board["keys"] = board["keys"][:2]
        self.board["peripherals"]["buttons"]["count"] = 2
        self.assertIn(("HARDWARE", "/keys"), diagnostics(self.board))


class GuideExamplesTest(unittest.TestCase):
    def test_board_product_pairs(self):
        guide = REPO / "docs/framework/board-capability-and-display-guide.md"
        blocks = re.findall(r"```json\n(.*?)\n```", guide.read_text(encoding="utf-8"), re.S)
        cases = [(1, "full"), (1, "custom"), (2, "eyes"), (1, "status"), (0, "none"), (0, "none")]
        self.assertEqual(len(blocks), 2 * len(cases))
        for index, (count, content) in enumerate(cases):
            with self.subTest(example=index + 1), tempfile.TemporaryDirectory() as tmp:
                board = Path(tmp) / "board.json"
                product = Path(tmp) / "product.json"
                board.write_text(blocks[2 * index], encoding="utf-8")
                product.write_text(blocks[2 * index + 1], encoding="utf-8")
                if find_spec("jsonschema") is not None:
                    self.assertEqual(dispatcher.contract_errors(REPO, board), [])
                files = gen.render(REPO, board, product)
                header = files[gen.HEADER_NAME].decode()
                self.assertRegex(header, rf"XIAOTAI_BOARD_DISPLAY_COUNT\s+{count}\b")
                self.assertNotIn("XIAOTAI_PRODUCT_DISPLAY_CONTENT", header)
                self.assertIn(f"XIAOTAI_DISPLAY_CONTENT_{content.upper()},", files[gen.POLICY_NAME].decode())
                source = board.with_suffix(".c")
                source.write_bytes(files["xiaotai_board_gen.c"])
                board_smoke.compile_board(REPO, source, board.parent)


class Bk7258GenerationTests(unittest.TestCase):
    def test_dual_display_and_key_macros_compile_with_hal(self):
        board = gen.read_json(REPO / "boards/schema/fixtures/mgkfb-bk7258-v3.json")
        board["peripherals"]["display"]["full_ui_capable"] = False
        board["keys"] = [
            {"name": "boot", "role": "system", "software_readable": True, "as": "main"},
            {"name": "reset", "role": "system", "software_readable": False},
            {"name": "vol_up", "role": "user", "software_readable": True},
            {"name": "vol_down", "role": "user", "software_readable": True},
        ]
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            path = out / "board.json"
            path.write_text(json.dumps(board))
            product = out / "product.json"
            ui = {"profile": "display-key", "layout": "compact", "display_content": "eyes"}
            product.write_text(json.dumps(dict(HOST_PRODUCT, interaction=ui)))
            self.assertEqual(gen.run(REPO, path, product, out, False), [])
            code = (out / "xiaotai_board_gen.c").read_text()
            self.assertIn('.role = "volume_up"', code)
            self.assertIn("XIAOTAI_DISPLAY_FULL_UI_LIMITED", code)
            board_smoke.compile_board(REPO, out / "xiaotai_board_gen.c", out)
            self.assertIn("XIAOTAI_DISPLAY_CONTENT_EYES,", (out / gen.POLICY_NAME).read_text())
            probe = out / "probe.c"
            probe.write_text("""
#include "xiaotai/hal.h"
#include "xiaotai_product_config.h"
_Static_assert(XIAOTAI_BOARD_DISPLAY_COUNT == 2, "screens");
_Static_assert(XIAOTAI_BOARD_FULL_UI_CAPABLE == 0, "limited");
_Static_assert(XIAOTAI_DISPLAY_SCREEN_COUNT(XIAOTAI_BOARD_DISPLAY_FLAGS) == 2, "flags");
_Static_assert((XIAOTAI_BOARD_DISPLAY_FLAGS & XIAOTAI_DISPLAY_FULL_UI_MASK)
               == XIAOTAI_DISPLAY_FULL_UI_LIMITED, "capacity");
_Static_assert(XIAOTAI_BOARD_KEY_COUNT == 4, "physical keys");
_Static_assert(XIAOTAI_BOARD_KEY_0_NAME == XIAOTAI_KEY_NAME_BOOT, "physical");
_Static_assert(XIAOTAI_BOARD_KEY_0_LOGICAL == XIAOTAI_KEY_NAME_MAIN, "alias");
_Static_assert(XIAOTAI_BOARD_KEY_1_LOGICAL == XIAOTAI_KEY_NAME_NONE, "hardware reset");
_Static_assert(XIAOTAI_BOARD_KEY_2_LOGICAL == XIAOTAI_KEY_NAME_VOL_UP, "up");
_Static_assert(XIAOTAI_BOARD_KEY_3_LOGICAL == XIAOTAI_KEY_NAME_VOL_DOWN, "down");
""")
            board_smoke.compile_board(REPO, probe, out)
            ui["display_content"] = "full"
            product.write_text(json.dumps(dict(HOST_PRODUCT, interaction=ui)))
            with self.assertRaisesRegex(gen.ConfigError, "P5.*full_ui_capable"):
                gen.render(REPO, path, product)

    def test_managed_product_flags_follow_resolved_features(self):
        board = REPO / "boards/schema/fixtures/mgkfb-bk7258-v3.json"
        with tempfile.TemporaryDirectory() as tmp:
            product = Path(tmp) / "product.json"
            product.write_text(json.dumps(dict(HOST_PRODUCT, id="companion")))
            files = gen.render(REPO, board, product)
            header = files[gen.HEADER_NAME].decode()
            self.assertRegex(header, r'XIAOTAI_PRODUCT_FEATURES\s+"ai_talk"')
            for feature in ("CALL", "WECHAT", "AI_TALK", "ROOM", "LIVE_VIEW", "VIDEO_CALL"):
                flag = f"XIAOTAI_ENABLE_{feature}"
                value = int(feature == "AI_TALK")
                self.assertRegex(header, rf"#define {flag}\s+{value}\b")
                self.assertIn(f"set({flag} {value})", files[gen.CMAKE_NAME].decode())

    def test_direct_codegen_checks_managed_schema_constraints(self):
        for field in ("native_height", "wifi-hosted"):
            with self.subTest(field=field), tempfile.TemporaryDirectory() as tmp:
                board = json.loads((REPO / "boards/schema/fixtures/lckfb-bk7258-v3.json").read_text())
                if field == "native_height":
                    del board["sdk_managed"]["touch"][field]
                else:
                    board["capabilities"].append(field)
                path = Path(tmp) / "board.json"
                path.write_text(json.dumps(board))
                with self.assertRaisesRegex(gen.ConfigError, field):
                    gen.render(REPO, path, P4_PRODUCT)

    def test_managed_board_compiles_and_keeps_migration_identity_separate(self):
        for vendor, baseline in (("lckfb", 127), ("mgkfb", 71)):
            path = REPO / f"boards/schema/fixtures/{vendor}-bk7258-v3.json"
            board = json.loads(path.read_text())
            with self.subTest(vendor=vendor), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp) / "generated"
                self.assertEqual(gen.run(REPO, path, P4_PRODUCT, out, False), [])
                self.assertEqual(gen.run(REPO, path, P4_PRODUCT, out, True), [])
                source = out / "xiaotai_board_gen.c"
                code = source.read_text(encoding="ascii")
                self.assertIn("/* Generated by tools/generate_3_0_config.py. Edit board.json, not this file. */",
                              code.splitlines()[:4])
                for line in code.splitlines():
                    if line.startswith("#include"):
                        self.assertRegex(line, r'^#include "xiaotai/(board_ops|drivers/\w+)\.h"$')
                self.assertIn("xiaotai_board_selected", code)
                self.assertNotRegex(code.lower(), "es8311|i2s|esp_platform")
                for button in board["sdk_managed"]["buttons"]:
                    self.assertIn(f'.role = "{button["role"]}"', code)
                board_smoke.compile_board(REPO, source, out)
                header = (out / gen.HEADER_NAME).read_text(encoding="ascii")
                self.assertRegex(header, r'XIAOTAI_MIGRATION_VERSION\s+"2\.1\.6"')
                self.assertRegex(header, rf'XIAOTAI_MIGRATION_BUILD\s+{baseline}u')
                self.assertIn(f'"{gen.firmware_version(REPO)[0]}"', header)
                cmake = (out / gen.CMAKE_NAME).read_text()
                self.assertIn("set(XIAOTAI_GENERATED_BOARD ON)", cmake)
                self.assertNotIn("xiaotai_esp_app", cmake)
                sdk = (out / "xiaotai_sdk_managed.h").read_text(encoding="ascii")
                if vendor == "mgkfb":
                    self.assertRegex(header, r"XIAOTAI_BOARD_PSRAM_BYTES\s+-1")
                    self.assertNotIn("16777216", header)
                    self.assertNotIn("XIAOTAI_NEED_TOUCH", header)
                    self.assertNotIn(".touch =", code)
                    self.assertIn(".output = get_output,", code)
                    self.assertIn("return sdk->output ? sdk->output(sdk->ctx, index) : NULL;", code)
                    self.assertIn("XIAOTAI_SDK_DISPLAY_LEFT_BUS 1", sdk)
                    self.assertIn("XIAOTAI_SDK_DISPLAY_RIGHT_BUS 0", sdk)
                    self.assertIn("XIAOTAI_SDK_DISPLAY_LOGICAL_WIDTH 320", sdk)
                else:
                    self.assertRegex(header, r"XIAOTAI_BOARD_PSRAM_BYTES\s+16777216")
                    self.assertIn("XIAOTAI_NEED_TOUCH", header)
                    self.assertIn(".touch =", code)
                    self.assertNotIn(".output =", code)
                    self.assertIn("XIAOTAI_SDK_TOUCH_SCL_PIN 42", sdk)

    def test_invalid_managed_wiring_cannot_reach_codegen(self):
        for field, change in (
            ("mclk_pin", lambda sdk: sdk["camera"].update(mclk_pin=10)),
            ("camera", lambda sdk: sdk["camera"].pop("sensors")),
            ("display", lambda sdk: sdk["display"]["left"].update(extra_pin=46)),
            ("buttons", lambda sdk: sdk["buttons"][1].update(pin="pin()")),
            ("audio", lambda sdk: sdk["audio"]["amp"].pop("enable_pin")),
        ):
            with self.subTest(field=field), tempfile.TemporaryDirectory() as tmp:
                bad = json.loads((REPO / "boards/schema/fixtures/mgkfb-bk7258-v3.json").read_text())
                change(bad["sdk_managed"])
                path = Path(tmp) / "board.json"
                path.write_text(json.dumps(bad))
                with self.assertRaisesRegex(gen.ConfigError, field):
                    gen.render(REPO, path, P4_PRODUCT)


class WiringTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "board.json"
        self.board = board_smoke.new_board(REPO)

    def manifest(self, board):
        self.path.write_text(json.dumps(board), encoding="utf-8")
        return self.path

    def test_unknown_platform_never_falls_through_to_pin_validation(self):
        from firmware import board_wiring

        for platform in ("unregistered", "host", "rtos", "unknown", None, ["linux"]):
            with self.subTest(platform=platform):
                board = dict(self.board, platform=platform)
                self.assertIsNone(board_wiring.button_capacity(board))
                with self.assertRaises(board_wiring.WiringError) as error:
                    board_wiring.validate_drivers(board)
                self.assertEqual(error.exception.path, "/platform")

    def test_legacy_beken_board_does_not_enter_sdk_managed_validation(self):
        from firmware import board_wiring

        with self.assertRaises(board_wiring.WiringError) as error:
            board_wiring.validate_drivers({"platform": "beken", "schema_version": 1})
        self.assertEqual(error.exception.path, "/schema_version")

    def test_wiring_plugin_receives_board_after_common_route_checks(self):
        from firmware import board_wiring, platforms

        board = dict(self.board, platform="fixture")
        plugin = mock.Mock()
        plugin.button_capacity.return_value = 3
        with mock.patch.dict(platforms.WIRING_PLUGINS, {"fixture": plugin}):
            self.assertEqual(board_wiring.button_capacity(board), 3)
            board_wiring.validate(board)
            plugin.validate_drivers.assert_called_once_with(board)
            bus = board["wiring"]["buses"]["i2c"]
            bus["scl_pin"] = bus["sda_pin"]
            with self.assertRaisesRegex(board_wiring.WiringError, "already in use"):
                board_wiring.validate(board)
            plugin.validate_drivers.assert_called_once()

    def test_isolated_call_and_room_link_cloud_components(self):
        def components(path):
            cmake = gen.render(REPO, SZPI_BOARD, path)[gen.CMAKE_NAME].decode()
            return set(re.search(r"set\(XIAOTAI_COMPONENTS\n([^)]*)\)", cmake).group(1).split())

        cloud = {"xiaotai_api", "xiaotai_discovery", "xiaotai_signaling"}
        required = cloud | {"xiaotai_json", "xiaotai_media", "xiaotai_call"}
        self.assertLessEqual(required | {"xiaotai_intercom"}, components(REPO / "products/doorbell/product.json"))
        path = self.path.with_name("product.json")
        for feature in ("call", "room", "ai_talk"):
            with self.subTest(feature=feature):
                product = copy.deepcopy(HOST_PRODUCT)
                product["required_features"] = [feature]
                product["interaction"].update(profile="headless-key", layout="none")
                path.write_text(json.dumps(product), encoding="utf-8")
                selected = components(path)
                if feature == "ai_talk":
                    self.assertTrue(selected.isdisjoint(cloud | {"xiaotai_call", "xiaotai_intercom"}))
                    self.assertIn("xiaotai_json", selected)
                else:
                    self.assertLessEqual(required, selected)
                    self.assertEqual("xiaotai_intercom" in selected, feature == "room")

    def test_button_gpio_conflict_precedes_driver_selection(self):
        board = gen.read_json(P4_BOARD)
        devices = board["wiring"]["devices"]
        first = devices["buttons"]
        board["peripherals"]["buttons"]["count"] = 2
        board["keys"] = [dict(name=name, role="user", software_readable=True) for name in ("main", "ptt")]
        for pin, low in ((35, False), (35, True), (7, False), (16, True)):
            with self.subTest(pin=pin, low=low):
                devices["buttons"] = [first, dict(first, pin=pin, active_low=low, pullup=False)]
                path = self.manifest(board)
                with self.assertRaisesRegex(gen.ConfigError, f"GPIO {pin}.*already"):
                    gen.render(REPO, path, P4_PRODUCT)
                if find_spec("jsonschema") is not None:
                    errors = dispatcher.contract_errors(REPO, path)
                    self.assertEqual([e["path"] for e in errors], ["/wiring/devices/buttons/1/pin"])

    def split_i2s_board(self):
        board = self.board
        board["target"] = "esp32s3"
        board["resources"]["psram_bytes"] = 8388608
        board["peripherals"]["microphone"]["part"] = "INMP441"
        board["peripherals"]["speaker"]["part"] = "MAX98357A"
        buses = board["wiring"]["buses"]
        buses["i2c"].update(sda_pin=41, scl_pin=42)
        buses["i2s"] = dict(rx=dict(i2s_port=0, bclk_pin=5, ws_pin=4, din_pin=6),
                            tx=dict(i2s_port=1, bclk_pin=15, ws_pin=16, dout_pin=7))
        board["wiring"]["devices"]["audio"] = dict(driver="inmp441_max98357a", mic_slot=0)
        return board

    def test_split_i2s_contract_without_runtime_assembly(self):
        from firmware import board_wiring

        board = self.split_i2s_board()
        board_wiring.validate_routes(board)
        board_wiring.validate_contract(board)
        path = self.manifest(board)
        with self.assertRaisesRegex(gen.ConfigError, "split I2S assembly"):
            gen.render(REPO, path, P4_PRODUCT)
        if find_spec("jsonschema"):
            errors = dispatcher.contract_errors(REPO, path)
            self.assertEqual(len(errors), 1, errors)
            self.assertIn("split I2S assembly", str(errors))
        for field, value in (("i2s_port", 0), ("dout_pin", 6), ("din_pin", 8), ("ws_pin", -1)):
            with self.subTest(field=field):
                bad = copy.deepcopy(board)
                bad["wiring"]["buses"]["i2s"]["tx"][field] = value
                with self.assertRaises(board_wiring.WiringError):
                    board_wiring.validate_routes(bad)
                    board_wiring.validate_contract(bad)

    def test_split_i2s_requires_the_microphone_slot(self):
        """INMP441 的数据在左还是右声道由硬件接法决定，板表必须写明，只有 0 和 1。"""
        from firmware import board_wiring

        for slot in (0, 1):
            board = self.split_i2s_board()
            board["wiring"]["devices"]["audio"]["mic_slot"] = slot
            board_wiring.validate_contract(board)
        for slot in (None, 2, -1, True):
            board = copy.deepcopy(self.split_i2s_board())
            if slot is None:
                del board["wiring"]["devices"]["audio"]["mic_slot"]
            else:
                board["wiring"]["devices"]["audio"]["mic_slot"] = slot
            with self.subTest(slot=slot), self.assertRaises(board_wiring.WiringError) as caught:
                board_wiring.validate_contract(board)
            self.assertTrue(caught.exception.path.startswith("/wiring/devices/audio"), caught.exception.path)
            if find_spec("jsonschema"):
                self.assertFalse(self.schema_accepts(board))

    def schema_accepts(self, board):
        from jsonschema import Draft202012Validator

        schema = gen.read_json(REPO / "boards/schema/board.schema.json")
        return Draft202012Validator(schema).is_valid(board)

    def test_split_i2s_pins_reach_the_chip_guard(self):
        """rx、tx 比单路多一层，保留脚、启动脚、不存在的脚和冲突仍要逐脚报出准确位置。"""
        schema = REPO / "boards/schema"
        chip = gen.read_json(schema / "chips.json")["chips"]["esp32s3"]
        devices = gen.read_json(schema / "devices.json")["devices"]

        def found(board):
            errors = []
            dispatcher.check_wiring(board, chip, devices, lambda code, path, *_: errors.append((code, path)))
            return errors

        self.assertEqual(found(self.split_i2s_board()), [])
        for direction, field, pin, code in (
                ("rx", "bclk_pin", 0, "STRAPPING_PIN"), ("tx", "ws_pin", 46, "STRAPPING_PIN"),
                ("rx", "din_pin", 33, "RESERVED_PIN"), ("tx", "dout_pin", 26, "RESERVED_PIN"),
                ("rx", "ws_pin", 22, "INVALID_PIN"), ("tx", "bclk_pin", 4, "PIN_CONFLICT"),
                ("tx", "dout_pin", 41, "PIN_CONFLICT")):
            with self.subTest(direction=direction, field=field, pin=pin):
                board = copy.deepcopy(self.split_i2s_board())
                board["wiring"]["buses"]["i2s"][direction][field] = pin
                self.assertEqual(found(board), [(code, f"/wiring/buses/i2s/{direction}/{field}")])

    def test_split_i2s_rejects_incomplete_or_mismatched_boards(self):
        from firmware import board_wiring

        good = copy.deepcopy(self.split_i2s_board())
        single = dict(i2s_port=0, mclk_pin=-1, bclk_pin=5, ws_pin=4, din_pin=6, dout_pin=7)
        es8311 = dict(driver="es8311", amp_pin=-1, mic_gain_db=30)
        adc = dict(driver="es7210", addresses=[64], tdm_slots=4, mic_slot=0, reference_slot=1)
        cases = [(f"{direction} without {field}", "/wiring/buses/i2s/" + direction,
                  lambda w, d=direction, f=field: w["buses"]["i2s"][d].pop(f))
                 for direction, data in (("rx", "din_pin"), ("tx", "dout_pin"))
                 for field in ("i2s_port", "bclk_pin", "ws_pin", data)]
        cases += [
            ("rx only", "/wiring/buses/i2s", lambda w: w["buses"]["i2s"].pop("tx")),
            ("same port", "/wiring/buses/i2s/tx/i2s_port", lambda w: w["buses"]["i2s"]["tx"].update(i2s_port=0)),
            ("single bus with split parts", "/wiring/buses/i2s", lambda w: w["buses"].update(i2s=single)),
            ("split bus with one codec", "/wiring/buses/i2s", lambda w: w["devices"].update(audio=es8311)),
            ("external adc", "/wiring/devices/audio", lambda w: w["devices"].update(adc=adc)),
        ]
        for name, path, spoil in cases:
            with self.subTest(name=name):
                board = copy.deepcopy(good)
                spoil(board["wiring"])
                with self.assertRaises(board_wiring.WiringError) as caught:
                    board_wiring.validate_contract(board)
                self.assertTrue(caught.exception.path.startswith(path), caught.exception.path)
                if find_spec("jsonschema"):
                    self.assertFalse(self.schema_accepts(board))
        good["target"] = "esp32p4"
        with self.assertRaisesRegex(board_wiring.WiringError, "split I2S needs ESP32-S3"):
            board_wiring.validate_contract(good)

    def test_amp_hook_needs_an_amplifier_pin_to_replace(self):
        """amp 钩子顶替的是 amp_pin，MAX98357A 没有这个字段，两层校验都要拒绝。"""
        from firmware import board_wiring

        board = copy.deepcopy(self.split_i2s_board())
        if find_spec("jsonschema"):
            self.assertTrue(self.schema_accepts(board))
        board["wiring"]["hooks"] = ["amp"]
        with self.assertRaises(board_wiring.WiringError) as caught:
            board_wiring.validate_contract(board)
        self.assertEqual(caught.exception.path, "/wiring/devices/audio/amp_pin")
        if find_spec("jsonschema"):
            self.assertFalse(self.schema_accepts(board))

    def test_c3_internal_ram_capacity_is_required(self):
        path = REPO / "boards/xmini/c3-v3/board.json"
        board = gen.read_json(path)
        self.assertEqual(board["resources"].get("ram_bytes"), 384 * 1024)
        for invalid in (None, 384 * 1024 + 1):
            with self.subTest(ram_bytes=invalid):
                if invalid is None:
                    del board["resources"]["ram_bytes"]
                else:
                    board["resources"]["ram_bytes"] = invalid
                with self.assertRaisesRegex(gen.ConfigError, "ram_bytes"):
                    gen.validate(REPO, self.manifest(board), P4_PRODUCT)

    def test_c3_companion_budget_checks_both_rtc_modes(self):
        path = REPO / "boards/xmini/c3-v3/board.json"
        board, product = gen.validate(REPO, path, P4_PRODUCT)
        for rtc in (False, True):
            with self.subTest(tirtc=rtc):
                report = gen.product_build.budget(board, product, rtc)
                used = report["total"]["ram_bytes"]
                self.assertEqual(used, 388608 if rtc else 208384)
                self.assertEqual(report["components"]["call"]["ram_bytes"], 16 * 1024)
                gen.render(REPO, path, P4_PRODUCT, tirtc=rtc)
                for delta in (0, -1):
                    limited = copy.deepcopy(board)
                    limited["resources"]["ram_bytes"] = used + delta
                    with mock.patch.object(gen, "read_json", side_effect=[limited, gen.read_json(P4_PRODUCT)]):
                        if delta == 0:
                            gen.render(REPO, path, P4_PRODUCT, tirtc=rtc)
                        else:
                            with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET"):
                                gen.render(REPO, path, P4_PRODUCT, tirtc=rtc)

    def test_room_and_ai_share_only_the_active_ram_allowance(self):
        board, product = gen.validate(REPO, P4_BOARD, P4_PRODUCT)

        def costs(*features):
            return gen.product_build.budget(board, dict(product, features=features))["total"]

        base, room, ai, both = costs(), costs("room"), costs("ai_talk"), costs("room", "ai_talk")
        self.assertGreater(room["ram_bytes"], base["ram_bytes"])
        self.assertGreater(ai["ram_bytes"], base["ram_bytes"])
        self.assertEqual(both["ram_bytes"], max(room["ram_bytes"], ai["ram_bytes"]))
        self.assertEqual(both["flash_bytes"], room["flash_bytes"] + ai["flash_bytes"] - base["flash_bytes"])

    def test_call_notification_stacks_on_internal_ram_targets(self):
        header = (REPO / "core/live/src/live_session_internal.h").read_text(encoding="utf-8")
        stack = int(re.search(r"^#define LIVE_AI_IO_STACK_BYTES\s+(\d+)U", header, re.M)[1])
        for path in (REPO / "boards/xmini/c3-v3/board.json",
                     REPO / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json", P4_BOARD):
            with self.subTest(path=path):
                board, product = gen.validate(REPO, path, P4_PRODUCT)
                report = gen.product_build.budget(board, product)
                expected = 12 * 1024 if path == P4_BOARD else 2 * stack
                self.assertEqual(report["components"]["call"]["ram_bytes"], expected)

    def test_legacy_output_format_does_not_skip_product_budget(self):
        path = C3_BOARD
        self.assertNotIn(path.relative_to(REPO).as_posix(), {board for board, _, _ in gen.LEGACY_TARGETS})
        legacy = gen.read_json(path)
        legacy["resources"]["ram_bytes"] = 131072
        old = (path.relative_to(REPO).as_posix(), gen.COMPANION, C3_NATIVE + "/generated")
        for targets in (gen.LEGACY_TARGETS, (*gen.LEGACY_TARGETS, old)):
            with mock.patch.object(gen, "LEGACY_TARGETS", targets), \
                    mock.patch.object(gen, "read_json", side_effect=[legacy, gen.read_json(P4_PRODUCT)]):
                with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*131072"):
                    gen.render(REPO, path, P4_PRODUCT)
        # The same holds for a registered board on the shared project.
        board = gen.read_json(P4_BOARD)
        board["resources"]["ram_bytes"] = 512 * 1024
        board["wiring"]["devices"]["display"]["transfer_pixels"] = 368 * 448
        with mock.patch.object(gen, "read_json", side_effect=[board, gen.read_json(P4_PRODUCT)]):
            with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*524288"):
                gen.render(REPO, P4_BOARD, P4_PRODUCT)

    def test_budget_uses_exact_wiring_emitted_for_headless_product(self):
        board = gen.read_json(P4_BOARD)
        board["wiring"]["devices"]["display"]["transfer_pixels"] = 368 * 448
        board["resources"]["ram_bytes"] = 524288
        product = gen.read_json(P4_PRODUCT)
        product["interaction"].update(profile="headless-key", layout="none")
        for entry in (gen.validate, gen.render):
            with self.subTest(entry=entry.__name__), mock.patch.object(gen, "read_json", side_effect=[board, product]):
                with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*589056.*524288"):
                    entry(REPO, P4_BOARD, P4_PRODUCT)

        # External builds really prune the panel. They must keep the smaller estimate.
        external = self.manifest(board)
        custom = self.path.with_name("product.json")
        custom.write_text(json.dumps(product))
        gen.validate(REPO, external, custom)
        files = gen.render(REPO, external, custom)
        self.assertIn(b'set(XIAOTAI_UI_STACK "none")', files[gen.CMAKE_NAME])
        self.assertEqual(json.loads(files["budget.json"])["total"]["ram_bytes"], 249088)
        self.assertNotIn(b"xiaotai_display_st7796_create", files["xiaotai_board_gen.c"])

    def test_custom_ram_limit_applies_to_validation_and_render(self):
        self.board["resources"]["ram_bytes"] = 131072
        path = self.manifest(self.board)
        for entry in (gen.validate, gen.render):
            with self.subTest(entry=entry.__name__), self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*131072"):
                entry(REPO, path, P4_PRODUCT)

    def test_validation_checks_selected_product_against_declared_budget(self):
        self.board["resources"].update(ram_bytes=524288, reserved_bytes={"ram_bytes": 340000})
        with mock.patch.dict(gen.board_registry.RAM_LIMITS, esp32c3=524288):
            with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*524288"):
                gen.validate(REPO, self.manifest(self.board), P4_PRODUCT)

    def test_pruned_touch_requires_voice_when_no_keys_remain(self):
        board = dict(gen.read_json(P4_BOARD), keys=[])
        path = self.manifest(board)
        product = self.path.with_name("product.json")
        for profile, layout in (("display-key", "compact"), ("headless-key", "none")):
            with self.subTest(profile=profile):
                ui = {"profile": profile, "layout": layout}
                product.write_text(json.dumps(dict(HOST_PRODUCT, interaction=ui)))
                files = gen.render(REPO, path, product)
                header = files[gen.HEADER_NAME].decode()
                self.assertNotIn("XIAOTAI_NEED_TOUCH", header)
                self.assertRegex(header, r"XIAOTAI_PRODUCT_VOICE_CONTROL\s+1\b")
                ui["voice_control"] = False
                product.write_text(json.dumps(dict(HOST_PRODUCT, interaction=ui)))
                with self.assertRaisesRegex(gen.ConfigError, "P5.*voice_control"):
                    gen.render(REPO, path, product)

    def test_single_panel_wiring_rejects_two_physical_displays(self):
        self.board["peripherals"]["display"]["count"] = 2
        with self.assertRaisesRegex(gen.ConfigError, "display.count"):
            gen.render(REPO, self.manifest(self.board), P4_PRODUCT)

    def test_screen_defaults_and_explicit_capacity(self):
        self.board["keys"] = []
        display = self.board["peripherals"]["display"]
        for capable, count, value in ((None, 1, -1), (True, 1, 1), (None, 0, -1)):
            with self.subTest(count=count, capable=capable):
                if capable is not None:
                    display["full_ui_capable"] = capable
                if not count:
                    del self.board["wiring"]["devices"]["display"]
                    self.board["capabilities"].remove("display")
                    self.board["peripherals"]["display"] = {"presence": "absent"}
                files = gen.render(REPO, self.manifest(self.board), P4_PRODUCT)
                header = files[gen.HEADER_NAME].decode()
                self.assertRegex(header, rf"XIAOTAI_BOARD_DISPLAY_COUNT\s+{count}\b")
                self.assertRegex(header, rf"XIAOTAI_BOARD_FULL_UI_CAPABLE\s+{value}\b")
                self.assertRegex(header, r"XIAOTAI_BOARD_KEY_COUNT\s+0\b")
                if capable:
                    source = self.path.with_suffix(".c")
                    source.write_bytes(files["xiaotai_board_gen.c"])
                    self.assertIn("XIAOTAI_DISPLAY_FULL_UI_CAPABLE", source.read_text())
                    board_smoke.compile_board(REPO, source, self.path.parent)
                if not count:
                    self.assertNotIn("XIAOTAI_DISPLAY_SCREENS(", header)

    def test_one_external_manifest_compiles_against_hal(self):
        board_smoke.smoke(REPO)

    def test_reject_invalid_wiring(self):
        for section, role, key, value in (
            ("devices", "audio", "driver", "unknown"),
            ("devices", "audio", "amp_pin", True),
            ("devices", "audio", "amp_pin", 3),
            ("devices", "audio", "amp_pin", 22),
            ("devices", "audio", "amp_pin", 12),
            ("devices", "audio", "adc_address", 60),
            ("devices", "audio", "mic_gain_db", 31),
            ("devices", "audio", "i2c_hz", "100000"),
            ("devices", "audio", "amp", "arbitrary()"),
            ("devices", "display", "address", 128),
            ("devices", "display", "mirror_y", 1),
            ("devices", "network", "driver", "hosted"),
            ("buses", "i2c", "port", 1),
            ("buses", "i2s", "din_pin", -1),
        ):
            with self.subTest(key=key, value=value):
                board = copy.deepcopy(self.board)
                board["wiring"][section][role][key] = value
                with self.assertRaisesRegex(gen.ConfigError, "wiring"):
                    gen.render(REPO, self.manifest(board), P4_PRODUCT)

    def test_missing_inconsistent_and_unknown_fields(self):
        for change in (
            lambda b: b["wiring"]["devices"].pop("network"),
            lambda b: b["wiring"]["buses"].pop("i2s"),
            lambda b: b["wiring"].update(hooks=["../other.c"]),
            lambda b: b["wiring"].update(hooks=["init"]),
            lambda b: b["peripherals"]["display"].update(part="ST7789"),
            lambda b: b["capabilities"].append("usb-cdc"),
            lambda b: b["wiring"]["devices"].update(buttons={"driver": "button_gpio", "pin": 9,
                                                              "active_low": True, "pullup": True}),
            lambda b: b.update(wiring=None),
        ):
            board = copy.deepcopy(self.board)
            change(board)
            with self.assertRaises(gen.ConfigError):
                gen.render(REPO, self.manifest(board), P4_PRODUCT)

    def test_spi_backlight_and_shared_clock_amplifier_follow_product_selection(self):
        board = gen.read_json(SZPI_BOARD)
        wiring, parts = board["wiring"], board["peripherals"]
        devices = wiring["devices"]
        del devices["gpio_expander"], devices["camera"]["power_pin"]
        wiring["hooks"] = ["init", "camera_power", "backlight"]
        parts["display"].update(part="ILI9342C", width=240, height=320)
        parts["speaker"]["part"] = "AW88298"
        devices["display"] = dict(driver="ili9342c", cs_pin=42, dc_pin=39, reset_pin=-1,
                                  backlight_pin=-1, swap_xy=True, transfer_pixels=3200, touch_address=56)
        devices["audio"] = dict(driver="aw88298", amp_gain_db=15, mic_gain_db=30)
        devices["adc"] = dict(driver="es7210", addresses=[65, 64], tdm_slots=4, mic_slot=0, reference_slot=1)
        path = self.manifest(board)
        path.with_name("board_hooks.c").write_text("/* fixture */", encoding="ascii")
        headless = path.with_name("product.json")
        product = copy.deepcopy(HOST_PRODUCT)
        product["interaction"].update(profile="headless-key", layout="none")
        headless.write_text(json.dumps(product))
        for selected in (P4_PRODUCT, REPO / "products/doorbell/product.json", headless):
            with self.subTest(product=selected):
                code = gen.render(REPO, path, selected)["xiaotai_board_gen.c"].decode()
                self.assertIn("const xiaotai_chip_query_t xiaotai_output_query = xiaotai_chip_query;", code)
                self.assertNotIn("es8311", code)
                for token in ("xiaotai_audio_aw88298_create(&audio, &s_audio_input, &s_audio_output)",
                              "xiaotai_audio_aw88298_report(s_audio_input,", ".amp_gain_db = 15,",
                              ".adc_addresses = {65, 64},", ".adc_address_count = 2,", ".mic_slot = 0,",
                              ".reference_slot = 1,", "xiaotai_board_hook_init(s_i2c)"):
                    self.assertIn(token, code)
                if selected == headless:
                    self.assertNotRegex(code, "ili9342c|backlight|touch_bus|camera_power")
                else:
                    for token in ("xiaotai_display_ili9342c_create(&display, &s_display)",
                                  ".backlight = xiaotai_board_hook_backlight,", ".backlight_ctx = s_i2c,",
                                  ".touch_bus = s_i2c,", ".touch_reset_pin = -1,", ".native_width = 320,",
                                  ".native_height = 240,", ".power = xiaotai_board_hook_camera_power,"):
                        self.assertIn(token, code)

    def test_hooks_are_explicit_and_staged_only_when_requested(self):
        self.board["wiring"].update(hooks=["init", "amp"])
        self.board["wiring"]["devices"]["audio"]["amp_pin"] = -1
        hooks = self.path.with_name("board_hooks.c")
        hooks.write_text("/* fixture */", encoding="ascii")
        _, project = stage(self.manifest(self.board), P4_PRODUCT, self.path.parent / "out", None)
        self.assertEqual(hooks.read_bytes(), (project / "main/board_hooks.c").read_bytes())
        code = (project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii")
        self.assertIn("xiaotai_board_hook_init(s_i2c)", code)
        self.assertIn(".amp = xiaotai_board_hook_amp", code)
        with self.assertRaisesRegex(gen.ConfigError, "empty directory"):
            stage(self.path, P4_PRODUCT, self.path.parent / "out", None)

    def test_default_output_appears_only_after_every_check(self):
        """不给 --out：被拒绝时一个临时目录都不留，通过时只建一个。给了 --out：被拒绝时不新建、原样不动。"""
        root = self.path.parent
        temporary, given = root / "tmp", root / "given"
        temporary.mkdir()
        given.mkdir()

        def run(board, *extra):
            argv = ["build_3_0.py", "--board", str(self.manifest(board)), "--product", str(P4_PRODUCT),
                    "--generate-only", *extra]
            output = io.StringIO()
            with mock.patch.object(sys, "argv", argv), mock.patch.object(build.tempfile, "tempdir", str(temporary)), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                try:
                    code = build.main()
                except SystemExit as exc:
                    code = exc.code
            return code, output.getvalue()

        wiring, budget, flash, title = (copy.deepcopy(self.board) for _ in range(4))
        title["vendor"] = "V" * 24  # Only rendering checks the on-screen name.
        # The registry accepts any positive capacity; only the partition layout knows which ones it can lay out.
        flash["resources"]["flash_bytes"] = 24 * 1024 * 1024
        del wiring["wiring"]["devices"]["network"]
        budget["resources"]["flash_bytes"] = 4 * 1024 * 1024
        budget["resources"]["reserved_bytes"] = dict(flash_bytes=4 * 1024 * 1024 - 1)
        drift = mock.patch.object(gen, "main_component_drift", return_value=["main: xiaotai_hal_camera"])
        for name, board, reason, patch in (("wiring", wiring, "wiring", contextlib.nullcontext()),
                                           ("budget", budget, "BUDGET", contextlib.nullcontext()),
                                           ("flash", flash, "flash capacity", contextlib.nullcontext()),
                                           ("title", title, "XIAOTAI_DESK_BOARD_MAX", contextlib.nullcontext()),
                                           ("components", self.board, "xiaotai_hal_camera", drift)):
            with self.subTest(name), patch:
                code, text = run(board)
                self.assertEqual(code, 2, text)
                self.assertIn(reason, text)
                self.assertEqual(list(temporary.iterdir()), [])
            new, empty = root / (name + "-new"), root / (name + "-empty")
            empty.mkdir()
            for out in (new, empty):
                with self.subTest(out.name), patch:
                    code, text = run(board, "--out", str(out))
                    self.assertEqual(code, 2, text)
                    self.assertIn(reason, text)
                    self.assertFalse(new.exists(), "被拒绝还新建了输出目录")
                    self.assertEqual(list(empty.iterdir()), [], "被拒绝还往输出目录里写了东西")
        code, text = run(wiring, "--out", str(given))
        self.assertEqual((code, list(given.iterdir())), (2, []))
        (given / "notes.txt").write_text("keep me", encoding="utf-8")
        code, text = run(self.board, "--out", str(given))
        self.assertEqual((code, [p.name for p in given.iterdir()]), (2, ["notes.txt"]))
        self.assertEqual((given / "notes.txt").read_text(encoding="utf-8"), "keep me")
        code, text = run(self.board)
        made = list(temporary.iterdir())
        self.assertEqual((code, len(made)), (0, 1), text)
        self.assertIn(f"Output: {Path(made[0]).resolve()}", text.splitlines())
        self.assertTrue((made[0] / "project/generated/xiaotai_board_gen.c").is_file())
        self.board["resources"]["flash_bytes"] = 128 * 1024 * 1024
        code, text = run(self.board, "--out", str(root / "largest"))
        self.assertEqual(code, 0, text)
        self.assertIn("FLASHSIZE_128MB=y", (root / "largest/project/sdkconfig.defaults").read_text(encoding="utf-8"))

    def test_external_generation_detects_stale_board_code(self):
        out = self.path.parent / "generated"
        self.assertEqual(gen.run(REPO, self.manifest(self.board), P4_PRODUCT, out, False), [])
        self.assertEqual(gen.run(REPO, self.path, P4_PRODUCT, out, True), [])
        self.board["wiring"]["buses"]["i2c"]["sda_pin"] = 0
        errors = gen.run(REPO, self.manifest(self.board), P4_PRODUCT, out, True)
        self.assertEqual(len(errors), 1)
        self.assertIn("xiaotai_board_gen.c", errors[0])

    def c6_board(self):
        board = self.board
        board.update(target="esp32c6", tier="T1")
        board["resources"].update(psram_bytes=0, ram_bytes=524288)
        board["peripherals"]["display"].update(kind="color-lcd", part="CO5300", width=368, height=448,
                                               color_bits=16)
        wiring = board["wiring"]
        wiring["buses"]["i2c"].update(sda_pin=11, scl_pin=7)
        wiring["buses"]["i2s"].update(mclk_pin=19, bclk_pin=20, ws_pin=22, din_pin=21, dout_pin=23)
        wiring["buses"]["qspi"] = dict(spi_host=1, sclk_pin=0, data_pins=[1, 2, 3, 16], hz=40000000)
        wiring["devices"]["display"] = dict(driver="co5300", cs_pin=6, reset_pin=-1, transfer_pixels=5888)
        board["capabilities"].append("buttons")
        board["peripherals"]["buttons"] = dict(presence="required", count=1)
        wiring["devices"]["buttons"] = dict(driver="button_gpio", pin=17, active_low=True, pullup=True)
        return board

    def test_registered_c6_cannot_borrow_a_legacy_project_to_skip_budget(self):
        board = self.c6_board()
        board["wiring"]["devices"]["display"]["transfer_pixels"] = 368 * 448
        # A real registered location supplies the README and existing IDF project.
        path = REPO / "boards/xmini/c3-v3/board.json"
        product = gen.read_json(P4_PRODUCT)
        with mock.patch.object(gen, "read_json", side_effect=[board, product]):
            with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET.*524288"):
                gen.render(REPO, path, P4_PRODUCT)
        board["project_dir"] = "firmware/esp-idf/esp32c3/xmini-c3-xiaotai"
        for entry in (gen.validate, gen.render):
            with self.subTest(entry=entry.__name__), mock.patch.object(gen, "read_json", side_effect=[board, product]):
                with self.assertRaisesRegex(gen.ConfigError, "project_dir.*firmware/esp-idf/app"):
                    entry(REPO, path, P4_PRODUCT)
        if find_spec("jsonschema"):
            root = self.path.parent
            shutil.copytree(REPO / "boards/schema", root / "boards/schema")
            manifest = root / path.relative_to(REPO)
            manifest.parent.mkdir(parents=True)
            manifest.write_text(json.dumps(board))
            self.assertEqual([e["path"] for e in dispatcher.contract_errors(root, manifest)], ["/project_dir"])

    def test_c6_package_excludes_gpio14_with_either_gpio10_or_gpio11(self):
        board = self.c6_board()
        wiring = board["wiring"]
        gen.validate(REPO, self.manifest(board), P4_PRODUCT)
        wiring["devices"]["buttons"]["pin"] = 14
        for amp, sda in ((10, 18), (17, 11), (10, 11), (17, 18)):
            with self.subTest(amp=amp, sda=sda):
                wiring["devices"]["audio"]["amp_pin"] = amp
                wiring["buses"]["i2c"]["sda_pin"] = sda
                path = self.manifest(board)
                if amp == 17 and sda == 18:
                    gen.validate(REPO, path, P4_PRODUCT)
                    continue
                with self.assertRaisesRegex(gen.ConfigError, "GPIO14"):
                    gen.validate(REPO, path, P4_PRODUCT)
                if find_spec("jsonschema"):
                    errors = dispatcher.contract_errors(REPO, path)
                    self.assertEqual([e["code"] for e in errors], ["HARDWARE"])

    def test_co5300_command_table_and_payload_consume_flash(self):
        board = self.c6_board()
        panel = board["wiring"]["devices"]["display"]

        def total():
            files = gen.render(REPO, self.manifest(board), P4_PRODUCT)
            return json.loads(files["budget.json"])["total"]

        base = total()
        panel["init_commands"] = [[17, [], 120]]
        self.assertEqual(total()["flash_bytes"], base["flash_bytes"] + 12)
        panel["init_commands"] = [[42, list(range(255)), 0]] * 256
        full = total()
        self.assertEqual(full, dict(base, flash_bytes=base["flash_bytes"] + 256 * 12 + 65280))
        resources = board["resources"]
        resources["reserved_bytes"] = {"flash_bytes": resources["flash_bytes"] - base["flash_bytes"] - 4096}
        with self.assertRaises(gen.BudgetError) as failure:
            total()
        self.assertEqual([(e["code"], e["path"]) for e in failure.exception.errors],
                         [("OVER_BUDGET", "/resources/flash_bytes")])
        del panel["init_commands"]
        self.assertLessEqual(total()["flash_bytes"], resources["flash_bytes"])

    def test_internal_only_target_cannot_buy_lua_with_fictitious_ram(self):
        board = self.c6_board()
        wiring = board["wiring"]
        product = self.path.with_name("product.json")
        product.write_text(json.dumps(dict(gen.read_json(P4_PRODUCT), plugins=["lua"])), encoding="utf-8")
        _, resolved = gen.validate(REPO, self.manifest(board), product)
        self.assertEqual(resolved["plugins"], [])
        files = gen.render(REPO, self.path, product)
        budget = json.loads(files["budget.json"])
        self.assertEqual(budget["capacity"]["psram_bytes"], 0)
        self.assertEqual(budget["capacity"]["ram_bytes"], 524288)
        self.assertLess(budget["total"]["ram_bytes"], 524288)
        self.assertNotIn("lua", budget["components"])
        source = self.path.with_name("generated.c")
        source.write_bytes(files["xiaotai_board_gen.c"])
        board_smoke.compile_board(REPO, source, self.path.parent)
        # A whole-frame buffer exceeds internal memory; deleting capacity
        # must not turn this into a legacy board with an unchecked budget.
        wiring["devices"]["display"]["transfer_pixels"] = 368 * 448
        with self.assertRaisesRegex(gen.ConfigError, "OVER_BUDGET"):
            gen.render(REPO, self.manifest(board), product)
        del board["resources"]["ram_bytes"]
        with self.assertRaisesRegex(gen.ConfigError, "RAM"):
            gen.render(REPO, self.manifest(board), product)
        for invalid in (None, 0, False, True, 1.5, 524289):
            board["resources"]["ram_bytes"] = invalid
            with self.subTest(invalid=invalid), self.assertRaises(gen.ConfigError):
                gen.validate(REPO, self.manifest(board), product)
        board["resources"]["ram_bytes"] = 524288
        wiring["devices"]["display"]["transfer_pixels"] = 5888
        self.manifest(board)
        with mock.patch.dict(build.PROFILES):
            del build.PROFILES["esp32c6"]
            with self.assertRaisesRegex(gen.ConfigError, "no IDF profile"):
                stage(self.path, product, self.path.parent / "no-profile", None)
        target, project = stage(self.path, product, self.path.parent / "c6", None)
        self.assertEqual(target, "esp32c6")
        self.assertIn("# CONFIG_SPIRAM is not set", (project / "sdkconfig.defaults").read_text(encoding="utf-8"))
        self.assertIn("espressif/esp_lcd_co5300:", (project / "main/idf_component.yml").read_text(encoding="utf-8"))
        wiring["buses"]["qspi"]["data_pins"][3] = 4
        with self.assertRaisesRegex(gen.ConfigError, "strapping"):
            gen.validate(REPO, self.manifest(board), product)
        wiring["buses"]["qspi"]["data_pins"][3] = 16
        board.update(tier="T2")
        board["resources"].update(psram_bytes=8388608, octal_memory=True)
        with self.assertRaisesRegex(gen.ConfigError, "no PSRAM"):
            gen.render(REPO, self.manifest(board), product)

    def test_tirtc_budget_moves_inside_only_on_chips_without_external_ram(self):
        """没有外部内存的芯片，TiRTC 的缓冲全算进内部内存；有外部内存的板，数字一个不变。"""
        KIB = 1024
        product = gen.read_json(P4_PRODUCT)

        def costs(board, tirtc=True):
            _, resolved = gen.validate(REPO, self.manifest(board), P4_PRODUCT)
            return gen.product_build.budget(board, resolved, tirtc)

        for path in (P4_BOARD, SZPI_BOARD, REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"):
            with self.subTest(path=path):
                _, resolved = gen.validate(REPO, path, P4_PRODUCT)
                report = gen.product_build.budget(gen.read_json(path), resolved, True)
                self.assertEqual(report["components"]["tirtc"],
                                 {"flash_bytes": 1024 * KIB, "ram_bytes": 48 * KIB, "psram_bytes": 512 * KIB})
        inside = {"flash_bytes": 1024 * KIB, "ram_bytes": (48 + 128) * KIB, "psram_bytes": 0}
        board = self.c6_board()
        self.assertEqual(costs(board)["components"]["tirtc"], inside)
        self.assertNotIn("tirtc", costs(board, False)["components"])
        plain, whole = costs(board, False)["total"], costs(board)["total"]
        self.assertEqual({key: whole[key] - plain[key] for key in whole}, inside)
        gen.render(REPO, self.path, P4_PRODUCT, tirtc=True)
        gen.render(REPO, REPO / "boards/xmini/c3-v3/board.json", P4_PRODUCT, tirtc=True)

        # 内部内存差一个字节也不放行，而且只有带 TiRTC 的那一档被拦。
        board["resources"]["ram_bytes"] = whole["ram_bytes"]
        gen.render(REPO, self.manifest(board), P4_PRODUCT, tirtc=True)
        board["resources"]["ram_bytes"] -= 1
        gen.render(REPO, self.manifest(board), P4_PRODUCT)
        with self.assertRaises(gen.BudgetError) as failure:
            gen.render(REPO, self.path, P4_PRODUCT, tirtc=True)
        self.assertEqual([e["path"] for e in failure.exception.errors], ["/resources/ram_bytes"])

        # 能接外部内存的芯片没配外部内存，照旧拦在外部内存上，不许改算内部内存绕过去。
        szpi = gen.read_json(SZPI_BOARD)
        for missing in (0, None):
            szpi["resources"]["psram_bytes"] = missing
            with self.subTest(missing=missing), mock.patch.object(gen, "read_json", side_effect=[szpi, product]):
                with self.assertRaises(gen.BudgetError) as failure:
                    gen.render(REPO, SZPI_BOARD, P4_PRODUCT, tirtc=True)
            self.assertIn("/resources/psram_bytes", [e["path"] for e in failure.exception.errors])

    def test_tirtc_internal_estimate_follows_the_sizes_in_the_code(self):
        """估算里的 128 KiB 是三处代码的和，哪处改了大小都要回来改估算。"""
        def number(path, pattern):
            found = re.search(pattern, (REPO / path).read_text(encoding="utf-8"))
            self.assertIsNotNone(found, pattern)
            return math.prod(int(factor) for factor in re.findall(r"[0-9]+", found.group(1)))

        header = "net/rtc/tirtc/include/xiaotai/rtc_tirtc.h"
        send = number("net/rtc/tirtc/src/rtc_tirtc.c", r"TIRTC_DEFAULT_SEND_BUFFER_BYTES = ([0-9U *]+),")
        commands = (number(header, r"#define XIAOTAI_RTC_TIRTC_COMMAND_QUEUE ([0-9]+U)")
                    * number(header, r"#define XIAOTAI_RTC_TIRTC_COMMAND_MAX ([0-9]+U)"))
        stack = number("net/api/src/cloud_rtc.c", r'"cloud_rtc",(?s:.*?)\.stack_bytes = ([0-9]+),')
        self.assertEqual(send + commands + stack, gen.product_build.TIRTC_INTERNAL_KIB * 1024)

    def test_dvp_external_clock_does_not_claim_a_gpio(self):
        board = self.board
        board["target"] = "esp32s3"
        board["resources"]["psram_bytes"] = 8388608
        board["capabilities"].append("camera-mjpeg")
        board["wiring"]["buses"]["i2c"]["sda_pin"] = 1
        board["peripherals"]["camera"] = dict(
            presence="required", part="GC0308", codec="mjpeg", width=320, height=240)
        board["wiring"]["devices"]["camera"] = dict(
            driver="dvp", xclk_pin=-1, xclk_hz=24000000, xclk_timer=0, xclk_channel=1,
            vsync_pin=16, href_pin=17, pclk_pin=18, data_pins=[19, 20, 21, 11, 12, 13, 38, 39])
        path = self.manifest(board)
        if find_spec("jsonschema") is not None:
            self.assertEqual(dispatcher.contract_errors(REPO, path), [])
        files = gen.render(REPO, path, P4_PRODUCT)
        self.assertIn(b".xclk_pin = -1,", files["xiaotai_board_gen.c"])
        self.assertIn(b"{19, 20, 21, 11, 12, 13, 38, 39}, 16, 17, 18, -1, 24000000, 0, 1",
                      files["xiaotai_dvp_route.h"])
        self.assertIn(b".xclk_hz = 24000000,", files["xiaotai_board_gen.c"])
        for field, value in (("xclk_pin", -2), ("xclk_pin", 16), ("pclk_pin", -1), ("xclk_hz", 0)):
            with self.subTest(field=field, value=value):
                invalid = copy.deepcopy(board)
                invalid["wiring"]["devices"]["camera"][field] = value
                path = self.manifest(invalid)
                with self.assertRaises(gen.ConfigError):
                    gen.render(REPO, path, P4_PRODUCT)
                if find_spec("jsonschema") is not None:
                    self.assertTrue(dispatcher.contract_errors(REPO, path))

    def test_color_drivers_compile_with_real_factory_signatures(self):
        for family, path in (("p4", P4_BOARD), ("s3", SZPI_BOARD),
                             ("s31", REPO / "boards/espressif/esp-mosaico-v3/board.json")):
            with self.subTest(family=family):
                board = gen.read_json(path)
                board.update(id="fixture-color", project_dir="firmware/esp-idf/app")
                wiring = board["wiring"] = copy.deepcopy(self.board["wiring"])
                devices, buses = wiring["devices"], wiring["buses"]
                devices["buttons"] = {"driver": "button_gpio", "pin": 9, "active_low": True, "pullup": True}
                devices["display"] = {"driver": board["peripherals"]["display"]["part"].lower(),
                                      "cs_pin": 11, "reset_pin": -1, "transfer_pixels": 9600, "touch_address": 56}
                if family == "s31":
                    buses["qspi"] = dict(spi_host=1, sclk_pin=12, hz=40000000, data_pins=[13, 14, 15, 16])
                else:
                    buses["spi"] = dict(spi_host=1, sclk_pin=12, hz=40000000, mosi_pin=13)
                    devices["display"].update(dc_pin=14, backlight_pin=-1, swap_xy=True)
                if family == "p4":
                    buses["sdio"] = dict(clk_pin=15, cmd_pin=16, data_pins=[17, 18, 19, 20], reset_pin=21)
                    devices["network"] = {"driver": "hosted"}
                    devices["camera"] = dict(driver="csi", sccb_hz=100000, sensor_address=54,
                                             sensor_id_reg=12298, sensor_id=22087, fps=45, setup=[[14848, 32, 32]])
                elif family == "s3":
                    devices["audio"]["adc_address"] = 64
                    devices["camera"] = dict(driver="dvp", xclk_pin=15, xclk_hz=20000000,
                                             xclk_timer=0, xclk_channel=0, vsync_pin=16, href_pin=17, pclk_pin=18,
                                             data_pins=[19, 20, 21, 35, 36, 37, 38, 39])
                _, project = stage(self.manifest(board), P4_PRODUCT, self.path.parent / family, None)
                board_smoke.compile_board(REPO, project / "generated/xiaotai_board_gen.c", project)
                if family == "s31":
                    panel = devices["display"]
                    panel["init_commands"] = [[58, [85], 0], [17, [], 120]]
                    _, custom = stage(self.manifest(board), P4_PRODUCT, self.path.parent / "commands", None)
                    source = custom / "generated/xiaotai_board_gen.c"
                    board_smoke.compile_board(REPO, source, custom)
                    code = source.read_text(encoding="ascii")
                    self.assertIn(".init = s_init,", code)
                    self.assertIn(".init_count = 2,", code)
                    self.assertIn("{0x3a, (const uint8_t[]){85}, 1, 0}", code)
                    self.assertIn("{0x11, NULL, 0, 120}", code)
                    self.assertNotIn("touch_cst820", code)
                    for key, value in (("gap_x", 15), ("gap_x", 65536 - 478), ("switch_only", 1),
                                       ("init_commands", [[17, [256], 0]])):
                        invalid = copy.deepcopy(board)
                        invalid["wiring"]["devices"]["display"][key] = value
                        with self.subTest(key=key, value=value), self.assertRaises(gen.ConfigError):
                            gen.validate(REPO, self.manifest(invalid), P4_PRODUCT)
                    panel.update(gap_x=16, switch_only=True)
                    board["peripherals"]["touch"]["part"] = "CST820"
                    with self.assertRaisesRegex(gen.ConfigError, "0x15"):
                        gen.validate(REPO, self.manifest(board), P4_PRODUCT)
                    panel["touch_address"] = 0x15
                    _, offset = stage(self.manifest(board), P4_PRODUCT, self.path.parent / "offset", None)
                    source = offset / "generated/xiaotai_board_gen.c"
                    board_smoke.compile_board(REPO, source, offset)
                    code = source.read_text(encoding="ascii")
                    for setting in (".gap_x = 16,", ".switch_only = true,", ".touch_address = 21,",
                                    ".touch_cst820 = true,"):
                        self.assertIn(setting, code)
                if family == "p4":
                    defaults = (project / "generated/xiaotai_hosted.defaults").read_text(encoding="utf-8")
                    self.assertIn("CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK=15\n", defaults)
                    self.assertEqual(defaults.count("CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK="), 1)

    def test_p4_shared_touch_and_audio_wiring(self):
        _, project = stage(P4_BOARD, P4_PRODUCT, self.path.parent / "p4", None)
        code = (project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii")

        # Pin the rev3 wiring here: the generated table is not committed, so a
        # swapped DIN/DOUT pair in board.json would show up nowhere else.
        def check_config(driver, **expected):
            block = re.search(rf"\bxiaotai_{driver}_config_t\s+\w+\s*=\s*\{{([^}}]*)\}};", code)
            self.assertIsNotNone(block, driver)
            fields = dict(re.findall(r"\.(\w+)\s*=\s*([^,]+?)\s*(?:,|$)", block.group(1)))
            for key, value in expected.items():
                with self.subTest(driver=driver, field=key):
                    self.assertEqual(fields.get(key), str(value))
            return fields

        check_config("i2c_bus", port=1, sda_pin=7, scl_pin=8, hz=400000)
        display = check_config("display_st7796", touch_bus="s_i2c", touch_address=0x38,
                               touch_reset_pin=29, touch_mirror_y="true", touch_swap_xy="true",
                               spi_host=1, hz=80000000, sclk_pin=21, mosi_pin=20, cs_pin=23, dc_pin=26,
                               reset_pin=27, transfer_pixels=19200, bgr="true", invert="true", swap_xy="true",
                               mirror_x="true", mirror_y="true", backlight_pin=28, backlight_hz=5000,
                               backlight_timer=1, backlight_channel=1)
        self.assertEqual(display.get("touch_mirror_x", "false"), "false")
        check_config("audio_es8311", bus="s_i2c", i2c_hz=100000, i2s_port=1,
                     mclk_pin=13, bclk_pin=12, ws_pin=10, din_pin=11, dout_pin=9,
                     rate_hz=16000, mclk_multiple=256, amp_pin=53, amp_enable_ms=120, mic_gain_db=30,
                     dma_descriptors=6, dma_frames=240)
        check_config("button_gpio", pin=35, active_low="true", pullup="true", role='"main"')
        check_config("coprocessor_hosted", link_timeout_ms=10000)
        check_config("camera_csi", sccb="s_i2c", sccb_hz=100000, sensor_address=54, sensor_id_reg=12298,
                     width=1280, height=960, fps=45, buffers=3)

    def test_p4_shared_rev3_profile(self):
        _, project = stage(P4_BOARD, P4_PRODUCT, self.path.parent / "p4", None)
        generated = project / "generated"
        defaults = (generated / "xiaotai_p4.defaults").read_text(encoding="ascii").splitlines()
        cmake = (generated / "xiaotai_3_0.cmake").read_text(encoding="ascii")
        self.assertIn("set(XIAOTAI_APP_P4_DEFAULTS ON)", cmake)
        header = (generated / "xiaotai_product_config.h").read_text(encoding="ascii")
        for field, value in (("DISPLAY_COUNT", "1"), ("FULL_UI_CAPABLE", "1"),
                             ("KEY_COUNT", "1"), ("KEY_0_NAME", "XIAOTAI_KEY_NAME_MAIN")):
            self.assertRegex(header, rf"(?m)^#define XIAOTAI_BOARD_{field}\s+{value}$")
        for line in ("CONFIG_ESP32P4_REV_MIN_301=y", "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y",
                     "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y"):
            self.assertIn(line, defaults)
        # The 3.5-inch board keeps its original single factory slot, not the
        # 32 MiB dual-OTA layout of the 4.3-inch board using the same project.
        rows = (project / "partitions.csv").read_text(encoding="utf-8").splitlines()
        partitions = [(row[0], row[1], row[2], int(row[3], 0), int(row[4], 0))
                      for row in csv.reader(rows, skipinitialspace=True) if row and not row[0].startswith("#")]
        self.assertEqual(partitions, [
            ("nvs", "data", "nvs", 0x9000, 0x4000),
            ("phy_init", "data", "phy", 0xF000, 0x1000),
            ("factory", "app", "factory", 0x10000, 0xFF0000),
        ])

    def test_p4_shared_pins_and_sensor_mode(self):
        self.assertFalse(P4_BOARD.with_name("board.c").exists())
        _, project = stage(P4_BOARD, P4_PRODUCT, self.path.parent / "p4", None)
        generated = project / "generated"
        code = (generated / "xiaotai_board_gen.c").read_text(encoding="ascii")
        for field in ('.profile_model = "ESP32-P4-WIFI6-Touch-LCD-3.5"', ".native_width = 320,",
                      ".native_height = 480,", ".amp_pin = 53,", ".touch_reset_pin = 29,", ".pin = 35,",
                      ".sensor_id = 22087,", ".rotation = 3,", ".setup_count = 3,",
                      "{{14848, 32, 32}, {15360, 4, 4}, {15361, 128, 128}}"):
            self.assertIn(field, code)
        board_smoke.compile_board(REPO, generated / "xiaotai_board_gen.c", project)
        # The whole file: Hosted takes its pins and bus policy from here alone.
        self.assertEqual((generated / "xiaotai_hosted.defaults").read_text(encoding="ascii").splitlines(), [
            "CONFIG_ESP_HOSTED_HOST_RESET_GPIO=54",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK=18",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CMD=19",
            *(f"CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D{i}={14 + i}" for i in range(4)),
            "CONFIG_SLAVE_IDF_TARGET_ESP32C6=y",
            "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6=y",
            "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y",
            "# CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_1 is not set",
            "CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y",
            "CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ=40000",
            "# CONFIG_ESP_HOSTED_HOST_SDIO_RX_NONE is not set",
            "# CONFIG_ESP_HOSTED_HOST_SDIO_RX_MAX_SIZE is not set",
            "CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE=y",
        ])

    def test_szpi_s3_camera_rotation_is_zero(self):
        files = gen.render(REPO, SZPI_BOARD, P4_PRODUCT)
        self.assertIn(b"{16, 18, 8, 17, 15, 6, 4, 9}, 3, 46, 7, 5, 20000000, 1, 1",
                      files["xiaotai_dvp_route.h"])
        self.assertIn(b"const xiaotai_chip_query_t xiaotai_camera_query = xiaotai_chip_query;",
                      files["xiaotai_board_gen.c"])
        self.assertNotIn("xiaotai_dvp_route.h", gen.render(REPO, P4_BOARD, P4_PRODUCT))
        dvp = re.search(r"xiaotai_camera_dvp_config_t\s+camera\s*=\s*\{(?P<body>.*?)\n    \};",
                        files["xiaotai_board_gen.c"].decode("ascii"), re.S)
        self.assertIsNotNone(dvp)
        self.assertRegex(dvp.group("body"), r"\.rotation\s*=\s*0\b")

    def test_sdk_cli_overrides_environment(self):
        root = self.path.parent
        (root / "tools").mkdir()
        (root / "tools/idf.py").touch()
        for sdk_dir in (root, root / "tools"):
            (sdk_dir / "lib").mkdir(parents=True, exist_ok=True)
            (sdk_dir / "include/tirtc").mkdir(parents=True, exist_ok=True)
            (sdk_dir / "lib/libTiRTC.a").write_bytes(b"!<arch>\n")
            (sdk_dir / "include/tirtc/tiRTC.h").write_text("/* stub */\n", encoding="ascii")
            (sdk_dir / "include/tirtc/basedef.h").write_text("/* stub */\n", encoding="ascii")
        env = {"IDF_PATH": str(root), "XIAOTAI_TIRTC_DIR": str(root)}
        for name, extra, selected in (("env", [], root), ("cli", ["--tirtc-dir", str(root / "tools")], root / "tools")):
            argv = ["build_3_0.py", "--board", str(P4_BOARD), "--product", str(P4_PRODUCT),
                    "--out", str(root / name), *extra]
            # This dispatch mock emits no IDF files. Check the handoff here;
            # test_p4_tirtc_stack exercises the receipt on staged IDF outputs.
            with mock.patch.dict(build.os.environ, env), mock.patch.object(sys, "argv", argv), \
                    mock.patch.object(build, "write_receipt") as receipt, \
                    mock.patch.object(build.subprocess, "call", return_value=0) as call:
                self.assertEqual(build.main(), 0)
                self.assertIn("-DXIAOTAI_TIRTC_DIR=" + selected.resolve().as_posix(), call.call_args.args[0])
                self.assertNotIn("XIAOTAI_TIRTC_DIR", call.call_args.kwargs["env"])
                if (REPO / ".git").exists():
                    receipt.assert_called_once()
                    self.assertEqual(receipt.call_args.args[1], (root / name).resolve())
                    self.assertEqual(receipt.call_args.args[2]["chip"], "esp32p4")

    def test_c3_preserves_module_probes_and_key_filter(self):
        path = REPO / "boards/xmini/c3-v3/board.json"
        self.assertFalse(path.with_name("board.c").exists())
        files = gen.render(REPO, path, P4_PRODUCT)
        header = files[gen.HEADER_NAME].decode("ascii")
        self.assertRegex(header, r"XIAOTAI_BOARD_DISPLAY_COUNT\s+1\b")
        self.assertRegex(header, r"XIAOTAI_BOARD_KEY_COUNT\s+1\b")
        self.assertRegex(header, r"XIAOTAI_BOARD_KEY_0_NAME\s+XIAOTAI_KEY_NAME_BOOT\b")
        self.assertRegex(header, r"XIAOTAI_BOARD_KEY_0_LOGICAL\s+XIAOTAI_KEY_NAME_MAIN\b")
        code = files["xiaotai_board_gen.c"].decode("ascii")
        for text in ("display_addr = 60;", "display_addr = 61;", "audio_addr = 24;", "audio_addr = 25;",
                     ".debounce_ms = 80,", ".amp_pin = 10,", '.profile_model = "Xmini-C3-V3"'):
            self.assertIn(text, code)


class DeclarativeBoardTests(unittest.TestCase):
    """AC-01: exercise the real entry points without writing to the checkout."""

    def test_one_manifest_registers_and_stages_a_new_s3(self):
        from firmware import external_project

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve() / "repo"
            for name in ("tools/build.py", "tools/build_3_0.py", "tools/generate_3_0_config.py",
                         gen.VERSION_FILE, gen.NEEDS_HEADER, gen.COMPANION, "product/interaction/profiles.json",
                         "core/media/sense/third_party/xiaozhi-wake/src/xz_wake_vocab.c",
                         "product/assets/audio/prompts/ap_provisioning_guide_8k.wav"):
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO / name, root / name)
            for name in ("tools/firmware", "boards/schema", "firmware/esp-idf/app",
                         "firmware/esp-idf/common/chips/esp32s3", *(Path(o).parent for _, _, o in gen.TARGETS)):
                shutil.copytree(REPO / name, root / name, ignore=shutil.ignore_patterns("__pycache__", "build"))

            def cli(script, *args, expected=0):
                result = subprocess.run([sys.executable, "-B", "tools/" + script, *args], cwd=root,
                                        env=dict(os.environ, XIAOTAI_BUILD_PROFILE="dev"),
                                        capture_output=True, encoding="utf-8")
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout

            def snapshot():
                return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}

            before = snapshot()
            board = external_project.scaffold("touch")
            board.update(id="acme-panel", vendor="Acme", model="Panel", status="bring-up")
            board["capabilities"].append("aec")
            manifest = Path("boards/acme/panel/board.json")
            (root / manifest).parent.mkdir(parents=True)
            (root / manifest).write_text(json.dumps(board), encoding="utf-8")
            self.assertIn(board["id"], cli("build.py", "--list-boards"))
            self.assertIn("validated 1 board manifests", cli("build.py", "--validate"))
            if find_spec("jsonschema"):
                self.assertEqual(json.loads(cli("build.py", "--validate-only", "--json")), [])
            command = cli("build.py", "--board", board["id"], "--dry-run", "--tirtc-dir=")
            self.assertIn("tools/build_3_0.py", command)
            self.assertIn(str(root / manifest), command)
            out = root.parent / "out"
            pair = ["--board", manifest, "--product", gen.COMPANION]
            cli("build_3_0.py", *pair, "--generate-only", "--tirtc-dir=", "--out", out)
            generated = out / "project/generated"
            cli("generate_3_0_config.py", *pair, "--out", generated, "--check")
            self.assertIn('set(XIAOTAI_BOARD_DIR "boards/acme/panel")', (generated / gen.CMAKE_NAME).read_text())
            self.assertIn('.model = "acme-panel"', (generated / "xiaotai_board_gen.c").read_text())
            self.assertIn("xiaotai_esp_app_start(", (out / "project/main/main.c").read_text())
            self.assertIn(board["id"], cli("generate_3_0_config.py", "--all", "--check"))
            cli("generate_3_0_config.py", "--all")
            self.assertEqual(snapshot(), {**before, manifest: json.dumps(board).encode()})

            over_budget = dict(board, resources=dict(board["resources"], ram_bytes=1024))
            (root / manifest).write_text(json.dumps(over_budget), encoding="utf-8")
            log = cli("generate_3_0_config.py", "--all", "--check", expected=1)
            self.assertIn(board["id"], log)
            self.assertIn("OVER_BUDGET", log)

            board["project_dir"] = "firmware/esp-idf/unregistered"
            (root / manifest).write_text(json.dumps(board), encoding="utf-8")
            log = cli("generate_3_0_config.py", "--all", "--check", expected=1)
            self.assertIn(manifest.as_posix(), log.replace("\\", "/"))
            self.assertIn("project_dir", log)


class ByleGenerationTests(unittest.TestCase):
    board = REPO / "boards/byle/ace86s-baseboard-v3/board.json"
    product = REPO / "products/voice-companion/product.json"

    def test_managed_audio_only(self):
        files = gen.render(REPO, self.board, self.product)
        sdk = files["xiaotai_sdk_managed.h"].decode()
        self.assertIn('#define XIAOTAI_SDK_BUTTONS_PIN "PB1"', sdk)
        self.assertIn('#define XIAOTAI_SDK_AUDIO_AEC_REFERENCE "dac"', sdk)
        self.assertIn('#define XIAOTAI_SDK_NETWORK_MODULE "BK7238"', sdk)
        board = files["xiaotai_board_gen.c"].decode()
        self.assertIn("xiaotai_board_selected", board)
        self.assertIn('"ace86s-baseboard-v3"', board)
        self.assertNotIn("beken", board.lower())
        header = files[gen.HEADER_NAME].decode()
        macros = dict(re.findall(r"^#define XIAOTAI_(\w+)[ \t]+(.+)$", header, re.M))
        self.assertEqual(macros["PRODUCT_ID"], '"voice-companion"')
        self.assertEqual(macros["PRODUCT_RING_TIMEOUT_S"], "45")
        self.assertEqual(macros["PRODUCT_INTERACTION"], '"headless-key"')
        self.assertEqual(macros["UI_STACK"], '"none"')
        self.assertEqual(macros["BOARD_DISPLAY_COUNT"], "0")
        self.assertEqual(set(re.findall(r"XIAOTAI_NEED_(\w+)", header)),
                         {"KEY", "AUDIO_IN", "AUDIO_OUT", "NETWORK"})
        for key in ("AI_TALK", "CALL", "WECHAT"):
            self.assertEqual(macros["FEATURE_" + key], "1")
        for key in ("ROOM", "LIVE_VIEW", "VIDEO_CALL", "REMOTE_CONTROL"):
            self.assertEqual(macros["FEATURE_" + key], "0")
        cmake = files[gen.CMAKE_NAME].decode()
        self.assertEqual(macros["PRODUCT_HOME"], '"headless_key"')
        for name in ("xiaotai_call", "xiaotai_ai_chat", "xiaotai_port"):
            self.assertIn("    " + name + "\n", cmake)
        for name in ("intercom", "camera", "status_panel", "console", "xiaotai_at", "esp_app",
                     "xiaotai_desk", "xiaotai_contacts", "xiaotai_bridge"):
            self.assertNotIn(name, cmake)
        self.assertFalse(any("CONSOLE" in key or key.startswith("SCREEN_") for key in macros))

    def test_boot_consumes_generated_headers(self):
        # Stop at the real main.c compile command. No SDK/toolchain or hardware required.
        from importlib.util import module_from_spec, spec_from_file_location
        spec = spec_from_file_location("boot_link", REPO / "firmware/byle/app/link.py")
        boot = module_from_spec(spec)
        spec.loader.exec_module(boot)
        run = subprocess.run
        main = boot.APP / "main/main.c"

        def prepare(repo, sdk):
            (sdk / "build").mkdir()
            (sdk / "build/include_dir.mk").touch()

        def compile_unit(argv, **kwargs):
            if Path(argv[-1]).name == "sdk.used":
                Path(argv[-1]).write_text("sdfile_vfs_ops")
            if main not in argv:
                return
            include = Path(argv[argv.index("-I") + 1])
            self.assertEqual(include.name, "generated")
            run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                 "-I", REPO / "hal/include", "-I", REPO / "port/include",
                 include / "xiaotai_board_gen.c"], check=True)
            # Only preprocess the SDK-facing entry. Keep all generated headers real.
            for name in ("system/includes.h", "asm/spi.h", "byle_startup.h",
                         "xiaotai/port/log.h", "xiaotai/port/mem.h"):
                path = tmp / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            expanded = run(["cc", "-E", "-P", "-I", include, "-I", tmp, main],
                           check=True, capture_output=True, text=True).stdout
            self.assertIn('"ace86s-baseboard-v3", "voice-companion"', expanded)
            self.assertNotIn("XIAOTAI_SDK_BUTTONS_", expanded)
            raise RuntimeError("host probe complete")

        with tempfile.TemporaryDirectory() as folder, contextlib.ExitStack() as stack:
            tmp = Path(folder)
            stack.enter_context(mock.patch.object(boot, "prepare", prepare))
            stack.enter_context(mock.patch.object(boot, "verify_toolchain", return_value=(tmp, tmp)))
            stack.enter_context(mock.patch.object(boot, "flags", return_value=[]))
            stack.enter_context(mock.patch.object(boot.subprocess, "run", compile_unit))
            # check_link.py redirects only the port sources for its same-basename probes.
            (tmp / "port").mkdir()
            for root in (REPO, tmp):
                with self.subTest(port_root=root), mock.patch.object(boot, "ROOT", root):
                    with self.assertRaisesRegex(RuntimeError, "host probe complete"):
                        boot.build(tmp, tmp, tmp / "out", board=self.board, product=self.product)
                    self.assertFalse((tmp / "out").exists())

    def test_invalid_hardware_before_emission(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "board.json"
            for key, value in (("buttons.pin", "PB2"), ("buttons.pullup", 1), ("buttons.active_low", 1),
                               ("network.module", "other"), ("audio.aec_reference", "adc"),
                               ("sdk.version", "wrong"), ("sdk.name", "other")):
                data = gen.read_json(self.board)
                group, field = key.split(".")
                section = data["sdk"] if group == "sdk" else data["sdk_managed"][group]
                section[field] = value
                path.write_text(json.dumps(data), encoding="utf-8")
                with self.subTest(field=key), self.assertRaises(gen.ConfigError):
                    gen.render(REPO, path, self.product)


class RepositoryTargets(unittest.TestCase):
    def test_product_config_omits_retired_macros(self):
        for name, board, product, _ in gen.all_jobs(REPO, check=True):
            with self.subTest(board=name):
                files = gen.render(REPO, board, product)
                for output in (gen.HEADER_NAME, gen.CMAKE_NAME, gen.POLICY_NAME):
                    for field in ("PLUGINS", "DISPLAY_CONTENT", "LAYOUT"):
                        self.assertNotIn(f"XIAOTAI_PRODUCT_{field}".encode(), files[output], output)

    def test_committed_outputs_match_manifests(self):
        code, out = quiet_main(["--all", "--check"])
        self.assertEqual(code, 0, out)
        shared = [b for b in gen.board_registry.load_boards(REPO)
                  if b.project_dir == f"firmware/{b.data['platform']}/app"]
        for board in shared:
            product = "voice-companion" if board.data["platform"] == "byle" else "companion"
            self.assertIn(f"OK   {board.id} + {product}", out)
        total = len(gen.TARGETS) + len(shared)
        self.assertIn(f"PASS：{total}/{total}", out)

    def test_registered_boards_stage_the_whole_application(self):
        """登记板必须生成完整应用工程，不能悄悄换成只有首页的样例，也不能丢掉本板的分区表。"""
        staged = set()
        boards = [(REPO / board, REPO / product, (REPO / generated).parent) for board, product, generated in gen.TARGETS]
        # Boards on the shared project commit no generated files; their partition table is the chip's
        # unless the board declares its own.
        boards.extend((b.manifest_path, REPO / gen.COMPANION, build.IDF / build.PROFILES[b.data["target"]])
                      for b in gen.board_registry.load_boards(REPO)
                      if b.project_dir == gen.board_registry.GENERIC_APP and "display" in b.data["capabilities"])
        for board, product, source in boards:
            data = gen.read_json(board)
            if data["platform"] != "esp-idf":
                continue
            with self.subTest(board=data["id"]), tempfile.TemporaryDirectory() as tmp:
                target, project = stage(board, product, Path(tmp) / "out", None)
                staged.add(target)
                main = (project / "main/main.c").read_text(encoding="utf-8")
                self.assertIn("xiaotai_esp_app_start(", main)
                self.assertNotIn("xiaotai_home_start(", main)
                expected = (source / "partitions.csv").read_bytes()
                if data["id"] == "lckfb-szpi-esp32s31":
                    expected = (b"# Name, Type, SubType, Offset, Size\n"
                                b"nvs, data, nvs, 0x9000, 0x6000\n"
                                b"phy_init, data, phy, 0xf000, 0x1000\n"
                                b"factory, app, factory, 0x10000, 0xf00000\n")
                for section, tables in (("s3", build.product_build.S3_PARTITIONS),
                                        ("p4", build.product_build.P4_PARTITIONS)):
                    layout = data.get("wiring", {}).get(section, {}).get("partition_layout")
                    if layout:
                        expected = tables[layout].encode("ascii")
                self.assertEqual((project / "partitions.csv").read_bytes(), expected)
        self.assertEqual(staged, set(build.PROFILES))

    def test_registered_s3_psram_mode_follows_board(self):
        """A registered S3 can free GPIO33..37 for peripherals only with quad memory."""
        read_json = gen.read_json
        for octal in (False, True, None):
            with self.subTest(octal=octal), tempfile.TemporaryDirectory() as tmp:
                board = read_json(SZPI_BOARD)
                if octal is not None:
                    board["resources"]["octal_memory"] = octal
                with mock.patch.object(gen, "read_json", side_effect=lambda path:
                                       copy.deepcopy(board) if path == SZPI_BOARD else read_json(path)):
                    _, project = stage(SZPI_BOARD, P4_PRODUCT, Path(tmp), None)
                defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8")
                modes = [line for line in defaults.splitlines() if line.startswith("CONFIG_SPIRAM_MODE_")]
                self.assertEqual(modes, ["CONFIG_SPIRAM_MODE_QUAD=y" if octal is False else "CONFIG_SPIRAM_MODE_OCT=y"])
                self.assertIn("xiaotai_esp_app_start(", (project / "main/main.c").read_text(encoding="utf-8"))
                self.assertEqual((project / "partitions.csv").read_bytes(),
                                 build.product_build.S3_PARTITIONS["legacy-dual-ota"].encode("ascii"))

    def test_early_firmware_storage_reaches_only_the_board_that_declares_it(self):
        """早期固件的绑定存法只跟着声明它的板走：别的板多出一行，就会去读错地方。"""
        c3 = REPO / "boards/xmini/c3-v3/board.json"
        product = REPO / "products/companion/product.json"
        expected = [
            'set(XIAOTAI_LEGACY_IDENTITY_SPACE "xmini")',
            'set(XIAOTAI_LEGACY_IDENTITY_FINGERPRINT "XIAOTAI_FINGERPRINT_LOWER_COLON")',
            'set(XIAOTAI_LEGACY_IDENTITY_CLIENT_PREFIX "c3")',
            'set(XIAOTAI_LEGACY_WIFI_SPACE "xmini")',
        ]

        def legacy_lines(files):
            return [line for line in files[gen.CMAKE_NAME].decode("ascii").splitlines() if "LEGACY" in line]

        self.assertEqual(legacy_lines(gen.render(REPO, c3, product)), expected)
        others = [board for board, _, _ in gen.TARGETS if REPO / board != c3]
        self.assertTrue(others)
        for board in others:
            with self.subTest(board=board):
                self.assertEqual(legacy_lines(gen.render(REPO, REPO / board, product)), [])

        # Each part stands alone, and the enumerator is the one the engine's header declares.
        data = gen.read_json(c3)
        storage = data["migration"]["legacy_storage"]
        header = (REPO / "core/identity/include/xiaotai/identity.h").read_text(encoding="utf-8")
        for spelling, name in (("upper-colon", "UPPER"), ("lower-colon", "LOWER")):
            enumerator = f"XIAOTAI_FINGERPRINT_{name}_COLON"
            self.assertRegex(header, rf"\b{enumerator}\b")
            storage["identity"]["fingerprint"] = spelling
            data["migration"]["legacy_storage"] = {"identity": storage["identity"]}
            with mock.patch.object(gen, "read_json", side_effect=[data, gen.read_json(product)]):
                lines = legacy_lines(gen.render(REPO, c3, product))
            self.assertEqual(lines, [expected[0], f'set(XIAOTAI_LEGACY_IDENTITY_FINGERPRINT "{enumerator}")',
                                     expected[2]])
        data["migration"]["legacy_storage"] = {"wifi": storage["wifi"]}
        with mock.patch.object(gen, "read_json", side_effect=[data, gen.read_json(product)]):
            self.assertEqual(legacy_lines(gen.render(REPO, c3, product)), expected[3:])

    def test_only_a_written_profile_model_replaces_the_cloud_model(self):
        """云端型号默认是板 ID。板表写了 profile_model 才换成它，沿用 2.x 已上报的名字。"""
        deployed = {"lckfb-szpi-esp32s3": "lckfb-esp32s3", "m5stack-cores3-lite": "m5stack-esp32s3-cores3-lite",
                    "espressif-esp-mosaico-v3": "ESP-MOSAICO"}
        for board in gen.board_registry.load_boards(REPO):
            if board.data["schema_version"] != 2:
                continue
            model = board.data.get("profile_model")
            if board.id in deployed:
                self.assertEqual(model, deployed.pop(board.id))
            product = gen.board_registry.default_product(board)
            cmake = gen.render(REPO, board.manifest_path, REPO / product)[gen.CMAKE_NAME].decode("utf-8")
            values = re.findall(r"^set\(XIAOTAI_PROFILE_MODEL (.*)\)$", cmake, re.M)
            self.assertEqual(values, [gen.cmake_string(model)] if model else [], board.id)
        self.assertFalse(deployed)

    def test_profile_model_the_device_cannot_report_whole_is_rejected(self):
        path = REPO / "boards/lckfb/szpi-esp32s3/board.json"
        for model, fits in (("M" * 47, True), ("M" * 48, False), ('A"B', False), ("A\\B", False),
                            ("A#B", False), ("A$<0:x>B", False)):
            board = dict(gen.read_json(path), profile_model=model)
            with self.subTest(model=model), \
                    mock.patch.object(gen, "read_json", side_effect=[board, gen.read_json(P4_PRODUCT)]):
                if fits:
                    self.assertIn(model.encode(), gen.render(REPO, path, P4_PRODUCT)[gen.CMAKE_NAME])
                else:
                    with self.assertRaisesRegex(gen.ConfigError, "profile_model"):
                        gen.render(REPO, path, P4_PRODUCT)

    def test_profile_model_checks_utf8_byte_length(self):
        """profile_model 上限按 UTF-8 字节数（47 字节）检查，而非字符数。"""
        base = gen._validate_assembly(REPO, SZPI_BOARD, P4_PRODUCT, variant=None, tirtc=False)
        physical, product, board, report, isolated, plugin = base
        for model, fits in (("中" * 15 + "ab", True), ("中" * 16, False), ("中" * 15 + "abc", False)):
            patched = (physical, product, {**board, "profile_model": model}, report, isolated, plugin)
            with self.subTest(model=model, utf8_len=len(model.encode("utf-8"))), \
                    mock.patch.object(gen, "_validate_assembly", return_value=patched):
                if fits:
                    cmake = gen.render(REPO, SZPI_BOARD, P4_PRODUCT)[gen.CMAKE_NAME].decode("utf-8")
                    self.assertIn(f"set(XIAOTAI_PROFILE_MODEL {gen.cmake_string(model)})", cmake)
                else:
                    with self.assertRaisesRegex(gen.ConfigError, "profile_model 最长 47 字节"):
                        gen.render(REPO, SZPI_BOARD, P4_PRODUCT)

    def test_all_targets_resolve_one_product(self):
        self.assertEqual({p for _, p, _ in gen.TARGETS}, {"products/companion/product.json"})
        for b, p, _ in gen.TARGETS:
            board, effective = gen.validate(REPO, REPO / b, REPO / p)
            self.assertEqual(effective["tier"], board["tier"])
            self.assertEqual("video_call" in effective["features"],
                             any(c.startswith("camera-") for c in board["capabilities"]))

    def test_p4_board_declares_its_hosted_coprocessor(self):
        """3.5 寸板的 C6 写在板表里，型号、协议和总线策略随它生成，开机日志才报得出期望版本。"""
        files = gen.render(REPO, P4_BOARD, P4_PRODUCT)
        defaults = files["xiaotai_hosted.defaults"].decode("ascii").splitlines()
        for line in ("CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6=y", "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y",
                     "CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y", "CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ=40000",
                     "CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE=y"):
            self.assertIn(line, defaults)
        header = files["xiaotai_product_config.h"].decode("ascii")
        for name, value in (("PROTOCOL_VERSION", "3.0.7"), ("APP_PROJECT", "eh_cp_wifi_sta"),
                            ("PROVISIONING", "manual")):
            self.assertRegex(header, rf'#define XIAOTAI_COPROCESSOR_{name} +"{re.escape(value)}"')

    def test_p4_needs_and_components(self):
        files = gen.render(REPO, P4_BOARD, P4_PRODUCT)
        header = files[gen.HEADER_NAME].decode("utf-8")
        cmake = files[gen.CMAKE_NAME].decode("utf-8")
        # AUDIO_IN AUDIO_OUT DISPLAY TOUCH KEY CAMERA NETWORK, as the P4 basic build always required.
        self.assertRegex(header, r"#define XIAOTAI_PRODUCT_NEEDS_MASK +0x0000033Du\n")
        self.assertRegex(header, r'#define XIAOTAI_PRODUCT_TIER_NAME +"T3"\n')
        self.assertIn('set(XIAOTAI_BOARD_DIR "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5")', cmake)
        for name in ("xiaotai_hal_hosted", "xiaotai_hal_camera", "xiaotai_discovery", "xiaotai_signaling",
                     "xiaotai_status_panel"):
            self.assertIn(f"    {name}\n", cmake)
        # The single version source and the board revision the device profile carries.
        version = (REPO / "VERSION").read_text(encoding="utf-8").strip()
        self.assertRegex(header, rf'#define XIAOTAI_FIRMWARE_VERSION +"{re.escape(version)}"\n')
        self.assertRegex(header, r'#define XIAOTAI_BOARD_REVISION +"rev3"\n')
        self.assertIn(f'set(XIAOTAI_FIRMWARE_VERSION "{version}")', cmake)

    def test_s31_title_and_non_ascii_model(self):
        """S31 的型号带中文：头文件里写成 UTF-8 八进制转义，仍是纯 ASCII；短板名取厂商加芯片。"""
        files = gen.render(REPO, REPO / "boards/espressif/esp-mosaico-v3/board.json",
                           REPO / "products/companion/product.json")
        header = files[gen.HEADER_NAME].decode("ascii")
        self.assertIn('"\\344\\271\\220\\351\\221\\253 ESP-Mosaico"', header)
        self.assertIn('#define XIAOTAI_BOARD_TITLE            "Espressif S31"', header)
        self.assertIn("XIAOTAI_PRODUCT_NEEDS_MASK     0x0000023Du", header)
        code = files["xiaotai_board_gen.c"].decode()
        self.assertLess(code.index("const xiaotai_chip_query_t xiaotai_output_query = xiaotai_chip_query;"),
                        code.index("xiaotai_board_hook_init(s_i2c)"))
        cmake = files[gen.CMAKE_NAME].decode("ascii")
        self.assertNotIn("xiaotai_hal_camera", cmake)
        self.assertNotIn("xiaotai_hal_hosted", cmake)

    def test_main_requires_only_generated_components(self):
        """共享工程的 main 只要清单选中的组件；要了板子给不起的层（S31 没有摄像头）就拦下。"""
        for board in (P4_BOARD, REPO / "boards/espressif/esp-mosaico-v3/board.json"):
            self.assertEqual(gen.main_component_drift(REPO, board), [])
        # The shared main names its requirements in variables, which the scan above cannot see.
        shared = (REPO / "firmware/esp-idf/app/main/CMakeLists.txt").read_text(encoding="utf-8")
        required = set(re.findall(r"\bxiaotai_\w+", re.search(r"set\(deps ([^)]*)\)", shared).group(1)))
        self.assertIn("xiaotai_esp_app", required)
        cmake = gen.render(REPO, P4_BOARD, P4_PRODUCT)[gen.CMAKE_NAME].decode("ascii")
        selected = set(re.search(r"set\(XIAOTAI_COMPONENTS\n([^)]*)\)", cmake).group(1).split())
        self.assertLessEqual(required, selected)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data = gen.read_json(MOSAICO_BOARD)
            board = root / MOSAICO_BOARD.relative_to(REPO)
            board.parent.mkdir(parents=True)
            board.write_text(json.dumps(data), encoding="utf-8")
            main = root / data["project_dir"] / "main"
            main.mkdir(parents=True)
            (main / "CMakeLists.txt").write_text(
                'idf_component_register(SRCS "main.c"\n'
                '    PRIV_REQUIRES xiaotai_hal xiaotai_hal_camera xiaotai_rtc_tirtc xiaotai_status_panel)\n',
                encoding="utf-8")
            drift = gen.main_component_drift(root, board)
            self.assertEqual(len(drift), 1)
            self.assertIn("xiaotai_hal_camera", drift[0])

    def test_main_component_drift_handles_comments_quotes_and_nested_parens(self):
        """idf_component_register 扫描须跳过注释与引号并做括号平衡，不被内嵌 ) 提前截断。"""
        cases = (
            ("comment_paren",
             'idf_component_register(\n'
             '    SRCS "main.c"\n'
             '    # camera support (optional)\n'
             '    PRIV_REQUIRES xiaotai_hal xiaotai_hal_camera\n'
             ')\n',
             True),
            ("quoted_paren_and_hash",
             'idf_component_register(\n'
             '    SRCS "main(1).c" "note#\\")still_string.c"\n'
             '    PRIV_REQUIRES "xiaotai_hal_camera"\n'
             ')\n',
             True),
            ("nested_cmake_parens",
             'idf_component_register(\n'
             '    SRCS "main.c"\n'
             '    PRIV_REQUIRES (xiaotai_hal) $<$<BOOL:(1)>:xiaotai_hal_camera>\n'
             ')\n',
             True),
            ("commented_out_component_ignored",
             '# idf_component_register(PRIV_REQUIRES xiaotai_hal_camera)\n'
             'idf_component_register(\n'
             '    SRCS "main.c"\n'
             '    # xiaotai_hal_camera (disabled)\n'
             '    PRIV_REQUIRES xiaotai_hal\n'
             ')\n',
             False),
        )
        data = gen.read_json(MOSAICO_BOARD)
        for label, cmake_text, expect_drift in cases:
            with self.subTest(label=label), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                board = root / MOSAICO_BOARD.relative_to(REPO)
                board.parent.mkdir(parents=True)
                board.write_text(json.dumps(data), encoding="utf-8")
                main = root / data["project_dir"] / "main"
                main.mkdir(parents=True)
                (main / "CMakeLists.txt").write_text(cmake_text, encoding="utf-8")
                drift = gen.main_component_drift(root, board)
                if expect_drift:
                    self.assertEqual(len(drift), 1, drift)
                    self.assertIn("xiaotai_hal_camera", drift[0])
                else:
                    self.assertEqual(drift, [])

    def test_aec_boards_declare_esp_sr_dependency(self):
        """所有 3.0 ESP-IDF 板级清单：声明 aec 能力的工程必须声明 espressif/esp-sr 依赖，未声明的不得多余引入。"""
        seen = set()
        board_paths = []
        for b, _, _ in gen.TARGETS:
            p = (REPO / b).resolve()
            if p not in seen:
                seen.add(p)
                board_paths.append(p)
        for p in sorted(REPO.glob("boards/**/board.json")):
            rp = p.resolve()
            if rp not in seen:
                seen.add(rp)
                board_paths.append(rp)

        checked = 0
        for board_path in board_paths:
            board = gen.read_json(board_path)
            if board.get("schema_version") != 2 or board.get("platform") != "esp-idf":
                continue
            checked += 1
            if board["project_dir"] == "firmware/esp-idf/app":
                manifest = build.IDF / build.PROFILES[board["target"]] / "main/idf_component.yml"
                if board["target"] == "esp32s31" and board_path.with_name("sdkconfig.single-slot.defaults").is_file():
                    manifest = board_path.with_name("idf_component.yml")
            else:
                manifest = REPO / board["project_dir"] / "main" / "idf_component.yml"
            self.assertTrue(manifest.is_file(), f"{board['id']}: 缺少 {manifest.relative_to(REPO)}")
            lines = [line.split("#", 1)[0] for line in manifest.read_text(encoding="utf-8").splitlines()]
            in_deps = False
            has_esp_sr = False
            for line in lines:
                stripped = line.strip()
                if not stripped:
                    continue
                if not line[0].isspace():
                    in_deps = stripped == "dependencies:"
                    continue
                if in_deps and stripped.startswith("espressif/esp-sr:"):
                    has_esp_sr = True
                    break
            wants_aec = "aec" in board.get("capabilities", [])
            with self.subTest(board=board["id"]):
                if wants_aec:
                    self.assertTrue(
                        has_esp_sr,
                        f"{board['id']} ({board_path.relative_to(REPO)}) 声明了 aec 能力，"
                        f"但 {manifest.relative_to(REPO)} 缺少 espressif/esp-sr 依赖",
                    )
                else:
                    self.assertFalse(
                        has_esp_sr,
                        f"{board['id']} ({board_path.relative_to(REPO)}) 未声明 aec 能力，"
                        f"但 {manifest.relative_to(REPO)} 多余引入了 espressif/esp-sr 依赖",
                    )
        self.assertGreaterEqual(checked, 4)

    def test_titles(self):
        self.assertEqual(gen.board_title({"platform": "esp-idf", "vendor": "Waveshare", "target": "esp32p4",
                                          "model": "x"}), "Waveshare P4")
        self.assertEqual(gen.board_title({"platform": "host", "vendor": "XiaoTai", "target": "win32",
                                          "model": "Windows virtual desk"}), "Windows virtual desk")
        with self.assertRaises(gen.ConfigError):
            gen.board_title({"platform": "host", "vendor": "X", "target": "linux", "model": "x" * 24})
        with self.assertRaises(gen.ConfigError):
            gen.c_string("line\nbreak")
        self.assertEqual(gen.c_string('a"b\\c'), '"a\\042b\\134c"')

    def test_esp_idf_profiles_declare_sntp_max_servers_at_least_two(self):
        """每份 3.0 ESP-IDF 芯片配置的 sdkconfig.defaults 均需声明 CONFIG_LWIP_SNTP_MAX_SERVERS>=2，
        与 live_start 传入 2 个 NTP 服务器匹配，避免 port/esp-idf/clock.c 拒绝启动 SNTP。"""
        profiles = {path.parent.name for path in (build.IDF / "common/chips").glob("*/sdkconfig.defaults")}
        self.assertEqual(set(build.PROFILES), profiles)
        for target, profile in sorted(build.PROFILES.items()):
            defaults = build.IDF / profile / "sdkconfig.defaults"
            with self.subTest(target=target, profile=profile):
                self.assertTrue(defaults.is_file(), f"缺少 {defaults}")
                text = defaults.read_text(encoding="utf-8")
                matches = re.findall(r"(?m)^CONFIG_LWIP_SNTP_MAX_SERVERS=(\d+)\s*$", text)
                self.assertEqual(
                    len(matches), 1,
                    f"{defaults.relative_to(REPO)} 须明确声明一次 CONFIG_LWIP_SNTP_MAX_SERVERS>=2",
                )
                self.assertGreaterEqual(
                    int(matches[0]), 2,
                    f"{defaults.relative_to(REPO)} 的 CONFIG_LWIP_SNTP_MAX_SERVERS={matches[0]} 小于 2",
                )

    def test_szpi_s3_display_and_system_keys(self):
        board = SZPI_BOARD
        header = gen.render(REPO, board, P4_PRODUCT)[gen.HEADER_NAME].decode()
        for field, value in (
            ("DISPLAY_COUNT", "1"), ("FULL_UI_CAPABLE", "1"),
            ("KEY_COUNT", "2"),
            ("KEY_0_NAME", "XIAOTAI_KEY_NAME_BOOT"),
            ("KEY_0_LOGICAL", "XIAOTAI_KEY_NAME_MAIN"),
            ("KEY_1_NAME", "XIAOTAI_KEY_NAME_RESET"),
            ("KEY_1_LOGICAL", "XIAOTAI_KEY_NAME_NONE"),
        ):
            self.assertRegex(header, rf"XIAOTAI_BOARD_{field}\s+{value}\b")

    def test_szpi_s3_sdkconfig_tightens_camera_and_wifi_dma_buffers(self):
        """实战派 S3 须保持关闭 CAMERA_PSRAM_DMA、将相机 DMA 单块上限收紧到 8192 字节，
        并收紧 PSRAM 模式下 Wi-Fi 静态 RX/TX DMA 缓冲与 RX BA 窗口，避免通话开相机 DMA 分配失败。"""
        defaults = REPO / "firmware/esp-idf/common/chips/esp32s3/sdkconfig.defaults"
        text = defaults.read_text(encoding="utf-8")
        expected_lines = (
            "CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y",
            "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6",
            "CONFIG_ESP_WIFI_RX_BA_WIN=6",
            "CONFIG_ESP_WIFI_STATIC_TX_BUFFER=y",
            "CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM=6",
            "# CONFIG_CAMERA_PSRAM_DMA is not set",
            "CONFIG_CAMERA_DMA_BUFFER_SIZE_MAX=8192",
        )
        for line in expected_lines:
            with self.subTest(line=line):
                self.assertRegex(
                    text,
                    rf"(?m)^{re.escape(line)}\s*$",
                    f"{defaults.relative_to(REPO)} 缺少预期配置：{line}",
                )

    def test_output_is_the_same_on_every_system(self):
        """Windows 和 Linux 字节相同：只用 LF，不写本机路径，路径写法不影响结果。"""
        first = gen.render(REPO, P4_BOARD, P4_PRODUCT)
        odd = REPO / "boards" / ".." / "boards" / "waveshare" / "esp32-p4-wifi6-touch-lcd-3-5" / "board.json"
        self.assertEqual(first, gen.render(REPO, odd, P4_PRODUCT))
        for content in first.values():
            self.assertNotIn(b"\r", content)
            self.assertNotIn(str(REPO).encode("utf-8"), content)
            self.assertNotIn(REPO.as_posix().encode("utf-8"), content)
            self.assertNotIn(b"\\\\", content)
            content.decode("ascii")


class Negatives(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="xiaotai-gen-")
        self.root = Path(self.tmp.name).resolve()
        for relative in ("product/interaction/profiles.json", "port/include/xiaotai/needs.h", "VERSION"):
            target = self.root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(REPO / relative, target)
        (self.root / "sample").mkdir()
        self.board = self.root / "manifest/test-host-v3/board.json"
        self.product = self.root / "manifest/test-desk/product.json"
        self.out = self.root / "sample/generated"
        self.write(HOST_BOARD, HOST_PRODUCT)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, board, product):
        for path, data in ((self.board, board), (self.product, product)):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(data), encoding="utf-8")

    def rejected(self, board=None, product=None):
        self.write(board or HOST_BOARD, product or HOST_PRODUCT)
        with self.assertRaises(gen.ConfigError) as caught:
            gen.run(self.root, self.board, self.product, self.out, check=False)
        self.assertFalse(self.out.exists(), "被拦下时不能留下生成文件")
        return str(caught.exception)

    def changed(self, base, **fields):
        data = copy.deepcopy(base)
        data.update(fields)
        return data

    def test_ring_timeout_must_fit_millisecond_timer(self):
        product = self.changed(HOST_PRODUCT, arbitration={"ring_timeout_s": 4294968})
        self.assertIn("ring_timeout_s", self.rejected(product=product))

    def test_positive_generate_then_check(self):
        self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=False), [])
        self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=True), [])
        header = (self.out / gen.HEADER_NAME).read_text(encoding="utf-8")
        # 按键是 optional：不进需求位；产品要的音频、屏、触摸都在。
        self.assertIn("XIAOTAI_PRODUCT_NEEDS_MASK     0x0000001Du", header)
        self.assertIn("XIAOTAI_PRODUCT_RING_TIMEOUT_S 20", header)
        cmake = (self.out / gen.CMAKE_NAME).read_text(encoding="utf-8")
        self.assertNotIn("xiaotai_hal\n", cmake)

    def test_variant_display_drives_validation_and_generated_flags(self):
        board = copy.deepcopy(HOST_BOARD)
        display = board["peripherals"]["display"]
        display["full_ui_capable"] = True
        board["variants"] = [
            {"name": "standard", "default": False},
            {"name": "small", "default": True, "peripherals": {
                "display": dict(display, count=2, full_ui_capable=False)}},
        ]
        ui = dict(HOST_PRODUCT["interaction"], display_content="full")
        product = dict(HOST_PRODUCT, interaction=ui)
        self.assertIn("full_ui_capable", self.rejected(board, product))
        args = ["--root", str(self.root), "--board", str(self.board),
                "--product", str(self.product), "--out", str(self.out)]
        self.assertEqual(quiet_main(args + ["--variant", "standard"])[0], 0)
        header = (self.out / gen.HEADER_NAME).read_text()
        self.assertRegex(header, r"XIAOTAI_BOARD_DISPLAY_COUNT\s+1\b")
        self.assertRegex(header, r"XIAOTAI_BOARD_FULL_UI_CAPABLE\s+1\b")
        self.assertIn("full_ui_capable", quiet_main(args + ["--variant", "small"])[1])
        self.assertIn("unknown variant", quiet_main(args + ["--variant", "missing"])[1])
        ui["display_content"] = "eyes"
        self.write(board, product)
        header = gen.render(self.root, self.board, self.product)[gen.HEADER_NAME].decode()
        self.assertRegex(header, r"XIAOTAI_BOARD_DISPLAY_COUNT\s+2\b")
        self.assertRegex(header, r"XIAOTAI_BOARD_FULL_UI_CAPABLE\s+0\b")

    def test_unwired_variant_cannot_invent_touch_without_capability(self):
        board = copy.deepcopy(HOST_BOARD)
        board["capabilities"].remove("touch")
        board["peripherals"]["touch"] = {"presence": "absent"}
        board["variants"].append({"name": "extra", "default": False,
                                  "peripherals": {"touch": {"presence": "required"}}})
        self.assertIn("extra", self.rejected(board))

    def test_headless_profile_cannot_restore_pruned_panel_through_layout(self):
        product = dict(HOST_PRODUCT, interaction={"profile": "headless-key", "layout": "large"})
        self.write(HOST_BOARD, product)
        files = gen.render(self.root, self.board, self.product)
        self.assertNotRegex(files[gen.HEADER_NAME].decode(), "XIAOTAI_NEED_(DISPLAY|TOUCH)")
        self.assertIn(b"XIAOTAI_LAYOUT_NONE,", files[gen.POLICY_NAME])

    def test_unwired_pruned_inputs_require_voice_and_drop_touch_need(self):
        board = dict(HOST_BOARD, keys=[])
        product = dict(HOST_PRODUCT, interaction={"profile": "display-key", "layout": "compact"})
        self.write(board, product)
        header = gen.render(self.root, self.board, self.product)[gen.HEADER_NAME].decode()
        self.assertRegex(header, r"XIAOTAI_PRODUCT_VOICE_CONTROL\s+1\b")
        self.assertNotIn("XIAOTAI_NEED_TOUCH", header)
        product["interaction"]["voice_control"] = False
        self.assertIn("voice_control", self.rejected(board, product))

    def test_absent_variant_inputs_do_not_leak_into_config(self):
        board = copy.deepcopy(HOST_BOARD)
        board["variants"][0]["peripherals"] = {
            name: {"presence": "absent"} for name in ("buttons", "touch", "display")
        }
        board["keys"] = [{"name": "main", "role": "user", "software_readable": True}]
        self.assertIn("keys", self.rejected(board=board))
        del board["keys"]
        self.write(board, HOST_PRODUCT)
        header = gen.render(self.root, self.board, self.product)[gen.HEADER_NAME].decode()
        self.assertRegex(header, r"XIAOTAI_BOARD_DISPLAY_COUNT\s+0\b")
        self.assertRegex(header, r'XIAOTAI_PRODUCT_INTERACTION\s+"headless-key"')
        self.assertNotRegex(header, "XIAOTAI_NEED_(KEY|DISPLAY|TOUCH)")

    def test_version_and_build_number(self):
        for text, build in (("3.0.0-dev", 0), ("3.0.0-rc.2", 2), ("3.0.0", 1000), ("12.34.5-rc.100", 100)):
            (self.root / "VERSION").write_text(text + "\n", encoding="utf-8", newline="\n")
            self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=False), [])
            header = (self.out / gen.HEADER_NAME).read_text(encoding="utf-8")
            cmake = (self.out / gen.CMAKE_NAME).read_text(encoding="utf-8")
            self.assertIn(f'#define XIAOTAI_FIRMWARE_VERSION       "{text}"', header)
            self.assertIn(f"#define XIAOTAI_FIRMWARE_BUILD         {build}u", header)
            self.assertIn(f'set(XIAOTAI_FIRMWARE_VERSION "{text}")', cmake)
            self.assertIn(f"set(XIAOTAI_FIRMWARE_BUILD {build})", cmake)

    def test_bad_version_is_blocked(self):
        import shutil
        for text in ("3.0\n", "3.0.0-beta\n", "3.0.0-rc.0\n", "03.0.0\n", "3.0.0", "3.0.0\r\n",
                     " 3.0.0\n", "3.0.0-dev\n\n", "1.2.3-rc.1000\n", ""):
            shutil.rmtree(self.out, ignore_errors=True)
            (self.root / "VERSION").write_bytes(text.encode("utf-8"))
            self.assertIn("VERSION", self.rejected(), text)
        (self.root / "VERSION").unlink()
        self.assertIn("读不到", self.rejected())

    def test_host_board_revision(self):
        self.write(self.changed(HOST_BOARD, revision="v3"), HOST_PRODUCT)
        self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=False), [])
        header = (self.out / gen.HEADER_NAME).read_text(encoding="utf-8")
        self.assertIn('#define XIAOTAI_BOARD_REVISION         "v3"', header)
        import shutil
        for bad in (3, "", "v 3", "x" * 16):
            shutil.rmtree(self.out, ignore_errors=True)
            self.assertIn("revision", self.rejected(self.changed(HOST_BOARD, revision=bad)), bad)

    def test_capability_mismatch_is_blocked(self):
        message = self.rejected(product=self.changed(HOST_PRODUCT, required_features=["ai_talk", "live_view"]))
        self.assertIn("P4 功能 live_view 需要板子具备：camera", message)

    def test_product_cannot_pin_hardware(self):
        for fields in ({"board": "other-board"}, {"tier": "T2"}):
            message = self.rejected(product=self.changed(HOST_PRODUCT, **fields))
            self.assertIn("P2", message)

    def test_t1_filters_lua_and_video(self):
        self.write(HOST_BOARD, self.changed(HOST_PRODUCT, plugins=["lua"], optional_features=["video_call"]))
        _, effective = gen.validate(self.root, self.board, self.product)
        self.assertEqual(effective["plugins"], [])
        self.assertEqual(effective["features"], ["ai_talk"])

    def test_capability_without_peripheral_is_blocked(self):
        board = copy.deepcopy(HOST_BOARD)
        del board["peripherals"]["touch"]
        self.assertIn("capability touch requires peripherals: touch", self.rejected(board=board))

    def test_unknown_host_target_is_blocked(self):
        self.assertIn("target", self.rejected(board=self.changed(HOST_BOARD, target="macos")))

    def test_voice_control_without_audio_is_blocked(self):
        board = self.changed(HOST_BOARD, capabilities=["buttons", "display", "touch"])
        for name in ("microphone", "speaker"):
            del board["peripherals"][name]
        product = self.changed(HOST_PRODUCT, required_features=[])
        self.assertIn("P5 启用 voice_control 需要板子具备 audio", self.rejected(board=board, product=product))

    def test_bad_json_is_blocked(self):
        self.write(HOST_BOARD, HOST_PRODUCT)
        self.product.write_text("{\"id\": ", encoding="utf-8")
        with self.assertRaises(gen.ConfigError) as caught:
            gen.run(self.root, self.board, self.product, self.out, check=False)
        self.assertIn("不是合法 JSON", str(caught.exception))

    def test_check_catches_hand_edit_and_missing_file(self):
        gen.run(self.root, self.board, self.product, self.out, check=False)
        header = self.out / gen.HEADER_NAME
        header.write_bytes(header.read_bytes().replace(b"0x0000001Du", b"0x0000003Du"))
        (self.out / gen.CMAKE_NAME).unlink()
        drift = gen.run(self.root, self.board, self.product, self.out, check=True)
        self.assertEqual(len(drift), 2, drift)
        self.assertIn("手改过", drift[0])
        self.assertIn("缺文件", drift[1])
        code, out = quiet_main(["--root", str(self.root), "--board", str(self.board),
                                "--product", str(self.product), "--out", str(self.out), "--check"])
        self.assertEqual(code, 1)
        self.assertIn("FAIL", out)

    def test_check_catches_manifest_change_without_regenerate(self):
        gen.run(self.root, self.board, self.product, self.out, check=False)
        self.write(HOST_BOARD, self.changed(HOST_PRODUCT, arbitration={"policy": "phone", "ring_timeout_s": 45}))
        drift = gen.run(self.root, self.board, self.product, self.out, check=True)
        self.assertEqual([item.split(":")[0].rsplit("/", 1)[-1] for item in drift],
                         [gen.HEADER_NAME, gen.CMAKE_NAME])

    def test_crlf_checkout_counts_as_drift(self):
        """生成文件按字节比：被检出成 CRLF 也算不一致（.gitattributes 把它们钉成 LF）。"""
        gen.run(self.root, self.board, self.product, self.out, check=False)
        cmake = self.out / gen.CMAKE_NAME
        cmake.write_bytes(cmake.read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(len(gen.run(self.root, self.board, self.product, self.out, check=True)), 1)

    def test_main_component_mismatch_writes_nothing(self):
        """main 要了板子给不起的组件：命令报失败，也不能新建或改写生成文件。"""
        main = self.root / "sample/main/CMakeLists.txt"
        main.parent.mkdir()
        good = 'idf_component_register(SRCS "main.c")\n'
        bad = 'idf_component_register(SRCS "main.c" PRIV_REQUIRES xiaotai_hal_camera)\n'
        argv = ["--root", str(self.root), "--board", str(self.board), "--product", str(self.product), "--out", str(self.out)]
        main.write_text(bad, encoding="utf-8")
        code, out = quiet_main(argv)
        self.assertEqual(code, 1)
        self.assertIn("xiaotai_hal_camera", out)
        self.assertFalse(self.out.exists(), "报了失败还新建了生成文件")
        main.write_text(good, encoding="utf-8")
        self.assertEqual(quiet_main(argv)[0], 0)
        before = {p.name: p.read_bytes() for p in self.out.iterdir()}
        main.write_text(bad, encoding="utf-8")
        self.write(HOST_BOARD, self.changed(HOST_PRODUCT, arbitration={"policy": "phone", "ring_timeout_s": 45}))
        self.assertEqual(quiet_main(argv)[0], 1)
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()}, before, "报了失败还改写了生成文件")
        code, out = quiet_main([*argv, "--check"])  # 只比对时照旧把不一致的都列出来。
        self.assertEqual(code, 1)
        self.assertIn("xiaotai_hal_camera", out)
        self.assertIn("内容和清单生成的不一致", out)


RTOS_BOARD = dict(copy.deepcopy(HOST_BOARD), id="test-rtos-v3", vendor="Acme", model="Acme dev board",
                  platform="rtos", target="acme-m33", capabilities=["audio", "buttons", "display", "touch", "wifi"])
RTOS_PRODUCT = dict(copy.deepcopy(HOST_PRODUCT), id="test-rtos-desk")


class Platforms(unittest.TestCase):
    """通用平台：esp-idf（登记表里的板）、linux/win32（主机虚拟板）、rtos（接入期新芯片板）；以及反例。"""

    write = Negatives.write
    changed = Negatives.changed
    tearDown = Negatives.tearDown

    def setUp(self):
        Negatives.setUp(self)
        self.board = self.root / "manifest/test-rtos-v3/board.json"
        self.product = self.root / "manifest/test-rtos-desk/product.json"
        self.write(RTOS_BOARD, RTOS_PRODUCT)

    def rejected(self, board=None, product=None):
        return Negatives.rejected(self, board or RTOS_BOARD, product or RTOS_PRODUCT)

    def test_positive_generate_then_check(self):
        self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=False), [])
        self.assertEqual(gen.run(self.root, self.board, self.product, self.out, check=True), [])
        header = (self.out / gen.HEADER_NAME).read_text(encoding="utf-8")
        cmake = (self.out / gen.CMAKE_NAME).read_text(encoding="utf-8")
        self.assertIn('#define XIAOTAI_BOARD_PLATFORM         "rtos"', header)
        self.assertIn('#define XIAOTAI_BOARD_TARGET           "acme-m33"', header)
        self.assertIn('#define XIAOTAI_BOARD_TITLE            "Acme ACME-M33"', header)
        # 设备板：hal、身份、事件日志、AT 都编进来；有 wifi 就要联网（需求位含 NETWORK）。
        for name in ("xiaotai_hal", "xiaotai_identity", "xiaotai_eventlog", "xiaotai_at", "xiaotai_net",
                     "xiaotai_protocol"):
            self.assertIn(f"    {name}\n", cmake)
        self.assertNotIn("xiaotai_hal_hosted", cmake)
        self.assertNotIn("XIAOTAI_PRODUCT_NEEDS_MASK     0x0000001Du", header)

    def test_linux_host_board_is_a_host(self):
        board = self.root / "manifest/test-host-v3/board.json"
        product = self.root / "manifest/test-desk/product.json"
        self.write_to(board, HOST_BOARD)
        self.write_to(product, HOST_PRODUCT)
        files = gen.render(self.root, board, product)
        self.assertIn(b'"host"', files[gen.HEADER_NAME])
        self.assertNotIn(b"    xiaotai_hal\n", files[gen.CMAKE_NAME])

    def write_to(self, path, data):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data), encoding="utf-8")

    def test_registered_chip_must_use_its_platform(self):
        for target, owner in (("esp32p4", "esp-idf"), ("esp32s31", "esp-idf"), ("bk7258", "beken")):
            message = self.rejected(board=self.changed(RTOS_BOARD, target=target))
            self.assertIn(f"已属登记平台 {owner}", message)

    def test_host_target_on_rtos_is_blocked(self):
        for target in ("linux", "win32"):
            self.assertIn("platform 写 host", self.rejected(board=self.changed(RTOS_BOARD, target=target)))

    def test_rtos_target_must_be_a_chip_id(self):
        for target in ("Acme_M33", "acme m33", "", 7):
            self.assertIn("小写字母", self.rejected(board=self.changed(RTOS_BOARD, target=target)))

    def test_unknown_platform_is_blocked(self):
        for platform in ("zephyr", "linux-unregistered", "freertos", None, ["esp-idf"], {"name": "linux"}):
            message = self.rejected(board=self.changed(RTOS_BOARD, platform=platform))
            self.assertIn("不认识的平台", message)
            self.assertIn("rtos", message)

    def test_rtos_board_cannot_claim_a_linux_target(self):
        self.assertEqual(gen.registered_platform("rv1106"), "linux")
        self.assertIn("linux", self.rejected(board=self.changed(RTOS_BOARD, target="rv1106")))
        self.assertIn("板清单", self.rejected(board=self.changed(RTOS_BOARD, platform="linux")))

    def test_rtos_board_fields_are_checked(self):
        board = copy.deepcopy(RTOS_BOARD)
        del board["variants"]
        self.assertIn("接入期新芯片板缺字段 ['variants']", self.rejected(board=board))
        self.assertIn("schema_version 2", self.rejected(board=self.changed(RTOS_BOARD, schema_version=1)))
        self.assertIn("project_dir", self.rejected(board=self.changed(RTOS_BOARD, project_dir="nowhere")))
        self.assertIn("project_dir", self.rejected(board=self.changed(RTOS_BOARD, project_dir="../outside")))

    def test_capability_without_peripheral_is_blocked(self):
        board = copy.deepcopy(RTOS_BOARD)
        del board["peripherals"]["touch"]
        self.assertIn("capability touch requires peripherals: touch", self.rejected(board=board))

    def test_registry_never_takes_host_or_rtos_boards(self):
        """注册表只纳入实板平台。host/linux 虚拟板和 rtos 接入期板仍须隔离。"""
        self.assertEqual(set(gen.board_registry.PLATFORM_TARGETS), {"esp-idf", "beken", "linux", "byle"})
        self.assertEqual(gen.registered_platform("br28"), "byle")
        self.assertEqual(gen.board_registry.PLATFORM_TARGETS["linux"], {"rv1106"})
        self.assertIsNone(gen.registered_platform("linux"))
        for platform in ("host", "rtos"):
            self.assertNotIn(platform, gen.board_registry.PLATFORM_TARGETS)
        self.assertEqual(gen.registered_platform("esp32p4"), "esp-idf")
        self.assertIsNone(gen.registered_platform("acme-m33"))


class P4DsiTouchAdcAndKeysTests(unittest.TestCase):
    """#160 W3: MIPI-DSI/ST7701, GT911, ES7210 TDM4, multi-key, C6 Hosted polarity,
    P4 chip revision/32MB flash/partitions, PR #328 P2 checks, and PR #336 board_codegen->HAL E2E."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="xiaotai-p4-w3-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name).resolve()
        self.board = {
            "schema_version": 2,
            "id": "fixture-p4-dsi-43c",
            "vendor": "Waveshare",
            "model": "ESP32-P4-WIFI6-Touch-LCD-4.3",
            "revision": "V1.0",
            "platform": "esp-idf",
            "target": "esp32p4",
            "sdk": {"name": "ESP-IDF", "version": "6.1.1"},
            "project_dir": "firmware/esp-idf/app",
            "capabilities": ["aec", "audio", "buttons", "camera-h264", "display", "touch", "wifi-hosted"],
            "resources": {"flash_bytes": 32 << 20, "psram_bytes": 32 << 20},
            "tier": "T3",
            "status": "bring-up",
            "peripherals": {
                "display": {
                    "presence": "required", "kind": "color-lcd", "part": "ST7701",
                    "width": 800, "height": 480, "color_bits": 16, "count": 1, "full_ui_capable": True,
                },
                "touch": {"presence": "required", "part": "GT911"},
                "camera": {"presence": "required", "part": "OV5647", "codec": "h264", "width": 1280, "height": 960},
                "microphone": {"presence": "required", "part": "ES7210", "sample_rate_hz": 16000, "channels": 4},
                "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
                "buttons": {"presence": "required", "count": 2},
            },
            "keys": [
                {"name": "boot", "role": "system", "software_readable": True, "as": "main"},
                {"name": "reset", "role": "system", "software_readable": False},
                {"name": "aux1", "role": "user", "software_readable": True},
            ],
            "wiring": {
                "p4": {"revision_min": 100, "cpu_mhz": 360, "partition_layout": "factory-dual-ota"},
                "buses": {
                    "i2c": {"port": 1, "sda_pin": 7, "scl_pin": 8, "hz": 400000, "pullup": True},
                    "i2s": {
                        "i2s_port": 1, "mclk_pin": 13, "bclk_pin": 12, "ws_pin": 10,
                        "din_pin": 11, "dout_pin": 9, "mclk_multiple": 256,
                        "dma_descriptors": 6, "dma_frames": 240,
                    },
                    "sdio": {
                        "clk_pin": 18, "cmd_pin": 19, "data_pins": [14, 15, 16, 17],
                        "reset_pin": 54, "reset_active_level": "high", "slave_version": "3.0.7",
                    },
                    "dsi": {"lanes": 2, "lane_mbps": 500, "ldo_channel": 3, "ldo_mv": 2500},
                },
                "devices": {
                    "display": {
                        "driver": "st7701", "pixel_clock_hz": 30000000, "format": "rgb565",
                        "buffers": 2, "hbp": 42, "hsync": 12, "hfp": 42,
                        "vbp": 2, "vsync": 8, "vfp": 60, "rotation": 90,
                        "reset_pin": 27, "backlight_pin": 26, "backlight_hz": 5000,
                        "backlight_active_low": True,
                    },
                    "touch": {"driver": "gt911", "address": 0x5D, "alternate_address": 0x14, "polling": True},
                    "audio": {"driver": "es8311", "i2c_hz": 100000, "amp_pin": 53, "amp_enable_ms": 120,
                              "mic_gain_db": 30, "address": 0x18},
                    "adc": {
                        "driver": "es7210", "addresses": [0x40, 0x41, 0x42, 0x43],
                        "tdm_slots": 4, "mic_slot": 2, "reference_slot": 1,
                    },
                    "network": {"driver": "hosted", "link_timeout_ms": 10000},
                    "buttons": [
                        {"driver": "button_gpio", "pin": 21, "active_low": True, "pullup": True},
                        {"driver": "button_gpio", "pin": 23, "active_low": True, "pullup": True},
                    ],
                    "camera": {
                        "driver": "csi", "sccb_hz": 100000, "sensor_address": 54,
                        "sensor_id_reg": 12298, "sensor_id": 22087, "fps": 45,
                        "rotation": 3, "buffers": 3, "setup": [[14848, 32, 32], [15360, 4, 4], [15361, 128, 128]],
                    },
                },
            },
            "variants": [{"name": "default", "default": True}],
            "migration": {"stage": "board-adapter"},
        }

    def manifest(self, board=None, name="board.json"):
        path = self.work / name
        path.write_text(json.dumps(board if board is not None else self.board), encoding="utf-8")
        return path

    def test_p4_dsi_st7701_gt911_es7210_multikey_codegen_and_staging(self):
        path = self.manifest()
        if find_spec("jsonschema") is not None:
            self.assertEqual(dispatcher.contract_errors(REPO, path), [])
        out = self.work / "staged"
        target, project = stage(path, P4_PRODUCT, out, None)
        self.assertEqual(target, "esp32p4")
        generated = project / "generated"
        code = (generated / "xiaotai_board_gen.c").read_text(encoding="ascii")
        for expected in (
            '#include "bus_idf.h"',
            '#include "xiaotai/drivers/display_st7701.h"',
            '#include "xiaotai/drivers/touch_gt911.h"',
            '#include "xiaotai/drivers/audio_es8311.h"',
            "bus_route_dsi(0u, &dsi_route)",
            ".ldo_channel = 3,",
            ".ldo_mv = 2500,",
            ".h_size = 480,",
            ".v_size = 800,",
            ".query = xiaotai_chip_query,",
            ".native_width = 480,",
            ".native_height = 800,",
            ".rotation = 90,",
            "xiaotai_display_st7701_create(&display, &s_display)",
            ".address = 93,",
            ".alternate_address = 20,",
            "xiaotai_touch_gt911_create(&touch, &s_touch)",
            ".touch = get_touch,",
            ".adc_address_count = 4,",
            ".adc_addresses = {64, 65, 66, 67},",
            ".mic_slot = 2,",
            ".reference_slot = 1,",
            ".provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,",
            '.role = "main"',
            '.role = "aux1"',
        ):
            self.assertIn(expected, code)
        self.assertNotIn(".provisioning = 0,", code)
        self.assertNotIn("xiaotai_display_st7701_report", code)
        self.assertNotIn("xiaotai_touch_gt911_report", code)
        board_smoke.compile_board(REPO, generated / "xiaotai_board_gen.c", self.work)

        hosted = (generated / "xiaotai_hosted.defaults").read_text(encoding="ascii")
        self.assertIn("CONFIG_ESP_HOSTED_HOST_RESET_GPIO=54\n", hosted)
        self.assertIn("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW is not set\n", hosted)
        self.assertIn("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y\n", hosted)

        p4_defaults = (generated / "xiaotai_p4.defaults").read_text(encoding="ascii")
        for line in (
            "CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y",
            "CONFIG_ESP32P4_REV_MIN_100=y",
            "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y",
            "# CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400 is not set",
            "CONFIG_ESPTOOLPY_FLASHSIZE_32MB=y",
            'CONFIG_ESPTOOLPY_FLASHSIZE="32MB"',
            "CONFIG_LCD_DSI_ISR_CACHE_SAFE=y",
            "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y",
        ):
            self.assertIn(line + "\n", p4_defaults)

        partitions = (project / "partitions.csv").read_text(encoding="ascii")
        self.assertIn("factory,    app,  factory,  0x10000,   0x1F0000,", partitions)
        self.assertIn("ota_0,      app,  ota_0,    0x200000,  0x730000,", partitions)
        self.assertIn("ota_1,      app,  ota_1,    0x930000,  0x730000,", partitions)
        self.assertIn("set(XIAOTAI_APP_P4_DEFAULTS ON)", (generated / gen.CMAKE_NAME).read_text(encoding="ascii"))
        self.assertIn('XIAOTAI_HOSTED_SLAVE_VERSION', (generated / gen.HEADER_NAME).read_text(encoding="ascii"))

    def test_p4_legacy_dual_ota_and_low_reset_polarity(self):
        board = copy.deepcopy(self.board)
        board["wiring"]["p4"] = {"revision_min": 301, "cpu_mhz": 400, "partition_layout": "legacy-dual-ota"}
        board["wiring"]["buses"]["sdio"]["reset_active_level"] = "low"
        out = self.work / "legacy_ota"
        _, project = stage(self.manifest(board, "legacy.json"), P4_PRODUCT, out, None)
        hosted = (project / "generated/xiaotai_hosted.defaults").read_text(encoding="ascii")
        self.assertIn("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y\n", hosted)
        self.assertIn("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set\n", hosted)
        p4_defaults = (project / "generated/xiaotai_p4.defaults").read_text(encoding="ascii")
        self.assertIn("# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set\n", p4_defaults)
        self.assertIn("CONFIG_ESP32P4_REV_MIN_301=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y\n", p4_defaults)
        partitions = (project / "partitions.csv").read_text(encoding="ascii")
        self.assertNotIn("factory,", partitions)
        self.assertIn("ota_0,      app,  ota_0,    0x10000,   0x730000,", partitions)
        self.assertIn("ota_1,      app,  ota_1,    0x740000,  0x730000,", partitions)

    def test_registered_generic_app_board_uses_shared_live_app_not_standalone_stub(self):
        board_path = REPO / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json"
        board = copy.deepcopy(self.board)
        self.assertFalse(gen.standalone(board, board_path, P4_PRODUCT, REPO))

    def test_hosted_p4_boards_emit_portal_and_serial_provisioning_mask(self):
        for rel in (
            "boards/waveshare/esp32p4-touch-lcd-43c/board.json",
            "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json",
        ):
            with self.subTest(board=rel):
                files = gen.render(REPO, REPO / rel, P4_PRODUCT)
                code = files["xiaotai_board_gen.c"].decode("ascii")
                self.assertIn("xiaotai_coprocessor_hosted_create(&network, &s_network)", code)
                self.assertIn(
                    ".provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,",
                    code,
                )
                self.assertNotIn(".provisioning = 0,", code)

    def test_pr328_p2_st7701_dimension_bounds(self):
        for w, h, rot, ok in (
            (800, 480, 90, True),
            (1280, 800, 0, True),
            (1281, 480, 0, False),
            (480, 1281, 90, False),
            (1280, 801, 0, False),
            (1024, 1024, 0, False),
            (1, 480, 0, False),
        ):
            with self.subTest(w=w, h=h, rot=rot):
                board = copy.deepcopy(self.board)
                board["peripherals"]["display"]["width"] = w
                board["peripherals"]["display"]["height"] = h
                board["wiring"]["devices"]["display"]["rotation"] = rot
                path = self.manifest(board, f"dim_{w}_{h}_{rot}.json")
                if ok:
                    gen.validate(REPO, path, P4_PRODUCT)
                else:
                    with self.assertRaises(gen.ConfigError):
                        gen.validate(REPO, path, P4_PRODUCT)

    def test_pr328_p2_same_gpio_cross_polarity_conflict(self):
        cases = (
            ("buttons_opposite_polarity", lambda b: b["wiring"]["devices"]["buttons"][1].update(pin=21, active_low=False)),
            ("backlight_vs_button", lambda b: b["wiring"]["devices"]["buttons"][1].update(pin=26, active_low=False)),
            ("sdio_reset_vs_amp", lambda b: b["wiring"]["devices"]["audio"].update(amp_pin=54, amp_active_low=True)),
            ("gt911_int_vs_reset", lambda b: b["wiring"]["devices"]["touch"].update(reset_pin=5, int_pin=5)),
            ("st7701_reset_vs_backlight", lambda b: b["wiring"]["devices"]["display"].update(reset_pin=26)),
        )
        for label, mutate in cases:
            with self.subTest(case=label):
                board = copy.deepcopy(self.board)
                mutate(board)
                with self.assertRaisesRegex(gen.ConfigError, "GPIO.*already"):
                    gen.render(REPO, self.manifest(board, f"{label}.json"), P4_PRODUCT)

    def test_pr328_p2_multikey_count_limit(self):
        # 4 wired buttons match hal/drivers/esp-idf/button_gpio.c MAX_BUTTONS=4; 5 must be rejected.
        for count, ok in ((4, True), (5, False)):
            with self.subTest(count=count):
                board = copy.deepcopy(self.board)
                names = ["main", "vol_up", "vol_down", "ptt", "call"][:count]
                pins = [35, 21, 23, 28, 4][:count]
                board["peripherals"]["buttons"]["count"] = count
                board["keys"] = [{"name": n, "role": "user", "software_readable": True} for n in names]
                board["wiring"]["devices"]["buttons"] = [
                    {"driver": "button_gpio", "pin": pin, "active_low": True, "pullup": True} for pin in pins
                ]
                path = self.manifest(board, f"keys_{count}.json")
                if ok:
                    files = gen.render(REPO, path, P4_PRODUCT)
                    code = files["xiaotai_board_gen.c"].decode("ascii")
                    for name in names:
                        self.assertIn(f'.role = "{name}"', code)
                    src = self.work / f"keys_{count}.c"
                    src.write_bytes(files["xiaotai_board_gen.c"])
                    board_smoke.compile_board(REPO, src, self.work)
                else:
                    with self.assertRaisesRegex(gen.ConfigError, "buttons"):
                        gen.render(REPO, path, P4_PRODUCT)

    def test_portable_codec_defaults_preserve_tdm_routing(self):
        wiring = self.board["wiring"]
        del wiring["devices"]["audio"]["address"]
        del wiring["buses"]["i2s"]["mclk_multiple"]
        code = gen.render(REPO, self.manifest(), P4_PRODUCT)["xiaotai_board_gen.c"].decode()
        config = code.split("const xiaotai_audio_es8311_config_t audio = {", 1)[1].split("};", 1)[0]
        for field in (".address = 24,", ".mclk_multiple = 256,", ".rate_hz = 16000,",
                      ".adc_addresses = {64, 65, 66, 67},", ".mic_slot = 2,", ".reference_slot = 1,"):
            self.assertIn(field, config)

    def test_pr328_invalid_p4_dsi_gt911_es7210_rejected(self):
        cases = (
            ("rev_lt3_400mhz", lambda b: b["wiring"]["p4"].update(revision_min=100, cpu_mhz=400)),
            ("p4_layout_16mb", lambda b: b["resources"].update(flash_bytes=16 << 20)),
            ("dsi_missing_ldo_mv", lambda b: b["wiring"]["buses"]["dsi"].pop("ldo_mv")),
            ("dsi_without_st7701", lambda b: (b["wiring"]["devices"].pop("display"), b["capabilities"].remove("display"),
                                              b["peripherals"].__setitem__("display", {"presence": "absent"}))),
            ("gt911_same_alt", lambda b: b["wiring"]["devices"]["touch"].update(alternate_address=0x5D)),
            ("gt911_irq_no_int", lambda b: b["wiring"]["devices"]["touch"].update(polling=False)),
            ("es7210_same_slot", lambda b: b["wiring"]["devices"]["adc"].update(reference_slot=2)),
            ("es7210_mix_legacy", lambda b: b["wiring"]["devices"]["audio"].update(adc_address=0x40)),
            ("codec_mclk", lambda b: b["wiring"]["buses"]["i2s"].update(mclk_multiple=384)),
            ("codec_address", lambda b: b["wiring"]["devices"]["audio"].update(address=0x1a)),
            ("codec_speed", lambda b: b["wiring"]["devices"]["audio"].update(i2c_hz=500000)),
            ("es7210_bad_addr", lambda b: b["wiring"]["devices"]["adc"].update(addresses=[0x44])),
            ("st7701_bl_hz_no_pin", lambda b: b["wiring"]["devices"]["display"].update(backlight_pin=-1)),
            ("sdio_bad_polarity", lambda b: b["wiring"]["buses"]["sdio"].update(reset_active_level="up")),
            ("sdio_bad_slave_ver", lambda b: b["wiring"]["buses"]["sdio"].update(slave_version="2.13")),
        )
        for label, mutate in cases:
            with self.subTest(case=label):
                board = copy.deepcopy(self.board)
                mutate(board)
                with self.assertRaises(gen.ConfigError):
                    gen.render(REPO, self.manifest(board, f"bad_{label}.json"), P4_PRODUCT)

    def _run_generated_board_live_display_e2e(self, board, expected_declared_expr, expected_input_count,
                                              press_index=-1, expected_pressed_bit="0U", label="case"):
        """Compile generated xiaotai_board_gen.c + real hal/src/hal.c + hal/src/live_display.c and execute."""
        product = copy.deepcopy(HOST_PRODUCT)
        product["interaction"] = {"profile": "headless-key", "layout": "none", "voice_control": True}
        prod_path = self.work / f"{label}_product.json"
        prod_path.write_text(json.dumps(product), encoding="utf-8")
        files = gen.render(REPO, self.manifest(board, f"{label}_board.json"), prod_path)
        gen_c = self.work / f"{label}_board_gen.c"
        gen_c.write_bytes(files["xiaotai_board_gen.c"])

        harness_c = self.work / f"{label}_harness.c"
        harness_c.write_text(f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/drivers/coprocessor_hosted.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

extern void xiaotai_hal_live_test_stop(void);

typedef struct {{
    xiaotai_input_t part;
    uint32_t next_bits;
}} stub_btn_t;

static stub_btn_t s_btns[8];
static size_t s_btn_count;
static xiaotai_audio_input_t s_ain;
static xiaotai_audio_output_t s_aout;
static xiaotai_network_t s_net;
static int s_i2c_dummy;

const xiaotai_board_ops_t xiaotai_beken_sdk_ops = {{0}};

/* This standalone board harness runs entirely before framework startup. */
bool xiaotai_framework_active(void) {{ return false; }}

static xiaotai_err_t btn_open(void *self) {{ (void)self; return XIAOTAI_OK; }}
static uint32_t btn_poll(void *self) {{
    stub_btn_t *b = (stub_btn_t *)self;
    uint32_t v = b->next_bits;
    b->next_bits = 0U;
    return v;
}}

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out) {{
    (void)c; *out = (xiaotai_i2c_bus_t *)&s_i2c_dummy; return XIAOTAI_OK;
}}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t addr) {{
    (void)bus; (void)addr; return XIAOTAI_OK;
}}
xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *cfg, const xiaotai_input_t **out) {{
    assert(s_btn_count < 8);
    stub_btn_t *b = &s_btns[s_btn_count++];
    memset(b, 0, sizeof(*b));
    b->part.desc.kind = XIAOTAI_INPUT_BUTTON;
    b->part.desc.role = cfg->role;
    b->part.desc.events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED;
    b->part.open = btn_open;
    b->part.poll = btn_poll;
    b->part.self = b;
    *out = &b->part;
    return XIAOTAI_OK;
}}
void xiaotai_button_gpio_report(const xiaotai_input_t *in, xiaotai_hal_write_fn_t w, void *c) {{
    (void)in; (void)w; (void)c;
}}
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *c,
                                          const xiaotai_audio_input_t **i,
                                          const xiaotai_audio_output_t **o) {{
    (void)c; *i = &s_ain; *o = &s_aout; return XIAOTAI_OK;
}}
void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *i, xiaotai_hal_write_fn_t w, void *c) {{
    (void)i; (void)w; (void)c;
}}
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *c, const xiaotai_network_t **o) {{
    (void)c; *o = &s_net; return XIAOTAI_OK;
}}
void xiaotai_network_wifi_report(const xiaotai_network_t *n, xiaotai_hal_write_fn_t w, void *c) {{
    (void)n; (void)w; (void)c;
}}
xiaotai_err_t xiaotai_coprocessor_hosted_create(const xiaotai_coprocessor_hosted_config_t *c,
                                                const xiaotai_network_t **o) {{
    (void)c; *o = &s_net; return XIAOTAI_OK;
}}
void xiaotai_coprocessor_hosted_report(const xiaotai_network_t *n, xiaotai_hal_write_fn_t w, void *c) {{
    (void)n; (void)w; (void)c;
}}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size) {{ (void)kind; return calloc(1, size ? size : 1); }}
void xiaotai_mem_free(void *ptr) {{ free(ptr); }}
bool xiaotai_mem_has_external(void) {{ return false; }}
bool xiaotai_log_enabled(uint8_t level, const char *tag) {{ (void)level; (void)tag; return false; }}
int64_t xiaotai_time_us(void) {{ return 0; }}
void xiaotai_delay_ms(uint32_t ms) {{ (void)ms; }}
xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *out) {{
    (void)cfg; (void)out; return XIAOTAI_ERR_NOT_SUPPORTED;
}}
void xiaotai_task_notify(xiaotai_task_t *task) {{ (void)task; }}
void xiaotai_task_exit(void) {{ abort(); }}
bool xiaotai_task_wait_notify(uint32_t ms) {{ (void)ms; return false; }}
xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex) {{ (void)mutex; return XIAOTAI_OK; }}
bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t timeout_ms) {{ (void)mutex; (void)timeout_ms; return true; }}
void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex) {{ (void)mutex; }}
void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex) {{ (void)mutex; }}

int main(void) {{
    uint32_t needs = 0U;
    xiaotai_live_display_t live = {{0}};
    assert(xiaotai_hal_live_prepare(&needs, &live) == XIAOTAI_OK);
    size_t count = 0U;
    while (xiaotai_hal_input(count) != NULL) ++count;
    assert(count == (size_t){expected_input_count});
    assert(live.declared_keys == ({expected_declared_expr}));
    {f'''
    assert(live.poll != NULL);
    s_btns[{press_index}].next_bits = XIAOTAI_INPUT_PRESSED;
    xiaotai_live_input_t sample = {{0}};
    assert(live.poll(&sample) == XIAOTAI_OK);
    assert(sample.keys == ({expected_pressed_bit}));
    ''' if press_index >= 0 else ''}
    xiaotai_hal_live_test_stop();
    return 0;
}}
""", encoding="ascii")

        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
        exe = self.work / f"{label}_e2e"
        subprocess.run([
            *compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-DXIAOTAI_HAL_LIVE_TEST=1",
            "-Ihal/include", "-Ihal/drivers/include", "-Ihal/assembly", "-Ihal/drivers/camera/include",
            "-Ihal/drivers/hosted/include", "-Iport/include", "-Iport/host/include",
            "-Icommon/framework/include", "-Iport/esp-idf/include", "hal/drivers/tests/pcm/board_stub.c",
            str(gen_c), str(harness_c), "hal/src/hal.c", "hal/src/video_decoder.c", "hal/src/live_display.c",
            "-o", str(exe),
        ], cwd=REPO, check=True)
        subprocess.run([str(exe)], cwd=REPO, check=True)

    def test_pr336_board_codegen_to_live_display_e2e_explicit_keys(self):
        """显式 keys: []、单 ptt、未设 as 的 boot 均不得按旧 wiring.devices.buttons 回退导出 main。"""
        base = gen.read_json(P4_BOARD)
        base["project_dir"] = "firmware/esp-idf/app"

        # 1. Explicit keys: [] with legacy wiring.devices.buttons still present -> 0 inputs, EXPLICIT only, no main.
        keyless = copy.deepcopy(base)
        keyless["keys"] = []
        self._run_generated_board_live_display_e2e(
            keyless, "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT", 0, label="esp_keys_empty")

        # 2. Single ptt key -> 1 input role "ptt", EXPLICIT | CAP_PTT, never CAP_MAIN.
        ptt_only = copy.deepcopy(base)
        ptt_only["keys"] = [{"name": "ptt", "role": "user", "software_readable": True}]
        self._run_generated_board_live_display_e2e(
            ptt_only, "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_PTT", 1,
            press_index=0, expected_pressed_bit="XIAOTAI_LIVE_KEY_PTT_PRESSED", label="esp_ptt_only")

        # 3. Readable boot without "as" -> 1 input role "boot", EXPLICIT only, never CAP_MAIN.
        boot_no_as = copy.deepcopy(base)
        boot_no_as["keys"] = [{"name": "boot", "role": "system", "software_readable": True}]
        self._run_generated_board_live_display_e2e(
            boot_no_as, "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT", 1, label="esp_boot_no_as")

        # 4. Multi-key: boot(as=main) + hardware reset + aux1 -> 2 inputs ("main", "aux1").
        multi = copy.deepcopy(self.board)
        self._run_generated_board_live_display_e2e(
            multi,
            "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_AUX1",
            2, press_index=1, expected_pressed_bit="XIAOTAI_LIVE_KEY_AUX1_PRESSED", label="esp_multikey")

        # 5. Beken sdk_managed with explicit keys: [] / single ptt / boot without as -> never forge main.
        bk = gen.read_json(REPO / "boards/schema/fixtures/mgkfb-bk7258-v3.json")
        del bk["sdk_managed"]["display"], bk["peripherals"]["display"]
        bk["capabilities"].remove("display")
        for label, keys, decl, count, idx, bit in (
            ("bk_keys_empty", [], "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT", 0, -1, "0U"),
            ("bk_ptt_only", [{"name": "ptt", "role": "user", "software_readable": True}],
             "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_PTT", 1, 0, "XIAOTAI_LIVE_KEY_PTT_PRESSED"),
            ("bk_boot_no_as", [{"name": "boot", "role": "system", "software_readable": True}],
             "XIAOTAI_LIVE_KEY_CAPS_EXPLICIT", 1, -1, "0U"),
        ):
            with self.subTest(beken_case=label):
                case = copy.deepcopy(bk)
                case["keys"] = keys
                self._run_generated_board_live_display_e2e(case, decl, count, idx, bit, label=label)

    def test_p0_factory_dual_ota_flash_redirect_and_updater_staging(self):
        """P0: factory-dual-ota 必须重定向 app 至 ota_0(0x200000)、保护 0x10000 并支持更新器装配与超限拒绝。"""
        app_cmake = (REPO / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('XIAOTAI_P4_PARTITION_LAYOUT STREQUAL "factory-dual-ota"', app_cmake)
        flash_cmake_path = REPO / "firmware/esp-idf/app/flash_factory.cmake"
        self.assertTrue(flash_cmake_path.is_file())
        flash_cmake = flash_cmake_path.read_text(encoding="utf-8")
        for token in (
            "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE",
            "--partition-name ota_0",
            "--partition-name factory",
            "0x200000",
            "0x10000",
            "esptool_py_flash_target_image",
            "esptool_py_flash_to_partition",
        ):
            self.assertIn(token, flash_cmake)

        # Stage with an explicit factory updater binary and verify copy + oversize rejection.
        updater = self.work / "c6-updater.img"
        updater.write_bytes(b"UPDATER" * 16)
        path = self.manifest(self.board, "factory_ok.json")
        _, project = stage(path, P4_PRODUCT, self.work / "factory_with_updater", None, factory_updater=updater)
        staged_updater = project / "factory/c6-updater.img"
        self.assertTrue(staged_updater.is_file())
        self.assertEqual(staged_updater.read_bytes(), updater.read_bytes())

        oversize = self.work / "oversize.img"
        oversize.write_bytes(b"\x00" * (0x1F0000 + 1))
        with self.assertRaisesRegex(gen.ConfigError, "factory"):
            stage(path, P4_PRODUCT, self.work / "factory_oversize", None, factory_updater=oversize)
        with self.assertRaisesRegex(gen.ConfigError, "missing factory updater"):
            stage(path, P4_PRODUCT, self.work / "factory_missing", None, factory_updater=self.work / "none.img")
        for name in ("factory_oversize", "factory_missing"):
            self.assertFalse((self.work / name).exists(), "被拒绝还新建了输出目录")

        # Adjacent factory/c6-updater.img is staged automatically for factory-dual-ota boards.
        adj_dir = self.work / "adj_board"
        (adj_dir / "factory").mkdir(parents=True)
        (adj_dir / "factory" / "c6-updater.img").write_bytes(updater.read_bytes())
        adj_manifest = adj_dir / "board.json"
        adj_manifest.write_text(json.dumps(self.board), encoding="utf-8")
        _, adj_project = stage(adj_manifest, P4_PRODUCT, self.work / "factory_adjacent", None)
        self.assertEqual((adj_project / "factory/c6-updater.img").read_bytes(), updater.read_bytes())

        # Reject --factory-updater on legacy-dual-ota boards.
        legacy = copy.deepcopy(self.board)
        legacy["wiring"]["p4"]["partition_layout"] = "legacy-dual-ota"
        with self.assertRaisesRegex(gen.ConfigError, "factory-dual-ota"):
            stage(self.manifest(legacy, "legacy_with_updater.json"), P4_PRODUCT,
                  self.work / "legacy_reject", None, factory_updater=updater)

    def test_p1_audio_pruned_live_view_only_product_generates_without_crash(self):
        """P1-1: 外部 P4 仅启用 live_view 且关闭语音裁剪 audio 后，不得 KeyError('audio')。"""
        product = {
            "schema_version": 2,
            "id": "live-viewer",
            "applications": ["companion"],
            "home": "companion",
            "required_features": ["live_view"],
            "optional_features": [],
            "interaction": {"profile": "touch-full", "layout": "large", "voice_control": False},
            "arbitration": {"policy": "phone", "ring_timeout_s": 30},
            "plugins": [],
        }
        prod_path = self.work / "live_only_product.json"
        prod_path.write_text(json.dumps(product), encoding="utf-8")
        board_path = self.manifest(self.board, "p4_live_only.json")
        files = gen.render(REPO, board_path, prod_path)
        code = files["xiaotai_board_gen.c"].decode("ascii")
        self.assertNotIn("audio_es8311", code)
        self.assertIn("xiaotai_display_st7701_create", code)
        self.assertIn("xiaotai_camera_csi_create", code)
        self.assertIn("const xiaotai_chip_query_t xiaotai_camera_query = xiaotai_chip_query;", code)
        src = self.work / "p4_live_only.c"
        src.write_bytes(files["xiaotai_board_gen.c"])
        board_smoke.compile_board(REPO, src, self.work)
        _, staged_project = stage(board_path, prod_path, self.work / "p4_live_only_stage", None)
        self.assertNotIn("audio_es8311", (staged_project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii"))

    def test_p1_multikey_array_enforces_strapping_and_reserved_pins(self):
        """P1-2: 多键数组不得跳过 tools/build.py 的绑带脚与保留脚校验。"""
        if find_spec("jsonschema") is None:
            self.skipTest("strict contract tests require jsonschema >= 4.10")
        p4_strap = copy.deepcopy(self.board)
        p4_strap["wiring"]["devices"]["buttons"][0]["pin"] = 35
        errors = dispatcher.contract_errors(REPO, self.manifest(p4_strap, "p4_multikey_strap.json"))
        self.assertIn(("STRAPPING_PIN", "/wiring/devices/buttons/0/pin"),
                      {(e["code"], e["path"]) for e in errors})

        s3_board = gen.read_json(SZPI_BOARD)
        s3_board.update(id="fixture-s3-multikey", project_dir="firmware/esp-idf/app")
        s3_board["capabilities"] = ["audio", "buttons", "wifi"]
        s3_board["peripherals"] = {
            "display": {"presence": "absent"},
            "microphone": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
            "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000, "channels": 2},
            "buttons": {"presence": "required", "count": 2},
        }
        s3_board["keys"] = [
            {"name": "main", "role": "user", "software_readable": True},
            {"name": "ptt", "role": "user", "software_readable": True},
        ]
        s3_board["wiring"] = {
            "buses": {
                "i2c": {"port": 0, "sda_pin": 1, "scl_pin": 2, "hz": 400000, "pullup": True},
                "i2s": {"i2s_port": 0, "mclk_pin": 4, "bclk_pin": 5, "ws_pin": 6, "din_pin": 7, "dout_pin": 8},
            },
            "devices": {
                "audio": {"driver": "es8311", "amp_pin": 9, "mic_gain_db": 24},
                "network": {"driver": "wifi"},
                "buttons": [
                    {"driver": "button_gpio", "pin": 10, "active_low": True, "pullup": True},
                    {"driver": "button_gpio", "pin": 26, "active_low": True, "pullup": True},
                ],
            },
        }
        errors = dispatcher.contract_errors(REPO, self.manifest(s3_board, "s3_multikey_reserved.json"))
        self.assertIn(("RESERVED_PIN", "/wiring/devices/buttons/1/pin"),
                      {(e["code"], e["path"]) for e in errors})

    def test_p1_gt911_unsupported_pins_and_interrupt_rejected(self):
        """P1-3: GT911 接入 reset_pin>=0、int_pin>=0 或 polling=False 时前置拒绝（对齐 touch_gt911.c NOT_SUPPORTED）。"""
        for label, updates, pointer in (
            ("reset_pin", {"reset_pin": 5}, "/wiring/devices/touch/reset_pin"),
            ("int_pin", {"int_pin": 5}, "/wiring/devices/touch/int_pin"),
            ("polling_false", {"polling": False, "int_pin": 5}, "/wiring/devices/touch/polling"),
        ):
            with self.subTest(case=label):
                board = copy.deepcopy(self.board)
                board["wiring"]["devices"]["touch"].update(updates)
                with self.assertRaises(gen.board_registry.ManifestError) as caught:
                    gen.board_registry.validate_manifest(REPO, self.manifest(board, f"gt911_{label}.json"),
                                                         board, {}, {}, check_project=False)
                self.assertEqual(caught.exception.path, pointer)
                self.assertIn("NOT_SUPPORTED", str(caught.exception))

        # Disconnected explicit pins (-1) with polling=True remain accepted.
        ok_board = copy.deepcopy(self.board)
        ok_board["wiring"]["devices"]["touch"].update(reset_pin=-1, int_pin=-1, polling=True)
        gen.validate(REPO, self.manifest(ok_board, "gt911_disconnected.json"), P4_PRODUCT)

    def test_p1_gt911_forwards_display_swap_xy_for_st7796(self):
        """P1-4: ST7796 480x320 swap_xy=True 配独立 GT911 必须透传 .swap_xy = true。"""
        board = copy.deepcopy(gen.read_json(P4_BOARD))
        board.update(id="fixture-p4-st7796-gt911", project_dir="firmware/esp-idf/app")
        board["peripherals"]["touch"]["part"] = "GT911"
        disp = board["wiring"]["devices"]["display"]
        for key in list(disp):
            if key.startswith("touch_"):
                del disp[key]
        board["wiring"]["devices"]["touch"] = {
            "driver": "gt911", "address": 0x5D, "alternate_address": 0x14, "polling": True,
        }
        files = gen.render(REPO, self.manifest(board, "st7796_gt911.json"), P4_PRODUCT)
        code = files["xiaotai_board_gen.c"].decode("ascii")
        gt_block = re.search(r"xiaotai_touch_gt911_config_t\s+touch\s*=\s*\{([^}]*)\};", code)
        self.assertIsNotNone(gt_block)
        self.assertIn(".native_width = 320,", gt_block.group(1))
        self.assertIn(".native_height = 480,", gt_block.group(1))
        self.assertIn(".swap_xy = true,", gt_block.group(1))
        src = self.work / "st7796_gt911.c"
        src.write_bytes(files["xiaotai_board_gen.c"])
        board_smoke.compile_board(REPO, src, self.work)

    def test_p1_p4_revision_and_cpu_freq_exact_idf_constraints(self):
        """P1-5: P4 修订与主频精确对齐 ESP-IDF v6.1.1 Kconfig.hw_support + Kconfig.cpu，禁止静默降级或非法组合。"""
        for rev, cpu, ok, pointer in (
            (100, 360, True, None),
            (300, 400, True, None),
            (301, 400, True, None),
            (103, 360, False, "/wiring/p4/revision_min"),
            (302, 400, False, "/wiring/p4/revision_min"),
            (100, 400, False, "/wiring/p4/cpu_mhz"),
            (300, 360, False, "/wiring/p4/cpu_mhz"),
            (301, 360, False, "/wiring/p4/cpu_mhz"),
        ):
            with self.subTest(rev=rev, cpu=cpu):
                board = copy.deepcopy(self.board)
                board["wiring"]["p4"].update(revision_min=rev, cpu_mhz=cpu)
                path = self.manifest(board, f"p4_rev_{rev}_{cpu}.json")
                if ok:
                    files = gen.render(REPO, path, P4_PRODUCT)
                    p4_def = files["xiaotai_p4.defaults"].decode("ascii")
                    self.assertIn(f"CONFIG_ESP32P4_REV_MIN_{rev}=y\n", p4_def)
                    self.assertIn(f"CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_{cpu}=y\n", p4_def)
                else:
                    with self.assertRaises(gen.board_registry.ManifestError) as caught:
                        gen.board_registry.validate_manifest(REPO, path, board, {}, {}, check_project=False)
                    self.assertEqual(caught.exception.path, pointer)

    def test_p2_st7701_rotated_size_error_points_to_offending_axis(self):
        """P2: ST7701 旋转 90/270 时原生宽高超限错误指针须对应实际超限的逻辑字段。"""
        for w, h, rot, expected_ptr in (
            (480, 1281, 90, "/peripherals/display/height"),
            (1281, 480, 90, "/peripherals/display/width"),
            (480, 1281, 270, "/peripherals/display/height"),
            (1281, 480, 0, "/peripherals/display/width"),
            (480, 1281, 180, "/peripherals/display/height"),
        ):
            with self.subTest(w=w, h=h, rot=rot):
                board = copy.deepcopy(self.board)
                board["peripherals"]["display"]["width"] = w
                board["peripherals"]["display"]["height"] = h
                board["wiring"]["devices"]["display"]["rotation"] = rot
                path = self.manifest(board, f"rot_ptr_{w}_{h}_{rot}.json")
                with self.assertRaises(gen.board_registry.ManifestError) as caught:
                    gen.board_registry.validate_manifest(REPO, path, board, {}, {}, check_project=False)
                self.assertEqual(caught.exception.path, expected_ptr)

    def test_flash_factory_cmake_rejects_flash_encryption(self):
        """flash_factory.cmake 必须在开启 CONFIG_SECURE_FLASH_ENC_ENABLED 时直接拒绝未适配的加密烧录组合。"""
        flash_cmake = REPO / "firmware/esp-idf/app/flash_factory.cmake"
        text = flash_cmake.read_text(encoding="utf-8")
        self.assertIn("CONFIG_SECURE_FLASH_ENC_ENABLED", text)
        self.assertIn("FATAL_ERROR", text)
        script = self.work / "check_enc_guard.cmake"
        script.write_text(
            'set(CONFIG_SECURE_FLASH_ENC_ENABLED ON)\n'
            'set(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE ON)\n'
            f'include("{flash_cmake.as_posix()}")\n',
            encoding="ascii",
        )
        result = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("CONFIG_SECURE_FLASH_ENC_ENABLED", result.stderr)

    def test_registered_waveshare_p4_43c_manifest_stages_and_compiles_board_table(self):
        """已切板的微雪 4.3C 正式清单必须通过代码生成、冒烟编译与 factory-dual-ota 装配。"""
        manifest = REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        board = gen.read_json(manifest)
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["id"], "waveshare-esp32p4-touch-lcd-43c-v10")
        self.assertEqual(board["project_dir"], "firmware/esp-idf/app")
        self.assertNotIn("status", board)
        self.assertEqual(board["wiring"]["p4"]["partition_layout"], "factory-dual-ota")
        if find_spec("jsonschema") is not None:
            self.assertEqual(dispatcher.contract_errors(REPO, manifest), [])
        out = self.work / "waveshare_43c_staged"
        target, project = stage(manifest, P4_PRODUCT, out, None)
        self.assertEqual(target, "esp32p4")
        generated = project / "generated"
        code = (generated / "xiaotai_board_gen.c").read_text(encoding="ascii")
        for token in (
            '.model = "waveshare-esp32p4-touch-lcd-43c-v10"',
            "xiaotai_display_st7701_create",
            "xiaotai_touch_gt911_create",
            ".adc_address_count = 4,",
            ".mic_slot = 2,",
            ".reference_slot = 1,",
            '.role = "main"',
            '.role = "power"',
            '.role = "aux1"',
        ):
            self.assertIn(token, code)
        board_smoke.compile_board(REPO, generated / "xiaotai_board_gen.c", self.work)
        partitions = (project / "partitions.csv").read_text(encoding="ascii")
        self.assertIn("factory,    app,  factory,  0x10000,   0x1F0000,", partitions)
        self.assertIn("ota_0,      app,  ota_0,    0x200000,  0x730000,", partitions)

    def _board_with_coprocessors(self, coprocessors=None, *, network_ref="c6"):
        board = copy.deepcopy(self.board)
        board["wiring"]["buses"]["sdio"].pop("slave_version", None)
        board["coprocessors"] = (
            {
                "c6": {
                    "target": "esp32c6",
                    "module": "ESP32-C6-MINI-1-N4",
                    "flash_bytes": 4194304,
                    "roles": ["wifi"],
                    "transport": {
                        "bus": "sdio",
                        "mode": "streaming",
                        "clock_khz": 40000,
                        "bus_width": 4,
                    },
                    "firmware": {
                        "stack": "esp-hosted",
                        "protocol_version": "3.0.7",
                        "app_project": "eh_cp_wifi_sta",
                        "provisioning": "factory-updater",
                    },
                }
            }
            if coprocessors is None
            else coprocessors
        )
        if network_ref is not None:
            board["wiring"]["devices"]["network"]["coprocessor"] = network_ref
        else:
            board["wiring"]["devices"]["network"].pop("coprocessor", None)
        return board

    def test_coprocessor_network_ref_dangling_and_missing_rejected(self):
        # Dangling reference to nonexistent key in top-level coprocessors.
        dangling = self._board_with_coprocessors(network_ref="c5_missing")
        with self.assertRaises(gen.board_wiring.WiringError) as ctx:
            gen.board_wiring.validate_contract(dangling)
        self.assertEqual(ctx.exception.path, "/wiring/devices/network/coprocessor")

        # Reference declared without top-level coprocessors.
        orphan = copy.deepcopy(self.board)
        orphan["wiring"]["devices"]["network"]["coprocessor"] = "c6"
        with self.assertRaises(gen.board_wiring.WiringError) as ctx2:
            gen.board_wiring.validate_contract(orphan)
        self.assertEqual(ctx2.exception.path, "/wiring/devices/network/coprocessor")

        # Valid reference passes without polluting FIELDS["hosted"].
        self.assertNotIn("coprocessor", gen.board_wiring.FIELDS["hosted"][1].split())
        gen.board_wiring.validate_contract(self._board_with_coprocessors())

    def test_coprocessor_transport_bus_existence_and_non_sdio_dual_chip(self):
        # Missing SDIO bus when coprocessor uses SDIO is rejected.
        no_sdio = self._board_with_coprocessors()
        del no_sdio["wiring"]["buses"]["sdio"]
        with self.assertRaises(gen.board_wiring.WiringError) as ctx_sdio:
            gen.board_wiring.validate_contract(no_sdio)
        self.assertEqual(ctx_sdio.exception.path, "/coprocessors/c6/transport/bus")

        # Missing SPI bus when coprocessor uses SPI is rejected.
        c3_spi = {
            "c3": {
                "target": "esp32c3",
                "roles": ["wifi"],
                "transport": {"bus": "spi", "clock_khz": 20000},
                "firmware": {"stack": "esp-hosted", "protocol_version": "3.0.7", "provisioning": "manual"},
            }
        }
        missing_spi = self._board_with_coprocessors(c3_spi, network_ref="c3")
        del missing_spi["wiring"]["buses"]["sdio"]
        with self.assertRaises(gen.board_wiring.WiringError) as ctx_spi:
            gen.board_wiring.validate_contract(missing_spi)
        self.assertEqual(ctx_spi.exception.path, "/coprocessors/c3/transport/bus")

        # Non-SDIO dual-chip P4 + C3 over SPI passes when wiring.buses.spi exists (no hardcoded P4->sdio).
        p4_spi = copy.deepcopy(missing_spi)
        p4_spi["wiring"]["buses"]["spi"] = {"spi_host": 1, "sclk_pin": 18, "mosi_pin": 19, "hz": 20000000}
        gen.board_wiring.validate_contract(p4_spi)

    def test_coprocessor_app_project_rejects_unsafe_identifiers(self):
        for bad in ("eh cp", "eh\ncp", "eh\rcp", "eh\tcp", "dir/eh_cp", "dir\\eh_cp", "../eh_cp", "eh;rm", ""):
            with self.subTest(app_project=bad):
                board = self._board_with_coprocessors()
                board["coprocessors"]["c6"]["firmware"]["app_project"] = bad
                with self.assertRaises(gen.board_wiring.WiringError) as ctx:
                    gen.board_wiring.validate_contract(board)
                self.assertEqual(ctx.exception.path, "/coprocessors/c6/firmware/app_project")

    def test_esp_hosted_protocol_version_gate_matches_idf_component_yml(self):
        # Mismatching protocol_version (2.13.1 vs idf_component.yml ==3.0.7) is rejected.
        mismatch = self._board_with_coprocessors()
        mismatch["coprocessors"]["c6"]["firmware"]["protocol_version"] = "2.13.1"
        with self.assertRaisesRegex(gen.ConfigError, "3\\.0\\.7"):
            gen.render(REPO, self.manifest(mismatch, "mismatch_co.json"), P4_PRODUCT)

        # Legacy sdio.slave_version mismatch (2.13.1 vs ==3.0.7) is also rejected.
        legacy_mismatch = copy.deepcopy(self.board)
        legacy_mismatch["wiring"]["buses"]["sdio"]["slave_version"] = "2.13.1"
        with self.assertRaisesRegex(gen.ConfigError, "3\\.0\\.7"):
            gen.render(REPO, self.manifest(legacy_mismatch, "mismatch_legacy.json"), P4_PRODUCT)

        # Same major.minor (e.g. 3.0.9 vs ==3.0.7) is accepted.
        same_mm = self._board_with_coprocessors()
        same_mm["coprocessors"]["c6"]["firmware"]["protocol_version"] = "3.0.9"
        gen.render(REPO, self.manifest(same_mm, "same_mm.json"), P4_PRODUCT)

        # YAML parser handles ==, ^, ~, bare version, block mapping and flow mapping.
        for yaml_body, expected_mm in (
            ('dependencies:\n  espressif/esp_hosted: "==3.0.7"\n', (3, 0)),
            ("dependencies:\n  espressif/esp_hosted: '^3.0.7'\n", (3, 0)),
            ("dependencies:\n  espressif/esp_hosted: ~3.0.7 # comment\n", (3, 0)),
            ("dependencies:\n  espressif/esp_hosted: 3.0.7\n", (3, 0)),
            ('dependencies:\n  espressif/esp_hosted:\n    require: private\n    version: "==3.0.7"\n', (3, 0)),
            ('dependencies:\n  espressif/esp_hosted: {version: "^3.1.2"}\n', (3, 1)),
        ):
            with self.subTest(yaml_body=yaml_body):
                yml = self.work / "test_idf_component.yml"
                yml.write_text(yaml_body, encoding="utf-8")
                spec = gen.parse_esp_hosted_version(yml)
                self.assertEqual(gen.parse_major_minor(spec), expected_mm)

    def test_factory_updater_provisioning_dev_warning_and_release_block(self):
        import contextlib
        import io

        manifest = REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        # Dev mode without --factory-updater warns prominently on stderr and succeeds.
        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            _, project = stage(manifest, P4_PRODUCT, self.work / "dev_43c_warn", None, release=False)
        warn_text = stderr_buf.getvalue()
        self.assertIn("WARNING", warn_text)
        self.assertIn("3.0.7", warn_text)
        self.assertIn("--factory-updater", warn_text)
        self.assertFalse((project / "factory/c6-updater.img").exists())

        # Release mode without --factory-updater is rejected before creating output directory.
        rel_out = self.work / "rel_43c_blocked"
        with self.assertRaisesRegex(gen.ConfigError, "factory-updater"):
            stage(manifest, P4_PRODUCT, rel_out, None, release=True)
        self.assertFalse(rel_out.exists(), "发布模式被拒不得创建输出目录")

        # Release mode with --factory-updater and valid TiRTC SDK succeeds.
        updater = self.work / "rel_c6_updater.img"
        updater.write_bytes(b"UPDATER" * 16)
        rel_tirtc = self.work / "rel_tirtc"
        (rel_tirtc / "lib").mkdir(parents=True)
        (rel_tirtc / "include/tirtc").mkdir(parents=True)
        (rel_tirtc / "lib/libTiRTC.a").write_bytes(b"!<arch>\n")
        (rel_tirtc / "include/tirtc/tiRTC.h").write_text("/* stub */\n", encoding="ascii")
        (rel_tirtc / "include/tirtc/basedef.h").write_text("/* stub */\n", encoding="ascii")
        _, rel_project = stage(manifest, P4_PRODUCT, self.work / "rel_43c_ok", rel_tirtc,
                               factory_updater=updater, release=True)
        self.assertEqual((rel_project / "factory/c6-updater.img").read_bytes(), updater.read_bytes())

    def test_43c_migration_generates_hosted_kconfig_and_coprocessor_macros(self):
        manifest = REPO / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        files = gen.render(REPO, manifest, P4_PRODUCT)
        hosted = files["xiaotai_hosted.defaults"].decode("ascii")
        header = files[gen.HEADER_NAME].decode("ascii")
        cmake = files[gen.CMAKE_NAME].decode("ascii")
        board_c = files["xiaotai_board_gen.c"].decode("ascii")
        for line in (
            "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6=y",
            "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y",
            "CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y",
            "CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ=40000",
            "CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE=y",
            "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y",
        ):
            self.assertIn(line + "\n", hosted)
        for macro, val in (
            ("XIAOTAI_COPROCESSOR_COUNT", "1"),
            ("XIAOTAI_COPROCESSOR_KEY", '"c6"'),
            ("XIAOTAI_COPROCESSOR_TARGET", '"esp32c6"'),
            ("XIAOTAI_COPROCESSOR_MODULE", '"ESP32-C6-MINI-1-N4"'),
            ("XIAOTAI_COPROCESSOR_FLASH_BYTES", "4194304u"),
            ("XIAOTAI_COPROCESSOR_ROLES", '"wifi"'),
            ("XIAOTAI_COPROCESSOR_BUS", '"sdio"'),
            ("XIAOTAI_COPROCESSOR_STACK", '"esp-hosted"'),
            ("XIAOTAI_COPROCESSOR_PROTOCOL_VERSION", '"3.0.7"'),
            ("XIAOTAI_COPROCESSOR_APP_PROJECT", '"xiaotai_c6_cp"'),
            ("XIAOTAI_COPROCESSOR_PROVISIONING", '"factory-updater"'),
        ):
            self.assertRegex(header, rf"(?m)^#define\s+{macro}\s+{re.escape(val)}$")
        for cmake_line in (
            'set(XIAOTAI_COPROCESSOR_COUNT 1)',
            'set(XIAOTAI_COPROCESSOR_KEY "c6")',
            'set(XIAOTAI_COPROCESSOR_TARGET "esp32c6")',
            'set(XIAOTAI_COPROCESSOR_MODULE "ESP32-C6-MINI-1-N4")',
            'set(XIAOTAI_COPROCESSOR_FLASH_BYTES 4194304)',
            'set(XIAOTAI_COPROCESSOR_ROLES "wifi")',
            'set(XIAOTAI_COPROCESSOR_BUS "sdio")',
            'set(XIAOTAI_COPROCESSOR_STACK "esp-hosted")',
            'set(XIAOTAI_COPROCESSOR_PROTOCOL_VERSION "3.0.7")',
            'set(XIAOTAI_COPROCESSOR_APP_PROJECT "xiaotai_c6_cp")',
            'set(XIAOTAI_COPROCESSOR_PROVISIONING "factory-updater")',
        ):
            self.assertIn(cmake_line, cmake)
        # Ensure wiring.devices.network.coprocessor is NOT emitted into C struct xiaotai_coprocessor_hosted_config_t.
        self.assertNotIn(".coprocessor", board_c)
        src = self.work / "check_43c_board_gen.c"
        src.write_bytes(files["xiaotai_board_gen.c"])
        board_smoke.compile_board(REPO, src, self.work)

    def test_registered_waveshare_c6_amoled_manifest_stages_and_compiles_board_table(self):
        """微雪 C6 AMOLED 走共享工程：竖屏触摸界面、内部内存预算、扩展口钩子，缺文件的 TiRTC 目录不收。"""
        manifest = REPO / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json"
        if find_spec("jsonschema") is not None:
            self.assertEqual(dispatcher.contract_errors(REPO, manifest), [])
        board, product = gen.validate(REPO, manifest, P4_PRODUCT)
        interaction = product["interaction"]
        self.assertEqual(interaction["profile"], "touch-full")
        self.assertEqual(interaction["layout"], "compact")
        self.assertIs(interaction["voice_control"], True)
        self.assertEqual(product["interaction_policy"]["display_content"], "full")
        self.assertEqual(product["features"], ["ai_talk", "call", "wechat", "room"])
        out = self.work / "waveshare_c6_staged"
        target, project = stage(manifest, P4_PRODUCT, out, None)
        self.assertEqual(target, "esp32c6")
        generated = project / "generated"
        code = (generated / "xiaotai_board_gen.c").read_text(encoding="ascii")
        # On this PSRAM-less board both the HAL and LVGL retain a strip.
        pixels = board["wiring"]["devices"]["display"]["transfer_pixels"]
        self.assertEqual(pixels % (368 * 2), 0)  # whole pairs of CO5300 rows
        self.assertLessEqual(2 * pixels * 2, 6 * 1024)
        self.assertIn(f".transfer_pixels = {pixels}", code)
        defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
        self.assertIn("CONFIG_SPI_FLASH_ROM_IMPL=y", defaults)
        for opt in ("ESP_WIFI_EXTRA_IRAM_OPT", "ESP_WIFI_SLP_IRAM_OPT", "ESP_PHY_IRAM_OPT", "SPI_MASTER_ISR_IN_IRAM"):
            self.assertIn(f"CONFIG_{opt}=n", defaults)
        for token in (
            '.model = "waveshare-esp32-c6-touch-amoled-1-8-v2"',
            "xiaotai_display_co5300_create",
            ".width = 368,",
            ".height = 448,",
            ".gap_x = 16,",
            ".switch_only = true,",
            ".touch_cst820 = true,",
            ".init_count = 10,",
            "xiaotai_board_hook_init(s_i2c)",
            ".amp = xiaotai_board_hook_amp,",
            '.role = "main"',
        ):
            self.assertIn(token, code)
        for absent in ("camera", "hosted", '"power"'):
            self.assertNotIn(absent, code)
        board_smoke.compile_board(REPO, generated / "xiaotai_board_gen.c", self.work)
        self.assertEqual((project / "main/board_hooks.c").read_bytes(),
                         manifest.with_name("board_hooks.c").read_bytes())
        self.assertIn(" TOUCH", (generated / "xiaotai_3_0.cmake").read_text(encoding="ascii"))
        self.assertIn("0x10000, 0xff0000,", (project / "partitions.csv").read_text(encoding="ascii"))
        with self.assertRaisesRegex(gen.ConfigError, "TiRTC.*esp32c6-idf6.1"):
            stage(manifest, P4_PRODUCT, self.work / "rtc", self.work)
        self.assertFalse((self.work / "rtc").exists())

    def test_backlight_shutdown_registration_emitted_only_for_gpio_pwm_boards(self):
        """仅带 GPIO/PWM 背光引脚的 ESP-IDF 板卡注册软重启关背光钩子，极性与 board.json 严格一致。"""
        cases = (
            ("boards/waveshare/esp32p4-touch-lcd-43c/board.json",
             "bus_register_backlight_shutdown(26, true)", "xiaotai_display_st7701_create"),
            ("boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json",
             "bus_register_backlight_shutdown(28, false)", "xiaotai_display_st7796_create"),
            ("boards/lckfb/szpi-esp32s3/board.json",
             "bus_register_backlight_shutdown(42, true)", "xiaotai_display_st7789_create"),
        )
        for rel, expected_call, factory in cases:
            with self.subTest(board=rel):
                files = gen.render(REPO, REPO / rel, P4_PRODUCT)
                code = files["xiaotai_board_gen.c"].decode("ascii")
                self.assertIn(expected_call, code)
                self.assertLess(code.index(expected_call), code.index(factory))
                src = self.work / (Path(rel).parent.name + "_board_gen.c")
                src.write_text(code, encoding="ascii")
                board_smoke.compile_board(REPO, src, self.work)

        no_bl_boards = (
            "boards/m5stack/cores3-lite/board.json",
            "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json",
            "boards/xmini/c3-v3/board.json",
            "boards/espressif/esp-mosaico-v3/board.json",
        )
        for rel in no_bl_boards:
            with self.subTest(no_bl_board=rel):
                files = gen.render(REPO, REPO / rel, P4_PRODUCT)
                code = files["xiaotai_board_gen.c"].decode("ascii")
                self.assertNotIn("bus_register_backlight_shutdown", code)


if __name__ == "__main__":
    unittest.main()
