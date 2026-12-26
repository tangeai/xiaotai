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
        for name in ("pcm.h", "camera.h", "display.h", "touch.h", "chip.h", "stream.h", "codec.h", "tensor.h"):
            text = (ROOT / "port/include/xiaotai/port" / name).read_text("utf-8")
            self.assertNotRegex(text, r"wpa_supplicant|wlan0|control_path|state_director|run_director|"
                                      r"media_active|RTC/AI|XT_NV12_(?:WIDTH|HEIGHT)|APP_KWS_MODEL_(?:INPUT|OUTPUT)_|\b3136u?\b")
        self.assertFalse((ROOT / "hal/include/xiaotai/panel.h").exists())
        panel = (ROOT / "hal/include/xiaotai/board_ops.h").read_text("utf-8")
        self.assertNotIn("xiaotai_managed_", panel)
        self.assertIn("const xiaotai_touch_t *xiaotai_managed_touch(",
                      (ROOT / "hal/adapters/managed_parts.h").read_text("utf-8"))
        self.assertFalse((ROOT / "hal/include/xiaotai/integrated_av.h").exists())
        self.assertNotIn("xt_hal_touch_t", panel)
        self.assertNotRegex(panel, r"xiaotai_(?:ui_surface|live_input)")

    def test_optional_caps_are_discovered_without_new_mandatory_exports(self):
        import json

        stored = json.loads((ROOT / "port/contract.json").read_text(encoding="utf-8"))
        mandatory = {name for group in stored["groups"].values() for name in group}
        self.assertNotIn("xiaotai_port_launch", mandatory)
        self.assertFalse(any("tensor" in name for name in mandatory))
        self.assertIn("xiaotai_port_launch(", (ROOT / "port/linux/launch.h").read_text("utf-8"))
        for header in ("entry.h", "av.h", "panel.h", "wifi.h", "wifi_types.h", "scaler.h", "kws_model.h", "inference.h"):
            self.assertFalse((ROOT / "port/include/xiaotai/port" / header).exists())
        lookup = {
            "hal/src/panel.c": ("integrated_part", ("DISPLAY", "TOUCH")),
            "hal/src/integrated_av.c": ("integrated_part", ("PCM", "CAMERA")),
            "hal/src/scaler.c": ("integrated_processor", ("CODEC",)),
            "hal/src/tensor.c": ("integrated_processor", ("TENSOR",)),
        }
        for path, (query, capabilities) in lookup.items():
            bodies = (ROOT / path).read_text("utf-8")
            for capability in capabilities:
                context = r"ctx,\s*" if query == "integrated_part" else ""
                self.assertRegex(bodies, rf"\b{query}\(\s*{context}XIAOTAI_CHIP_{capability},", path)
            self.assertNotRegex(bodies, r"xt_(?:av|pcm|camera|panel)_|xiaotai_port_(?:camera|pcm|display)")
        tensor = (ROOT / "port/include/xiaotai/port/tensor.h").read_text("utf-8")
        self.assertIn("xiaotai_tensor_ops_t", tensor)
        self.assertNotRegex(tensor, r"xt_port_|TFLite|rknn|KWS|person|threshold")
        for old in ("inference.h", "wake_inference.h"):
            self.assertFalse((ROOT / "hal/include/xiaotai" / old).exists())
        unit = "".join(f'#include "xiaotai/port/{name}.h"\n' for name in ("chip", "codec", "stream", "tensor", "pcm", "camera", "display", "touch"))
        unit += "".join(f'#include "xiaotai/{name}.h"\n' for name in
                        ("board_ops", "hal", "hal_tensor", "hal_video_decoder"))
        for lang, cc, mode in (("c", "CC", "-std=c11"), ("c++", "CXX", "-std=c++17")):
            subprocess.run([*shlex.split(os.environ.get(cc, "cc" if lang == "c" else "c++")),
                            mode, "-Werror", "-fsyntax-only", "-Ihal/include", "-Iport/include", "-Iport/host/include",
                            "-x", lang, "-"], cwd=ROOT, input=unit, text=True, check=True)

    def test_cxx_caller_uses_c_linkage_and_existing_camera_bits(self):
        headers = """
#include "xiaotai/board_ops.h"
#include "managed_parts.h"
#include "chip_linux.h"
#include "launch.h"
#include "xiaotai/hal_tensor.h"
#include "panel_driver.h"
"""
        provider = headers + """
_Static_assert(XIAOTAI_CAMERA_H264 == (1u << 4), "existing H.264 ABI");
_Static_assert(XIAOTAI_CAMERA_NV12 == (1u << 5), "separate NV12 bit");
const xiaotai_touch_t *xiaotai_managed_touch(void *ctx, size_t index)
{ (void)ctx; (void)index; return NULL; }
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id) { (void)id; return NULL; }
xiaotai_err_t xiaotai_hal_tensor_close(xiaotai_hal_tensor_t *model) { (void)model; return 17; }
int xt_panel_brightness(int n) { return n; }
int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run)
{ (void)argc; (void)argv; (void)run; return 19; }
"""
        caller = headers + """
int main() {
    if (xiaotai_port_launch(0, nullptr, nullptr) != 19) return 1;
    return xiaotai_managed_touch(nullptr, 0) != nullptr || xiaotai_chip_query(0) != nullptr ||
           xiaotai_hal_tensor_close(nullptr) != 17 || xt_panel_brightness(47) != 47;
}
"""
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        opts = ["-Werror", "-Ihal/adapters", "-Iport/linux", "-Iport/linux/include", "-Ihal/include", "-Iport/include", "-Iport/host/include"]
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
