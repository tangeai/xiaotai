"""Exercise monitor timing and camera lease cleanup."""
import unittest

from test_s3_product_regressions import ROOT, function, run_c


PROJECT = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
SERVICES = PROJECT / "src/services"
PROBE = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include "vision_monitor.h"
#include "vision_camera.h"

static int fail_cond_clock;

static int monitor_clock_gettime(clockid_t clock, struct timespec *result) {
    int rc = clock_gettime(clock, result);
    /* Model a realtime timestamp sampled just before a backward clock step. */
    if (!rc && clock == CLOCK_REALTIME) result->tv_sec += 3600;
    return rc;
}

static int monitor_condattr_setclock(pthread_condattr_t *attr, clockid_t clock) {
    assert(clock == CLOCK_MONOTONIC);
    if (fail_cond_clock) {
        fail_cond_clock = 0;
        return ENOTSUP;
    }
    return pthread_condattr_setclock(attr, clock);
}

#define clock_gettime monitor_clock_gettime
#define pthread_condattr_setclock monitor_condattr_setclock
#include "vision_monitor.c"
#undef pthread_condattr_setclock
#undef clock_gettime

int rv1106_vision_camera_frame(uint8_t buffer[VISION_NV12_BYTES]) {
    memset(buffer, 128, VISION_NV12_BYTES);
    return 0;
}

void rv1106_vision_camera_close(int release_lease) { (void)release_lease; }

int main(void) {
    VisionMonitorSnapshot snapshot = {0};
#ifdef INJECT_COND_CLOCK_FAILURE
    fail_cond_clock = 1;
    vision_monitor_set_enabled(1);
    vision_monitor_snapshot(&snapshot);
    assert(!snapshot.enabled && snapshot.state == VISION_ERROR);
    assert(snapshot.error == -ENOTSUP);
#endif
    vision_monitor_set_enabled(1);
    for (unsigned i = 0; i < 150; ++i) {
        vision_monitor_snapshot(&snapshot);
        if (snapshot.frames >= 3) break;
        nanosleep(&(struct timespec){.tv_nsec = 20000000L}, NULL);
    }
    vision_monitor_set_enabled(0);
    vision_monitor_shutdown();
    assert(snapshot.frames >= 3);
}
"""


class VisionMonitorTest(unittest.TestCase):
    def run_worker(self, *defines):
        run_c(PROBE, include_dirs=(PROJECT / "include", SERVICES),
              sources=tuple(SERVICES / f"vision_{name}.c" for name in ("rules", "flame", "person")),
              libraries=("m", "pthread"), cflags=("-D_POSIX_C_SOURCE=200809L", *defines))

    def test_wall_clock_rollback_does_not_stall_sampling(self):
        self.run_worker()

    def test_clock_setup_failure_leaves_worker_retryable(self):
        self.run_worker("-DINJECT_COND_CLOCK_FAILURE")

    def test_final_close_restores_only_monitor_owned_camera(self):
        media = (PROJECT / "src/rv1106_media.c").read_text(encoding="utf-8")
        run_c(r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static struct {
    pthread_mutex_t lock;
    pthread_cond_t transition_done;
    int transitioning, vision_chn, vision_lock_owned, lock_fd;
} g = {.lock=PTHREAD_MUTEX_INITIALIZER, .transition_done=PTHREAD_COND_INITIALIZER};
static unsigned stops, restores, closes;
#define close close_test
#define fprintf(...) ((void)0)

static void stop_vision_camera(void)
{
    assert(g.vision_chn);
    g.vision_chn = 0;
    ++stops;
}

static int restore_rkipc(void)
{
    assert(!g.vision_chn && g.lock_fd == 10);
    ++restores;
    return 0;
}

static int close_test(int descriptor)
{
    assert(descriptor == 10);
    ++closes;
    return 0;
}
''' + function(media, "rv1106_vision_camera_close") + r'''

int main(void)
{
    g.vision_chn = 1;
    g.vision_lock_owned = 1;
    g.lock_fd = 10;
    rv1106_vision_camera_close(0);
    assert(stops == 1 && !restores && !closes && g.vision_lock_owned);
    rv1106_vision_camera_close(1);
    assert(restores == 1 && closes == 1 && g.lock_fd == -1 && !g.vision_lock_owned);
    rv1106_vision_camera_close(1);
    assert(restores == 1 && closes == 1);

    /* A real media lease took the descriptor while monitoring was active. */
    g.vision_chn = 1;
    g.lock_fd = 10;
    rv1106_vision_camera_close(1);
    assert(stops == 2 && restores == 1 && closes == 1 && g.lock_fd == 10);
}
''', libraries=("pthread",))


if __name__ == "__main__":
    unittest.main()
