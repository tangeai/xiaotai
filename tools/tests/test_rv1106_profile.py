"""Exercise the RK build identity and the actual /v1/device/profile serializer."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
CORE = APP / "vendor/device-core/src"


class RvProfile(unittest.TestCase):
    def test_build_number_rejects_invalid_and_exhausted_counters(self):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp)
            (project / "media/include/rkaiq").mkdir(parents=True)
            deps = project / ".deps"
            deps.mkdir()
            counter = deps / "BUILD_NUMBER"
            for invalid in ["-1", "2x", "2 ", "01", "2147483647", ""]:
                with self.subTest(invalid=invalid):
                    (project / "build/build-number").unlink(missing_ok=True)
                    counter.write_text(invalid)
                    proc = subprocess.run(
                        ["make", "-sf", str(APP / "Makefile"), "UI=0", "MEDIA=media",
                         "build/build-number"], cwd=project, capture_output=True)
                    self.assertNotEqual(proc.returncode, 0)
                    self.assertEqual(counter.read_text(), invalid)
                    self.assertFalse((project / "build/build-number").exists())

    def test_wire_identity_is_independent_of_application_package(self):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp)
            # Exercise the native object rule without requiring Rockchip or MQTT.
            core = project / "vendor/device-core/src"
            core.mkdir(parents=True)
            (project / "scripts").symlink_to(APP / "scripts")
            (project / "Makefile").write_bytes((APP / "Makefile").read_bytes())
            (project / "include").symlink_to(CORE)
            (project / "media/include/rkaiq").mkdir(parents=True)
            flow = (CORE / "device_flow.c").read_text(encoding="utf-8")
            voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
            source = (
                '#include "common.h"\n#include "device_flow.h"\n#include "media_format.h"\n'
                '#include <math.h>\n#include <limits.h>\n#include <assert.h>\n'
                '#undef LOG_W\n#undef LOG_E\n#undef LOG_I\n#define LOG_W(...) ((void)0)\n'
                '#define LOG_E(...) ((void)0)\n#define LOG_I(...) ((void)0)\n'
                + voip[voip.index("static int voip_env_bool("):voip.index("/* Redeclare HTTP")]
                + voip[voip.index("static const AudioFormat *s_voip_up_audio_format;"):
                       voip.index("int voip_refresh_contacts(")]
                + flow[flow.index("static int json_code("):flow.index("static int json_root_str(")]
                + r'''
volatile sig_atomic_t g_stop;
static int replies, status_code, response_code;
#define device_platform_sleep_ms(...) ((void)0)
static int http_post(const char *url, const char *json, const char **headers,
                     int count, StrBuf *body, long *status) {
    assert(!strcmp(url, "https://device.invalid/v1/device/profile"));
    assert(count==1 && !strcmp(headers[0], "Authorization: Bearer fixture"));
    assert(json && strstr(json, "\"profiles\""));
    ++replies;
    *status = status_code;
    sprintf(body->buf, "{\"code\":%d}", response_code);
    return 0;
}
'''
                + flow[flow.index("static int presentation_bool("):]
                + r'''
int main(void) {
    char buf[1536];
    char voip[512];
    for (int video = 0; video <= 1; ++video) {
        assert(!voip_configure_profile("alaw_8khz", "alaw_8khz", "h264", "mjpeg", video));
        assert(!voip_profile_json(voip, sizeof(voip)));
        if (device_media_profile_json(buf, sizeof(buf), "alaw_8khz", "opus_16khz",
                "h264", "mjpeg", video, voip, NULL)) return 1;
        puts(buf);
        replies=0;
        status_code=response_code=200;
        assert(!report_device_media("https://device.invalid", "fixture", buf) && replies==1);
        response_code=400;
        assert(report_device_media("https://device.invalid", "fixture", buf) && replies==2);
        status_code=503; response_code=200;
        assert(report_device_media("https://device.invalid", "fixture", buf) && replies==5);
    }
    if (!device_media_profile_json(buf, 4, "alaw_8khz", "opus_16khz",
                                  "h264", "mjpeg", 1, voip, NULL) || buf[0]) return 2;
    return 0;
}
''')
            (core / "device_flow.c").write_text(source, encoding="utf-8")
            sdk = ROOT / "platforms/beken/third_party/tirtc"
            obj = "build/vendor/device-core/src/device_flow.o"
            make = ["make", "-s", "UI=0", "CC=cc", "CFLAGS=-std=gnu11",
                    "MEDIA=media", "SYSROOT=/", f"TIRTC={sdk}", obj]
            previous = 0
            for label in ["customer-001", "vision-rk-009"]:
                subprocess.run([*make, f"APP_VERSION={label}", "FIRMWARE_VERSION=staging"],
                               cwd=project, check=True)
                subprocess.run(["cc", obj, str(CORE / "media_format.c"), "-I", str(sdk / "include"),
                                "-lcjson", "-o", "profile"], cwd=project, check=True)
                env = {k: v for k, v in os.environ.items() if not k.startswith("VOIP_")}
                env.update(VOIP_SCREEN_WIDTH="320", VOIP_SCREEN_HEIGHT="240",
                           VOIP_VIDEO_RES_MODE="auto", VOIP_OBJECT_FIT="contain")
                result = subprocess.check_output(["./profile"], cwd=project, text=True, env=env)
                audio, video = map(json.loads, result.splitlines())
                for payload in [audio, video]:
                    self.assertEqual(payload["hardware"], {"chip_model": "RV1106",
                                                          "board_model": "Luckfox-Pico-Ultra-W"})
                    self.assertRegex(payload["firmware_version"], r"^\d+\.\d+\.\d+$")
                    self.assertEqual(payload["firmware_family"], "xiaotai")
                    self.assertIs(type(payload["build_number"]), int)
                    self.assertGreater(payload["build_number"], previous)
                    self.assertNotIn(label, result)
                    profiles = payload["profiles"]
                    self.assertEqual(profiles["stream"]["up_audio_mt"], ["alaw"])
                    self.assertEqual(profiles["stream"]["down_audio_mt"], ["opus"])
                    self.assertEqual(profiles["voip"]["audio_rate"], 8000)
                    self.assertEqual(profiles["voip"]["down_audio_mt"], "alaw")
                    self.assertEqual(profiles["stream"]["audio_rate"], 16000)
                    self.assertEqual(profiles["stream"]["up_audio_streamid"], 10)
                    self.assertEqual(profiles["stream"]["up_video_streamid"], 11)
                    self.assertEqual(profiles["stream"]["down_audio_streamid"], 14)
                self.assertEqual(audio["build_number"], video["build_number"])
                previous = video["build_number"]
                self.assertTrue(audio["profiles"]["voip"]["no_video"])
                self.assertEqual(audio["profiles"]["voip"]["down_video_mt"], "none")
                self.assertEqual(video["profiles"]["voip"]["down_video_mt"], "mjpeg")
                self.assertEqual(video["profiles"]["voip"]["up_video_mt"], "h264")
                self.assertEqual(video["profiles"]["voip"]["screen_width"], 320)
                self.assertEqual(video["profiles"]["voip"]["screen_height"], 240)
                self.assertEqual(audio["profiles"]["call"]["down_video_mt"], [])
                self.assertEqual(video["profiles"]["call"]["down_video_mt"], ["mjpeg"])
                self.assertEqual(video["profiles"]["stream"]["up_video_mt"], ["h264"])


if __name__ == "__main__":
    unittest.main()
