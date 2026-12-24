#!/usr/bin/env python3
"""Host unit tests for the BK7258 TiRTC runtime recovery state machine."""

from pathlib import Path
import subprocess
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[3]


class TirtcRecoveryTest(unittest.TestCase):
    def test_recovery_state_machine_and_quiet_window(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "tirtc_recovery_test"
            test_source = Path(tmp) / "tirtc_recovery_test.c"
            test_source.write_text(r'''
#include <assert.h>
#include "xiaotai_tirtc_recovery.h"
int main(void) {
    xiaotai_tirtc_recovery_t recovery;
    xiaotai_tirtc_recovery_init(&recovery);
    /* Exact first-failure values captured on BK7258: about 27 KiB retained. */
    assert(xiaotai_tirtc_recovery_heap_leaked(85488U, 57968U, 12U * 1024U));
    assert(!xiaotai_tirtc_recovery_heap_leaked(85488U, 80000U, 12U * 1024U));
    assert(!xiaotai_tirtc_recovery_heap_leaked(80000U, 85488U, 12U * 1024U));
    /* A closed callback precedes the SDK socket teardown. A new connection
     * must not start inside the observed CP Wi-Fi cleanup race window. */
    assert(!xiaotai_tirtc_transport_quiet_elapsed(1000U, 1499U, 500U));
    assert(xiaotai_tirtc_transport_quiet_elapsed(1000U, 1500U, 500U));
    assert(!xiaotai_tirtc_transport_quiet_elapsed(0xffffff00U,
                                                  0x000000f3U, 500U));
    assert(xiaotai_tirtc_transport_quiet_elapsed(0xffffff00U,
                                                 0x000000f4U, 500U));
    assert(xiaotai_tirtc_recovery_step(&recovery, false,
        XIAOTAI_TIRTC_RECOVERY_SDK_READY, 100U) ==
        XIAOTAI_TIRTC_RECOVERY_NONE);
    xiaotai_tirtc_recovery_request(&recovery);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_READY, 100U) ==
        XIAOTAI_TIRTC_RECOVERY_STOP);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_STOPPING, 5099U) ==
        XIAOTAI_TIRTC_RECOVERY_NONE);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_STOPPED, 5100U) ==
        XIAOTAI_TIRTC_RECOVERY_RESTART);
    assert(xiaotai_tirtc_recovery_step(&recovery, false,
        XIAOTAI_TIRTC_RECOVERY_SDK_STARTING, 10099U) ==
        XIAOTAI_TIRTC_RECOVERY_NONE);
    assert(xiaotai_tirtc_recovery_step(&recovery, false,
        XIAOTAI_TIRTC_RECOVERY_SDK_READY, 10100U) ==
        XIAOTAI_TIRTC_RECOVERY_COMPLETE);

    xiaotai_tirtc_recovery_request(&recovery);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_READY, 0xfffffff0U) ==
        XIAOTAI_TIRTC_RECOVERY_STOP);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_STOPPING, 0x1377U) ==
        XIAOTAI_TIRTC_RECOVERY_NONE);
    assert(xiaotai_tirtc_recovery_step(&recovery, true,
        XIAOTAI_TIRTC_RECOVERY_SDK_STOPPING, 0x1378U) ==
        XIAOTAI_TIRTC_RECOVERY_REBOOT);
    return 0;
}
''', encoding="utf-8")
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(REPO_ROOT / "platforms/beken/runtime/include"),
                str(REPO_ROOT / "platforms/beken/runtime/src/xiaotai_tirtc_recovery.c"),
                str(test_source), "-o", str(output),
            ], check=True)
            subprocess.run([str(output)], check=True)


if __name__ == "__main__":
    unittest.main()
