# SPDX-License-Identifier: MIT
"""Replay collapsed DMA notifications in the pinned BK-AVDK microphone worker."""
import os
import re
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get("SDK_DIR", ROOT / ".tools/bk_avdk_smp-release-v3.1.1.10"))
PIN = "398cab28b938e69ba2071a597daf00845dd080b6"
SOURCE = Path("ap/components/audio_record/src/onboard_mic_record.c")
TOOLS = ROOT / "firmware/beken/app/tools"
PATCHES = ("bk-avdk-mic-dma-drain.patch", "bk-avdk-mic-fifo-rearm.patch")


class MicDMA(unittest.TestCase):
    @unittest.skipUnless((SDK / SOURCE).exists(), "requires pinned BK-AVDK checkout")
    def test_coalesced_interrupts_and_stale_wakeup(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / SOURCE
            file.parent.mkdir(parents=True)
            file.write_bytes(subprocess.check_output(["git", "show", f"{PIN}:{SOURCE}"], cwd=SDK))
            for patch in PATCHES:
                self.assertIn(patch, (TOOLS / "build.sh").read_text())
                subprocess.run(["git", "apply", "--ignore-whitespace", str(TOOLS / "patches" / patch)],
                               cwd=tmp, check=True)
            source = file.read_text()
            worker = source[source.index("/* read mic data and write to ringbuffer */"):
                            source.index("mic_data_write_exit:")].rstrip().removesuffix("}")
            helper = source[source.index("static void mic_rearm_overrun("):
                            source.index("static void mic_data_write_task_main(")]
            frames = re.search(r"#define DMA_CARRY_MIC_FRAME_NUM\s+\((\d+)\)", source)[1]
            harness = r"""
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#define BK_OK 0
#define AUD_ADCL_NEAR_FULL_MASK 4
#define AUD_ADCL_FIFO_FULL_MASK 1024
#define AUD_ADCL_FIFO_EMPTY_MASK 16384
#define bk_dma_get_enable_status(id) enabled
#define bk_dma_stop(id) (enabled = 0, BK_OK)
/* A producer that is still running can refill the FIFO during rearm.
 * Model a lost request edge until DMA is listening before ADC resumes. */
static int producing = 1, lost_edge;
#define bk_aud_adc_stop() (producing = 0, BK_OK)
#define bk_aud_adc_start() (producing = 1, BK_OK)
#define bk_dma_start(id) (lost_edge = producing || fifo, enabled = 1, ++rearmed, BK_OK)
#define ring_buffer_clear(rb) (buffered = 0)
#define rtos_enter_critical() 0
#define rtos_exit_critical(x) ((void)(x))
#define LOGE(...)
static int rearmed;
#define bk_aud_adc_get_status(status) (*(status) = fifo >= 4 ? 1028 : (fifo ? 0 : AUD_ADCL_FIFO_EMPTY_MASK), BK_OK)
#define bk_aud_adc_get_fifo_data(sample) (--fifo, BK_OK)
static int fifo, enabled = 1;
#define portTICK_RATE_MS 1
#define ONBOARD_MIC_RECORD_READ_FIFO_START()
#define ONBOARD_MIC_RECORD_READ_FIFO_END()
#define ONBOARD_MIC_RECORD_WRITE_RB_START()
#define ONBOARD_MIC_RECORD_WRITE_RB_END()
#define LOGW(...)
#define LOGV(...)
#define LOGI(...)
#define rb_bytes_available(x) 1280
#define rb_write(rb,b,n,t) (sent += (n), (n))
#define rtos_get_semaphore(s,t) signal
#define ring_buffer_get_fill_size(r) buffered
#define ring_buffer_read(r,b,n) (buffered -= (n), (n))
static int buffered, sent, signal;
typedef struct { int running, frame_size, frame_num; } onboard_mic_record_priv_t;
static onboard_mic_record_priv_t mic = {1, 320, """ + frames + r"""};
static uint32_t peak_fill, lost_bytes;
""" + helper + r"""
static void step(void) {
    typeof(mic) *mic_data_write_handle = &mic;
    do {
""" + worker + r"""
    } while (0);
}
int main(void) {
    /* Two DMA frames, one binary wake. DMA paused, no more interrupts. */
    buffered = 640; signal = 0; step(); signal = -1; step();
    if (sent != 640 || buffered != 0) return 1;
    /* Stale wake must never publish a short or stale frame. */
    signal = 0; buffered = 100; step();
    if (sent != 640 || buffered != 100) return 2;
    signal = -1; buffered = 320; step();
    if (sent != 960 || buffered != 0) return 3;
    /* Full ADC with no DMA progress. Never consume during shutdown. */
    fifo = 4; enabled = 0; step();
    if (fifo != 4) return 4;
    enabled = 1; step();
    if (lost_edge || !producing) return 8;
    if (fifo || sent != 960) return 5;
    if (!enabled || rearmed != 1 || buffered) return 7;
    buffered = 320; signal = 0; step();
    if (sent != 1280) return 6;
    /* Service resumes 30 ms late. Keep room for the in-flight transfer. */
    if (mic.frame_num < 4) return 9;
    buffered = 960; step();
    if (buffered || sent != 2240 || peak_fill != 960 || lost_bytes) return 10;
    return 0;
}
"""
            exe = Path(tmp) / "mic"
            subprocess.run(["cc", "-std=gnu11", "-x", "c", "-", "-o", str(exe)],
                           input=harness, text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
