"""Run the opt-in P2P wide stream and the shipped CALL receivers together."""
from pathlib import Path
import os
import unittest

from test_s3_product_regressions import ROOT, function, run_c


class CallWidebandTrial(unittest.TestCase):
    def test_native_receivers_and_rollback(self):
        current = ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c"
        baseline_paths = os.environ.get("CALL_TRIAL_OLD_SOURCES", "").split(os.pathsep)
        if not all(baseline_paths):
            baseline_paths = [str(current)]
        for baseline in baseline_paths:
            with self.subTest(baseline=baseline):
                self.replay(current.read_text(), Path(baseline).read_text())

    def replay(self, current, old):
        sdk = ROOT / "platforms/esp-idf/third_party/tirtc/esp32s3/include"
        names = ("on_subscribe_audio", "on_unsubscribe_audio", "on_audio")
        old_callbacks = "\n".join(function(old, name).replace(name, "old_" + name, 1)
                                  for name in names)
        callbacks = "\n".join(function(current, name) for name in (
            "starter_tirtc_call_wideband_enabled", "starter_tirtc_call_wideband_set",
            "starter_tirtc_call_wideband_ready", "starter_tirtc_send_call_wideband",
            "starter_tirtc_subscribe_call_audio", *names,
        ))
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include "tirtc/tiRTC.h"
#include "xiaotai_call_media.h"
#define CONFIG_STARTER_CALL_WIDEBAND_TRIAL 1
#define CALL_AUDIO_STREAM 10U
#define CALL_WIDE_AUDIO_STREAM 12U
#define CALL_WIDE_FRAME_BYTES 320U
#define STARTER_TIRTC_NONE 0
#define STARTER_TIRTC_H5 1
#define STARTER_TIRTC_AI 2
#define STARTER_TIRTC_VOIP 3
#define STARTER_TIRTC_CALL 4
#define STARTER_TIRTC_ROOM 5
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
typedef int starter_tirtc_mode_t;
typedef struct {unsigned stream_id,media,flags,timestamp_ms,length;} starter_tirtc_frame_t;
static atomic_int s_mode;
static atomic_uintptr_t s_connection;
static atomic_uint_fast32_t s_active_generation, s_call_audio_rx_generation;
static atomic_uint_fast32_t s_call_wide_rx_generation, s_call_wide_tx_generation;
static atomic_uint_fast32_t s_downlink_audio_accepted, s_downlink_audio_rejected;
static atomic_bool s_audio_subscribed, s_call_wide_enabled;
static bool connection_matches(tirtc_conn_t c) {return (uintptr_t)c == s_connection;}
static uint32_t starter_tirtc_generation(void) {return s_active_generation;}
static int starter_tirtc_mode(void) {return s_mode;}
static uint8_t audio_stream_for_mode(int mode) {return 10;}
static unsigned legacy_rx, wide_rx, wide_send, extra_subscribe;
static bool reject_extra;
static int send_result;
int TiRtcSubscribeAudio(tirtc_conn_t c, uint8_t stream) {
    assert(c == (void *)1 && (stream == 10 || stream == 12));
    if (stream == 10) return 0;
    ++extra_subscribe;
    return reject_extra ? -1 : 0;
}
int TiRtcSendAudioStream(tirtc_conn_t c,const TIRTCFRAMEINFO *f,const void *pcm) {
    assert(c == (void *)1 && pcm && f->media == TIRTC_AUDIO_ALAW);
    assert(f->stream_id == 12 && f->flags == TIRTC_AUDIOSAMPLE_16K16B1C && f->length == 320);
    ++wide_send;
    return send_result;
}
static void receive(int mode,uint32_t gen,const starter_tirtc_frame_t *f,
                    const void *data,void *ctx) {
    assert(mode == STARTER_TIRTC_CALL && gen == s_active_generation && data);
    if (f->stream_id == 12) ++wide_rx;
    else { assert(f->stream_id == 10); ++legacy_rx; }
}
static struct {void (*on_audio)(int,uint32_t,const starter_tirtc_frame_t *,const void *,void *);
               void *user_data;} s_handlers={receive,NULL};
