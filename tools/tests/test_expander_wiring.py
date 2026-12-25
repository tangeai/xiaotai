# SPDX-License-Identifier: MIT
"""Expander and level-driven backlight on an invented S3, not a board registration."""
from contextlib import contextmanager
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build  # noqa: E402
from firmware import board_codegen, board_smoke, board_wiring as wiring, external_project  # noqa: E402

# Runs the generated init() with every factory replaced by a recorder, then
# flips each switch and prints what reaches the expander.
RECORDER = r'''
#include "xiaotai_board_gen.c"

static const xiaotai_audio_es8311_config_t *amp;
static xiaotai_audio_es8311_config_t audio_config;
static xiaotai_camera_dvp_config_t camera_config;
static int opened;

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out)
{
    static int bus;
    (void)c;
    *out = (xiaotai_i2c_bus_t *)&bus;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *b, uint8_t a) { (void)b; (void)a; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_gpio_expander_pca9557_open(const xiaotai_gpio_expander_pca9557_config_t *c,
                                                 xiaotai_gpio_expander_pca9557_t **out)
{
    static int chip;
    printf("open %02x %02x %02x %d\n", c->address, c->outputs, c->levels, c->bus == s_i2c);
    *out = (xiaotai_gpio_expander_pca9557_t *)&chip;
    opened = 1;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_gpio_expander_pca9557_write(xiaotai_gpio_expander_pca9557_t *e, uint8_t line, bool high)
{
    printf("line %d %d %d\n", line, high, e == s_expander);
    return XIAOTAI_ERR_TIMEOUT;
}
#define PART(name, type) \
    xiaotai_err_t xiaotai_##name##_create(const xiaotai_##name##_config_t *c, const type **out) \
    { \
        static const type part; \
        (void)c; \
        *out = &part; \
        return opened ? XIAOTAI_OK : XIAOTAI_FAIL; \
    } \
    void xiaotai_##name##_report(const type *p, xiaotai_hal_write_fn_t w, void *x) { (void)p; (void)w; (void)x; }
PART(button_gpio, xiaotai_input_t)
PART(network_wifi, xiaotai_network_t)
xiaotai_err_t xiaotai_display_st7789_create(const xiaotai_display_st7789_config_t *c, const xiaotai_display_t **out)
{
    static const xiaotai_display_t part;
    printf("display %d %d %d %d\n", c->cs_pin, c->backlight_pin, (int)c->backlight_hz, c->backlight_active_low);
    *out = &part;
    return opened ? XIAOTAI_OK : XIAOTAI_FAIL;
}
void xiaotai_display_st7789_report(const xiaotai_display_t *p, xiaotai_hal_write_fn_t w, void *x)
{ (void)p; (void)w; (void)x; }
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *c, const xiaotai_audio_input_t **in,
                                          const xiaotai_audio_output_t **out)
{
    static const xiaotai_audio_input_t mic;
    static const xiaotai_audio_output_t speaker;
    audio_config = *c;
    amp = &audio_config;
    *in = &mic;
    *out = &speaker;
    return opened ? XIAOTAI_OK : XIAOTAI_FAIL;
}
void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *p, xiaotai_hal_write_fn_t w, void *x)
{ (void)p; (void)w; (void)x; }
xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *c, const xiaotai_camera_t **out)
{
    static const xiaotai_camera_t part;
    camera_config = *c;
    *out = &part;
    return opened ? XIAOTAI_OK : XIAOTAI_FAIL;
}
void xiaotai_camera_dvp_report(const xiaotai_camera_t *p, xiaotai_hal_write_fn_t w, void *x)
{ (void)p; (void)w; (void)x; }

int main(void)
{
    if (xiaotai_board_selected()->init(NULL) != XIAOTAI_OK) return 1;
    int errors = 0;
    for (int on = 1; on >= 0; --on) {
        errors += xiaotai_board_spi_lcd_select(on) == XIAOTAI_ERR_TIMEOUT;
        errors += amp->amp_pin == -1 && amp->amp(amp->amp_ctx, on) == XIAOTAI_ERR_TIMEOUT;
        errors += camera_config.power(camera_config.power_ctx, on) == XIAOTAI_ERR_TIMEOUT;
    }
    printf("errors %d\n", errors);
    return 0;
}
'''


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

    def run_table(self, board):
        """Generate the board table, run its init() and switches, return what the parts saw."""
        wiring.validate(board)
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            table = work / "xiaotai_board_gen.c"
            table.write_bytes(board_codegen.render(board, json.dumps))
            board_smoke.compile_board(ROOT, table, work)
            source = work / "recorder.c"
            source.write_text(RECORDER, encoding="ascii")
            cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
            program = work / "recorder.exe"
            includes = ["hal/include", "hal/drivers/include", "hal/drivers/camera/include", "port/include"]
            subprocess.run([*([cc] if cc else [sys.executable, "-m", "ziglang", "cc"]), "-std=c11", "-Wall", "-Wextra",
                            "-Werror", *["-I" + str(ROOT / path) for path in includes], "-I" + str(work),
                            "-o", str(program), str(source)], check=True)
            return subprocess.run([str(program)], check=True, capture_output=True, text=True).stdout.splitlines()

    def test_switches_reach_their_lines(self):
        self.assertEqual(self.run_table(self.board), [
            "open 19 07 05 1", "display -1 42 0 1",
            "line 0 0 1", "line 1 1 1", "line 2 0 1",
            "line 0 1 1", "line 1 0 1", "line 2 1 1", "errors 6"])

    def test_polarity_and_line_come_from_the_board(self):
        self.cs.update(line=5)
        del self.cs["external_pullup"]
        self.d["audio"]["amp_pin"].update(line=0, active_low=True, external_pullup=True)
        self.d["camera"]["power_pin"].update(line=7, active_low=False)
        self.chip.update(address=0x1c, outputs=0xa1)
        self.assertEqual(self.run_table(self.board), [
            "open 1c a1 21 1", "display -1 42 0 1",
            "line 5 0 1", "line 0 0 1", "line 7 1 1",
            "line 5 1 1", "line 0 1 1", "line 7 0 1", "errors 6"])

    def test_a_line_nobody_uses_leaves_no_switch(self):
        self.d["audio"]["amp_pin"] = 48
        del self.d["camera"]["power_pin"]
        self.chip["outputs"] = 1
        wiring.validate(self.board)
        code = board_codegen.render(self.board, json.dumps).decode("ascii")
        self.assertIn(".amp_pin = 48,", code)
        self.assertIn(".levels = 1,", code)
        for absent in ("switch_amp", "switch_camera", ".power ="):
            self.assertNotIn(absent, code)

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
        wiring.validate(board)
        code = board_codegen.render(board, json.dumps).decode("ascii")
        self.assertIn(".backlight_hz = 0,", code)
        self.assertNotIn("expander", code)
        self.assertNotIn("backlight_mode", code)

    def test_reject_bad_wiring(self):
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
