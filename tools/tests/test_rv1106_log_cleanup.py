"""Exercise persistent RV1106 failure retries with captured warnings."""
import unittest

from test_s3_product_regressions import ROOT, function, run_c


SERVICES = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w/src/services"


class Rv1106RetryLogTest(unittest.TestCase):
    def test_alternating_malformed_audio_keeps_playing_and_limits_warnings(self):
        media = (SERVICES.parent / "rv1106_media.c").read_text(encoding="utf-8")
        worker = function(media, "playback_worker")
        declaration = worker.split("AudioItem item;", 1)[1].split("int16_t pcm", 1)[0]
        start = worker.index("            if (samples > 0)")
        delivery = worker[start:worker.index("\n        }\n        atomic_store", start)]
        run_c(r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>

enum { SAMPLES=320, RATE=16000 };
static struct {
    atomic_uint prompt_token, business;
    atomic_int playback_error;
} g;
static unsigned delivered, warnings;
static int64_t clock_ms;

static int64_t now_ms(void) { return clock_ms; }
static int ao_send(const int16_t *pcm, unsigned count, int live, uint32_t rx) {
    assert(pcm && count == SAMPLES);
    return 0;
}
static void playback_clock_delivered(unsigned business, uint64_t generation,
                                      uint64_t epoch, uint32_t time, unsigned samples) {
    assert(!business && !generation && !epoch && time == 20 && samples == SAMPLES);
    ++delivered;
}
static void warn(FILE *file, const char *format, ...) {
    assert(file == stderr && format);
    ++warnings;
}

int main(void) {
    struct {unsigned prompt_token, generation, epoch, timestamp_ms, business, received_ms;} item = {0};
    int live = 1;
    int16_t pcm[SAMPLES] = {0};
    const int inputs[] = {320, -1, 320, -3, -1, 320, -3};
    const int64_t times[] = {0, 0, 20, 40, 4999, 4999, 5000};
    const unsigned expected_warnings[] = {0, 1, 1, 1, 1, 1, 2};
''' + declaration + r'''
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        int samples = inputs[i];
        clock_ms = times[i];
#define fprintf warn
''' + delivery + r'''
#undef fprintf
        assert(warnings == expected_warnings[i]);
    }
    assert(delivered == 3);
}
''')

    def test_settings_retry_does_not_repeat_unchanged_errors(self):
        source = (SERVICES / "app_model.c").read_text(encoding="utf-8")
        worker = function(source, "worker")
        start = worker.index("        if(dirty", worker.index("if(volume!=model.applied_volume)"))
        retries = worker[start:worker.index("        usleep(100000);", start)]
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static struct {
    pthread_mutex_t lock;
    int settings_dirty, expression_dirty;
} model = {.lock=PTHREAD_MUTEX_INITIALIZER, .settings_dirty=1, .expression_dirty=1};
static time_t retry_after, expression_retry_after;
static int settings_error, expression_error, result;
static unsigned saves, expressions, settings_warnings, expression_warnings;

static int save_settings(int volume, int brightness) {
    assert(volume == 40 && brightness == 60);
    ++saves;
    return result;
}

static int save_expression(const char *key, int variant) {
    assert(!strcmp(key, "neutral") && variant == 1);
    ++expressions;
    return result;
}

static void warn(FILE *file, const char *format, ...) {
    assert(file == stderr);
    if (strstr(format, "expression")) ++expression_warnings;
    else ++settings_warnings;
}

static void step(time_t seconds) {
    struct timespec now = {.tv_sec=seconds};
    int dirty = model.settings_dirty && now.tv_sec >= retry_after;
    int expression_dirty = model.expression_dirty && now.tv_sec >= expression_retry_after;
    int volume = 40, brightness = 60, expression_variant = 1;
    const char *expression_key = "neutral";
    if(dirty) model.settings_dirty=0;
    if(expression_dirty) model.expression_dirty=0;
#define fprintf warn
''' + retries + r'''
#undef fprintf
}

int main(void) {
    result = -ENOSPC;
    step(10);
    assert(saves == 1 && expressions == 1 &&
           settings_warnings == 1 && expression_warnings == 1 &&
           retry_after == 12 && expression_retry_after == 12);
    step(11);
    assert(saves == 1 && expressions == 1);
    step(12);
    assert(saves == 2 && expressions == 2 &&
           settings_warnings == 1 && expression_warnings == 1 &&
           retry_after == 14 && expression_retry_after == 14);
    result = -EIO;
    step(14);
    assert(settings_warnings == 2 && expression_warnings == 2);
    result = 0;
    step(16);
    assert(saves == 4 && expressions == 4 &&
           !model.settings_dirty && !model.expression_dirty);
    result = -EIO;
    model.settings_dirty = model.expression_dirty = 1;
    step(17);
    assert(saves == 5 && expressions == 5 &&
           settings_warnings == 3 && expression_warnings == 3);
}
''', libraries=("pthread",), cflags=("-Wno-unused-variable",))

    def test_dhcp_retry_warns_on_changed_failure_or_new_episode(self):
        source = (SERVICES / "network_service.c").read_text(encoding="utf-8")
        start = source.index("        if(now>=w.dhcp_reconcile_at)")
        retries = source[start:source.index("        gateway_recovery(&w);", start)]
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

enum { APP_NETWORK_CONNECTED=1, WNOHANG=1 };
typedef struct {
    int command, events, dhcp_recovery_error;
    int64_t dhcp_reconcile_at;
    pid_t managed_dhcp_pid;
} Worker;
static Worker w = {.command=3, .events=4};
static struct {
    pthread_mutex_t lock;
    struct {int state, connecting;} snapshot;
    int count;
} net = {.lock=PTHREAD_MUTEX_INITIALIZER, .snapshot={.state=APP_NETWORK_CONNECTED}};
static int lookup = -ESRCH, recovery = -EIO;
static unsigned attempts, warnings;

static int dhcp_select(Worker *worker, pid_t *pid, uint64_t *start, int create) {
    assert(worker == &w && pid && start);
    attempts += !!create;
    return create ? recovery : lookup;
}

static int close(int fd) { assert(fd >= 0); return 0; }
static pid_t waitpid(pid_t pid, int *status, int flags) {
    (void)pid; (void)status; (void)flags;
    assert(!"unexpected child");
    return -1;
}
static void warn(FILE *file, const char *format, ...) {
    assert(file == stderr && format);
    ++warnings;
}

static void step(int64_t now) {
#define fprintf warn
''' + retries + r'''
#undef fprintf
}

int main(void) {
    step(0);
    assert(attempts == 1 && warnings == 1 && w.dhcp_reconcile_at == 5000);
    step(4999);
    assert(attempts == 1 && warnings == 1);
    step(5000);
    assert(attempts == 2 && warnings == 1 && w.dhcp_reconcile_at == 10000);
    recovery = -ENOSPC;
    step(10000);
    assert(attempts == 3 && warnings == 2 && w.dhcp_reconcile_at == 15000);
    lookup = 10;
    step(15000);
    assert(attempts == 3 && warnings == 2 && w.dhcp_reconcile_at == 16000);
    lookup = -ESRCH;
    step(16000);
    assert(attempts == 4 && warnings == 3 && w.dhcp_reconcile_at == 21000);
}
''', libraries=("pthread",))


if __name__ == "__main__":
    unittest.main()
