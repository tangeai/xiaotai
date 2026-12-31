// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static xiaotai_signal_t done;
static unsigned starts, cancels, fences;
static enum { NORMAL, RESET_RACE, RESET_BUSY, RESET_RACE_BUSY } scenario;
static uint64_t last;
static xiaotai_live_net_snapshot_t ap = {.setup_state = XIAOTAI_UI_SETUP_WAITING, .setup_name = "AP"};

static xiaotai_err_t snapshot(xiaotai_live_net_snapshot_t *out, void *ctx)
{
    (void)ctx;
    *out = ap;
    return XIAOTAI_OK;
}

static xiaotai_err_t request(uint8_t action, uint64_t id, void *ctx)
{
    CHECK(xiaotai_on_owner() && ctx == &ap);
    if (action == XIAOTAI_LIVE_GUIDE_CANCEL) {
        CHECK(id == last && (cancels < starts || scenario == RESET_BUSY || scenario == RESET_RACE_BUSY));
        ++cancels;
        return XIAOTAI_OK;
    }
    CHECK(action == XIAOTAI_LIVE_GUIDE_AP_PROVISIONING && id > last);
    last = id;
    if (scenario == RESET_RACE || scenario == RESET_RACE_BUSY) {
        /* Hold owner admission until the non-owner seals (or incorrectly
         * wipes) the session. No timer or other owner job can run yet. */
        xiaotai_signal_give(&done);
        const int64_t end = xiaotai_time_us() + 2000000;
        for (;;) {
            live_lock_acquire();
            const bool sealed = g_live.ai.io_stopping || !g_live_variant.system_hooks.on_local_guide;
            live_lock_release();
            if (sealed) break;
            CHECK(xiaotai_time_us() < end);
            xiaotai_delay_ms(1);
        }
    }
    return ++starts == 3 ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_media_status_t fence(uint64_t id)
{
    CHECK(xiaotai_on_owner() && id == last && cancels > fences);
    ++fences;
    return (scenario == RESET_BUSY || scenario == RESET_RACE_BUSY) && fences == 1 ? XIAOTAI_MEDIA_BUSY : XIAOTAI_MEDIA_OK;
}

static void open_during_reset(void *ctx)
{
    (void)ctx;
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url"));
    if (scenario == RESET_RACE || scenario == RESET_RACE_BUSY) {
        /* Cancellation must precede the next queued owner step. */
        CHECK(cancels == 1 && fences == 1);
        live_lock_acquire();
        CHECK(!g_live.guide_request);
        live_lock_release();
    }
    xiaotai_signal_give(&done);
}

static void exercise(void *ctx)
{
    (void)ctx;
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "", "url"));
    CHECK(!xiaotai_live_refresh_net_snapshot() && !starts);
    ap.setup_address[0] = 'u';
    CHECK(!xiaotai_live_refresh_net_snapshot() && starts == 1);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 1);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_CONNECTING, "AP", "url") && cancels == 1);
    CHECK(!xiaotai_live_refresh_net_snapshot() && starts == 2);
    ap.setup_state = XIAOTAI_UI_SETUP_OFF;
    CHECK(!xiaotai_live_refresh_net_snapshot() && cancels == 2);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 3);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 3);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_REJECTED, NULL, NULL) && cancels == 2);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 4);
    CHECK(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING}));
    CHECK(cancels == 3);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 4);
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_OFF, NULL, NULL));
    CHECK(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, "AP", "url") && starts == 5);
    xiaotai_signal_give(&done);
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        if (!strcmp(argv[1], "race")) scenario = RESET_RACE;
        else if (!strcmp(argv[1], "busy")) scenario = RESET_BUSY;
        else scenario = RESET_RACE_BUSY;
    }
    CHECK(!xiaotai_signal_init(&done));
    xiaotai_live_set_assembly(&(xiaotai_live_assembly_hooks_t){.net_snapshot = snapshot});
    xiaotai_live_set_system_hooks(&(xiaotai_live_system_hooks_t){.ctx = &ap, .on_local_guide = request});
    CHECK(!xiaotai_framework_start(&(xiaotai_framework_config_t){0}));
    if (scenario != NORMAL) xiaotai_live_set_media(&(xiaotai_live_media_ops_t){.prompt_cancel = fence});
    CHECK(!xiaotai_run(scenario == NORMAL ? exercise : open_during_reset, NULL));
    CHECK(xiaotai_signal_take(&done, 3000));
    xiaotai_live_reset();
    if (scenario == RESET_RACE || scenario == RESET_RACE_BUSY) CHECK(xiaotai_signal_take(&done, 3000));
    xiaotai_framework_reset();
    if (scenario == NORMAL) CHECK(cancels == 4);
    else {
        CHECK(starts == 1 && fences == (scenario == RESET_RACE ? 1U : 2U));
        CHECK(!g_live.ai.io_stopping && !g_live.guide_request && !g_live_variant.system_hooks.on_local_guide);
    }
    xiaotai_signal_deinit(&done);
    return 0;
}
