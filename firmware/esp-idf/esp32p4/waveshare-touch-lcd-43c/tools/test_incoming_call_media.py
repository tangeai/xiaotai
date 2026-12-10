#!/usr/bin/env python3
"""Replay pending-call media selection and explicit-answer activation.

The session uses the wx_room_type in the current MQTT notification.
The harness replaces RTOS locking/media hardware, not runtime selection logic.
Incoming calls activate the selected media after answer. Outbound matches
apply the room type before connecting.
"""
from pathlib import Path
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[5]
source = (repo / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c").read_text()
start = source.index("    s_call_wechat = wechat;", source.index("static void handle_platform_signal("))
selection = source[start:source.index("    (void)snprintf(s_call_room_id", start)]
outbound_start = source.index("    if (outgoing_wechat) {", start + len(selection))
outbound_activation = source[outbound_start:source.index("        product_snapshot_reset();", outbound_start)] + "    }"
start = source.index("static void product_set_call(")
publisher = source[start:source.index("\n}", start) + 2]
start = source.index("static void reset_call_media_state(")
resetter = source[start:source.index("\n}", start) + 2]
start = source.index("static bool call_video_for_request(const char *media, bool wechat)\n{")
selector = source[start:source.index("\n}", start) + 2]
code = r'''
#include <assert.h>
#include <stdbool.h>
#if !CONFIG_IDF_TARGET_ESP32P4
static bool starter_media_camera_available(void) { return true; }
#endif
#include <stdio.h>
#include <string.h>
#include "xiaotai_call_protocol.h"
#define pdMS_TO_TICKS(x) (x)
#define pdTRUE 1
static void *s_product_mutex = (void *)1;
static int xSemaphoreTake(void *m, int ms) { (void)m; (void)ms; return 1; }
static void xSemaphoreGive(void *m) { (void)m; }
static bool s_call_wechat, s_call_outgoing, s_call_video, s_call_camera_enabled;
static unsigned short s_call_remote_rotation __attribute__((unused));
static bool s_call_remote_rotation_reported __attribute__((unused));
typedef struct cJSON cJSON;
static const cJSON *payload __attribute__((unused));
static void __attribute__((unused))
configure_remote_video_presentation(const cJSON *metadata, bool wechat)
{ (void)metadata; (void)wechat; }
static bool media_video;
static struct {
    bool call_incoming, call_wechat, call_microphone_muted;
    bool call_video, call_camera_enabled;
    char call_peer[65];
} s_product_snapshot;
void starter_media_set_call_video(bool video) { media_video = video; }
''' + selector + '\n' + resetter + "\n" + publisher + r'''
static void incoming(bool wechat, const char *room_type) {
    bool outgoing_wechat = wechat && s_call_outgoing;
''' + selection + outbound_activation + r'''
    product_set_call(!s_call_outgoing, s_call_wechat, "test caller", false);
}
static void accept_pending(void) {
    /* Match accept_call(): release the current foreground owner first, then
     * activate the media choice stored by the pending incoming call. */
    reset_call_media_state(true);
    starter_media_set_call_video(s_call_video);
}
static int check(bool wechat, const char *type, bool outgoing, bool chosen, bool expected) {
    s_call_outgoing = outgoing;
    s_call_video = s_call_camera_enabled = media_video = chosen;
    incoming(wechat, type);
    if (s_product_snapshot.call_video != expected || media_video != (outgoing ? expected : chosen) ||
        (CONFIG_IDF_TARGET_ESP32P4 && s_product_snapshot.call_camera_enabled != expected)) {
        fprintf(stderr, "FAIL pending: wx=%d type='%s' outgoing=%d chosen=%d expected_video=%d actual_ui_video=%d media_video=%d\n",
                wechat, type, outgoing, chosen, expected,
                s_product_snapshot.call_video, media_video);
        return 1;
    }
    if (!outgoing) {
        accept_pending();
        if (media_video != expected) {
            fprintf(stderr, "FAIL accept: wx=%d type='%s' chosen=%d expected_video=%d media_video=%d\n",
                    wechat, type, chosen, expected, media_video);
            return 1;
        }
    }
    return 0;
}
int main(void) {
    int failures = 0;
    const char *types[] = {"", "video", "voice", "audio", "unknown"};
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        bool video = i == 1;
        for (int chosen = 0; chosen <= 1; ++chosen) {
            /* Incoming calls must replace the previous call's media state. */
            failures += check(true, types[i], false, chosen, video);
            failures += check(false, types[i], false, chosen,
                              CONFIG_IDF_TARGET_ESP32P4 && i == 1);
            failures += check(true, types[i], true, chosen, video);
        }
    }
    return failures ? 1 : 0;
}
'''
with tempfile.TemporaryDirectory(prefix="incoming-call-media-") as tmp:
    path = Path(tmp)
    (path / "test.c").write_text(code)
    for p4 in (1, 0):
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        f"-DCONFIG_IDF_TARGET_ESP32P4={p4}", "-I", str(repo / "product/include"),
                        str(path / "test.c"),
                        "-o", str(path / "test")], check=True)
        subprocess.run([str(path / "test")], check=True)
print("PASS: P4/S3 pending-call UI and explicit-answer media selection")
