#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression tests for BK7258 TiRTC mutex leak guard (core FSM + GNU ld --wrap)."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
AP_DIR = ROOT / "firmware" / "beken" / "app" / "ap"
CORE_H = AP_DIR / "bk_rtc_mutex_guard_core.h"
CORE_C = AP_DIR / "bk_rtc_mutex_guard_core.c"
WRAP_C = AP_DIR / "bk_rtc_mutex_guard.c"
AP_CMAKE = AP_DIR / "CMakeLists.txt"
HOST_TEST_C = ROOT / "tests" / "host" / "bk_rtc_mutex_guard_test.c"


MOCK_OS_H = """\
#ifndef MOCK_OS_H
#define MOCK_OS_H
#include <stdbool.h>
#include <stdint.h>
typedef int bk_err_t;
typedef void *beken_mutex_t;
#define kNoErr 0
#define kGeneralErr (-1)
#define BK_OK 0
uint32_t rtos_enter_critical(void);
void rtos_exit_critical(uint32_t flags);
bool rtos_is_in_interrupt_context(void);
bk_err_t rtos_init_mutex(beken_mutex_t *mutex);
bk_err_t rtos_deinit_mutex(beken_mutex_t *mutex);
#endif
"""

MOCK_FREERTOS_H = """\
#ifndef MOCK_FREERTOS_H
#define MOCK_FREERTOS_H
#include <stdint.h>
typedef int BaseType_t;
typedef void *TaskHandle_t;
#define taskSCHEDULER_SUSPENDED 0
#define taskSCHEDULER_NOT_STARTED 1
#define taskSCHEDULER_RUNNING 2
#endif
"""

MOCK_TASK_H = """\
#ifndef MOCK_TASK_H
#define MOCK_TASK_H
#include "FreeRTOS.h"
BaseType_t xTaskGetSchedulerState(void);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
#endif
"""

MOCK_RTOS_C = """\
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <os/os.h>
#include <FreeRTOS.h>
#include <task.h>

int g_crit_depth = 0;
BaseType_t g_sched_state = taskSCHEDULER_NOT_STARTED;
TaskHandle_t g_cur_task = NULL;
bool g_in_isr = false;
int g_task_handle_calls = 0;
int g_real_inits = 0;
int g_real_deinits = 0;
int g_live_mutexes = 0;
static uintptr_t g_next_id = 0x40000000U;

uint32_t rtos_enter_critical(void) { ++g_crit_depth; return 0x55U; }
void rtos_exit_critical(uint32_t flags) { assert(flags == 0x55U); assert(g_crit_depth > 0); --g_crit_depth; }
bool rtos_is_in_interrupt_context(void) { return g_in_isr; }
BaseType_t xTaskGetSchedulerState(void) { return g_sched_state; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) {
    assert(g_sched_state != taskSCHEDULER_NOT_STARTED);
    ++g_task_handle_calls;
    return g_cur_task;
}

bk_err_t rtos_init_mutex(beken_mutex_t *mutex) {
    /* CRITICAL: real RTOS heap allocation must NEVER run inside critical section. */
    assert(g_crit_depth == 0);
    if (!mutex) return kGeneralErr;
    ++g_real_inits;
    ++g_live_mutexes;
    *mutex = (beken_mutex_t)(g_next_id += 128U);
    return kNoErr;
}

bk_err_t rtos_deinit_mutex(beken_mutex_t *mutex) {
    /* CRITICAL: real RTOS free must NEVER run inside critical section. */
    assert(g_crit_depth == 0);
    if (!mutex || !*mutex) return kGeneralErr;
    ++g_real_deinits;
    --g_live_mutexes;
    *mutex = NULL;
    return kNoErr;
}
"""

