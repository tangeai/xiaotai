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
