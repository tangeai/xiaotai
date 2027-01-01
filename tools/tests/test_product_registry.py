"""product.json 的 P1～P7：参考样例通过，每条规则至少一个越界反例被打回。"""

import copy
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_3_0_boundaries as boundaries  # noqa: E402
from firmware.product_registry import load_interaction_registry, resolve_product, validate_product  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
REGISTRY = load_interaction_registry(REPO)

REFERENCE_PRODUCTS = {
    "companion": ("phone", "manual", 30),
    "doorbell": ("doorbell", "always_auto", 60),
    "elderly-care": ("care", "whitelist_auto", 45),
}

SCREEN_BOARD = {
    "schema_version": 2, "id": "screen-board", "tier": "T2",
    "capabilities": ["audio", "buttons", "camera-mjpeg", "display", "touch"],
    "variants": [{"name": "default", "default": True}],
}
HEADLESS_BOARD = {
    "schema_version": 2, "id": "headless-board", "tier": "T1",
    "capabilities": ["audio"],
    "variants": [{"name": "default", "default": True}],
}
OLED_BOARD = {
    "schema_version": 2, "id": "oled-board", "tier": "T1",
    "capabilities": ["audio", "buttons", "display", "wifi"],
    "peripherals": {"display": {"presence": "required", "kind": "text-oled", "width": 128, "height": 64}},
    "variants": [{"name": "default", "default": True}],
}
PRODUCT = {
    "schema_version": 2,
    "id": "doorbell",
    "applications": ["doorbell", "companion"],
    "home": "doorbell",
    "required_features": ["call"],
    "optional_features": ["ai_talk", "video_call"],
    "interaction": {"profile": "touch-full", "layout": "large", "voice_control": True},
    "arbitration": {"policy": "phone", "ring_timeout_s": 30},
    "plugins": ["lua"],
}