MOCK_TIRTC_C = """\
#include <assert.h>
#include <stddef.h>
#include <os/os.h>

extern int g_crit_depth;

beken_mutex_t g_cache_lock = NULL;
beken_mutex_t g_sig_refresh_lock = NULL;
beken_mutex_t g_conn_lock = NULL;
static int g_conn_lock_inited = 0;
void (*g_mid_init_hook)(void) = NULL;
int g_fail_tirtc_init = 0;

/* Separate TU matching prebuilt libTiRTC.a (tiRTC.o) calling rtos_*_mutex. */
int TiRtcInit(void) {
    assert(g_crit_depth == 0);
    if (rtos_init_mutex(&g_cache_lock) != kNoErr) return -1;
    if (g_mid_init_hook != NULL) {
        g_mid_init_hook();
    }
    if (g_fail_tirtc_init) {
        assert(rtos_deinit_mutex(&g_cache_lock) == kNoErr);
        return -1;
    }
    if (rtos_init_mutex(&g_sig_refresh_lock) != kNoErr) return -1;
    if (!g_conn_lock_inited) {
        if (rtos_init_mutex(&g_conn_lock) != kNoErr) return -1;
        g_conn_lock_inited = 1;
    }
    return 0;
}

void mock_tirtc_uninit(void) {
    assert(rtos_deinit_mutex(&g_cache_lock) == kNoErr);
    /* Intentionally omit rtos_deinit_mutex(&g_sig_refresh_lock) as in libTiRTC.a v2.6.3 */
}

void mock_tirtc_upstream_fixed_uninit(void) {
    assert(rtos_deinit_mutex(&g_cache_lock) == kNoErr);
    assert(rtos_deinit_mutex(&g_sig_refresh_lock) == kNoErr);
}
"""

