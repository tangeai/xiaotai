"""product.json 的 P1～P7：参考样例通过，每条规则至少一个越界反例被打回。"""

import copy
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_3_0_boundaries as boundaries  # noqa: E402
from firmware.product_registry import load_interaction_registry, resolve_product, validate_product  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
REGISTRY = load_interaction_registry(REPO)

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
    def test_registered_interaction_profiles(self):
        self.assertEqual(set(REGISTRY["profiles"]), {"touch-full", "display-key", "headless-key"})

    def test_pure_products(self):
        paths = sorted((REPO / "products").glob("*/product.json"))
        references = {"companion", "doorbell"}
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
