#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the pinned AP station lifecycle against a mock lwIP interface list."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get("SDK_DIR", ROOT / ".tools/bk_avdk_smp-release-v3.1.1.10"))
SOURCE = Path("ap/components/bk_wifi/src/wifi_api.c")
TOOLS = ROOT / "firmware/beken/app/tools"
PATCH = TOOLS / "patches/bk-avdk-sta-netif.patch"
PIN = "398cab28b938e69ba2071a597daf00845dd080b6"


class StationRejoin(unittest.TestCase):
    @unittest.skipUnless((SDK / SOURCE).exists(), "requires pinned BK-AVDK checkout")
    def test_rejoin_keeps_station_enumerable(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / SOURCE
            file.parent.mkdir(parents=True)
            file.write_bytes(subprocess.check_output(["git", "show", f"{PIN}:{SOURCE}"], cwd=SDK))
            if PATCH.name in (TOOLS / "build.sh").read_text():
                subprocess.run(["git", "apply", str(PATCH)], cwd=tmp, check=True)
            source = file.read_text()
            functions = [re.search(r"bk_err_t bk_wifi_sta_" + op + r"\(void\).*?\n}", source, re.S)[0]
                         for op in ("stop", "start")]
            harness = r"""
#include <stdbool.h>
#define CONFIG_LWIP 1
#define WIFI_STA_STARTED_BIT 1
#define BK_OK 0
#define BK_ERR_WIFI_STA_NOT_CONFIG -1
#define WDRV_LOGD(...)
#define WDRV_LOGI(...)
#define wdrv_reset_sta_link_state(...)
#define wifi_sta_is_configured() true
#define wifi_sta_is_started() (s_wifi_state_bits & WIFI_STA_STARTED_BIT)
#define wifi_lock()
#define wifi_unlock()
#define wifi_clear_state_bit(bit) (s_wifi_state_bits &= ~(bit))
#define wifi_set_state_bit_locked(bit) (s_wifi_state_bits |= (bit))
#define wifi_sta_init_global_config()
#define bk_wifi_sta_connect()
#define bk_wifi_sta_disconnect() (ip_up = false)
#define host_wlan_remove_netif() (listed = false)
typedef int bk_err_t;
enum { STA_STOP, STA_START };
static bool listed = true, ip_up;
static unsigned s_wifi_state_bits;
static int wifi_send_com_api_cmd(int op, int arg) {
    ip_up = op == STA_START;
    return BK_OK;
}
"""
            main = """
int main(void) {
    for (int i = 0; i < 4; ++i) {
        if (bk_wifi_sta_start() || !ip_up) return 1;
        if (!listed) return 2;
        if (bk_wifi_sta_stop() || ip_up) return 3;
    }
    return 0;
}
"""
            binary = Path(tmp) / "sta"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", binary], text=True,
                           input=harness + "\n".join(functions) + main, check=True)
            self.assertEqual(subprocess.run([binary]).returncode, 0, "STA missing after rejoin")


if __name__ == "__main__":
    unittest.main()
