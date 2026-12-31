#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Lock the shared ABI used by the embedded Linux terminal."""
import copy
import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import tirtc_sources as sdk  # noqa: E402


class TerminalContracts(unittest.TestCase):
    def test_cxx_caller_links_to_c_implementation(self):
        # Parsing the headers alone does not check C linkage.
        headers = '#include "xiaotai/ui_contract.h"\n#include "xiaotai/media_live.h"\n#include "managed_station.h"\n'
        provider = headers + """
xiaotai_err_t xiaotai_media_live_video_copy(uint64_t generation, const xiaotai_ui_surface_buffer_t *dst,
    uint8_t turns, bool cover, uint64_t *sequence, bool *visible)
{
    (void)dst; (void)turns; (void)cover; (void)sequence; (void)visible;
    return generation ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}
xiaotai_err_t xt_managed_station_configure(const char *mac) { (void)mac; return XIAOTAI_OK; }
void xt_managed_station_update(const char *ssid, const char *ip) { (void)ssid; (void)ip; }
void xt_managed_station_detach(void) {}
"""
        consumer = headers + """
int main() {
    xt_managed_station_update("", "");
    xt_managed_station_detach();
    return xt_managed_station_configure("") != XIAOTAI_OK ||
           xiaotai_media_live_video_copy(0, nullptr, 0, false, nullptr, nullptr) != XIAOTAI_ERR_INVALID_ARG;
}
"""
        with tempfile.TemporaryDirectory() as folder:
            tmp = Path(folder)
            includes = ["-Icommon/framework/include", "-Icore/media/include", "-Inet/src", "-Iport/include", "-Iport/host/include"]
            cc = shlex.split(os.environ.get("CC", "cc"))
            cxx = shlex.split(os.environ.get("CXX", "c++"))
            for name, compiler, mode, body in (("provider.c", cc, "-std=c11", provider),
                                                ("consumer.cpp", cxx, "-std=c++17", consumer)):
                (tmp / name).write_text(body, encoding="utf-8")
                subprocess.run([*compiler, mode, *includes, "-c", str(tmp / name),
                                "-o", str(tmp / (name + ".o"))], cwd=ROOT, check=True)
            exe = tmp / "test-link"
            subprocess.run([*cxx, str(tmp / "provider.c.o"), str(tmp / "consumer.cpp.o"),
                            "-o", str(exe)], cwd=ROOT, check=True)
            subprocess.run([str(exe)], check=True)

    def test_ui_views_do_not_embed_books_rosters_or_history(self):
        source = """
#include "xiaotai/ui_contract.h"
#include <stdio.h>
int main(void) {
    printf("%zu %zu %zu\\n", sizeof(xiaotai_ui_snapshot_t),
           sizeof(xiaotai_ui_sound_view_t), sizeof(xiaotai_ui_sound_result_t));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "budget"
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11",
                            "-Icommon/framework/include", "-Iport/include", "-x", "c", "-",
                            "-o", str(exe)], input=source, text=True, cwd=ROOT, check=True)
            sizes = subprocess.check_output([str(exe)], text=True).split()
        for name, used, limit in zip(("panel", "monitor", "detail"), sizes, (4096, 4096, 7168)):
            with self.subTest(name=name):
                self.assertLessEqual(int(used), limit)

    def test_video_layout_belongs_to_the_renderer(self):
        for path in ("common/framework/include/xiaotai/live_types.h",
                     "core/media/include/xiaotai/media_live.h",
                     "port/include/xiaotai/port/codec.h", "hal/include/xiaotai/hal_video_decoder.h"):
            self.assertNotRegex((ROOT / path).read_text("utf-8"),
                                r"720|512|APP_VIDEO_(WIDTH|HEIGHT|STRIDE|BYTES)", path)

    def test_existing_formats_and_opt_in(self):
        probe = r'''
#define XIAOTAI_HAL_AUDIO_TIMING 1
#include "xiaotai/hal.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/resource_lease.h"
_Static_assert(XIAOTAI_PCM_CAPTURE_UNPROCESSED == (1u << 10), "capture mode ABI");
_Static_assert(!(XIAOTAI_PCM_CAPTURE_UNPROCESSED &
    (XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_REFERENCE | XIAOTAI_PCM_VOLUME |
     XIAOTAI_PCM_DISCARD | XIAOTAI_PCM_OBSERVATION | XIAOTAI_PCM_DUPLEX | XIAOTAI_PCM_TDM4 |
     XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP)), "capture mode must not alias existing capabilities");
_Static_assert(_Generic(&xiaotai_hal_audio_open_unprocessed,
    xiaotai_err_t (*)(const xiaotai_audio_input_t *): 1, default: 0), "optional input open signature");
_Static_assert(XIAOTAI_CAMERA_H264 == (1u << 4), "H.264 ABI");
_Static_assert(XIAOTAI_CAMERA_NV12 == (1u << 5), "separate NV12 bit");
_Static_assert(XIAOTAI_FRAME_ALAW_16K == 3 && XIAOTAI_FRAME_OPUS_16K == 4, "frame ABI");
_Static_assert(XIAOTAI_RTC_AUDIO_ALAW_16K == 3 && XIAOTAI_RTC_AUDIO_OPUS_16K == 4, "RTC ABI");
static xiaotai_err_t (*const flush_store)(uint32_t) = xiaotai_kv_flush;
int main(void) {
    xiaotai_rtc_caps_t legacy = {0};
    xiaotai_camera_frame_t frame = {.key = false};
    return legacy.opus_16k_duplex || legacy.alaw_16k_up_opus_16k_down ||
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
