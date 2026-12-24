#!/usr/bin/env python3
"""Exercise shared starter_tirtc video helpers and starter_product timer wiring."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c"
PRODUCT = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"


def extract_function(text: str, signature: str) -> str:
    start = text.index(signature)
    end = text.index("\n}", start) + 2
    return text[start:end]


class P4VideoHelpersTest(unittest.TestCase):
    def test_starter_tirtc_video_stream_and_subscription_helpers(self):
        sdk = SDK.read_text(encoding="utf-8")
        body = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
typedef enum {STARTER_TIRTC_H5, STARTER_TIRTC_AI, STARTER_TIRTC_CALL, STARTER_TIRTC_VOIP} starter_tirtc_mode_t;
#define ESP_LOGI(...) ((void)0)
typedef void *tirtc_conn_t;
static atomic_uintptr_t s_connection;
static bool ready;
static starter_tirtc_mode_t mode;
static atomic_int s_mode;
static atomic_bool s_video_subscribed;
static atomic_uint s_call_video_rx_generation;
#define CONFIG_IDF_TARGET_ESP32P4 1
static bool connection_matches(tirtc_conn_t conn) { return conn == (void *)1; }
static void on_request_key_frame(tirtc_conn_t conn, uint8_t stream) {
    assert(conn == (void *)1 && stream == (mode == STARTER_TIRTC_VOIP ? 1 : 11));
}
static uint32_t current_generation;
static unsigned subscribe_calls;
static int subscribe_result = 8;
static unsigned video_request_calls;
static int video_request_result = 8;
int TiRtcSendCommand(tirtc_conn_t conn, uint32_t command, const void *data, uint32_t length) {
    assert(conn == (void *)1 && (command & 0xffffU) == 0x1105U);
    assert(length == 1 && *(const uint8_t *)data == 1);
    ++video_request_calls;
    return video_request_result;
}
static uint32_t starter_tirtc_generation(void) { return current_generation; }
static starter_tirtc_mode_t starter_tirtc_mode(void) { return mode; }
static bool starter_tirtc_video_ready(void) { return ready; }
#define H5_VIDEO_STREAM 11
#define H5_DOWN_VIDEO_STREAM 15
#define VOIP_VIDEO_STREAM 1
#define TIRTC_E_BUSY -9
static atomic_uint s_send_buffer_limit;
static size_t queue_used;
static size_t TiRtcGetSendBufferUsed(void *c) { (void)c; return queue_used; }
#define TIRTC_VIDEO_H264 2
#define TIRTC_VIDEO_JPEG 1
#define TIRTC_FRAME_FLAG_KEY_FRAME 1
#define TIRTC_E_INVALID_PARAMETER -1
typedef struct {uint8_t stream_id, media, flags; uint32_t ts, length;} TIRTCFRAMEINFO;
static TIRTCFRAMEINFO sent;
static unsigned sdk_video_sends;
static int send_result = 7;
static int TiRtcSendVideoStream(tirtc_conn_t c, const TIRTCFRAMEINFO *f, const void *data) {
    assert(c && data);
    sent = *f;
    ++sdk_video_sends;
    return send_result;
}
static int TiRtcSubscribeVideo(tirtc_conn_t c, uint8_t stream) {
    assert(c && stream == (mode == STARTER_TIRTC_VOIP ? 1 : 11));
    ++subscribe_calls;
    return subscribe_result;
}
'''
        body += extract_function(sdk, "static uint8_t video_stream_for_mode(") + "\n"
        body += extract_function(sdk, "static uint8_t down_video_stream_for_mode(") + "\n"
        body += extract_function(sdk, "int starter_tirtc_send_h264(") + "\n"
        body += extract_function(sdk, "int starter_tirtc_send_mjpeg(") + "\n"
        body += extract_function(sdk, "int starter_tirtc_subscribe_call_video(") + "\n"
        body += extract_function(sdk, "static int on_subscribe_video(") + "\n"
        body += r'''
int main(void) {
    const char data[] = "frame";
    ready = true;
    assert(starter_tirtc_send_h264(40, data, 5, true) == -1);
    atomic_store(&s_connection, 1);
    assert(starter_tirtc_send_h264(40, data, 0, true) == -1);
    ready = false;
    assert(starter_tirtc_send_h264(40, data, 5, true) == -1);
    ready = true;
    assert(starter_tirtc_send_h264(40, data, 5, true) == 7);
    assert(sent.stream_id == 11 && sent.media == TIRTC_VIDEO_H264 && sent.flags == 1);
    assert(sent.ts == 40 && sent.length == 5);
    assert(starter_tirtc_send_h264(41, data, 5, false) == 7 && sent.flags == 0);
    mode = STARTER_TIRTC_CALL;
    assert(starter_tirtc_send_mjpeg(42, data, 5) == 7);
    assert(sent.stream_id == 11 && sent.media == TIRTC_VIDEO_JPEG && sent.flags == 1);
    mode = STARTER_TIRTC_VOIP;
    assert(starter_tirtc_send_mjpeg(42, data, 5) == -1);
    mode = STARTER_TIRTC_AI;
    assert(starter_tirtc_subscribe_call_video() == -1);
    mode = STARTER_TIRTC_CALL;
    current_generation = 7;
    assert(starter_tirtc_subscribe_call_video() == 8);
    mode = STARTER_TIRTC_VOIP;
    assert(starter_tirtc_subscribe_call_video() == 8);
    assert(video_request_calls == 1); /* VoIP also requires remote-video enable. */
    video_request_result = -1;
    assert(starter_tirtc_subscribe_call_video() == -1);
    video_request_result = 8;
    mode = STARTER_TIRTC_CALL; s_mode = mode;
    assert(on_subscribe_video((void *)1, 11) == 0);
    mode = STARTER_TIRTC_VOIP; s_mode = mode;
    assert(on_subscribe_video((void *)1, 1) == 0);
    assert(on_subscribe_video((void *)1, 11) == -1);
    mode = STARTER_TIRTC_H5; s_mode = mode;
    assert(on_subscribe_video((void *)1, 11) == 0);
    assert(on_subscribe_video((void *)2, 11) == -1);
    assert(on_subscribe_video((void *)1, 10) == -1);
    mode = STARTER_TIRTC_AI; s_mode = mode;
    assert(on_subscribe_video((void *)1, 11) == -1);
    assert(sdk_video_sends == 3 && subscribe_calls == 3);
    (void)down_video_stream_for_mode(STARTER_TIRTC_H5);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="xiaotai-p4-video-") as directory:
            path = Path(directory)
            (path / "test.c").write_text(body, encoding="utf-8")
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 str(path / "test.c"), "-o", str(path / "test")],
                check=True,
            )
            subprocess.run([str(path / "test")], check=True)

    def test_starter_product_video_timer_wiring(self):
        product = PRODUCT.read_text(encoding="utf-8")
        product_tick = extract_function(product, "static void product_tick(")
        video_tick = extract_function(product, "static void product_video_tick(")
        self.assertNotIn("p4_video_ui_tick", product_tick)
        self.assertIn("product_video_timer_sync();", video_tick)
        self.assertIn("if (s_video_timer_running) p4_video_ui_tick(lv_scr_act(), true);", video_tick)
        self.assertIn("product_video_timer_sync();", product_tick)
        self.assertIn("lv_timer_pause(s_video_timer);", extract_function(product, "static esp_err_t lvgl_init("))
        self.assertIn("#define PRODUCT_VIDEO_TICK_MS 30U", product)
        self.assertIn("lv_timer_create(product_video_tick, PRODUCT_VIDEO_TICK_MS, NULL)", product)


if __name__ == "__main__":
    unittest.main()
