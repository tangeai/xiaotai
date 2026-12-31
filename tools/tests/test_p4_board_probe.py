"""Allowlisted SDK transport logging contracts and 43C v2 board probe identity."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

from test_s3_product_regressions import ROOT, function, run_c

sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402

SDK = ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c"


class Probe(unittest.TestCase):
    def test_transport_formats_filter_before_varargs_and_log_only_numbers(self):
        code = function(SDK.read_text(), "sdk_transport_log")
        run_c(r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
static const char *TAG="probe";
static char output[512];
#define ESP_LOGI(tag,...) do{(void)(tag);snprintf(output,sizeof(output),__VA_ARGS__);}while(0)
#define ESP_LOGE ESP_LOGI
''' + code + r'''
static void emit(const char *fmt,...) {va_list ap;va_start(ap,fmt);sdk_transport_log(fmt,ap);va_end(ap);}
int main(void) {
 emit(NULL);emit("unknown secret %s");assert(!output[0]);
 emit("(%s:%d) peer_connection_tgtrp_init ok ice=%p mtu=%u poll_segments=%u pacing=%u send_buffer_max=%zu",
 "secret",12,(void*)1,1200U,8U,99U,(size_t)2097152);
 assert(strstr(output,"proto=TGMP") && strstr(output,"mtu=1200") && strstr(output,"poll_segments=8") && strstr(output,"2097152"));
 assert(!strstr(output,"secret") && !strstr(output,"ice="));
 emit("(%s:%d) peer_connection_kcp_init ikcp_nodelay(%d %d %d %d) sndwnd=%d mtu=%d",
 "secret",1,1,20,2,1,128,1200);
 assert(strstr(output,"proto=KCP") && strstr(output,"interval_ms=20"));
 emit("(%s:%d) peer_connection_tgtrp_init failed ice=%p ret=%d mtu=%u poll_segments=%u send_buffer_max=%zu",
 "secret",1,(void*)1,-35,1200U,8U,(size_t)99);
 assert(strstr(output,"init-failed") && strstr(output,"rc=-35"));
}
''')

    def test_v2_manifest_hardware_ir_and_generated_probe_match_43c(self):
        manifest = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        board = json.loads(manifest.read_text(encoding="utf-8"))
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["id"], "waveshare-esp32p4-touch-lcd-43c-v10")
        self.assertEqual(board["project_dir"], "firmware/esp-idf/app")
        ir_rel = board["evidence"]["hardware_ir"]
        self.assertEqual(ir_rel, "docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/hardware-ir.json")
        ir = json.loads((ROOT / ir_rel).read_text(encoding="utf-8"))
        self.assertEqual(ir["soc"]["target"], "esp32p4")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            self.assertEqual(gen.run(ROOT, manifest, product, out, False), [])
            code = (out / "xiaotai_board_gen.c").read_text(encoding="ascii")
            self.assertIn('.model = "waveshare-esp32p4-touch-lcd-43c-v10"', code)
            self.assertIn('.profile_chip = "ESP32-P4"', code)
            self.assertRegex(code, r"xiaotai_camera_csi_config_t camera = \{[^}]*\.rotation = 1,")
            self.assertRegex(code, r"xiaotai_display_st7701_config_t display = \{[^}]*\.rotation = 90,")
            self.assertIn("xiaotai_i2c_bus_probe(s_i2c, (uint8_t)a)", code)


if __name__ == "__main__":
    unittest.main()
