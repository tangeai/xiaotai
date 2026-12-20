"""Replay the ESP32-S3 phone board audio adapter with host-side driver failures."""
import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c

BOARD = ROOT / "boards/custom/esp32s3-phone"


class PhoneBoardAudio(unittest.TestCase):
    def test_pcm_ring_overwrites_only_oldest_and_preserves_concurrent_order(self):
        source = (BOARD / "board_adapter.c").read_text()
        ring = re.search(r"typedef struct \{[^}]+\} phone_ring_t;", source).group()
        helpers = "\n".join(function(source, name) for name in
                            ("ring_used_locked", "ring_used", "ring_write", "ring_read_fill")
                            if f" {name}(" in source)
        run_c(r"""
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
typedef pthread_mutex_t portMUX_TYPE;
#define portENTER_CRITICAL pthread_mutex_lock
#define portEXIT_CRITICAL pthread_mutex_unlock
""" + ring + helpers + r"""
static atomic_bool finished;
static int16_t buffer[17];
#if RING_HAS_LOCK
static phone_ring_t queue = {.buf = buffer, .cap = 17, .lock = PTHREAD_MUTEX_INITIALIZER};
#else
static phone_ring_t queue = {.buf = buffer, .cap = 17};
#endif
static void *producer(void *unused)
{
    (void)unused;
    for (int16_t n = 1; n < 32000; ) {
        int16_t chunk[] = {n, n + 1, n + 2};
        ring_write(&queue, chunk, 3);
        n += 3;
    }
    atomic_store(&finished, true);
    return NULL;
}
int main(void)
{
    const int16_t input[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    int16_t out[20];
    ring_write(&queue, input, 18);
    assert(ring_used(&queue) == 16);
    assert(ring_read_fill(&queue, out, 20) == 16);
    assert(memcmp(out, input + 2, 16 * sizeof(*out)) == 0);
    assert(out[16] == 0 && out[19] == 0);
    for (unsigned replay = 0; replay < 30; ++replay) {
        pthread_t worker;
        atomic_store(&finished, false);
        assert(pthread_create(&worker, NULL, producer, NULL) == 0);
        int16_t previous = 0;
        while (!atomic_load(&finished) || ring_used(&queue) > 0) {
            int count = ring_read_fill(&queue, out, 5);
            for (int i = 0; i < count; ++i) {
                assert(out[i] > previous);
                previous = out[i];
            }
        }
        assert(pthread_join(worker, NULL) == 0);
        assert(previous == 32001);
    }
}
""", cflags=["-pthread", "-Wno-unused-function", f"-DRING_HAS_LOCK={int('portMUX_TYPE' in ring)}"])

    def test_short_playback_drains_after_the_80_ms_prefill(self):
        source = (BOARD / "board_adapter.c").read_text()
        ring = re.search(r"typedef struct \{[^}]+\} phone_ring_t;", source).group()
        helpers = "\n".join(function(source, name) for name in
                            ("ring_used_locked", "ring_used", "ring_write", "ring_read_fill",
                             "phone_spk_task") if f" {name}(" in source)
        run_c(r"""
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int portMUX_TYPE;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define AUDIO_SPK_LEAD_SAMPLES 1280
#define ESP_OK 0
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(ticks) ((void)(ticks))
static int s_spk_chan;
static jmp_buf stop_worker;
static unsigned blocks, played;
static int i2s_channel_write(int channel, const int16_t *data, size_t size,
                             size_t *written, int timeout)
{
    assert(size == 640 * sizeof(*data));
    if (blocks == 10) longjmp(stop_worker, 1);
    for (unsigned i = 0; i < 640; ++i) {
        assert(data[i] == (blocks == 4 ? 1000 : 0));
        if (data[i]) ++played;
    }
    ++blocks;
    *written = size;
    return ESP_OK;
}
""" + ring + r"""
static phone_ring_t s_spk_ring, s_ref_ring;
""" + helpers + r"""
int main(void)
{
    static int16_t output[8000], reference[4000], input[320];
    for (unsigned i = 0; i < 320; ++i) input[i] = 1000;
    s_spk_ring.buf = output;
    s_spk_ring.cap = sizeof(output) / sizeof(*output);
    s_ref_ring.buf = reference;
    s_ref_ring.cap = sizeof(reference) / sizeof(*reference);
    ring_write(&s_spk_ring, input, 320);
    if (setjmp(stop_worker) == 0) phone_spk_task(NULL);
    assert(played == 640 && ring_used(&s_spk_ring) == 0);
}
""")

    def test_partial_start_releases_acquisitions_before_retry(self):
        source = (BOARD / "board_adapter.c").read_text()
        ring = re.search(r"typedef struct \{[^}]+\} phone_ring_t;", source).group()
        start = re.search(r"\.start = (\w+)", source).group(1)
        init = re.search(r"return (\w+)\(\);", function(source, start)).group(1)
        rollback = function(source, "audio_init_rollback") if "static void audio_init_rollback(" in source else ""
        helpers = "\n".join(function(source, name) for name in
                            ("ring_write", "ref_ring_reprime", "audio_buffers_alloc", init, start))
        run_c(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
typedef int esp_err_t;
typedef void *i2s_chan_handle_t;
typedef int portMUX_TYPE;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_ERR_NO_MEM -3
#define AUDIO_SPK_RING_SAMPLES 8000
#define AUDIO_REF_RING_SAMPLES 4000
#define AUDIO_REF_DELAY_SAMPLES 384
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_8BIT 4
#define pdPASS 1
#define portMUX_INITIALIZER_UNLOCKED 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define esp_err_to_name(e) ""
static atomic_bool s_audio_ready;
static i2s_chan_handle_t s_mic_chan, s_spk_chan;
static bool s_mic_enabled, s_spk_enabled;
static unsigned step, fail_at, live, workers;
static int32_t *s_mic_raw;
static bool fail(void) { return ++step == fail_at; }
static void portENTER_CRITICAL(portMUX_TYPE *lock) { assert((*lock)++ == 0); }
static void portEXIT_CRITICAL(portMUX_TYPE *lock) { assert(--*lock == 0); }
static void *heap_caps_malloc(size_t size, unsigned capabilities)
{
    (void)capabilities;
    if (fail()) return NULL;
    void *ptr = malloc(size);
    assert(ptr);
    ++live;
    return ptr;
}
static void heap_caps_free(void *ptr)
{
    if (!ptr) return;
    assert(live);
    --live;
    free(ptr);
}
static esp_err_t audio_i2s_init(void)
{
    if (!(s_mic_chan = heap_caps_malloc(1, 0))) return ESP_FAIL;
    if (!(s_spk_chan = heap_caps_malloc(1, 0))) return ESP_FAIL;
    if (fail()) return ESP_FAIL;
    s_mic_enabled = true;
    if (fail()) return ESP_FAIL;
    s_spk_enabled = true;
    return ESP_OK;
}
static int i2s_channel_disable(i2s_chan_handle_t channel)
{
    bool *enabled = channel == s_mic_chan ? &s_mic_enabled : &s_spk_enabled;
    assert(*enabled);
    *enabled = false;
    return ESP_OK;
}
static int i2s_del_channel(i2s_chan_handle_t channel)
{
    assert(!(channel == s_mic_chan ? s_mic_enabled : s_spk_enabled));
    heap_caps_free(channel);
    return ESP_OK;
}
#define xTaskCreatePinnedToCore(...) (fail() ? 0 : (++workers, pdPASS))
""" + ring + r"""
static phone_ring_t s_ref_ring, s_spk_ring;
""" + rollback + helpers + f"""
int main(void)
{{
    for (unsigned cycle = 0; cycle < 100; ++cycle) {{
        for (fail_at = 1; fail_at <= 8; ++fail_at) {{
            step = 0;
            assert({start}(NULL) != ESP_OK);
            assert(live == 0 && workers == 0 && !s_audio_ready);
            assert(!s_mic_chan && !s_spk_chan);
        }}
    }}
    step = 0;
    assert({start}(NULL) == ESP_OK);
    assert(live == 5 && workers == 1 && s_audio_ready);
    assert({start}(NULL) == ESP_OK);
    assert(live == 5 && workers == 1 && step == 8);
}}
""", cflags=["-Wno-unused-function", "-Wno-unused-variable"])


if __name__ == "__main__":
    unittest.main()
