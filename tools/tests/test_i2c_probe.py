# SPDX-License-Identifier: MIT
"""Exercise generated I2C bus selection and device address fallback."""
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
import generate_3_0_config as gen  # noqa: E402
from firmware import board_smoke, board_wiring  # noqa: E402


def sample():
    board = board_smoke.new_board(ROOT)
    board.update(target="esp32s31", tier="T2")
    board["resources"].update(psram_bytes=16777216)
    board["peripherals"]["display"].update(kind="color-lcd", part="CO5300", width=480, height=480, color_bits=16)
    board["capabilities"].append("touch")
    board["peripherals"]["touch"] = dict(presence="required", part="CST9217/CST9220")
    wiring = board["wiring"]
    wiring["hooks"] = ["init"]
    wiring["devices"]["audio"].pop("alternate_address")
    wiring["devices"]["display"] = dict(driver="co5300", cs_pin=50, reset_pin=44, transfer_pixels=11520,
                                        touch_address=0x5a, touch_hz=400000)
    buses = wiring["buses"]
    buses["i2c"].update(port=1, sda_pin=56, scl_pin=3)
    buses["qspi"] = dict(spi_host=1, sclk_pin=42, data_pins=[36, 51, 35, 9], hz=40000000)
    buses["i2c_probe"] = dict(bus=dict(port=0, sda_pin=0, scl_pin=1, hz=400000, pullup=True),
                               addresses=[0x69, 0x55], swap_qspi_clock_reset=True)
    return board


def compile_recorder(work, generated, recorder):
    (work / "xiaotai_board_gen.c").write_bytes(generated)
    src = work / "recorder.c"
    src.write_text(recorder, encoding="ascii")
    exe = work / "probe"
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
    subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Ihal/include",
                    "-Ihal/drivers/include", "-Ihal/drivers/assembly", "-Iport/esp-idf/include",
                    "hal/drivers/tests/pcm/board_stub.c", "-Iport/include", src, "-o", exe], check=True, cwd=ROOT)
    return exe


