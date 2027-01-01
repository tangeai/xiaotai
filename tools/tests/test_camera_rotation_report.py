"""Replay selected-board capability and both call HTTP submission boundaries."""
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_s3_product_regressions import ROOT, function, run_c

RUNTIME = ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c"


def runtime_config(source):
    return source[source.index("/* Receiver presentation only"):
                  source.index("#define RUNTIME_QUEUE_DEPTH")]


EXPECTED_MODELS = {"lckfb": "lckfb-esp32s3"}


def selected_defines(board):
    paths = {"lckfb": "esp32s3/lckfb-esp32s3-xiaotai"}
    cmake = (ROOT / "firmware/esp-idf" / paths[board] / "components/starter_runtime/CMakeLists.txt").read_text()
    definitions = re.findall(r'(XIAOTAI_(?:BOARD_\w+|FIRMWARE_FAMILY))=("[^"\n]+"|\d+(?:\.\d+)?)', cmake)
    definitions.extend([("XIAOTAI_BOARD_MODEL", re.search(r'set\(XIAOTAI_BOARD_MODEL ("[^"]+")\)', cmake)[1]),
                        ("XIAOTAI_FIRMWARE_FAMILY", '"xiaotai"')])
    return "#define CONFIG_IDF_TARGET_ESP32P4 0\n" + "".join(
        f"#define {name} {value}\n" for name, value in definitions)


