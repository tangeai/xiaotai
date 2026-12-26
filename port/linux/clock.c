// SPDX-License-Identifier: MIT
/* The board's time daemon owns NTP. Observe the real wall clock through the
 * common 3.0 gate. Never unset TZ, change the RTC or spawn a second daemon on
 * boot. A deliberate call of xiaotai_clock_set_unix_ms is the sole writer. */
#include "clock_internal.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <time.h>
#include <sys/timex.h>

int64_t clock_wall_ms(void)
{
    struct timespec ts;
    return clock_gettime(CLOCK_REALTIME, &ts) ? 0 : (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
bool clock_wall_set(int64_t ms)
{
    if (ms <= XIAOTAI_CLOCK_VALID_AFTER_S * 1000) return false;
    struct timespec ts = {.tv_sec = (time_t)(ms / 1000), .tv_nsec = (long)(ms % 1000) * 1000000L};
    return (int64_t)ts.tv_sec == ms / 1000 && !clock_settime(CLOCK_REALTIME, &ts);
}
uint32_t clock_service_budget(size_t servers)
{
    (void)servers;
    return 15000;
}
/* The common gate serializes starts. Polling callers need an independent
 * observer. A successful edge counts once even if the kernel keeps TIME_OK
 * for hours. A rejected second wall-clock read does not consume the edge. */
static void *observe(void *unused)
{
    (void)unused;
    int64_t initial = clock_wall_ms();
    int64_t start = xiaotai_time_us();
    clock_service_started(true);
    uint32_t pause = 20;
    bool reported = false;
    for (;;) {
        struct timex status = {0};
        int state = adjtimex(&status);
        int64_t now = clock_wall_ms();
        if (state < 0 || state == TIME_ERROR || (status.status & STA_UNSYNC) ||
            now <= XIAOTAI_CLOCK_VALID_AFTER_S * 1000) {
            reported = false;
        } else if (!reported) {
            int64_t sample = xiaotai_time_us();
            xiaotai_clock_stats_t before, after;
            xiaotai_clock_stats(&before);
            if (clock_service_answer(initial + (sample - start) / 1000, now)) {
                clock_service_stopped();
                return NULL;
            }
            /* false means either rejection or successful continuous mode. */
            xiaotai_clock_stats(&after);
            reported = before.invalid == after.invalid;
            if (reported) {
                initial = now;
                start = sample;
            }
        }
        xiaotai_delay_ms(pause);
        if (pause < 320) pause *= 2;
    }
}

bool clock_service_start(const clock_servers_t *servers, bool release_after_start)
{
    (void)servers;
    (void)release_after_start;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return false;
    pthread_t thread;
    int rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (!rc) rc = pthread_attr_setstacksize(&attr, 128U * 1024U);
    if (!rc) rc = pthread_create(&thread, &attr, observe, NULL);
    pthread_attr_destroy(&attr);
    return !rc;
}

void clock_service_poll(void)
{ /* independent observer, no caller-side I/O */
}
void clock_service_wait_timed_out(void)
{ /* the OS time service remains active */
}
bool clock_parallel_probe(const clock_servers_t *servers, int64_t *ms, uint32_t *invalid)
{
    (void)servers;
    *invalid = 0;
    *ms = clock_wall_ms();
    return false; /* no independent network probe on Linux */
}
