"""Exercise the historical callback fixture and firmware counters in isolation."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BYLE = ROOT / "platforms/byle"


class RtcProfileTest(unittest.TestCase):
    def test_legacy_audio_policy(self):
        source = r"""
#include <assert.h>
#include "xiaotai_rtc_profile.h"
#define TGTRP_RETAINED_BYTES 20480u
#define TGTRP_HISTORY_AGE_MS 200u

static int duplex;
int br28_wx198_active(void) { return duplex; }
int br28_wx197_wait(void) { return 1; }
int br28_paced206(void) { return 1; }

int main(void)
{
    assert(TIRTC_RTC_WAIT(20) == 1 && tgtrp_audio_policy_space_packet());
    assert(TGTRP_AUDIO_GAP_MS == 5 && TGTRP_AUDIO_GAP_LIMIT == 3);
    assert(TGTRP_AUDIO_RETAINED_LIMIT() == 20480 && tgtrp_audio_policy_history_ms() == 200);
    duplex = 1;
    assert(TGTRP_AUDIO_RETAINED_LIMIT() == 24576 && tgtrp_audio_policy_history_ms() == 240);
    assert(!tgtrp_audio_policy_feedback_enabled(20480));
    TGTRP_FEEDBACK_STATE a = {0}, b = {0};
    uint32_t start = UINT32_MAX - 2;
    tgtrp_feedback_nack(&a, start, 1, 0, 100);
    assert(!tgtrp_feedback_repeat(&b, 1, 24576, 100));
    assert(!tgtrp_feedback_repeat(&a, 1, 20480, 100));
    assert(!tgtrp_feedback_repeat(&a, 1, 24576, 90));
    assert(tgtrp_feedback_repeat(&a, start + 7999u, 24576, 100));
    assert(!tgtrp_feedback_repeat(&a, start + 8000u, 24576, 100));
    tgtrp_feedback_nack(&b, start, 0, 1, 100);
    assert(tgtrp_feedback_bundle(&b, 10, 1, 100) == 1);
    assert(tgtrp_feedback_bundle(&b, start + 8000u, 1, 100) == 0);
    assert(tgtrp_feedback_bundle(&b, 9999, 1, 100) == -1);
    tgtrp_feedback_nack(&a, 0, 1, 0, 100);
    duplex = 0;
    assert(!tgtrp_feedback_repeat(&a, 1, 24576, 100));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "policy"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", ROOT / "tools/tests/fixtures",
                            "-x", "c", "-", "-o", exe], input=source, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_service_counters_and_racing_dequeue(self):
        source = r"""
#include <assert.h>
#include "xiaotai_rtc_service.c"

static unsigned now;
unsigned long jiffies_msec(void) { return now; }

int main(void)
{
    int conn, data;
    void *packet = &data;
    now = 1000;
    br28_rx_offer(&conn, packet);
    now += 4;
    br28_rx_dq(&conn, &packet, 0);
    now += 2;
    br28_rx_post(&conn, packet, 0);
    assert(br28_service_count(S_RX_5) == 1);
    assert(br28_service_count(S_RX_LO_MAX) == 0);
    br28_rx_offer(&conn, packet);
    br28_rx_post(&conn, packet, ERR_MEM);
    assert(br28_service_count(S_RX_FULL) == 1);
    br28_service_note(0, 100);
    br28_service_note(1, 99);
    assert(br28_service_count(S_ICE_LONG) == 1 && !br28_service_count(S_CB_LONG));
    assert(br28_service_count(S_ICE_MAX) == 100);
    assert(br28_service_count(S_RX_OFFER) == 2);
    assert(br28_service_count(S_COUNT) == 0);
    br28_rx_offer(&conn, packet);
    now += 3;
    br28_rx_post(&conn, packet, 0);
    now += 6;
    br28_rx_dq(&conn, &packet, 0);
    assert(br28_service_count(S_RX_MAX) == 9);
    assert(br28_service_count(S_RX_LO_MAX) == 6);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for header, content in (("generic/jiffies.h", "unsigned long jiffies_msec(void);"),
                                    ("lwip/err.h", "#define ERR_MEM (-1)")):
                path = root / header
                path.parent.mkdir()
                path.write_text(content + "\n", encoding="utf8")
            exe = root / "service"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", root,
                            "-I", BYLE / "runtime/include", "-I", BYLE / "src",
                            "-x", "c", "-", "-o", exe], input=source, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
