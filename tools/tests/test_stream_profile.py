# SPDX-License-Identifier: MIT
"""The opt-in stream must preserve the existing control and frame interfaces."""
import hashlib
import os
import re
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INCLUDES = [f"-I{name}/include" for name in
            ("port", "port/host", "core/media", "net/rtc", "net/rtc/tirtc")]
HEADERS = """
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai/media_audio_format.h"
"""


class StreamProfile(unittest.TestCase):
    def test_privacy_frames(self):
        source = (ROOT / "core/media/stream/black_h264.h").read_text(encoding="utf-8")
        expected = {
            "1280x720": "a07d4bdc2b3809fd4b81076dc5e3dabf49c3c5c2abf6c9178db5533cab04ade9",
            "720x960": "7023bedd32080e2c41a229b43e67e8d5b5e5014481f9e4dbdb2f7022a0675697",
            "960x720": "e39f5c7f366166a9d0bac1c5b6b8b1e4feb89a266eac4cea7402110baa9af4ce",
        }
        frames = re.findall(r"black_(\d+x\d+)\[\]\s*=\s*\{([^}]+)", source)
        self.assertCountEqual([size for size, _ in frames], list(expected))
        for size, body in frames:
            with self.subTest(size=size):
                data = bytes(int(v, 16) for v in re.findall(r"0x([a-fA-F0-9]{2})", body))
                units = [u for u in re.split(rb"\x00\x00\x00?\x01", data) if u]
                types = [u[0] & 31 for u in units]
                self.assertLess(types.index(7), types.index(8))
                self.assertLess(types.index(8), types.index(5))
                self.assertNotIn(1, types)
                sps = units[types.index(7)][1:].replace(b"\x00\x00\x03", b"\x00\x00")
                self.assertEqual(66, sps[0])  # Constrained Baseline, progressive 4:2:0.
                bits = iter("".join(f"{byte:08b}" for byte in sps[3:]))

                def ue():
                    zeros = 0
                    while next(bits) == "0":
                        zeros += 1
                    return int("1" + "".join(next(bits) for _ in range(zeros)), 2) - 1

                ue()  # seq_parameter_set_id
                ue()  # log2_max_frame_num_minus4
                self.assertEqual(2, ue())  # pic_order_cnt_type
                ue()  # max_num_ref_frames
                next(bits)  # gaps_in_frame_num_value_allowed_flag
                width, height = 16 * (ue() + 1), 16 * (ue() + 1)
                self.assertEqual("1", next(bits))  # frame_mbs_only_flag
                next(bits)  # direct_8x8_inference_flag
                if next(bits) == "1":
                    width -= 2 * (ue() + ue())
                    height -= 2 * (ue() + ue())
                self.assertEqual(size, f"{width}x{height}")
                self.assertEqual(expected[size], hashlib.sha256(data).hexdigest())

    def test_legacy_defaults_and_c_linkage(self):
        provider = HEADERS + """
_Static_assert(XIAOTAI_FRAME_ALAW_16K == 3 && XIAOTAI_FRAME_OPUS_16K == 4, "standard tags");
_Static_assert(XIAOTAI_RTC_AUDIO_ALAW_16K == 3 && XIAOTAI_RTC_AUDIO_OPUS_16K == 4, "RTC tags");
_Static_assert(XIAOTAI_OPUS_16K_DOWN_SAMPLES == 320, "standard downlink");
_Static_assert(XIAOTAI_AUDIO_UP_PCMA_8K == 0 && XIAOTAI_AUDIO_DOWN_PCMA_8K == 0, "default pair");
xiaotai_media_status_t xiaotai_media_prepare_audio_profile(uint64_t generation,
    const xiaotai_media_config_t *cfg, xiaotai_playback_policy_t policy,
    xiaotai_h264_profile_t profile, xiaotai_media_audio_pair_t formats)
{
    (void)generation; (void)cfg; (void)policy; (void)profile;
    return formats.up == XIAOTAI_AUDIO_UP_OPUS_16K ? XIAOTAI_MEDIA_TIMEOUT : XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_playback_progress(
    uint64_t generation, bool end, bool *drained, uint64_t *completed)
{
    (void)generation; (void)end;
    return drained && completed ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_INVALID;
}
"""
        client = HEADERS + """
int main() {
    xiaotai_rtc_caps_t caps{};
    xiaotai_rtc_tirtc_config_t rtc{};
    xiaotai_media_audio_pair_t formats{};
    xiaotai_media_config_t cfg{};
    if (caps.opus_16k_duplex || caps.alaw_16k_up_opus_16k_down || rtc.opus_16k ||
        formats.up || formats.down || xiaotai_media_prepare_audio_profile(
            1, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE, formats) != XIAOTAI_MEDIA_OK) return 1;
    formats = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    return xiaotai_media_prepare_audio_profile(2, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE,
        formats) != XIAOTAI_MEDIA_TIMEOUT ||
        xiaotai_media_playback_progress(2, false, nullptr, nullptr) != XIAOTAI_MEDIA_INVALID;
}
"""
        with tempfile.TemporaryDirectory() as folder:
            obj = Path(folder) / "stream.o"
            exe = Path(folder) / "client"
            cc = shlex.split(os.environ.get("CC", "cc"))
            cxx = shlex.split(os.environ.get("CXX", "c++"))
            subprocess.run([*cc, "-std=c11", "-Werror", *INCLUDES, "-c", "-x", "c", "-", "-o", str(obj)],
                           cwd=ROOT, input=provider, text=True, check=True)
            subprocess.run([*cxx, "-std=c++17", "-Werror", *INCLUDES, "-x", "c++", "-", "-x", "none",
                            str(obj), "-o", str(exe)], cwd=ROOT, input=client, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_media_headers_do_not_depend_on_the_display_or_a_vendor(self):
        for name in ("media_control.h", "media_frame.h", "media_audio_format.h"):
            header = (ROOT / "core/media/include/xiaotai" / name).read_text(encoding="utf-8")
            # Shared H.264 modes document 720p in comments; dimensions in a declaration are different.
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.S)
            self.assertNotRegex(code, r"video_view\.h|ui_surface\.h|ui_contract\.h|monitor_view\.h|ui_details\.h|tiRTC\.h|720|512")
            self.assertNotIn("XT_VIDEO_WECHAT", header)


if __name__ == "__main__":
    unittest.main()
