# SPDX-License-Identifier: MIT
"""Expander and level-driven backlight on an invented S3, not a board registration."""
from contextlib import contextmanager
from itertools import product as combinations
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
from firmware import board_codegen, board_smoke, board_wiring as wiring, external_project, product_build  # noqa: E402

# Runs the generated init() with every factory replaced by a recorder, then
# flips each switch the product keeps and prints what reaches the expander.
RECORDER = r'''
#include "xiaotai_board_gen.c"

static int opened;

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out)
{
    static int bus;
    (void)c;
    *out = (xiaotai_i2c_bus_t *)&bus;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *b, uint8_t a) { (void)b; (void)a; return XIAOTAI_ERR_NOT_FOUND; }
int bus_register_backlight_shutdown(int pin, bool active_low)
{
    (void)pin;
    (void)active_low;
    return XIAOTAI_OK;
}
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
#ifdef HAS_DISPLAY
xiaotai_err_t xiaotai_display_st7789_create(const xiaotai_display_st7789_config_t *c, const xiaotai_display_t **out)
{
    static const xiaotai_display_t part;
    printf("display %d %d %d %d\n", c->cs_pin, c->backlight_pin, (int)c->backlight_hz, c->backlight_active_low);
    *out = &part;
    return opened ? XIAOTAI_OK : XIAOTAI_FAIL;
}
void xiaotai_display_st7789_report(const xiaotai_display_t *p, xiaotai_hal_write_fn_t w, void *x)
{ (void)p; (void)w; (void)x; }
#endif
#ifdef HAS_AUDIO
static const xiaotai_audio_es8311_config_t *amp;
static xiaotai_audio_es8311_config_t audio_config;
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
#endif
#ifdef HAS_CAMERA
static xiaotai_camera_dvp_config_t camera_config;
xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *c, const xiaotai_camera_t **out)
{
    static const xiaotai_camera_t part;
    camera_config = *c;
    *out = &part;
    return opened ? XIAOTAI_OK : XIAOTAI_FAIL;
}
void xiaotai_camera_dvp_report(const xiaotai_camera_t *p, xiaotai_hal_write_fn_t w, void *x)
{ (void)p; (void)w; (void)x; }
#endif

int main(void)
{
    if (xiaotai_board_selected()->init(NULL) != XIAOTAI_OK) return 1;
    int errors = 0;
    for (int on = 1; on >= 0; --on) {
#ifdef HAS_DISPLAY
        errors += xiaotai_board_spi_lcd_select(on) == XIAOTAI_ERR_TIMEOUT;
#endif
#ifdef HAS_AUDIO
        errors += amp->amp_pin == -1 && amp->amp(amp->amp_ctx, on) == XIAOTAI_ERR_TIMEOUT;
#endif
#ifdef HAS_CAMERA
        errors += camera_config.power(camera_config.power_ctx, on) == XIAOTAI_ERR_TIMEOUT;
#endif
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


# Expander users: device, wiring field, generated switch.
SWITCHED = (("display", "cs_pin", "xiaotai_board_spi_lcd_select"),
            ("audio", "amp_pin", "switch_amp"),
            ("camera", "power_pin", "switch_camera"))


def expander_config(code):
    """The outputs and first levels in a generated board table."""
    return tuple(int(re.search(rf"\.{name} = (\d+),", code)[1]) for name in ("outputs", "levels"))


def without(left_out):
    """A product that leaves these devices of the board out."""
    features = [] if "camera" in left_out else ["live_view"]
    if "audio" not in left_out:
        features.append("ai_talk")
    return dict(features=features, plugins=[], interaction=dict(
        profile="headless-key" if "display" in left_out else "touch-full", layout="compact",
        voice_control="audio" not in left_out))


class ExpanderContract(unittest.TestCase):
    def setUp(self):
        self.board = sample()
        self.w = self.board["wiring"]
        self.d = self.w["devices"]
        self.lcd = self.d["display"]
        self.cs = self.lcd["cs_pin"]
        self.chip = self.d["gpio_expander"]

    def run_table(self, board, product=None):
        """Generate the board table, run its init() and switches, return what the parts saw."""
        wiring.validate(board)
        if product:
            board = product_build.select(board, product)
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            table = work / "xiaotai_board_gen.c"
            table.write_bytes(board_codegen.render(board, json.dumps))
            board_smoke.compile_board(ROOT, table, work)
            source = work / "recorder.c"
            source.write_text(RECORDER, encoding="ascii")
            cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
            program = work / "recorder.exe"
            includes = ["hal/include", "hal/drivers/include", "hal/drivers/camera/include", "port/include",
                        "hal/drivers/assembly", "port/esp-idf/include"]
            subprocess.run([*([cc] if cc else [sys.executable, "-m", "ziglang", "cc"]), "-std=c11", "-Wall", "-Wextra",
                            "-Werror", *["-I" + str(ROOT / path) for path in includes], "-I" + str(work),
                            *["-DHAS_" + role.upper() for role, _, _ in SWITCHED if role in board["wiring"]["devices"]],
                            "-o", str(program), str(source), str(ROOT / "hal/drivers/tests/pcm/board_stub.c")], check=True)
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

    def test_devices_left_out_of_the_product_stay_off(self):
        """The board still carries them: every line keeps its off level, whoever may switch it later."""
        roles = [role for role, _, _ in SWITCHED]
        for flags in combinations((False, True), repeat=len(roles)):
            left_out = {role for role, flag in zip(roles, flags) if flag}
            for amp_low, camera_low in combinations((False, True), repeat=2):
                self.d["audio"]["amp_pin"]["active_low"] = amp_low
                self.d["camera"]["power_pin"]["active_low"] = camera_low
                wiring.validate(self.board)
                before = json.dumps(self.board)
                kept = product_build.select(self.board, without(left_out))
                self.assertEqual(json.dumps(self.board), before)
                self.assertEqual({role for role in roles if role not in kept["wiring"]["devices"]}, left_out)
                code = board_codegen.render(kept, json.dumps).decode("ascii")
                outputs, levels = expander_config(code)
                self.assertEqual(outputs, 7)
                for role, field, switch in SWITCHED:
                    line = self.d[role][field]
                    with self.subTest(left_out=sorted(left_out), role=role, active_low=line["active_low"]):
                        self.assertEqual(bool(levels >> line["line"] & 1), line["active_low"])
                        self.assertEqual(switch in code, role not in left_out)

    def test_left_out_devices_at_run_time(self):
        lines = {"display": ("line 0 0 1", "line 0 1 1"), "audio": ("line 1 1 1", "line 1 0 1"),
                 "camera": ("line 2 0 1", "line 2 1 1")}
        for left_out in ({"camera"}, {"display"}, {"audio"}, set(lines)):
            kept = [role for role in lines if role not in left_out]
            with self.subTest(left_out=sorted(left_out)):
                self.assertEqual(self.run_table(self.board, without(left_out)), [
                    "open 19 07 05 1", *(["display -1 42 0 1"] if "display" in kept else []),
                    *(lines[role][0] for role in kept), *(lines[role][1] for role in kept),
                    f"errors {2 * len(kept)}"])

    def test_generator_keeps_left_out_devices_off(self):
        """The whole path of an outside board: board.json and product.json in, board table out."""
        doorbell = json.loads((ROOT / "products/doorbell/product.json").read_text(encoding="utf-8"))
        doorbell["optional_features"] = []
        headless = json.loads(json.dumps(doorbell))
        headless["interaction"]["profile"] = "headless-key"
        with tempfile.TemporaryDirectory() as tmp:
            board, product = Path(tmp) / "board.json", Path(tmp) / "product.json"
            board.write_text(json.dumps(self.board), encoding="utf-8")
            for name, data, absent in (("camera", doorbell, ["switch_camera"]),
                                       ("display and camera", headless, ["switch_camera", "spi_lcd_select"])):
                with self.subTest(left_out=name):
                    product.write_text(json.dumps(data), encoding="utf-8")
                    code = gen.render(ROOT, board, product)["xiaotai_board_gen.c"].decode("ascii")
                    self.assertEqual(expander_config(code), (7, 5))
                    self.assertTrue("switch_amp" in code)
                    self.assertEqual([switch for switch in absent if switch in code], [])

    def test_unknown_off_level_is_refused(self):
        """An output without a known user must not be guessed: driving it low could switch a device on."""
        del self.d["camera"]
        with self.assertRaisesRegex(ValueError, "off level"):
            board_codegen.render(self.board, json.dumps)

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

    def test_camera_non_dict_power_pin_does_not_emit_undeclared_switch(self):
        """A direct integer camera power_pin must not be stripped into an undeclared switch_camera."""
        del self.d["gpio_expander"]
        self.lcd["cs_pin"] = 11
        self.d["audio"]["amp_pin"] = 48
        for pin in (10, 0):
            with self.subTest(power_pin=pin), change(self.d["camera"], "power_pin", pin):
                code = board_codegen.render(self.board, json.dumps).decode("ascii")
                self.assertNotIn("switch_camera", code)
                self.assertNotIn(".power =", code)
                self.assertIn(f".power_pin = {pin},", code)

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
                (self.chip, "levels", 0, "unknown fields"),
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
