"""Exercise the production serializer at the HTTP transport boundary."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DesktopVoiceProfile(unittest.TestCase):
    def test_call_capabilities(self):
        for video in (0, 1):
            self.check_profile(video)

    def check_profile(self, video):
        source = (ROOT / "platforms/desktop/src/desktop_thing_http.c").read_text()
        start = source.index("bool desktop_thing_voice_profile(")
        end = source.index("\n}", start) + 2
        harness = """
#include "desktop_thing_http.h"
#include "xiaotai_media_contract.h"
#include <stdio.h>
#include <string.h>
typedef struct { char bytes[32]; size_t size; } response_t;
static bool request_authorized(const char *service, const char *token, const char *path,
                               const char *body, response_t *response) {
    if (strcmp(path, "/v1/device/profile")) return false;
    puts(body);
    return false; /* Stop at the transport boundary. */
}
typedef void cJSON;
#define cJSON_ParseWithLengthOpts(...) NULL
#define response_code(json) (-1)
#define cJSON_Delete(json) ((void)0)
""" + source[start:end] + """
int main(void) {
    desktop_thing_services_t services = {0};
    for (int i = 0; i < 4; ++i)
        desktop_thing_voice_profile(&services, "test", i & 1, i & 2);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "profile"
            subprocess.run(["cc", "-std=c11", f"-DXIAOTAI_DESKTOP_VIDEO={video}", "-I", ROOT / "platforms/desktop/include",
                            "-I", ROOT / "product/include", ROOT / "product/src/xiaotai_media_contract.c",
                            "-x", "c", "-", "-o", binary], input=harness, text=True, check=True)
            rows = subprocess.check_output([binary], text=True).splitlines()
        self.assertEqual(len(rows), 4)
        for i, row in enumerate(rows):
            profiles = json.loads(row)["profiles"]
            if video and i == 3:
                stream = profiles["stream"]
                self.assertEqual((stream["up_audio_streamid"], stream["up_video_streamid"],
                                  stream["down_audio_streamid"]), (10, 11, 14))
                self.assertEqual(stream["up_video_mt"], ["h264"])
                self.assertEqual(stream["down_audio_mt"], ["alaw"])
                self.assertEqual(stream["camera_rotation"], 0)
                self.assertNotIn("watch_lease_v1", stream)
            else:
                self.assertNotIn("stream", profiles)
            if i == 3:
                if video:
                    self.assertEqual(profiles["call"]["up_video_mt"], ["mjpeg"])
                    self.assertEqual(profiles["call"]["down_video_mt"], ["mjpeg"])
                    v = profiles["voip"]
                    self.assertEqual((v["up_video_mt"], v["down_video_mt"]), ("h264", "h264"))
                    self.assertEqual((v["camera_rotation"], v["down_video_rotation"]), (270, 0))
                    self.assertEqual(v["video_res_mode"], "auto")
                    self.assertEqual((v["screen_width"], v["screen_height"]), (640, 480))
                    self.assertEqual(v["up_audio_mt"], "alaw")
                    self.assertEqual(v["down_audio_mt"], "alaw")
                    continue
                self.assertEqual(profiles["voip"], {
                    "up_video_mt": "none", "down_video_mt": "none",
                    "up_audio_mt": "alaw", "down_audio_mt": "alaw",
                    "audio_rate": 8000, "audio_channels": 1, "calling_timeout_sec": 30,
                })
            else:
                self.assertNotIn("voip", profiles)
            self.assertEqual(profiles["call"], {
                "up_video_mt": [], "down_video_mt": [],
                "up_audio_mt": ["alaw"] if i & 1 else [],
                "down_audio_mt": ["alaw"] if i & 2 else [],
                "audio_rate": 8000, "audio_channels": 1,
            })


if __name__ == "__main__":
    unittest.main()