MOCK_CALLER_C = """\
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <os/os.h>
#include <FreeRTOS.h>
#include <task.h>

extern int TiRtcInit(void);
extern void mock_tirtc_uninit(void);
extern void mock_tirtc_upstream_fixed_uninit(void);

extern int g_crit_depth;
extern BaseType_t g_sched_state;
extern TaskHandle_t g_cur_task;
extern bool g_in_isr;
extern int g_task_handle_calls;
extern int g_real_inits;
extern int g_real_deinits;
extern int g_live_mutexes;
extern beken_mutex_t g_sig_refresh_lock;
extern void (*g_mid_init_hook)(void);
extern int g_fail_tirtc_init;

static TaskHandle_t const T1 = (TaskHandle_t)(uintptr_t)0x1111U;
static TaskHandle_t const T2 = (TaskHandle_t)(uintptr_t)0x2222U;
static beken_mutex_t g_foreign_m = (beken_mutex_t)(uintptr_t)0xdeadbeefU;
static int g_hook_ran = 0;

static void interleave_foreign_task_and_isr_hook(void) {
    TaskHandle_t saved = g_cur_task;
    /* Foreign task T2 calls rtos_init_mutex while T1 is inside TiRtcInit: must pass through. */
    g_cur_task = T2;
    assert(rtos_init_mutex(&g_foreign_m) == kNoErr);
    assert(g_foreign_m != (beken_mutex_t)(uintptr_t)0xdeadbeefU);
    assert(rtos_deinit_mutex(&g_foreign_m) == kNoErr);

    /* ISR context while T1 is inside TiRtcInit: must also pass through untouched. */
    g_in_isr = true;
    beken_mutex_t isr_m = (beken_mutex_t)(uintptr_t)0xcafebabeU;
    assert(rtos_init_mutex(&isr_m) == kNoErr);
    assert(isr_m != (beken_mutex_t)(uintptr_t)0xcafebabeU);
    assert(rtos_deinit_mutex(&isr_m) == kNoErr);
    g_in_isr = false;

    g_cur_task = saved;
    ++g_hook_ran;
}

int main(void) {
    /* 1. Early boot before scheduler starts: neither rtos_init_mutex nor TiRtcInit
     *    may invoke xTaskGetCurrentTaskHandle(). */
    beken_mutex_t boot_m = NULL;
    assert(rtos_init_mutex(&boot_m) == kNoErr);
    assert(rtos_deinit_mutex(&boot_m) == kNoErr);
    assert(TiRtcInit() == 0);
    mock_tirtc_upstream_fixed_uninit();
    assert(g_task_handle_calls == 0);
    assert(g_live_mutexes == 1); /* _conn_lock stays alive */
    assert(g_sig_refresh_lock == NULL);

    /* 2. Start scheduler on task T1 and run 30 TiRtcInit/TiRtcUninit cycles. */
    g_sched_state = taskSCHEDULER_RUNNING;
    g_cur_task = T1;

    beken_mutex_t sig_first = NULL;
    for (int i = 0; i < 30; ++i) {
        assert(TiRtcInit() == 0);
        if (i == 0) sig_first = g_sig_refresh_lock;
        assert(g_sig_refresh_lock == sig_first);
        assert(g_live_mutexes == 3); /* _cache_lock + _sig_refresh_lock + _conn_lock */
        mock_tirtc_uninit();
        assert(g_live_mutexes == 2); /* ZERO leak across all 30 cycles! */
    }
    /* 1 boot + 1 pre-sched (cache+sig+conn=3) + 30 cache + 1 tracked sig = 35 */
    assert(g_real_inits == 1 + 3 + 30 + 1);
    /* 1 boot + 1 pre-sched (cache+sig=2) + 30 cache = 33 */
    assert(g_real_deinits == 1 + 2 + 30);

    /* 3. Interleaved foreign task T2 + ISR during TiRtcInit: both pass through
     *    while T1 still reuses sig_first. */
    g_mid_init_hook = interleave_foreign_task_and_isr_hook;
    assert(TiRtcInit() == 0);
    g_mid_init_hook = NULL;
    assert(g_hook_ran == 1);
    assert(g_sig_refresh_lock == sig_first);
    assert(g_live_mutexes == 3);
    mock_tirtc_uninit();
    assert(g_live_mutexes == 2);

    /* 4. ISR context calling TiRtcInit directly passes through without arming scope. */
    g_in_isr = true;
    int inits_before_isr = g_real_inits;
    beken_mutex_t saved_sig = g_sig_refresh_lock;
    assert(TiRtcInit() == 0);
    assert(g_real_inits == inits_before_isr + 2); /* both cache and sig pass through */
    assert(g_sig_refresh_lock != sig_first);
    assert(rtos_deinit_mutex(&g_sig_refresh_lock) == kNoErr);
    mock_tirtc_uninit();
    g_sig_refresh_lock = saved_sig;
    g_in_isr = false;
    assert(g_live_mutexes == 2);

    /* 5. TiRtcInit failure unwinds scope cleanly so subsequent Task T2 can enter. */
    g_fail_tirtc_init = 1;
    assert(TiRtcInit() == -1);
    g_fail_tirtc_init = 0;
    assert(g_crit_depth == 0);

    /* 6. Sequential T2 TiRtcInit reuses sig_first, then upstream SDK fix auto-retires:
     *    after real deinit of g_sig_refresh_lock, next TiRtcInit allocates fresh handle. */
    g_cur_task = T2;
    assert(TiRtcInit() == 0);
    assert(g_sig_refresh_lock == sig_first);
    assert(g_live_mutexes == 3);
    /* Simulate upstream SDK fixing TiRtcUninit to deinit _sig_refresh_lock. */
    mock_tirtc_upstream_fixed_uninit();
    assert(g_sig_refresh_lock == NULL);
    assert(g_live_mutexes == 1);
    assert(TiRtcInit() == 0);
    assert(g_sig_refresh_lock != NULL && g_sig_refresh_lock != sig_first);
    assert(g_live_mutexes == 3);
    mock_tirtc_upstream_fixed_uninit();
    assert(g_live_mutexes == 1);

    /* 7. Outside TiRtcInit, normal mutexes create/destroy normally without guard interference. */
    beken_mutex_t app_m = (beken_mutex_t)(uintptr_t)0xdeadbeefU;
    assert(rtos_init_mutex(&app_m) == kNoErr);
    assert(app_m != (beken_mutex_t)(uintptr_t)0xdeadbeefU);
    assert(rtos_deinit_mutex(&app_m) == kNoErr);
    assert(g_crit_depth == 0);

    printf("bk_rtc_mutex_guard wrap integration PASS (live=%d real_inits=%d real_deinits=%d)\\n",
           g_live_mutexes, g_real_inits, g_real_deinits);
    return 0;
}
"""


