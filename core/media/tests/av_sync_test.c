// SPDX-License-Identifier: MIT
#include "av_sync.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
    AvSync s = {.early_ms = 10, .late_ms = 60};
    uint32_t audio = UINT32_MAX - 9;
    AvDecision d = xt_av_sync_at(&s, &audio, 20, 500);
    CHECK(d.action == XT_AV_WAIT && d.drift_ms == 30 && d.wait_ms == 20);
    audio = 10;
    CHECK(xt_av_sync_at(&s, &audio, 20, 520).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, &audio, audio - 60, 520).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, &audio, audio - 61, 520).action == XT_AV_DROP_LATE);
    CHECK(s.rendered == 2 && s.waited == 1 && s.dropped == 1 && !s.unsynced);

    audio = 5000;
    CHECK(xt_av_sync_at(&s, &audio, 5200, 530).action == XT_AV_RENDER);
    audio = 0;
    CHECK(xt_av_sync_at(&s, &audio, 200, 540).action == XT_AV_RENDER);
    CHECK(s.unsynced == 2);
    CHECK(xt_av_sync_at(&s, &audio, 200, 550).wait_ms == 100);

    xt_av_sync_reset(&s);
    CHECK(!s.rendered && !s.waited && !s.dropped && !s.unsynced);
    CHECK(xt_av_sync_at(&s, NULL, 100, UINT32_MAX - 9).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, NULL, 160, 10).wait_ms == 30);
    CHECK(xt_av_sync_at(&s, NULL, 160, 40).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, NULL, 160, 111).action == XT_AV_DROP_LATE);
    CHECK(xt_av_sync_at(&s, NULL, 9000, 112).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, NULL, 9040, 113).wait_ms == 29);
    CHECK(s.local_polls == 6 && s.unsynced == 1);
    audio = 9050;
    CHECK(xt_av_sync_at(&s, &audio, 9050, 114).drift_ms == 0);
    CHECK(xt_av_sync_at(&s, NULL, 9090, 124).wait_ms == 20);
    CHECK(xt_av_sync_at(NULL, NULL, 123, 0).action == XT_AV_RENDER);
    xt_av_sync_reset(&s);
    audio = 100;
    CHECK(xt_av_sync_at(&s, &audio, 300, 0).wait_ms == 100);
    CHECK(xt_av_sync_at(&s, &audio, 300, 100).wait_ms == 90);
    CHECK(xt_av_sync_at(&s, &audio, 300, 190).action == XT_AV_RENDER);
    CHECK(s.local_polls == 2);
    audio = 270;
    CHECK(xt_av_sync_at(&s, &audio, 300, 200).wait_ms == 20);
    CHECK(xt_av_sync_at(&s, NULL, 600, 10).action == XT_AV_RENDER);
    CHECK(xt_av_sync_at(&s, NULL, 630, 20).wait_ms == 10);
    xt_av_sync_reset(NULL);
    return 0;
}
