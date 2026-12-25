#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check optional system-managed peripherals without a vendor SDK."""
import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))


class IntegratedDeviceContract(unittest.TestCase):
    def test_optional_headers_have_no_board_or_model_policy(self):
        for name in ("av.h", "entry.h", "wifi.h", "wifi_types.h", "kws_model.h"):
            text = (ROOT / "port/include/xiaotai/port" / name).read_text("utf-8")
            self.assertNotRegex(text, r"wpa_supplicant|wlan0|control_path|state_director|run_director|"
                                      r"media_active|RTC/AI|XT_NV12_(?:WIDTH|HEIGHT)|APP_KWS_MODEL_(?:INPUT|OUTPUT)_|\b3136u?\b")
        self.assertFalse((ROOT / "hal/include/xiaotai/panel.h").exists())
        panel = (ROOT / "hal/include/xiaotai/board_ops.h").read_text("utf-8")
        self.assertIn("const xiaotai_touch_t *xt_integrated_touch(", panel)
        self.assertNotIn("xt_hal_touch_t", panel)
        self.assertNotRegex(panel, r"xiaotai_(?:ui_surface|live_input)")

    def test_optional_ports_have_a_record_and_compile_in_c_and_cpp(self):
        import json
        import check_port_contract as contract

        stored = json.loads((ROOT / "port/contract.json").read_text(encoding="utf-8"))
        optional = stored["optional_interfaces"]
        self.assertEqual(optional, contract.optional_interfaces())
        self.assertIn("xiaotai_chip_query", optional["av.h"]["symbols"])
        self.assertNotIn("xiaotai_port_camera", optional["av.h"]["symbols"])
        self.assertNotIn("xiaotai_port_pcm", optional["av.h"]["symbols"])
        self.assertNotIn("xiaotai_port_display", optional["panel.h"]["symbols"])
        self.assertNotIn("local.h", optional)
        self.assertIn("xt_port_kws_model_infer", optional["kws_model.h"]["symbols"])
        self.assertNotIn("app_kws_model_infer", optional["kws_model.h"]["symbols"])
        mandatory = {name for group in stored["groups"].values() for name in group}
        for entry in optional.values():
            self.assertFalse(mandatory.intersection(entry["symbols"]))
        unit = "".join(f'#include "xiaotai/port/{name}"\n' for name in optional)
        unit += "".join(f'#include "xiaotai/{name}.h"\n' for name in
                        ("board_ops", "integrated_av", "inference", "scaler", "wake_inference"))
        for lang, cc, mode in (("c", "CC", "-std=c11"), ("c++", "CXX", "-std=c++17")):
            subprocess.run([*shlex.split(os.environ.get(cc, "cc" if lang == "c" else "c++")),
                            mode, "-Werror", "-fsyntax-only", "-Ihal/include", "-Iport/include", "-Iport/host/include",
                            "-x", lang, "-"], cwd=ROOT, input=unit, text=True, check=True)

    def test_cxx_caller_uses_c_linkage_and_existing_camera_bits(self):
        headers = """
#include "xiaotai/board_ops.h"
#include "xiaotai/port/av.h"
#include "xiaotai/port/kws_model.h"
#include "xiaotai/port/panel.h"
"""
        provider = headers + """
_Static_assert(XIAOTAI_CAMERA_H264 == (1u << 4), "existing H.264 ABI");
_Static_assert(XIAOTAI_CAMERA_NV12 == (1u << 5), "separate NV12 bit");
const xiaotai_touch_t *xt_integrated_touch(void *ctx, size_t index)
{ (void)ctx; (void)index; return NULL; }
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id) { (void)id; return NULL; }
int xt_port_kws_model_init(void) { return 17; }
int xt_panel_brightness(int n) { return n; }
"""
        caller = headers + """
int main() {
    return xt_integrated_touch(nullptr, 0) != nullptr || xiaotai_chip_query(0) != nullptr ||
           xt_port_kws_model_init() != 17 || xt_panel_brightness(47) != 47;
}
"""
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        opts = ["-Werror", "-Ihal/include", "-Iport/include", "-Iport/host/include"]
        with tempfile.TemporaryDirectory() as folder:
            obj = Path(folder) / "provider.o"
            exe = Path(folder) / "caller"
            subprocess.run([*cc, "-std=c11", *opts, "-c", "-x", "c", "-", "-o", str(obj)],
                           input=provider, cwd=ROOT, text=True, check=True)
            subprocess.run([*cxx, "-std=c++17", *opts, "-x", "c++", "-", "-x", "none", str(obj),
                            "-o", str(exe)], input=caller, cwd=ROOT, text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
