#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Lock the shared ABI used by the embedded Linux terminal."""
import copy
import os
import shlex
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import tirtc_sources as sdk  # noqa: E402


class TerminalContracts(unittest.TestCase):
    def test_optional_ports_have_a_record_and_compile_in_c_and_cpp(self):
        import json
        import check_port_contract as contract

        stored = json.loads((ROOT / "port/contract.json").read_text(encoding="utf-8"))
        optional = stored["optional_interfaces"]
        self.assertEqual(optional, contract.optional_interfaces())
        self.assertIn("xiaotai_port_camera", optional["av.h"]["symbols"])
        self.assertIn("xiaotai_port_pcm", optional["av.h"]["symbols"])
        self.assertIn("xiaotai_port_display", optional["panel.h"]["symbols"])
        self.assertNotIn("local.h", optional)
        mandatory = {name for group in stored["groups"].values() for name in group}
        for entry in optional.values():
            self.assertFalse(mandatory.intersection(entry["symbols"]))
        unit = "".join(f'#include "xiaotai/port/{name}"\n' for name in optional)
        for lang, cc, mode in (("c", "CC", "-std=c11"), ("c++", "CXX", "-std=c++17")):
            subprocess.run([*shlex.split(os.environ.get(cc, "cc" if lang == "c" else "c++")),
                            mode, "-Werror", "-fsyntax-only", "-Iport/include", "-Iport/host/include",
                            "-x", lang, "-"], cwd=ROOT, input=unit, text=True, check=True)

    def test_existing_formats_and_opt_in(self):
        probe = r'''
#include "xiaotai/hal.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/framework.h"
#include "xiaotai/resource_lease.h"
_Static_assert(XIAOTAI_CAMERA_H264 == (1u << 4), "H.264 ABI");
_Static_assert(XIAOTAI_CAMERA_NV12 == (1u << 5), "separate NV12 bit");
_Static_assert(XIAOTAI_FRAME_ALAW_16K == 3 && XIAOTAI_FRAME_OPUS_16K == 4, "frame ABI");
_Static_assert(XIAOTAI_RTC_AUDIO_ALAW_16K == 3 && XIAOTAI_RTC_AUDIO_OPUS_16K == 4, "RTC ABI");
static xiaotai_err_t (*const flush_store)(uint32_t) = xiaotai_storage_flush;
int main(void) {
    xiaotai_rtc_caps_t legacy = {0};
    xiaotai_camera_frame_t frame = {.key = false};
    return legacy.terminal_opus_16k || legacy.alaw_16k_up_opus_16k_down ||
           frame.key || !flush_store;
}
'''
        headers = ("port", "port/host", "hal", "core/media", "net/rtc", "common/framework")
        subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Werror", "-fsyntax-only", "-xc",
                        *(f"-I{x}/include" for x in headers), "-"],
                       cwd=ROOT, input=probe, text=True, check=True)

    def test_linux_is_an_explicit_release_only(self):
        data = sdk.load()
        entry = sdk.package(data, "rockchip-rv1103-linux")
        self.assertEqual(entry["abi"], "armv7-uclibc-hard-float")
        self.assertIn(entry, sdk.entries(data))
        for other in data["development"] + data["vendored"]:
            self.assertNotIn(other, sdk.entries(data))
            self.assertEqual(sdk.package(data, other["id"]), other)
        for field, value in (("chip", "esp32p4"), ("toolchain", "gcc"),
                             ("sha256", "short"), ("path", "../bad"),
                             ("id", data["development"][0]["id"])):
            bad = copy.deepcopy(data)
            bad["linux_packages"][0][field] = value
            with self.subTest(field=field), self.assertRaises(sdk.SourceError):
                sdk.validate(bad)


if __name__ == "__main__":
    unittest.main()
