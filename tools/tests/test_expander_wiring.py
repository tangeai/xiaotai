# SPDX-License-Identifier: MIT
"""Contract examples only: an invented S3, not a board registration."""
from contextlib import contextmanager
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build  # noqa: E402
from firmware import board_wiring as wiring, external_project  # noqa: E402


@contextmanager
def change(target, field, value):
    original = target.copy()
    try:
        if value is None:
            del target[field]
        else:
            target[field] = value
        yield
    finally:
        target.clear()
        target.update(original)


def sample():
    board = external_project.scaffold("lcd")
    devices = board["wiring"]["devices"]
    devices["audio"].pop("alternate_address")
    devices["gpio_expander"] = dict(driver="pca9557", address=25, outputs=7)
    devices["display"].update(
        cs_pin=dict(expander="pca9557", line=0, active_low=True, external_pullup=True),
        backlight_mode="gpio", backlight_pin=42, backlight_active_low=True)
    devices["audio"]["amp_pin"] = dict(expander="pca9557", line=1, active_low=False)
    devices["camera"] = dict(driver="dvp", xclk_pin=15, xclk_hz=20000000, xclk_timer=1, xclk_channel=1,
                             data_pins=[16, 17, 18, 19, 20, 21, 38, 39], vsync_pin=40, href_pin=41,
                             pclk_pin=47, power_pin=dict(expander="pca9557", line=2, active_low=True))
    board["peripherals"]["camera"] = dict(presence="required", part="GC2145", codec="mjpeg", width=320, height=240)
    board["capabilities"].append("camera-mjpeg")
    return board


class ExpanderContract(unittest.TestCase):
    def setUp(self):
        self.board = sample()
        self.w = self.board["wiring"]
        self.d = self.w["devices"]
        self.lcd = self.d["display"]
        self.cs = self.lcd["cs_pin"]
        self.chip = self.d["gpio_expander"]

    def test_generation_gate(self):
        wiring.validate_contract(self.board)
        with self.assertRaisesRegex(wiring.WiringError, "not implemented"):
            wiring.validate(self.board)

    def test_shape(self):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            self.skipTest("strict contract tests require jsonschema >= 4.10")
        schema = json.loads((ROOT / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        validator = Draft202012Validator(schema)
        validator.validate(self.board)
        for target, field, bad in (
                (self.d, "gpio_expander", None),
                (self.cs, "line", 8), (self.cs, "external_pullup", False),
                (self.cs, "gpio", 11), (self.chip, "bus", "spi"),
                (self.lcd, "backlight_hz", 5000), (self.lcd, "backlight_timer", 0),
                (self.lcd, "backlight_channel", 0), (self.lcd, "cs_pin", -1)):
            with self.subTest(field=field), change(target, field, bad):
                self.assertFalse(validator.is_valid(self.board))

    def test_gpio_alone_is_not_pwm(self):
        board = external_project.scaffold("lcd")
        lcd = board["wiring"]["devices"]["display"]
        wiring.validate(board)
        lcd.update(backlight_pin=42, backlight_hz=5000)
        wiring.validate(board)
        del lcd["backlight_hz"]
        with self.assertRaisesRegex(wiring.WiringError, "PWM"):
            wiring.validate(board)
        lcd.update(backlight_mode="gpio", backlight_active_low=True)
        wiring.validate_contract(board)
        with self.assertRaisesRegex(wiring.WiringError, "not implemented"):
            wiring.validate(board)

    def test_reject_before_assembly(self):
        for target, field, bad, reason in (
                (self.d, "gpio_expander", None, "missing expander"),
                (self.chip, "bus", "spi", "unknown fields"),
                (self.w["buses"], "i2c", None, "bus set"),
                (self.w["buses"]["i2c"], "hz", 400001, "400000"),
                (self.chip, "address", 24, "reused address"),
                (self.chip, "address", 32, "PCA9557 address"),
                (self.chip, "outputs", 3, "outputs"),
                (self.cs, "line", True, "line"),
                (self.cs, "line", 8, "line"),
                (self.d["camera"]["power_pin"], "line", 1, "duplicate"),
                (self.d["camera"]["power_pin"], "line", 7, "outputs"),
                (self.cs, "external_pullup", None, "pullup"),
                (self.cs, "expander", "other", "reference"),
                (self.cs, "gpio", 11, "reference"),
                (self.lcd, "cs_gpio", 11, "unknown fields"),
                (self.cs, "active_low", False, "active low"),
                (self.lcd, "cs_pin", 11, "outputs"),
                (self.lcd, "cs_pin", -1, "GPIO"),
                (self.lcd, "backlight_hz", 0, "backlight_hz"),
                (self.lcd, "backlight_hz", 1, "PWM"),
                (self.lcd, "backlight_timer", 0, "PWM"),
                (self.lcd, "backlight_channel", 1, "PWM"),
                (self.lcd, "backlight_mode", "pwm", "mode"),
                (self.lcd, "backlight_active_low", None, "polarity"),
                (self.lcd, "backlight_pin", -1, "backlight"),
                (self.d["audio"], "amp_active_low", True, "polarity"),
                (self.w, "hooks", ["init"], "hooks"),
                (self.d["camera"], "power_pin", 10, "reference")):
            with self.subTest(field=field, value=bad), change(target, field, bad):
                with self.assertRaisesRegex(wiring.WiringError, reason):
                    wiring.validate(self.board)

    def test_audio_without_an_amplifier_pin(self):
        """MAX98357A has no amp_pin; the expander then only owns the display and camera lines."""
        self.d["audio"] = dict(driver="inmp441_max98357a", mic_slot=0)
        self.w["buses"]["i2s"] = dict(rx=dict(i2s_port=0, bclk_pin=5, ws_pin=4, din_pin=6),
                                      tx=dict(i2s_port=1, bclk_pin=1, ws_pin=2, dout_pin=7))
        self.board["peripherals"]["microphone"]["part"] = "INMP441"
        self.board["peripherals"]["speaker"]["part"] = "MAX98357A"
        self.chip["outputs"] = 5
        wiring.validate_contract(self.board)
        with change(self.chip, "outputs", 7), self.assertRaisesRegex(wiring.WiringError, "outputs"):
            wiring.validate_contract(self.board)

    def test_startup_pins_stay_guarded(self):
        """A virtual output claims no GPIO, and the shared startup-pin guard still covers native CS."""
        schema = ROOT / "boards/schema"
        chip = json.loads((schema / "chips.json").read_text(encoding="utf-8"))["chips"]["esp32s3"]
        devices = json.loads((schema / "devices.json").read_text(encoding="utf-8"))["devices"]

        def codes():
            found = []
            build.check_wiring(self.board, chip, devices, lambda code, path, *_: found.append((code, path)))
            return found

        path = "/wiring/devices/display/cs_pin"
        self.assertNotIn(path, [entry[1] for entry in codes()])
        for strap in chip["strapping"]:
            with self.subTest(gpio=strap), change(self.lcd, "cs_pin", strap):
                self.assertIn(("STRAPPING_PIN", path), codes())