class ProductRegistryTest(unittest.TestCase):
    def test_ap_guide_prompt(self):
        name = "ap_provisioning_guide_8k.wav"
        data = json.loads((REPO / "products/companion/product.json").read_text(encoding="utf-8"))
        self.assertEqual(validate_product(dict(data, ap_guide_prompt=name), "companion", REGISTRY), [])
        for invalid in (None, 0, [], "../" + name, "/" + name, "sub/" + name,
                        "sub\\" + name, "missing.wav", "bad.h", name + "\n"):
            with self.subTest(invalid=invalid):
                errors = validate_product(dict(data, ap_guide_prompt=invalid), "companion", REGISTRY)
                self.assertIn("ap_guide_prompt", " ".join(errors))
        data.pop("ap_guide_prompt", None)
        self.assertEqual(resolve_product(data, SCREEN_BOARD, REGISTRY)["ap_guide_prompt"], "")
        self.assertEqual(validate_product(dict(data, ap_guide_prompt=""), "companion", REGISTRY), [])

    def test_versionless_probe_only_uses_v2_during_resolution(self):
        probe = dict(required_features=[], optional_features=[], plugins=[],
                     interaction={"profile": "touch-full", "layout": "large", "voice_control": True})
        self.assertEqual(resolve_product(probe, SCREEN_BOARD, REGISTRY)["interaction"]["profile"], "touch-full")
        manifest = dict(PRODUCT)
        del manifest["schema_version"]
        self.assertIn("schema_version", validate_product(manifest, "doorbell", REGISTRY)[0])

    def test_v2_preserves_interaction_and_normalizes_policy(self):
        data = copy.deepcopy(PRODUCT)
        del data["arbitration"]
        self.assertEqual(validate_product(data, "doorbell", REGISTRY), [])
        original = copy.deepcopy(data)
        resolved = resolve_product(data, SCREEN_BOARD, REGISTRY)
        self.assertEqual(data, original)
        self.assertEqual(resolved["schema_version"], 2)
        self.assertEqual(resolved["interaction"], dict(data["interaction"], layout="compact"))
        self.assertEqual(resolved["call_policy"], dict(
            answer_mode="manual", auto_answer_delay_s=0, camera_permit="manual_confirm",
            video_mismatch="reject", busy_policy="busy_reject", resume_room_after_call=False,
            ring_timeout_s=30))
        self.assertEqual(resolved["binding"], dict(require_local_confirm=False, headless_min_volume_pct=35))
        self.assertEqual(resolved["ota"]["headless_policy"], "cloud_confirmed")
        self.assertEqual(resolved["arbitration"]["policy"], "phone")
        brand = resolved["branding"]
        self.assertIsNone(brand["discovery_url"])
        self.assertEqual([brand[k] for k in ("display_name", "ap_ssid_prefix", "bind_base_url")], [None] * 3)
        self.assertEqual(brand["portal"], dict(title=None, subtitle=None, footer=None))
        self.assertEqual(brand["network_defaults"], dict(timezone_offset_min=0, dns_servers=[], ntp_servers=[]))

    def test_reference_manifests(self):
        for name, (policy, answer, timeout) in REFERENCE_PRODUCTS.items():
            with self.subTest(product=name):
                data = json.loads((REPO / f"products/{name}/product.json").read_text(encoding="utf-8"))
                self.assertEqual(data["schema_version"], 3)
                self.assertEqual(validate_product(data, name, REGISTRY), [])
                board = dict(SCREEN_BOARD, capabilities=[*SCREEN_BOARD["capabilities"], "wifi"])
                resolved = resolve_product(data, board, REGISTRY)
                self.assertEqual(resolved["arbitration"]["policy"], policy)
                self.assertEqual(resolved["call_policy"]["answer_mode"], answer)
                self.assertEqual(resolved["call_policy"]["ring_timeout_s"], timeout)
                self.assertEqual(resolved["home"], name)
                self.assertIn(name, resolved["applications"])
                features = {"call", "wechat", "ai_talk", "room", "live_view", "video_call"}
                if name != "companion":
                    features.add("remote_control")
                self.assertCountEqual(resolved["features"], features)
                if name == "elderly-care":
                    self.assertEqual(data["required_features"], ["call"])
                    self.assertEqual(resolved["call_policy"]["auto_answer_delay_s"], 3)
                    self.assertEqual(resolved["binding"]["headless_min_volume_pct"], 90)
                    self.assertEqual(resolved["ota"]["headless_policy"], "auto_idle")

    def test_discovery_url(self):
        base = dict(PRODUCT, schema_version=3, interaction={}, arbitration={})
        prefix = "https://service.example/"
        limit = prefix.ljust(255, "a")
        legacy = dict(PRODUCT, branding={"discovery_url": prefix})
        self.assertIn("branding", "\n".join(validate_product(legacy, "doorbell", REGISTRY)))
        for value in (None, limit, "http://localhost:8080/discover", "https://[::1]:065535/services",
                      "http://[fe80::1%eth0]/services", "http://a-b.example/services%3Fv%23"):
            with self.subTest(value=value):
                data = dict(base, branding={"discovery_url": value})
                self.assertEqual(validate_product(data, "doorbell", REGISTRY), [])
                resolved = resolve_product(data, SCREEN_BOARD, REGISTRY)
                self.assertEqual(resolved["branding"]["discovery_url"], value)
        for value in ("", 1, False, "ftp://service.example", "//service.example", "http:///path",
                      "HTTP://host", "HTTPS://host", "http://host:0", "http://host:/services",
                      "http://[::1]:/services", "http://ho_st/services", "http://ho%20st/services",
                      prefix + "services?v=1", prefix + "services#frag", prefix + "?", prefix + "#",
                      "https://[", "http://host:65536", limit + "a", prefix + "a b", prefix + "\n",
                      prefix + "\t", prefix + "\x7f", prefix + "中", prefix + "\\path",
                      prefix + "%zz", 'https://bad"host', "https://host:bad", "https://user@host"):
            with self.subTest(value=value):
                data = dict(base, branding={"discovery_url": value})
                self.assertIn("branding.discovery_url", "\n".join(validate_product(data, "doorbell", REGISTRY)))

    def test_v3_validation(self):
        base = dict(PRODUCT, schema_version=3, interaction={}, arbitration={})
        self.assertEqual(validate_product(base, "doorbell", REGISTRY), [])
        for field, bad in (
            ("call_policy.answer_mode", "yes"), ("call_policy.camera_permit", True),
            ("call_policy.busy_policy", "preempt"), ("call_policy.video_mismatch", []),
            ("call_policy.auto_answer_delay_s", 31), ("call_policy.resume_room_after_call", 1),
            ("call_policy.ring_timeout_s", 4), ("call_policy.ring_timeout_s", 181),
            ("arbitration", {"policy": "custom"}), ("arbitration", {"policy": "custom", "priorities": []}),
            ("arbitration.priorities", ["room", "room"]), ("arbitration.priorities", ["invalid"]),
            ("interaction.layout", "small"), ("interaction.key_timings.long_ms", -1),
            ("interaction.key_timings.debounce_ms", 2**32), ("interaction.key_bindings", {"idle.aux3.short": None}),
            ("interaction.key_bindings", {"idle.main.short": "custom:"}),
            ("interaction.key_bindings", {"idle.main.invalid": "custom:ok"}),
            ("interaction.rescue_key.enabled", 0), ("interaction.rescue_key.hold_ms", 4999),
            ("interaction.rescue_key.hold_ms", 30001), ("interaction.voice.allowed_intents", ["unknown"]),
            ("interaction.voice", {"allowed_intents": ["call_hangup"], "forbidden_intents": ["call_hangup"]}),
            ("interaction.voice.custom_skills_passthrough", 1), ("binding.require_local_confirm", None),
            ("binding.headless_min_volume_pct", True), ("binding.headless_min_volume_pct", 101),
            ("ota.headless_policy", "yes"), ("branding.display_name", "汉" * 11),
            ("branding.ap_ssid_prefix", "中"), ("branding.ap_ssid_prefix", "x" * 17),
            ("branding.bind_base_url", "http://example.org"), ("branding.bind_base_url", "https://"),
            ("branding.portal.title", "x\0y"), ("branding.portal.extra", "unknown"),
            ("branding.network_defaults.timezone_offset_min", -721),
            ("branding.network_defaults.timezone_offset_min", 841),
            ("branding.network_defaults.ntp_servers", [None]), ("branding.network_defaults.dns_servers", "x"),
        ):
            with self.subTest(field=field, bad=bad):
                value = bad
                for part in reversed(field.split(".")):
                    value = {part: value}
                self.assertTrue(validate_product({**base, **value}, "doorbell", REGISTRY))
        for text in ("esp32s3", "GPIO_12", "SSD1306", "waveshare-esp32-p4", "luckfox-pico-ultra-w",
                     "ST7789V2", "CST820", "MIS5001"):
            data = dict(base, branding={"portal": {"footer": text}})
            self.assertIn("P2", validate_product(data, "doorbell", REGISTRY)[0])

    def test_wake_words(self):
        voice = {"enabled": True}
        data = dict(PRODUCT, schema_version=3, arbitration={}, interaction={"voice": voice})
        for old in PRODUCT, data:
            self.assertEqual(validate_product(old, "doorbell", REGISTRY), [])
            policy = resolve_product(old, SCREEN_BOARD, REGISTRY)["interaction_policy"]
            self.assertNotIn("wake_words", policy["voice"].get("local", {}))
        local = voice["local"] = {}
        limit = ["ni " + s for s in "hao tai xiao zhi an bei jing men".split()]
        for supplied, expected in (([], []), (["  ni   hao "], ["ni hao"]),
                                   (["ni hao", " HH  EY1 "], ["ni hao", "HH EY1"]),
                                   (limit, limit), ([" ".join(["hao"] * 16)], [" ".join(["hao"] * 16)])):
            local["wake_words"] = supplied
            original = copy.deepcopy(data)
            self.assertEqual(validate_product(data, "doorbell", REGISTRY), [])
            result = resolve_product(data, SCREEN_BOARD, REGISTRY)
            self.assertEqual(result["interaction_policy"]["voice"]["local"]["wake_words"], expected)
            self.assertEqual(data, original)
        self.assertTrue(validate_product(dict(PRODUCT, interaction=data["interaction"]), "doorbell", REGISTRY))

    def test_invalid_wake_words(self):
        local = {}
        data = dict(PRODUCT, schema_version=3, arbitration={}, interaction={"voice": {"enabled": True, "local": local}})
        for bad in (None, False, 1, {}, "ni hao", [None], [True], [1], [{}], [[]], [""], ["   "],
                    ["ni"], ["xyz hao"], ["NI HAO"], ["Ni hao"], ["ni HH"], ["ni3 hao"], ["你好"],
                    ["HH EY3"], ["HH E1Y"], ["HH EY12"], ["HH XX"], ["ni\thao"], ["ni hao\n"],
                    ["ni\x00hao"], ["ni;hao"], ["ni,hao"], ["ni 'hao"], ['ni "hao'], ["ni \\hao"],
                    ["ni hao);#"], ["ni hao", " ni   hao "], ["HH EY1", "HH EY2"],
                    [" ".join(["zhuang"] * 10)], [" ".join(["ni"] * 17)],
                    ["ni " + s for s in "hao tai xiao zhi an bei jing men ren".split()]):
            with self.subTest(bad=bad):
                local["wake_words"] = bad
                self.assertIn("wake_words", " ".join(validate_product(data, "doorbell", REGISTRY)))
        for key in ("board", "chip", "engine", "tier", "model", "commands", "tiny", "small", "voicute", "xiaozhi"):
            data["interaction"]["voice"]["local"] = {key: "small", "wake_words": []}
            self.assertTrue(validate_product(data, "doorbell", REGISTRY))

    def test_wake_words_require_voice_and_audio(self):
        for words in ([], ["ni hao"], [False]):
            voice = {"enabled": True, "local": {"wake_words": words}}
            data = dict(PRODUCT, schema_version=3, arbitration={}, interaction={"voice": voice})
            remote = dict(data, required_features=["remote_control"], optional_features=[])
            self.assertTrue(validate_product(remote, "doorbell", REGISTRY))
            voice["enabled"] = False
            self.assertTrue(validate_product(data, "doorbell", REGISTRY))
            if words == [False]:
                continue
            del voice["enabled"]
            with self.assertRaisesRegex(ValueError, "wake_words"):
                resolve_product(data, SCREEN_BOARD, REGISTRY)
            voice["enabled"] = True
            with self.assertRaisesRegex(ValueError, "audio"):
                resolve_product(dict(data, required_features=[]), dict(HEADLESS_BOARD, capabilities=["buttons"]),
                                REGISTRY)

    def test_v3_capabilities_and_voice(self):
        with self.assertRaisesRegex(ValueError, "layout"):
            resolve_product(dict(PRODUCT, schema_version=3, arbitration={}, interaction={"layout": "none"}),
                            SCREEN_BOARD, REGISTRY)
        data = dict(PRODUCT, schema_version=3, interaction={}, arbitration={}, required_features=["remote_control"],
                    optional_features=["live_view"])
        for caps, expected in ((["wifi"], ["remote_control"]), (["ethernet", "camera-h264"],
                                                               ["remote_control", "live_view"])):
            board = dict(HEADLESS_BOARD, capabilities=caps + ["buttons"])
            self.assertEqual(resolve_product(data, board, REGISTRY)["features"], expected)
        with self.assertRaisesRegex(ValueError, "network"):
            resolve_product(data, SCREEN_BOARD, REGISTRY)
        with self.assertRaisesRegex(ValueError, "network"):
            resolve_product(dict(data, required_features=["live_view"]), SCREEN_BOARD, REGISTRY)
        data.update(required_features=[])
        self.assertTrue(resolve_product(data, HEADLESS_BOARD, REGISTRY)["interaction"]["voice_control"])
        data["interaction"]["voice"] = {"enabled": False}
        with self.assertRaisesRegex(ValueError, "voice"):
            resolve_product(data, HEADLESS_BOARD, REGISTRY)
        data["interaction"]["voice"]["force_wake_headless"] = False
        self.assertFalse(resolve_product(data, HEADLESS_BOARD, REGISTRY)["interaction"]["voice_control"])
        data["required_features"] = ["remote_control"]
        only_network = dict(HEADLESS_BOARD, capabilities=["network"])
        self.assertEqual(resolve_product(data, only_network, REGISTRY)["features"], ["remote_control"])

    def test_registered_interaction_profiles(self):
        self.assertEqual(set(REGISTRY["profiles"]), {"touch-full", "display-key", "headless-key"})

    def test_pure_products(self):
        paths = sorted((REPO / "products").glob("*/product.json"))
        references = REFERENCE_PRODUCTS.keys()
        self.assertTrue(references <= {p.parent.name for p in paths})
        findings = []
        boards = boundaries.load_board_manifests(REPO, [])
        boundaries.check_products(REPO, boards, findings)
        self.assertEqual(findings, [])
        for path in paths:
            data = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(validate_product(data, path.parent.name, REGISTRY), [])
            if path.parent.name not in references:
                continue
            for board in (SCREEN_BOARD, OLED_BOARD, HEADLESS_BOARD):
                self.assertIn("call", resolve_product(data, board, REGISTRY)["features"])

    def test_invalid_product(self):
        for patch, rule in [
            ({"board": "screen-board"}, "P2"), ({"tier": "T1"}, "P2"),
            ({"id": "waveshare-clock"}, "P2"), ({"id": "companion-esp32s3"}, "P2"),
            ({"speaker": {"pa_pin": 46}}, "P2"), ({"applications": ["es8311-tuner"]}, "P2"),
            ({"home": "settings"}, "P1"), ({"theme": "dark"}, "P1"), ({"schema_version": 1}, "P1"),
            ({"optional_features": ["call"]}, "P1"), ({"required_features": ["call", "call"]}, "P1"),
            ({"optional_features": ["teleport"]}, "P4"), ({"plugins": ["python"]}, "P6"),
            ({"arbitration": {"policy": "interrupt"}}, "P7"), ({"arbitration": {"ring_timeout_s": 0}}, "P7"),
        ]:
            with self.subTest(patch=patch):
                data = dict(PRODUCT, **patch)
                errors = validate_product(data, data["id"], REGISTRY)
                self.assertTrue(any(e.startswith(rule) for e in errors), errors)
        self.assertTrue(validate_product(PRODUCT, "other-dir", REGISTRY))

    def test_required_vs_optional(self):
        original = copy.deepcopy(PRODUCT)
        screen = resolve_product(PRODUCT, SCREEN_BOARD, REGISTRY)
        self.assertEqual(screen["features"], ["call", "ai_talk", "video_call"])
        self.assertEqual(screen["plugins"], ["lua"])
        compact = resolve_product(PRODUCT, OLED_BOARD, REGISTRY)
        self.assertEqual(compact["features"], ["call", "ai_talk"])
        self.assertEqual(compact["plugins"], [])
        self.assertEqual(compact["interaction"]["profile"], "display-key")
        self.assertEqual(compact["interaction"]["layout"], "compact")
        self.assertEqual(PRODUCT, original)
        mandatory = dict(PRODUCT, required_features=["video_call"], optional_features=[])
        with self.assertRaisesRegex(ValueError, "camera"):
            resolve_product(mandatory, HEADLESS_BOARD, REGISTRY)

    def test_receive_only_video_requires_audio_color_display_and_matching_decoder(self):
        product = dict(PRODUCT, required_features=[], optional_features=["video_call", "live_view"],
                       interaction=dict(profile="display-key", layout="compact", voice_control=False))
        display = dict(presence="optional", kind="color-lcd", width=320, height=240, color_bits=16)
        board = dict(OLED_BOARD, platform="sample", target="device", peripherals={"display": display})
        with tempfile.TemporaryDirectory() as tmp, mock.patch("firmware.product_registry.SCHEMA_DIR", Path(tmp)):
            catalog = Path(tmp) / "chips.json"
            catalog.write_text(json.dumps({"video_decoders": {"sample/device": ["mjpeg"]}}), encoding="utf-8")
            self.assertEqual(resolve_product(product, board, REGISTRY)["features"], ["video_call"])
            required = dict(product, schema_version=3, interaction={}, required_features=["video_call"],
                            optional_features=[], arbitration={})
            self.assertEqual(resolve_product(required, board, REGISTRY)["features"], ["video_call"])
            with self.assertRaisesRegex(ValueError, "video_call"):
                resolve_product(dict(required, interaction={"display_content": "none"}), board, REGISTRY)
            for change in (dict(platform="other"), dict(target="other"),
                           dict(capabilities=["buttons", "display", "wifi"]),
                           dict(capabilities=["audio", "buttons", "wifi"], peripherals={}),
                           dict(peripherals=OLED_BOARD["peripherals"]),
                           dict(peripherals={"display": dict(display, color_bits=1)}),
                           dict(peripherals={"display": {"presence": "absent"}})):
                with self.subTest(change=change):
                    self.assertEqual(resolve_product(product, dict(board, **change), REGISTRY)["features"], [])
            headless = dict(product, interaction=dict(profile="headless-key", layout="none", voice_control=False))
            self.assertEqual(resolve_product(headless, board, REGISTRY)["features"], [])
            required = dict(product, required_features=["live_view"], optional_features=[])
            with self.assertRaisesRegex(ValueError, "camera"):
                resolve_product(required, board, REGISTRY)

        for data in ({}, {"video_decoders": {}}, {"video_decoders": {"sample/device": []}}):
            with self.subTest(catalog=data), tempfile.TemporaryDirectory() as tmp, \
                    mock.patch("firmware.product_registry.SCHEMA_DIR", Path(tmp)):
                (Path(tmp) / "chips.json").write_text(json.dumps(data), encoding="utf-8")
                self.assertEqual(resolve_product(product, board, REGISTRY)["features"], [])

    def test_decoder_catalog_size_change_with_same_mtime(self):
        display = dict(presence="required", kind="color-lcd", width=320, height=240, color_bits=16)
        board = dict(OLED_BOARD, platform="sample", target="device", peripherals={"display": display})
        with tempfile.TemporaryDirectory() as tmp, mock.patch("firmware.product_registry.SCHEMA_DIR", Path(tmp)):
            catalog = Path(tmp) / "chips.json"
            catalog.write_text(json.dumps({"video_decoders": {"sample/device": ["mjpeg"]}}), encoding="utf-8")
            st = catalog.stat()
            self.assertIn("video_call", resolve_product(PRODUCT, board, REGISTRY)["features"])
            catalog.write_text(json.dumps({"video_decoders": {"sample/device": []}}), encoding="utf-8")
            os.utime(catalog, ns=(st.st_atime_ns, st.st_mtime_ns))
            self.assertEqual(catalog.stat().st_mtime_ns, st.st_mtime_ns)
            self.assertNotEqual(catalog.stat().st_size, st.st_size)
            self.assertNotIn("video_call", resolve_product(PRODUCT, board, REGISTRY)["features"])

    def test_headless(self):
        result = resolve_product(PRODUCT, HEADLESS_BOARD, REGISTRY)
        self.assertEqual(result["interaction"], {"profile": "headless-key", "layout": "none", "voice_control": True})
        with self.assertRaisesRegex(ValueError, "voice_control"):
            resolve_product(dict(PRODUCT, interaction=dict(PRODUCT["interaction"], voice_control=False)),
                            HEADLESS_BOARD, REGISTRY)
        with self.assertRaisesRegex(ValueError, "P3"):
            resolve_product(PRODUCT, dict(HEADLESS_BOARD, tier="T0"), REGISTRY)

    def test_resolver_rejects_invalid_screen_facts_before_fallback(self):
        for facts in ({"count": 0}, {"count": True}, {"full_ui_capable": 0}):
            with self.subTest(facts=facts), self.assertRaisesRegex(ValueError, "peripherals.display"):
                resolve_product(PRODUCT, dict(SCREEN_BOARD, peripherals={"display": facts}), REGISTRY)

    def test_display_content_is_independent_of_panel_count_and_touch(self):
        for value in (None, True, [], "unknown"):
            product = dict(PRODUCT, interaction=dict(PRODUCT["interaction"], display_content=value))
            self.assertRegex(validate_product(product, "doorbell", REGISTRY)[0], "P1.*display_content")
        for count, capable, touch, profile, content in (
            (1, True, True, "touch-full", "full"), (1, True, True, "touch-full", "eyes"),
            (1, True, True, "touch-full", "custom"), (1, False, True, "touch-full", "status"),
            (2, False, False, "display-key", "eyes"), (2, False, False, "display-key", "custom"),
            (1, False, False, "display-key", "status"), (0, None, False, "headless-key", "none"),
        ):
            with self.subTest(content=content, count=count, touch=touch):
                board = copy.deepcopy(SCREEN_BOARD if touch else OLED_BOARD) if count else HEADLESS_BOARD
                if count:
                    board["peripherals"] = {"display": {"count": count, "full_ui_capable": capable}}
                ui = dict(PRODUCT["interaction"], profile=profile, display_content=content)
                product = dict(PRODUCT, interaction=ui)
                self.assertEqual(validate_product(product, "doorbell", REGISTRY), [])
                resolved = resolve_product(product, board, REGISTRY)["interaction"]
                self.assertEqual((resolved["profile"], resolved["display_content"]), (profile, content))

    def test_explicit_display_requirements_never_silently_downgrade(self):
        limited = dict(OLED_BOARD, peripherals={"display": {"count": 2, "full_ui_capable": False}})
        for board, profile, content in (
            (limited, "touch-full", None), (limited, "display-key", "full"),
            (dict(SCREEN_BOARD, peripherals=limited["peripherals"]), "touch-full", "full"),
            (SCREEN_BOARD, "touch-full", "full"),
            (dict(OLED_BOARD, peripherals={"display": {"full_ui_capable": True}}), "touch-full", "full"),
            (HEADLESS_BOARD, "touch-full", "full"), (HEADLESS_BOARD, "display-key", "eyes"),
            (HEADLESS_BOARD, "headless-key", "custom"), (SCREEN_BOARD, "headless-key", "status"),
        ):
            with self.subTest(profile=profile, content=content, board=board):
                ui = dict(PRODUCT["interaction"], profile=profile)
                if content:
                    ui["display_content"] = content
                with self.assertRaisesRegex(ValueError, "P5.*interaction"):
                    resolve_product(dict(PRODUCT, interaction=ui), board, REGISTRY)

    def test_voice_fallback_uses_selected_profile_inputs(self):
        board = dict(SCREEN_BOARD, keys=[])
        for profile in ("display-key", "headless-key", "touch-full"):
            with self.subTest(profile=profile):
                ui = {"profile": profile, "layout": "none" if profile == "headless-key" else "compact",
                      "voice_control": False}
                product = dict(PRODUCT, interaction=ui)
                if profile != "touch-full":
                    with self.assertRaisesRegex(ValueError, "voice_control"):
                        resolve_product(product, board, REGISTRY)
                keyed = dict(board, keys=[{"name": "main", "role": "user", "software_readable": True}])
                effective = resolve_product(product, keyed if profile != "touch-full" else board, REGISTRY)
                self.assertFalse(effective["interaction"]["voice_control"])

    def test_full_content_requires_visible_layout(self):
        board = dict(SCREEN_BOARD, peripherals={"display": {"full_ui_capable": True}})
        ui = dict(PRODUCT["interaction"], display_content="full", layout="none")
        with self.assertRaisesRegex(ValueError, "P5.*layout"):
            resolve_product(dict(PRODUCT, interaction=ui), board, REGISTRY)

    def test_resolver_honours_default_and_selected_variant(self):
        display = {"presence": "required", "kind": "color-lcd", "full_ui_capable": True}
        board = dict(SCREEN_BOARD, peripherals={"display": display}, variants=[
            {"name": "standard", "default": False},
            {"name": "small", "default": True, "peripherals": {"display": dict(display, full_ui_capable=False)}},
        ])
        product = dict(PRODUCT, interaction=dict(PRODUCT["interaction"], display_content="full"))
        original = copy.deepcopy(board)
        with self.assertRaisesRegex(ValueError, "P5.*full_ui_capable"):
            resolve_product(product, board, REGISTRY)
        self.assertEqual(resolve_product(product, board, REGISTRY, variant="standard")["interaction"]["display_content"],
                         "full")
        self.assertEqual(board, original)

    def test_declared_hardware_only_keys_require_voice_without_touch(self):
        for keys in ([], [{"name": "reset", "role": "system", "software_readable": False}]):
            board = dict(OLED_BOARD, keys=keys)
            ui = {"profile": "display-key", "layout": "compact"}
            product = dict(PRODUCT, interaction=ui)
            self.assertTrue(resolve_product(product, board, REGISTRY)["interaction"]["voice_control"])
            ui["voice_control"] = False
            with self.assertRaisesRegex(ValueError, "voice_control"):
                resolve_product(product, board, REGISTRY)

    def test_large_layout_needs_both_axes(self):
        for width, height, expected in ((480, 480, "large"), (320, 480, "compact"), (480, 320, "compact")):
            board = dict(SCREEN_BOARD, peripherals={"display": {"width": width, "height": height}})
            resolved = resolve_product(PRODUCT, board, REGISTRY)
            self.assertEqual(resolved["interaction"]["layout"], expected)
            self.assertEqual(resolved["interaction"]["profile"], "touch-full")

    def test_invalid_choices_fail_before_board_selection(self):
        for change in ({"required_features": "call"}, {"optional_features": [None]},
                       {"interaction": {"profile": [], "layout": "compact"}},
                       {"plugins": ["lua", "lua"]}, {"arbitration": {"policy": []}}):
            self.assertTrue(validate_product(dict(PRODUCT, **change), "doorbell", REGISTRY))


if __name__ == "__main__":
    unittest.main()