''' + "\n#undef CONFIG_STARTER_CALL_WIDEBAND_TRIAL\n" + old_callbacks +
              "\n#define CONFIG_STARTER_CALL_WIDEBAND_TRIAL 1\n" + callbacks + r'''
static void new_call(void) {
    s_mode = STARTER_TIRTC_CALL;
    s_connection = 1;
    ++s_active_generation;
    s_audio_subscribed = false;
    s_call_audio_rx_generation = 0;
    s_call_wide_rx_generation = 0;
    s_call_wide_tx_generation = 0;
}
int main(void) {
    uint8_t bytes[320] = {0};
    TIRTCFRAMEINFO narrow = {.stream_id=10,.media=TIRTC_AUDIO_ALAW,.length=160};
    TIRTCFRAMEINFO wide = {.stream_id=12,.media=TIRTC_AUDIO_ALAW,
                          .flags=TIRTC_AUDIOSAMPLE_16K16B1C,.length=320};
    assert(!starter_tirtc_call_wideband_enabled());
    new_call();
    assert(!starter_tirtc_call_wideband_set(true));
    assert(on_subscribe_audio((void *)1,10) == 0);
    assert(starter_tirtc_subscribe_call_audio() == 0 && extra_subscribe == 0);
    on_audio((void *)1,&narrow,bytes);
    on_audio((void *)1,&wide,bytes);
    assert(legacy_rx==1 && wide_rx==0);
    s_mode = STARTER_TIRTC_NONE;
    s_connection = 0;
    assert(starter_tirtc_call_wideband_set(true));
    new_call();
    uint32_t g = s_active_generation;
    assert(old_on_subscribe_audio((void *)1,12) < 0);
    assert(old_on_subscribe_audio((void *)1,10) == 0);
    assert(starter_tirtc_subscribe_call_audio() == 0 && extra_subscribe == 1);
    assert(!starter_tirtc_call_wideband_ready(g));
    assert(starter_tirtc_send_call_wideband(g,20,bytes,320) < 0 && wide_send == 0);
    old_on_audio((void *)1,&wide,bytes);
    wide.stream_id = 10;
    old_on_audio((void *)1,&wide,bytes);
    wide.stream_id = 12;
    old_on_audio((void *)1,&narrow,bytes);
    assert(legacy_rx == 2 && wide_rx == 0);
    assert(on_subscribe_audio((void *)2,12) < 0);
    assert(on_subscribe_audio((void *)1,12) == 0);
    assert(starter_tirtc_call_wideband_ready(g));
    assert(starter_tirtc_send_call_wideband(g,20,bytes,320) == 0 && wide_send == 1);
    on_audio((void *)1,&wide,bytes);
    on_audio((void *)1,&narrow,bytes);
    wide.length = 319;
    on_audio((void *)1,&wide,bytes);
    assert(wide_rx == 1 && legacy_rx == 3);
    on_unsubscribe_audio((void *)1,12);
    assert(!starter_tirtc_call_wideband_ready(g) && s_audio_subscribed);
    assert(on_subscribe_audio((void *)1,12) == 0);
    send_result = -42;
    assert(starter_tirtc_send_call_wideband(g,40,bytes,320) == -42 && wide_send == 2);
    assert(!starter_tirtc_call_wideband_ready(g) && s_audio_subscribed);
    new_call();
    reject_extra = true;
    assert(starter_tirtc_subscribe_call_audio() == 0);
    assert(on_subscribe_audio((void *)1,10) == 0);
    assert(on_subscribe_audio((void *)1,12) == 0);
    assert(!starter_tirtc_call_wideband_ready(g) && !starter_tirtc_call_wideband_ready(s_active_generation));
    on_audio((void *)1,&narrow,bytes);
    assert(legacy_rx == 4);
    old_on_unsubscribe_audio((void *)1,12);
    assert(s_audio_subscribed);
    puts("PASS exact old receive gates, default off, two-way subscribe, length, unsubscribe, send error and replacement generation");
}
''', include_dirs=(sdk, ROOT / "platforms/common/include"))


if __name__ == "__main__":
    unittest.main()
