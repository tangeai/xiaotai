"""product.json 的 P1～P7：参考样例通过，每条规则至少一个越界反例被打回。"""

import copy
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from firmware.product_registry import load_interaction_registry, validate_product  # noqa: E402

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
LEGACY_BOARD = {
    "schema_version": 1, "id": "legacy-board", "capabilities": ["audio", "display", "touch"],
    "variants": [{"name": "default", "default": True,
                  "interaction_profile": "touch-full", "layout_profile": "compact"}],
}
BOARDS = {b["id"]: b for b in (SCREEN_BOARD, HEADLESS_BOARD, OLED_BOARD, LEGACY_BOARD)}

PRODUCT = {
    "schema_version": 1,
    "id": "doorbell-screen-board",
    "board": "screen-board",
    "tier": "T2",
    "applications": ["doorbell", "companion"],
    "home": "doorbell",
    "features": ["call", "ai_talk", "video_call"],
    "interaction": {"profile": "touch-full", "layout": "compact", "voice_control": True},
    "arbitration": {"policy": "phone", "ring_timeout_s": 30},
    "plugins": ["lua"],
}
HEADLESS = {
    "schema_version": 1,
    "id": "intercom-mini",
    "board": "headless-board",
    "tier": "T1",
    "applications": ["voice_terminal"],
    "home": "voice_terminal",
    "features": ["call", "ai_talk"],
    "interaction": {"profile": "headless-key", "layout": "none", "voice_control": True},
}
OLED = {
    "schema_version": 1,
    "id": "oled-mini",
    "board": "oled-board",
    "tier": "T1",
    "applications": ["companion"],
    "home": "companion",
    "features": ["call", "ai_talk"],
    "interaction": {"profile": "display-key", "layout": "compact", "voice_control": True},
    "plugins": [],
}


def check(product, **changes):
    data = copy.deepcopy(product)
    for key, value in changes.items():
        if value is None:
            data.pop(key, None)
        else:
            data[key] = value
    return validate_product(data, data.get("id", ""), BOARDS, REGISTRY)


class ProductRegistryTest(unittest.TestCase):
    def assertRule(self, errors, rule, fragment):
        self.assertTrue(any(e.startswith(rule) and fragment in e for e in errors), errors)

    def test_valid_products_pass(self):
        self.assertEqual(check(PRODUCT), [])
        self.assertEqual(check(HEADLESS), [])
        self.assertEqual(check(OLED), [])

    def test_repository_reference_sample_passes(self):
        boards = {}
        for path in (REPO / "boards").glob("*/*/board.json"):
            data = json.loads(path.read_text(encoding="utf-8"))
            boards[data["id"]] = data
        samples = sorted((REPO / "products").glob("*/product.json"))
        self.assertTrue(samples)
        for path in samples:
            with self.subTest(product=path.parent.name):
                data = json.loads(path.read_text(encoding="utf-8"))
                self.assertEqual(validate_product(data, path.parent.name, boards, REGISTRY), [])

    def test_p1_format(self):
        self.assertRule(check(PRODUCT, home=None), "P1", "home")
        self.assertRule(check(PRODUCT, home="settings"), "P1", "home 必须是")
        self.assertRule(check(PRODUCT, board="no-such-board"), "P1", "不存在")
        self.assertRule(check(PRODUCT, schema_version=2), "P1", "schema_version")
        self.assertRule(check(PRODUCT, theme="dark"), "P1", "不认识的字段")
        self.assertRule(validate_product(copy.deepcopy(PRODUCT), "other-dir", BOARDS, REGISTRY),
                        "P1", "目录名")

    def test_p2_no_hardware_facts(self):
        self.assertRule(check(PRODUCT, speaker={"pa_pin": 46}), "P2", "speaker.pa_pin")
        self.assertRule(check(PRODUCT, capabilities=["display"]), "P2", "capabilities")
        self.assertRule(check(PRODUCT, applications=["doorbell", "es8311-tuner"]), "P2", "器件型号")

    def test_p3_tier_not_above_board(self):
        self.assertRule(check(PRODUCT, tier="T3"), "P3", "高于板子")
        self.assertRule(check(PRODUCT, tier="T9"), "P3", "T1、T2、T3")

    def test_p4_board_must_have_capabilities(self):
        errors = check(HEADLESS, features=["call", "video_call"])
        self.assertRule(errors, "P4", "video_call 需要板子具备：camera")
        screen_on_headless = check(HEADLESS, interaction={"profile": "touch-full", "layout": "none"})
        self.assertRule(screen_on_headless, "P4", "touch-full 需要板子具备")
        self.assertRule(check(PRODUCT, features=["call", "teleport"]), "P4", "未登记的功能")

    def test_p4_schema1_board_must_match_default_variant(self):
        product = dict(PRODUCT, board="legacy-board", tier="T2", plugins=[],
                       features=["call"], id="doorbell-legacy-board")
        self.assertEqual(check(product), [])
        mismatch = check(product, interaction={"profile": "touch-full", "layout": "large"})
        self.assertRule(mismatch, "P4", "layout_profile")

    def test_p5_interaction_fallback(self):
        self.assertRule(check(HEADLESS, interaction={"profile": "headless-key", "layout": "compact"}),
                        "P5", "layout 必须是 none")
        self.assertRule(check(HEADLESS, interaction={"profile": "headless-key", "layout": "none",
                                                     "voice_control": False}),
                        "P5", "必须启用 voice_control")
        # 无屏但有按键时允许关闭语音控制，按键覆盖情况交检查 Skill 核对。
        boards = dict(BOARDS, **{"headless-board": dict(HEADLESS_BOARD, capabilities=["audio", "buttons"])})
        data = dict(HEADLESS, interaction={"profile": "headless-key", "layout": "none", "voice_control": False})
        self.assertEqual(validate_product(data, data["id"], boards, REGISTRY), [])

    def test_p5_text_oled_takes_the_compact_display(self):
        # 单色小屏 + 一个按键、无触摸：按键导航 + 精简显示（Y5 交互降级）。
        self.assertRule(check(OLED, interaction={"profile": "display-key", "layout": "large"}),
                        "P5", "text-oled")
        self.assertRule(check(OLED, interaction={"profile": "touch-full", "layout": "compact"}),
                        "P4", "touch-full 需要板子具备：touch")
        self.assertEqual(check(OLED, interaction={"profile": "eyes-key", "layout": "compact"}), [])

    def test_p6_t1_takes_no_plugins(self):
        self.assertRule(check(OLED, plugins=["lua"]), "P6", "T1 产品不带插件")
        self.assertRule(check(OLED, plugins=["lua"]), "P6", "不低于 T2")
        self.assertRule(check(HEADLESS, plugins=["python"]), "P6", "T1 产品不带插件")

    def test_p6_lua_needs_screen_and_t2(self):
        self.assertRule(check(HEADLESS, plugins=["lua"]), "P6", "lua")
        self.assertRule(check(PRODUCT, tier="T1"), "P6", "不低于 T2")
        self.assertRule(check(PRODUCT, plugins=["python"]), "P6", "未登记的插件")

    def test_p7_arbitration(self):
        self.assertRule(check(PRODUCT, arbitration={"policy": "interrupt"}), "P7", "未登记")
        self.assertRule(check(PRODUCT, arbitration={"policy": "phone", "ring_timeout_s": 0}),
                        "P7", "正整数")
        self.assertEqual(check(PRODUCT, arbitration=None), [])


if __name__ == "__main__":
    unittest.main()
