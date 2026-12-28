# SPDX-License-Identifier: MIT
"""Validate launcher storage identifiers and run the generated Wi-Fi factory."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen  # noqa: E402
from firmware import board_codegen, board_smoke, board_wiring, product_build  # noqa: E402


def source():
    return dict(partition="boot_store", namespace="shared", keys=["network_name", "network_access"])


class LauncherWifiTest(unittest.TestCase):
    def test_direct_validation_without_jsonschema(self):
        board = board_smoke.new_board(ROOT)
        wiring = board["wiring"]
        self.assertNotIn("launcher_wifi", wiring)
        board_wiring.validate(board)
        wiring["launcher_wifi"] = source()
        board_wiring.validate(board)
        for value in (None, [], {}, {"partition": "boot"}, dict(source(), extra=True),
                      dict(source(), partition="x" * 16), dict(source(), namespace="name\n"),
                      dict(source(), namespace=None), dict(source(), partition="a\0b"),
                      dict(source(), keys=["", "access"]), dict(source(), keys=["only"]),
                      dict(source(), keys=["first", "first"]), dict(source(), keys=["one", "two", "three"]),
                      dict(source(), keys=["name", 3]), dict(source(), keys="ab"),
                      dict(source(), keys=["name", "a/b"]), dict(source(), keys=["name", "value\n"])):
            with self.subTest(value=value), self.assertRaises(board_wiring.WiringError) as caught:
                wiring["launcher_wifi"] = value
                board_wiring.validate(board)
            self.assertTrue(caught.exception.path.startswith("/wiring/launcher_wifi"))
        hosted = gen.read_json(ROOT / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json")
        board_wiring.validate(hosted)
        hosted["wiring"]["launcher_wifi"] = source()
        with self.assertRaises(board_wiring.WiringError):
            board_wiring.validate(hosted)

    def test_linux_route_does_not_acquire_launcher_storage(self):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            self.skipTest("strict contract test requires jsonschema")
        schema = gen.read_json(ROOT / "boards/schema/board.schema.json")
        validator = Draft202012Validator({"$ref": "#/$defs/linuxWiring", "$defs": schema["$defs"]})
        wiring = dict(devices=dict(network=dict(driver="hosted", coprocessor="radio")))
        validator.validate(wiring)
        self.assertFalse(validator.is_valid(dict(wiring, launcher_wifi=source())))

    def test_companion_and_doorbell(self):
        board = board_smoke.new_board(ROOT)
        board["wiring"]["launcher_wifi"] = source()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "board.json"
            path.write_text(json.dumps(board), encoding="ascii")
            for product in ("companion", "doorbell"):
                files = gen.render(ROOT, path, ROOT / "products" / product / "product.json")
                code = files["xiaotai_board_gen.c"].decode("ascii")
                self.assertIn('.store = "boot_store",', code)
                self.assertIn('.space = "shared",', code)
                self.assertIn('.ssid_key = "network_name",', code)
                self.assertIn('.password_key = "network_access",', code)
                self.assertIn("XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL", code)

    def test_generated_entry_with_real_wifi_adapter(self):
        board = board_smoke.new_board(ROOT)
        product = dict(features=[], interaction=dict(profile="headless-key", voice_control=False))
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            recorder = work / "recorder.c"
            recorder.write_text(RECORDER, encoding="ascii")
            exe = work / "wifi"
            for declared in (False, True):
                if declared:
                    board["wiring"]["launcher_wifi"] = source()
                selected = product_build.select(board, product)
                (work / "xiaotai_board_gen.c").write_bytes(board_codegen.render(selected, gen.c_string))
                subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                                "-Ihal/include", "-Ihal/drivers/include", "-Iport/include",
                                "-Ihal/drivers/assembly", "-Iport/esp-idf/include",
                                "hal/adapters/network_wifi.c", recorder, "-o", exe], check=True, cwd=ROOT)
                subprocess.run([exe, str(int(declared))], check=True)


RECORDER = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai_board_gen.c"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/mem.h"

static int reads, queries;
static xiaotai_err_t second_result;
static bool open_network;

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t size)
{
    (void)kind;
    return calloc(n, size);
}
xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *c, xiaotai_i2c_bus_t **out)
{
    static int bus;
    assert(xiaotai_output_query == xiaotai_chip_query);
    (void)c;
    *out = (xiaotai_i2c_bus_t *)&bus;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    (void)bus; (void)address;
    return XIAOTAI_ERR_NOT_FOUND;
}
static xiaotai_err_t get_str(const char *store, const char *space, const char *key,
                             char *out, size_t capacity, uint32_t timeout_ms)
{
    assert(!strcmp(store, "boot_store") && !strcmp(space, "shared") && timeout_ms);
    bool second = reads++ % 2 != 0;
    assert(!strcmp(key, second ? "network_access" : "network_name"));
    if (second && second_result != XIAOTAI_OK) return second_result;
    snprintf(out, capacity, "%s", second ? (open_network ? "" : "mock-b") : "mock-a");
    return XIAOTAI_OK;
}
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_kv_ro_ops_t ops = {.get_str = get_str};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_KV_RO, .major = 1,
        .ops = &ops, .ops_size = sizeof(ops),
    };
    assert(id == XIAOTAI_CHIP_KV_RO);
    ++queries;
    return &cap;
}
static void line(void *ctx, const char *text)
{
    (void)ctx;
    assert(!strstr(text, "mock-"));
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    int declared = atoi(argv[1]);
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    assert(board->init(NULL) == XIAOTAI_OK);
    const xiaotai_network_t *net = board->network(NULL, 0);
    assert(net && !!net->launcher_network == declared && queries == declared && !reads);
    if (declared) {
        char name[32], value[64];
        const xiaotai_err_t results[] = {XIAOTAI_OK, XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_TIMEOUT, XIAOTAI_OK};
        for (size_t i = 0; i < sizeof(results) / sizeof(results[0]); ++i) {
            second_result = results[i];
            open_network = i == 3;
            assert(net->launcher_network(net->self, name, sizeof(name), value, sizeof(value)) == second_result);
            if (second_result == XIAOTAI_OK) {
                assert(!strcmp(name, "mock-a") && !strcmp(value, open_network ? "" : "mock-b"));
            } else {
                assert(!name[0] && !value[0]);
            }
        }
        assert(reads == 8);
    }
    board->report(NULL, line, NULL);
    free(net->self);
    return 0;
}
'''


if __name__ == "__main__":
    unittest.main()