class ProbeTest(unittest.TestCase):
    def test_schema_limits_swap_to_a_connected_qspi_display(self):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            self.skipTest("strict contract test requires jsonschema")
        schema = Draft202012Validator(gen.read_json(ROOT / "boards/schema/board.schema.json"))
        board = sample()
        schema.validate(board)
        wiring = board["wiring"]
        probe = wiring["buses"]["i2c_probe"]
        probe["swap_qspi_clock_reset"] = False
        self.assertFalse(schema.is_valid(board))
        probe["swap_qspi_clock_reset"] = True
        del wiring["devices"]["display"]
        self.assertFalse(schema.is_valid(board))
        oled = board_smoke.new_board(ROOT)
        oled["target"] = "esp32s3"
        oled["wiring"]["buses"].update(i2c_probe=probe, qspi=wiring["buses"]["qspi"])
        oled["wiring"]["buses"]["i2c"]["port"] = 1
        self.assertFalse(schema.is_valid(oled))
        del probe["swap_qspi_clock_reset"]
        schema.validate(oled)

    def test_wiring_without_jsonschema(self):
        board_wiring.validate(sample())
        for changes in (dict(addresses=[]), dict(addresses=[8, 8]), dict(addresses=[7]), dict(addresses=[120]),
                        dict(addresses=[True]), dict(addresses=[{}]), dict(retries=1), dict(bus=None),
                        dict(swap_qspi_clock_reset=False), dict(swap_qspi_clock_reset=1)):
            with self.subTest(changes=changes), self.assertRaises(board_wiring.WiringError):
                board = sample()
                board["wiring"]["buses"]["i2c_probe"].update(changes)
                board_wiring.validate(board)
        for changes in (dict(port=1), dict(hz=0), dict(sda_pin=26), dict(scl_pin=37),
                        dict(scl_pin=0), dict(scl_pin=56)):
            with self.subTest(changes=changes), self.assertRaises(board_wiring.WiringError):
                board = sample()
                board["wiring"]["buses"]["i2c_probe"]["bus"].update(changes)
                board_wiring.validate(board)
        board = sample()
        board["wiring"]["devices"]["display"]["reset_pin"] = -1
        with self.assertRaises(board_wiring.WiringError):
            board_wiring.validate(board)
        del board["wiring"]["devices"]["display"], board["wiring"]["buses"]["qspi"]
        with self.assertRaisesRegex(board_wiring.WiringError, "swap requires"):
            board_wiring.validate(board)
        for target in ("esp32s3", "esp32c3", "esp32c6"):
            board = board_smoke.new_board(ROOT)
            board["target"] = target
            probe = dict(bus=dict(port=1, sda_pin=18, scl_pin=19, hz=100000, pullup=False), addresses=[8])
            board["wiring"]["buses"]["i2c_probe"] = probe
            if target == "esp32s3":
                board["wiring"]["buses"]["i2c"]["sda_pin"] = 11
                board_wiring.validate(board)
                probe["swap_qspi_clock_reset"] = True
            error = "swap requires" if target == "esp32s3" else "probe requires two"
            with self.subTest(target=target), self.assertRaisesRegex(board_wiring.WiringError, error):
                board_wiring.validate(board)

    def test_probe_pins_remain_owned(self):
        catalog = ROOT / "boards/schema"
        chip = gen.read_json(catalog / "chips.json")["chips"]["esp32s31"]
        devices = gen.read_json(catalog / "devices.json")["devices"]
        for pin, kind in ((0, "PIN_CONFLICT"), (56, "PIN_CONFLICT"), (26, "RESERVED_PIN"), (37, "STRAPPING_PIN")):
            board = sample()
            board["wiring"]["buses"]["i2c_probe"]["bus"]["scl_pin"] = pin
            errors = []
            build.check_wiring(board, chip, devices, lambda key, path, *_: errors.append((key, path)))
            self.assertIn((kind, "/wiring/buses/i2c_probe/bus/scl_pin"), errors)

    def test_generated_init(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            manifest = work / "board.json"
            (work / "board_hooks.c").write_text("/* supplied by the recorder */", encoding="ascii")
            for mode in ("swap", "fixed", "headless"):
                board = sample()
                if mode == "fixed":
                    del board["wiring"]["buses"]["i2c_probe"]["swap_qspi_clock_reset"]
                manifest.write_text(json.dumps(board), encoding="ascii")
                product_id = "doorbell" if mode == "fixed" else "companion"
                product = gen.read_json(ROOT / "products" / product_id / "product.json")
                if mode == "headless":
                    product["interaction"].update(profile="headless-key", layout="none")
                selection = work / "product.json"
                selection.write_text(json.dumps(product), encoding="ascii")
                exe = compile_recorder(work, gen.render(ROOT, manifest, selection)["xiaotai_board_gen.c"], RECORDER)
                for case in ("first", "second", "none", "open-probe", "open-default", "timeout", "fault"):
                    with self.subTest(mode=mode, case=case):
                        subprocess.run([exe, mode, case], check=True)

    def test_c3_alternate_addresses_only_after_nack(self):
        files = gen.render(ROOT, ROOT / "boards/xmini/c3-v3/board.json", ROOT / "products/companion/product.json")
        with tempfile.TemporaryDirectory() as tmp:
            exe = compile_recorder(Path(tmp), files["xiaotai_board_gen.c"], ADDRESS_RECORDER)
            for answers, expected in (
                ("ok ok", "3c display=3c 18 audio=18 ok"),
                ("timeout ok", "3c timeout"),
                ("nack timeout", "3c 3d timeout"),
                ("nack nack", "3c 3d not-found"),
                ("nack ok ok", "3c 3d display=3d 18 audio=18 ok"),
                ("ok timeout ok", "3c display=3c 18 timeout"),
                ("ok nack timeout", "3c display=3c 18 19 timeout"),
                ("ok nack nack", "3c display=3c 18 19 not-found"),
                ("ok nack ok", "3c display=3c 18 19 audio=19 ok"),
                ("fault ok", "3c fault"),
                ("ok nack fault", "3c display=3c 18 19 fault"),
            ):
                with self.subTest(answers=answers):
                    run = subprocess.run([exe, *answers.split()], check=True, capture_output=True, text=True)
                    self.assertEqual(run.stdout.strip(), expected)


ADDRESS_RECORDER = r'''
#include <stdio.h>
#include <string.h>
#include "xiaotai_board_gen.c"

static char **answers;
struct xiaotai_i2c_bus { int port; };
xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out)
{
    static xiaotai_i2c_bus_t bus;
    bus.port = c->port;
    *out = &bus;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    printf("%02x ", (unsigned)address);
    if (!bus || !*answers) return XIAOTAI_ERR_INVALID_STATE;
    const char *answer = *answers++;
    if (!strcmp(answer, "ok")) return XIAOTAI_OK;
    if (!strcmp(answer, "nack")) return XIAOTAI_ERR_NOT_FOUND;
    if (!strcmp(answer, "timeout")) return XIAOTAI_ERR_TIMEOUT;
    return !strcmp(answer, "fault") ? XIAOTAI_FAIL : XIAOTAI_ERR_INVALID_ARG;
}
xiaotai_err_t xiaotai_display_ssd1306_create(const xiaotai_display_ssd1306_config_t *c, const xiaotai_display_t **out)
{
    static const xiaotai_display_t panel;
    printf("display=%02x ", (unsigned)c->address);
    *out = &panel;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *c,
                                         const xiaotai_audio_input_t **in, const xiaotai_audio_output_t **out)
{
    (void)in; (void)out;
    printf("audio=%02x ", (unsigned)c->address);
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *c, const xiaotai_input_t **out)
{ (void)c; (void)out; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *c, const xiaotai_network_t **out)
{ (void)c; (void)out; return XIAOTAI_OK; }
#define REPORT(name, type) \
    void xiaotai_##name##_report(const type *p, xiaotai_hal_write_fn_t w, void *x) \
    { (void)p; (void)w; (void)x; }
REPORT(button_gpio, xiaotai_input_t)
REPORT(display_ssd1306, xiaotai_display_t)
REPORT(audio_es8311, xiaotai_audio_input_t)
REPORT(network_wifi, xiaotai_network_t)
int main(int argc, char **argv)
{
    (void)argc;
    answers = argv + 1;
    xiaotai_err_t result = xiaotai_board_selected()->init(NULL);
    puts(result == XIAOTAI_OK ? "ok" : result == XIAOTAI_ERR_NOT_FOUND ? "not-found" :
         result == XIAOTAI_ERR_TIMEOUT ? "timeout" : result == XIAOTAI_FAIL ? "fault" : "unexpected");
    return 0;
}
'''


RECORDER = r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_board_gen.c"
#include "xiaotai/drivers/display_co5300.h"

struct xiaotai_i2c_bus { int port; };
static struct xiaotai_i2c_bus ports[] = {{0}, {1}};
static const char *mode, *scenario;
static int opens, probes, hooks, panels, audio, reports;
static bool ack, reporting;
#define CASE(name) (strcmp(scenario, name) == 0)

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out)
{
    assert(!hooks && c->port == opens && opens < 2);
    if (opens == 0) {
        assert(!probes && c->sda_pin == 0 && c->scl_pin == 1);
        if (CASE("open-probe")) return XIAOTAI_ERR_NO_MEM;
    } else {
        assert(!ack && probes == 2 && c->sda_pin == 56 && c->scl_pin == 3);
        if (CASE("open-default")) return XIAOTAI_ERR_INVALID_STATE;
    }
    *out = &ports[opens++];
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    if (reporting) {
        assert(bus && bus->port < opens);
        return XIAOTAI_ERR_NOT_FOUND;
    }
    assert(!hooks && bus == &ports[0] && probes < 2 && address == (probes ? 0x55 : 0x69));
    ++probes;
    if (CASE("timeout")) return XIAOTAI_ERR_TIMEOUT;
    if (CASE("fault") && probes == 2) return XIAOTAI_FAIL;
    return (CASE("first") || (CASE("second") && probes == 2)) ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)
{
    assert(bus == &ports[!ack] && probes == (CASE("first") ? 1 : 2));
    ++hooks;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_display_co5300_create(const xiaotai_display_co5300_config_t *c, const xiaotai_display_t **out)
{
    static const xiaotai_display_t part;
    bool swap = ack && strcmp(mode, "swap") == 0;
    assert(hooks == 1 && c->sclk_pin == (swap ? 44 : 42) && c->reset_pin == (swap ? 42 : 44));
    assert(c->touch_bus == &ports[!ack] && c->touch_address == 0x5a);
    ++panels;
    *out = &part;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *c,
                                          const xiaotai_audio_input_t **in, const xiaotai_audio_output_t **out)
{
    static const xiaotai_audio_input_t mic;
    static const xiaotai_audio_output_t speaker;
    assert(hooks == 1 && c->bus == &ports[!ack]);
    ++audio;
    *in = &mic;
    *out = &speaker;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *c, const xiaotai_network_t **out)
{
    static const xiaotai_network_t wifi;
    assert(hooks == 1 && c);
    *out = &wifi;
    return XIAOTAI_OK;
}
#define REPORT(name, type) \
    void xiaotai_##name##_report(const type *p, xiaotai_hal_write_fn_t w, void *x) \
    { (void)w; (void)x; assert(p && reporting); }
REPORT(display_co5300, xiaotai_display_t)
REPORT(audio_es8311, xiaotai_audio_input_t)
REPORT(network_wifi, xiaotai_network_t)
static void line(void *ctx, const char *text)
{
    (void)ctx;
    if (strstr(text, "i2c0 (sda 0, scl 1,")) reports |= 1;
    if (strstr(text, "i2c1 (sda 56, scl 3,")) reports |= 2;
}
int main(int argc, char **argv)
{
    assert(argc == 3);
    mode = argv[1];
    scenario = argv[2];
    ack = CASE("first") || CASE("second");
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    xiaotai_err_t result = board->init(NULL);
    if (ack || CASE("none")) {
        assert(result == XIAOTAI_OK && hooks == 1 && audio == 1 && opens == (ack ? 1 : 2));
        assert(panels == (strcmp(mode, "headless") != 0));
        reporting = true;
        board->report(NULL, line, NULL);
        assert(reports == (ack ? 1 : 3));
    } else {
        assert(!hooks && !audio && !panels);
        if (CASE("open-probe")) assert(result == XIAOTAI_ERR_NO_MEM && !opens && !probes);
        if (CASE("open-default")) assert(result == XIAOTAI_ERR_INVALID_STATE && opens == 1 && probes == 2);
        if (CASE("timeout")) assert(result == XIAOTAI_ERR_TIMEOUT && opens == 1 && probes == 1);
        if (CASE("fault")) assert(result == XIAOTAI_FAIL && opens == 1 && probes == 2);
    }
    return 0;
}
'''


if __name__ == "__main__":
    unittest.main()