FAKES = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#define XIAOTAI_PROFILE_VERSION "1.2.3"
#define ESP_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define PLATFORM_SERVICE_DEVICE 0
#define PLATFORM_SERVICE_CALL 1
#define PLATFORM_SERVICE_VOIP 2
#define VOIP_PROFILE_RETRY_MS 1000
#define CALL_CONNECT_TIMEOUT_MS 30000
#define CALL_HTTP_DEVICE_DIAL 1
#define CALL_HTTP_VOIP_DIAL 2
#define CALL_HTTP_DEVICE_INFO 3
#define XIAOTAI_OWNER_NONE 0
#define pdMS_TO_TICKS(x) (x)
#define pdTRUE 1
typedef int esp_err_t;
typedef int platform_service_t;
typedef int call_http_stage_t;
typedef int xiaotai_session_owner_t;
typedef struct {char id[16],wx_app_id[16],wx_model_id[16];} starter_product_contact_t;
static struct {unsigned contact_count;starter_product_contact_t contacts[1];} s_product_snapshot = {1};
static void *s_product_mutex = (void *)1;
static bool s_voip_profile_inflight, s_call_wechat, s_call_video, s_call_camera_enabled;
static unsigned s_voip_profile_retry_at_ms;
static int s_session;
static atomic_int s_last_error;
static char s_device_id[]="test",s_call_wx_app_id[]="test",s_call_peer_id[]="peer";
static char s_call_wx_model_id[]="test",s_call_peer_name[]="peer",s_call_room_id[]="room";
static bool camera_available = true;
static bool starter_media_camera_available(void){return camera_available;}
static bool platform_client_ready(void){return true;}
static bool platform_client_mqtt_connected(void){return true;}
static unsigned now_ms(void){return 1;}
static unsigned session_generation(void){return 1;}
static void ota_check_response(void){}
static int platform_client_request(int service, const char *url, const char *body,
    void (*callback)(void), void *context) {
    printf("%s\t%s\n", url, body);
    return ESP_OK;
}
static void voip_profile_response(void){}
static void call_http_response(void){}
static void *call_http_tag(unsigned g,int stage){return NULL;}
static int xSemaphoreTake(void *s,int ticks){return 1;}
static void xSemaphoreGive(void *s){}
static bool begin_call_common(const starter_product_contact_t *c){return true;}
static void starter_media_set_call_video(bool v){}
static void configure_remote_video_presentation(void *p,bool w){}
static void product_set_call(bool i,bool w,const char *name,bool a){}
static void starter_tirtc_expect_call(unsigned g){}
static void finish_call_session(int err,const char *text){}
static bool session_incoming_pending(void){return true;}
static bool preempt_for_call(bool incoming){return true;}
static bool xiaotai_runtime_accept_incoming(int *s,int *o,uint32_t *g){*g=1;return true;}
static void starter_tirtc_accept_h5(bool b){}
static void publish_state(void){}
static void arm_session_timeout(unsigned t){}
static void connect_voip(void){}
static int platform_client_request_timeout(int service,const char *url,
    const char *body,unsigned timeout,void (*callback)(void),void *context){
    printf("%s\t%s\n",url,body);
    return ESP_OK;
}
'''


def requests(board, build_number=112, camera=True, screen=(320, 240), declared=True):
    source = RUNTIME.read_text()
    build = "" if build_number is None else f"#define XIAOTAI_PROFILE_BUILD_NUMBER {build_number}\n"
    manifest_board = {"lckfb": "lckfb/esp32s3"}.get(board)
    codec = ""
    if manifest_board and declared:
        manifest = json.loads((ROOT / "boards" / manifest_board / "board.json").read_text())
        hardware = manifest if manifest["schema_version"] == 2 else manifest["variants"][0]
        codec = hardware["peripherals"]["camera"]["codec"]
    spec = f'#define XIAOTAI_BOARD_CAMERA_CODEC "{codec}"\n'
    code = selected_defines(board) + build + spec + runtime_config(source) + FAKES
    code += "static bool s_profile_requested_camera; static uint16_t s_screen_width, s_screen_height;\n"
    code += "\n".join(function(source, n) for n in
                      ("request_device_profile", "check_firmware_update", "dial_contact", "accept_call"))
    code += 'int main(void){\n    camera_available = '+str(int(camera))+';\n'
    code += f'    s_screen_width = {screen[0]}; s_screen_height = {screen[1]};\n' + r'''
    request_device_profile();
    assert(s_voip_profile_inflight);
    request_device_profile(); /* No duplicate while submission is pending. */
    check_firmware_update();
    dial_contact(0, true);
    accept_call();
}
'''
    with tempfile.TemporaryDirectory(prefix="camera-report-") as tmp:
        path = Path(tmp)
        (path / "main.c").write_text(code)
        subprocess.run(["cc", "-std=c11", "-Werror", "-Wno-unused-function",
                        str(path / "main.c"), "-o", str(path / "main")], check=True)
        output = subprocess.check_output([str(path / "main")], text=True)
    lines = [line.split("\t", 1) for line in output.splitlines()]
    assert len(lines) == 4, lines
    return {url: json.loads(body) for url, body in lines}


class CameraRotationReportTest(unittest.TestCase):
    def test_firmware_identity_in_profile(self):
        for board in EXPECTED_MODELS:
            for number in (112, None):
                with self.subTest(board=board, number=number):
                    result = requests(board, number)
                    profile = result["/v1/device/profile"]
                    expected = {"board_model": EXPECTED_MODELS[board],
                                "chip_model": "ESP32-S3",
                                "firmware_family": "xiaotai", "firmware_version": "1.2.3"}
                    if number is not None:
                        expected["build_number"] = number
                    identity = {**profile["hardware"],
                                **{k: profile[k] for k in ("firmware_family", "firmware_version", "build_number")
                                   if k in profile}}
                    self.assertEqual(identity, expected)
                    self.assertEqual(result["/v1/device/ota/check"], expected)

    def test_no_camera_profile_keeps_audio_and_explicitly_withdraws_video(self):
        for board in EXPECTED_MODELS:
            profiles = requests(board, camera=False)["/v1/device/profile"]["profiles"]
            self.assertNotIn("up_video_streamid", profiles["stream"])
            for scene in ("stream", "call"):
                self.assertEqual(profiles[scene]["up_video_mt"], [])
                self.assertEqual(profiles[scene]["down_video_mt"], [])
            self.assertNotIn("camera_rotation", profiles["call"])
            self.assertEqual(profiles["voip"]["up_video_mt"], "none")
            for profile in profiles.values():
                self.assertEqual(profile["audio_rate"], 8000)
                self.assertEqual(profile["audio_channels"], 1)

    def test_undeclared_camera_codec_does_not_get_a_default(self):
        profile = requests("lckfb", declared=False)["/v1/device/profile"]
        self.assertEqual(profile["profiles"]["stream"]["up_video_mt"], [])
        self.assertEqual(profile["profiles"]["voip"]["up_video_mt"], "none")

    def test_screen_dimensions_follow_display_independently_of_camera(self):
        for camera in (False, True):
            voip = requests("lckfb", camera=camera, screen=(320, 240))["/v1/device/profile"]["profiles"]["voip"]
            self.assertEqual((voip["screen_width"], voip["screen_height"]), (320, 240))
            headless = requests("lckfb", camera=camera, screen=(0, 0))["/v1/device/profile"]["profiles"]["voip"]
            self.assertNotIn("screen_width", headless)
            self.assertNotIn("screen_height", headless)
            self.assertEqual(headless["up_video_mt"], "mjpeg" if camera else "none")

    def test_lckfb_video_presentation_is_scoped_to_wechat(self):
        result = requests("lckfb")
        profiles = result["/v1/device/profile"]["profiles"]
        self.assertEqual(profiles["voip"]["camera_rotation"], 270)
        self.assertAlmostEqual(profiles["voip"]["aspect_ratio"], 320 / 240)
        self.assertEqual(profiles["voip"]["object_fit"], "contain")
        self.assertNotIn("video_res_mode", profiles["voip"])
        for scene in ("stream", "call"):
            self.assertNotIn("camera_rotation", profiles[scene])
            self.assertNotIn("aspect_ratio", profiles[scene])
            self.assertNotIn("object_fit", profiles[scene])
        for url in ("/v1/call/request", "/v1/call/device/info"):
            self.assertEqual(result[url]["camera_rotation"], 270)

    def test_p4_keeps_its_presentation_contract(self):
        manifest = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertEqual(manifest["schema_version"], 2)
        self.assertEqual(manifest["project_dir"], "firmware/esp-idf/app")
        self.assertEqual(manifest["wiring"]["devices"]["display"]["rotation"], 90)

    def test_board_rotation_reaches_all_video_profile_scenes(self):
        production = (ROOT / "core/live/production.c").read_text(encoding="utf-8")
        # Fix codec selection to an active uplink; exercise the real 3.0 layout mapping.
        code = r'''