class BkRtcMutexGuardTests(unittest.TestCase):
    def test_cmake_registers_guard_sources_and_wrap_flags(self) -> None:
        self.assertTrue(CORE_H.is_file(), f"missing {CORE_H}")
        self.assertTrue(CORE_C.is_file(), f"missing {CORE_C}")
        self.assertTrue(WRAP_C.is_file(), f"missing {WRAP_C}")
        cmake_text = AP_CMAKE.read_text(encoding="utf-8")
        self.assertIn("bk_rtc_mutex_guard_core.c", cmake_text)
        self.assertIn("bk_rtc_mutex_guard.c", cmake_text)
        self.assertIn("-Wl,--wrap=TiRtcInit", cmake_text)
        self.assertIn("-Wl,--wrap=rtos_init_mutex", cmake_text)
        self.assertIn("-Wl,--wrap=rtos_deinit_mutex", cmake_text)

    def test_core_state_machine_with_sanitizers(self) -> None:
        cc = shutil.which("cc") or shutil.which("gcc")
        self.assertIsNotNone(cc, "C compiler required")
        with tempfile.TemporaryDirectory(prefix="bk_rtc_guard_core_") as tmp:
            exe = Path(tmp) / "bk_rtc_mutex_guard_test"
            cmd = [
                cc,
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                f"-I{AP_DIR}",
                str(HOST_TEST_C),
                str(CORE_C),
                "-o",
                str(exe),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, msg=f"compile failed:\n{res.stdout}\n{res.stderr}")
            env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"}
            run = subprocess.run([str(exe)], capture_output=True, text=True, env=env, check=False)
            self.assertEqual(run.returncode, 0, msg=f"test failed:\n{run.stdout}\n{run.stderr}")

    @unittest.skipUnless(sys.platform.startswith("linux"), "GNU ld --wrap integration test requires Linux")
    def test_gnu_ld_wrap_integration_with_mock_rtos(self) -> None:
        if os.name != "posix" or os.uname().sysname != "Linux":
            self.skipTest("GNU ld --wrap host check requires Linux")
        cc = shutil.which("gcc") or shutil.which("cc")
        self.assertIsNotNone(cc, "C compiler required")
        with tempfile.TemporaryDirectory(prefix="bk_rtc_guard_wrap_") as tmp:
            inc = Path(tmp) / "mock_inc"
            (inc / "os").mkdir(parents=True)
            (inc / "os" / "os.h").write_text(MOCK_OS_H, encoding="utf-8")
            (inc / "FreeRTOS.h").write_text(MOCK_FREERTOS_H, encoding="utf-8")
            (inc / "task.h").write_text(MOCK_TASK_H, encoding="utf-8")
            mock_rtos = Path(tmp) / "mock_rtos.c"
            mock_tirtc = Path(tmp) / "mock_tirtc.c"
            mock_caller = Path(tmp) / "mock_caller.c"
            mock_rtos.write_text(MOCK_RTOS_C, encoding="utf-8")
            mock_tirtc.write_text(MOCK_TIRTC_C, encoding="utf-8")
            mock_caller.write_text(MOCK_CALLER_C, encoding="utf-8")
            exe = Path(tmp) / "wrap_test"
            cmd = [
                cc,
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                f"-I{inc}",
                f"-I{AP_DIR}",
                str(mock_caller),
                str(mock_tirtc),
                str(mock_rtos),
                str(CORE_C),
                str(WRAP_C),
                "-Wl,--wrap=TiRtcInit",
                "-Wl,--wrap=rtos_init_mutex",
                "-Wl,--wrap=rtos_deinit_mutex",
                "-o",
                str(exe),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, msg=f"wrap compile failed:\n{res.stdout}\n{res.stderr}")
            env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"}
            run = subprocess.run([str(exe)], capture_output=True, text=True, env=env, check=False)
            self.assertEqual(run.returncode, 0, msg=f"wrap test failed:\n{run.stdout}\n{run.stderr}")


if __name__ == "__main__":
    unittest.main()
