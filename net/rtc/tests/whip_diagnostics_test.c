// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "fake_tirtc.h"
#include "xiaotai/rtc_tirtc.h"

int main(void)
{
    const xiaotai_rtc_start_t opts = {.device_id = "device", .device_secret = "secret", .links = 1};
    const xiaotai_rtc_upcalls_t up = {0};
    const char raw[] = "peer_connection state change e=4 https://private.invalid/?sig=hidden TokenXYZ v=0 a=ice-pwd:private";
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    for (unsigned i = 0; i < 4; ++i) {
        fake_tirtc_reset();
        xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
        int detail = 0;
        assert(!b.ops->start(b.self, &opts, &up, &detail));
        if (i == 3) fake_tirtc.whip_result = TIRTC_E_HTTP_TIMEOUT;
        const xiaotai_err_t rc = b.ops->connect_service(b.self, "https://private.invalid/?sig=hidden",
                                                        "TokenXYZ", 1, &detail);
        assert(rc == (i == 3 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK));
        fake_tirtc.log_cb(raw, sizeof raw - 1);
        fake_tirtc.log_cb(raw, sizeof raw - 1);
        if (!i) fake_tirtc.cbs->on_command((tirtc_conn_t)(uintptr_t)7, 1, "private", 7);
        if (i == 1) fake_tirtc.log_cb("[RTC_THREAD_STAT] ice_udp", 25);
        if (i == 1 || i == 2) fake_tirtc.connect_cb(i == 1 ? -42 : 0, i == 1 ? NULL : (tirtc_conn_t)(uintptr_t)7,
                                      fake_tirtc.connect_user);
        b.ops->poll(b.self);
        assert(!b.ops->stop(b.self, &detail));
        const char closed[] = "peer_connection state change e=7";
        fake_tirtc.log_cb(closed, sizeof closed - 1);
        b.ops->poll(b.self);
        b.ops->uninit(b.self);
    }
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[512];
    unsigned summaries = 0;
    while (fgets(line, sizeof line, log)) {
        assert(!strstr(line, "private") && !strstr(line, "hidden") && !strstr(line, "TokenXYZ") &&
               !strstr(line, "v=0") && !strstr(line, "ice-pwd"));
        if (!strstr(line, "WHIP result=")) continue;
        assert(strstr(line, "tx=0") && strstr(line, "sdp=unknown"));
        if (summaries < 2) assert(strstr(line, "last_e=4") && strstr(line, "saw_e4=1"));
        if (!summaries) assert(strstr(line, "result=interrupted") && strstr(line, "rx=1"));
        else if (summaries == 1) {
            assert(strstr(line, "result=failed") && strstr(line, "detail=-42") && strstr(line, "rx=0"));
            assert(strstr(line, "ice_udp_seen=1"));
        } else assert(strstr(line, "result=http_timeout") && strstr(line, "last_e=-1"));
        ++summaries;
    }
    fclose(log);
    assert(summaries == 3);
    return 0;
}
