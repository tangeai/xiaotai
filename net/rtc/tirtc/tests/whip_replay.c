// SPDX-License-Identifier: MIT
/* The SDK prints e=N directly to stdout. Its independent transport callback
 * supplies transition arguments before that print, even at TiRTC WARN. */
#define _POSIX_C_SOURCE 200809L
#include "fake_tirtc.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stdout, "%d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name
void whip_start(bool incoming);
void whip_dial(void);
void whip_cancel(bool invitation);
void whip_collect(void);
void whip_peer_left(void);

enum replay {
    NORMAL, RETRY, TIMEOUT, CANCEL, PREEMPT, CANCEL_STOP, WITHDRAW, NO_FOUR, FIVE, INCOMING,
    LATE, RESTART_FAILED, DRAIN_TIMEOUT, WAIT_STOPPED, PEER_LEFT, INVALID, FAST, SLOW, AT_PROBE
};
static enum replay scenario;
static xiaotai_signal_t ready, admitted, closed;
static unsigned elapsed, retry_ms, connected, ended, started, end_ms;
static xiaotai_err_t result;
static _Thread_local bool owner, dialing;

static void report(const char *fmt, ...)
{
    if (scenario == NO_FOUR || fake_tirtc.transport_level < 6 || !fake_tirtc.transport_cb) return;
    va_list args;
    va_start(args, fmt);
    fake_tirtc.transport_cb(fmt, args);
    va_end(args);
}

static void transition(int from, int to)
{
    report("unknown format %s"); /* No arguments: reject before consuming any. */
    report("(%s:%d) peerconnection_changestate ice=%p  %d->%d",
           "private", 685, (void *)&fake_tirtc, from, to);
}

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return owner ? 1000000LL + elapsed * 1000LL : __real_xiaotai_time_us();
}

static void on_stop(void)
{
    if (fake_tirtc.stops != 1 || ended) return;
    CHECK(!fake_tirtc.transport_level);
    if (scenario == CANCEL_STOP) whip_cancel(false);
    if (scenario == RESTART_FAILED) fake_tirtc.init_result = TIRTC_E_LACK_OF_RESOURCE;
    if (scenario == DRAIN_TIMEOUT) elapsed = 15000;
    if (scenario == WAIT_STOPPED) fake_tirtc.defer_stop = 1;
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (!owner || !fake_tirtc.dials || ms > 20) return __real_xiaotai_signal_take(signal, ms);
    if (!dialing) {
        CHECK(__real_xiaotai_signal_take(&admitted, 2000));
        dialing = true;
        CHECK(fake_tirtc.log_level == 2);
        transition(0, 1);
        transition(1, 3);
        if (scenario == INVALID) {
            report(NULL);
            report("(%s:%d) peerconnection_changestate ice=%p %d->%d");
            transition(-1, 4);
            transition(4, 4);
            transition(5, 4);
            transition(3, 8);
        }
        if (scenario == INVALID || scenario == AT_PROBE) {
            const char legacy[] = "peer_connection state change e=4";
            fake_tirtc.log_cb(legacy, sizeof legacy - 1);
        }
    }
    if (fake_tirtc.dials == 2 && !retry_ms) {
        CHECK(fake_tirtc.stops == 1 && fake_tirtc.uninits == 1 && fake_tirtc.inits == 2);
        CHECK(!strcmp(fake_tirtc.service, "peer"));
        retry_ms = elapsed;
        CHECK((uintptr_t)fake_tirtc.connect_user == 2);
        if (scenario == LATE) fake_tirtc.connect_cb(0, (void *)(uintptr_t)9, (void *)(uintptr_t)1);
        transition(3, 4);
    }
    elapsed += ms;
    if (ended || connected) return false;
    CHECK(elapsed <= 15000);
    if (fake_tirtc.defer_stop && elapsed >= 5850) {
        CHECK(!fake_tirtc.uninits && fake_tirtc.inits == 1);
        fake_tirtc.defer_stop = 0;
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    }
    if (scenario == LATE && elapsed == 5600)
        fake_tirtc.connect_cb(0, (void *)(uintptr_t)8, fake_tirtc.connect_user);
    if (scenario == PEER_LEFT && elapsed == 1000) whip_peer_left();
    if (elapsed == 400 && scenario != INVALID) transition(3, 4);
    if (elapsed == 1200 && scenario == FIVE) transition(4, 5);
    if (elapsed == 2000 && scenario != INVALID) transition(3, 4); /* duplicate */
    if ((scenario == NORMAL && elapsed == 800) || (scenario == FAST && elapsed == 300) ||
        (scenario == SLOW && elapsed == 2000) || (scenario == AT_PROBE && elapsed == 5500) ||
        ((scenario == RETRY || scenario == LATE || scenario == WAIT_STOPPED || scenario == NO_FOUR) &&
         retry_ms && elapsed == retry_ms + 400)) {
        transition(4, 5);
        fake_tirtc.connect_cb(0, (void *)(uintptr_t)7, fake_tirtc.connect_user);
    }
    if ((scenario == CANCEL || scenario == WITHDRAW) && elapsed == 1000)
        whip_cancel(scenario == WITHDRAW);
    if (scenario == PREEMPT && retry_ms && elapsed == retry_ms + 200) whip_cancel(false);
    return false;
}

xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    if (strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC)) return XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event *event = data;
    CHECK(size == sizeof *event);
    if (event->state == RTC(READY)) {
        owner = true;
        ++started;
        xiaotai_signal_give(&ready);
    } else if (event->state == RTC(CONNECTED)) {
        ++connected;
        whip_cancel(false);
    } else if (event->state == RTC(ENDED)) {
        ++ended;
        result = event->result;
        end_ms = elapsed;
    } else if (event->state == RTC(CLOSED)) {
        xiaotai_signal_give(&closed);
    }
    return XIAOTAI_OK;
}

static void replay(enum replay mode, unsigned attempts, unsigned success)
{
    const int64_t before = xiaotai_mem_host_outstanding();
    scenario = mode;
    elapsed = retry_ms = connected = ended = started = end_ms = 0;
    fake_tirtc_reset();
    fake_tirtc.on_stop = on_stop;
    whip_start(mode == INCOMING || mode == INVALID);
    CHECK(xiaotai_signal_take(&ready, 2000));
    whip_dial();
    xiaotai_signal_give(&admitted);
    CHECK(xiaotai_signal_take(&closed, 2000));
    whip_collect();
    printf("mode=%d dials=%u retry_ms=%u connected=%u end_ms=%u result=%d stops=%u uninits=%u\n",
           mode, fake_tirtc.dials, retry_ms, connected, end_ms, result, fake_tirtc.stops, fake_tirtc.uninits);
    CHECK(started == 1 && ended == 1 && connected == success);
    CHECK(fake_tirtc.dials == attempts && fake_tirtc.stops == attempts && fake_tirtc.uninits == attempts);
    CHECK(fake_tirtc.inits == fake_tirtc.uninits && !fake_tirtc.transport_level);
    CHECK(fake_tirtc.disconnects == success + (mode == LATE ? 2U : 0U));
    CHECK(xiaotai_mem_host_outstanding() == before);
    if (attempts == 2) CHECK(retry_ms >= 5500 && retry_ms <= 6000);
    if (mode == NORMAL) CHECK(end_ms == 800);
    if (mode == FAST) CHECK(end_ms == 300);
    if (mode == SLOW) CHECK(end_ms == 2000);
    if (mode == AT_PROBE) CHECK(end_ms == 5500);
    if (attempts == 2 && success) CHECK(end_ms == retry_ms + 400);
    if (mode == WAIT_STOPPED) CHECK(retry_ms >= 5850);
    if (mode == PEER_LEFT) CHECK(end_ms == 1000);
    if (mode == CANCEL || mode == WITHDRAW) CHECK(end_ms == 1000);
    if (mode == CANCEL_STOP) CHECK(end_ms >= 5400 && end_ms <= 6400);
    if (mode == PREEMPT) CHECK(end_ms == retry_ms + 200);
    if (mode == TIMEOUT || mode == INVALID || mode == FIVE || mode == INCOMING || mode == DRAIN_TIMEOUT)
        CHECK(end_ms == 15000 && result == XIAOTAI_ERR_TIMEOUT);
    else if (mode == RESTART_FAILED) CHECK(result == XIAOTAI_ERR_NO_MEM);
    else CHECK(!result);
}

int main(int argc, char **argv)
{
    (void)argv;
    CHECK(!xiaotai_signal_init(&ready) && !xiaotai_signal_init(&admitted) && !xiaotai_signal_init(&closed));
    CHECK(!xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO));
    if (argc == 1) {
        FILE *log = tmpfile();
        int saved = dup(STDERR_FILENO);
        CHECK(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
        replay(INCOMING, 1, 0);
        replay(INVALID, 1, 0);
        fflush(stderr);
        CHECK(dup2(saved, STDERR_FILENO) >= 0);
        close(saved);
        rewind(log);
        char line[512];
        unsigned summaries = 0;
        while (fgets(line, sizeof line, log)) {
            CHECK(!strstr(line, "private") && !strstr(line, "peerconnection_changestate"));
            if (!strstr(line, "WHIP result=")) continue;
            puts(line);
            CHECK(strstr(line, summaries ? "last_e=3 saw_e4=0" : "last_e=4 saw_e4=1"));
            CHECK(strstr(line, summaries ? "e4_at_us=0" : "e4_at_us=1400000"));
            ++summaries;
        }
        fclose(log);
        CHECK(summaries == 2);
    } else {
        replay(NO_FOUR, 2, 1); /* No transport callbacks at all. */
        replay(FAST, 1, 1);
        replay(NORMAL, 1, 1);
        replay(SLOW, 1, 1);
        replay(AT_PROBE, 1, 1); /* Poll the answer before expiring the probe. */
        replay(CANCEL, 1, 0);
        replay(RETRY, 2, 1);
        replay(TIMEOUT, 2, 0);
        replay(PREEMPT, 2, 0);
        replay(CANCEL_STOP, 1, 0);
        replay(WITHDRAW, 1, 0);
        replay(FIVE, 2, 0); /* e=5 without a backend answer is still pending. */
        replay(LATE, 2, 1);
        replay(RESTART_FAILED, 1, 0);
        replay(DRAIN_TIMEOUT, 1, 0);
        replay(WAIT_STOPPED, 2, 1);
        replay(PEER_LEFT, 1, 0);
    }
    xiaotai_signal_deinit(&ready);
    xiaotai_signal_deinit(&admitted);
    xiaotai_signal_deinit(&closed);
    return 0;
}