#include <assert.h>
#include "xiaotai/cloud_service.h"
#include "xiaotai/media_control.h"
#define XIAOTAI_FEATURE_LIVE_VIEW 1
#define XIAOTAI_FEATURE_VIDEO_CALL 1
#define live_preferred_codec(mask) XIAOTAI_CLOUD_SERVICE_CODEC_H264
#define live_call_profile(caps, up, down) (*(up) = XIAOTAI_CLOUD_SERVICE_CODEC_H264)
#define live_profile_video(codec) (codec)
#define live_call_profile_masks(caps, up, down) (*(up) = (1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG))
#define live_profile_video_mask(mask) ((mask) ? XIAOTAI_CLOUD_SERVICE_VIDEO_SET((mask) >> 1) : XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
''' + function(production, "call_layout") + "\n" + function(production, "live_profile_scenes") + r'''
static void check(unsigned turns, unsigned expected) {
    xiaotai_media_video_capabilities_t caps = {.up_rotation_deg = turns * 90U};
    xiaotai_cloud_service_profile_fields profile = {0};
    live_profile_scenes(&profile, caps);
    const xiaotai_cloud_service_video_layout layouts[] = {
        profile.stream_layout, profile.voip_layout, profile.call_layout
    };
    for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; ++i) {
        assert(layouts[i].has_video_layout);
        assert(layouts[i].camera_rotation_deg == expected);
    }
}
int main(void) {
'''
        for board, degrees in (("waveshare/esp32p4-touch-lcd-43c", 90),
                               ("waveshare/esp32-p4-wifi6-touch-lcd-3-5", 270),
                               ("m5stack/cores3-lite", 180)):
            manifest = json.loads((ROOT / "boards" / board / "board.json").read_text(encoding="utf-8"))
            turns = manifest["wiring"]["devices"]["camera"]["rotation"]
            self.assertEqual(turns, degrees // 90, board)
            code += f"    check({turns}, {degrees});\n"
        run_c(code + "}", include_dirs=[ROOT / path for path in
                                        ("net/api/include", "core/media/include", "port/include")])


if __name__ == "__main__":
    unittest.main()
