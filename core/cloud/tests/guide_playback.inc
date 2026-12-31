// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>

void guide_double_click(void);

static void click_and_flush(void)
{
    guide_double_click();
    wait_owner_settled();
    wait_owner_settled();
}

static void guide_takeover(void *ctx)
{
    const uint64_t retired = voice_last;
    const unsigned before = guide_erases;
    const bool ring = ctx != NULL;
    const uint64_t next = live_next_prompt_generation();
    if (ring) {
        const xiaotai_media_prompt_options_t opts = {.repeat_count = 0, .gap_ms = 700};
        xiaotai_media_status_t rc = guide_media.prompt_start(next, XIAOTAI_MEDIA_PROMPT_RINGTONE, &opts);
        assert(!rc);
    } else {
        /* Borrow the valid test WAV as the binding controller's separate asset. */
        bool loaded = guide_env.voice_load(guide_asset, 33446);
        assert(loaded);
        bool started = guide_env.voice_start(next, true);
        assert(started);
        const uint64_t busy = live_next_prompt_generation();
        xiaotai_err_t err = guide_hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION,
                                                      busy, guide_hooks.ctx);
        assert(err == XIAOTAI_ERR_BUSY);
        guide_env.voice_stop(retired);
    }
    xiaotai_err_t err = guide_hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_CANCEL, retired, guide_hooks.ctx);
    assert(!err && guide_erases == before + 1 && guide_opens == guide_closes + 1);
    err = guide_hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION, retired, guide_hooks.ctx);
    assert(err == XIAOTAI_ERR_INVALID_STATE);
    if (ring) {
        xiaotai_media_status_t rc = guide_media.prompt_cancel(next);
        assert(!rc);
    } else {
        guide_env.voice_stop(next);
    }
    assert(guide_opens == guide_closes && guide_erases == before + (ring ? 1 : 2));
}

static void test_local_prompt(bool screen)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_err_t err = xiaotai_hal_init();
    assert(!err);
    g_prepare_needs = XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_KEY |
                      (screen ? XIAOTAI_NEED_DISPLAY : 0);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    err = xiaotai_live_start_last_error();
    assert(!err);
    install_bound_identity();
    const uint8_t mac[] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    err = xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac);
    assert(!err);
    err = xiaotai_event_emit("net.up", &up, NULL, 0);
    assert(!err);
    xiaotai_ui_snapshot_t snap;
    bool online = wait_snap(snap_resident_with_contacts, &snap, 5000);
    assert(online && !snap.wechat_count);
    wait_owner_settled();
    xiaotai_media_status_t rc = xiaotai_media_set_output(37, false);
    assert(!rc);
    click_and_flush();
    if (screen) {
        assert(!guide_loads && !guide_opens);
        reset_harness();
        return;
    }
    assert(guide_loads == 1 && guide_opens == 1);
    err = xiaotai_live_set_resident(true);
    assert(!err);
    wait_owner_settled();
    assert(guide_loads == 1);
    const int64_t until = xiaotai_time_us() + 5000000;
    while (!guide_erases && xiaotai_time_us() < until) xiaotai_delay_ms(5);
    assert(guide_erases == 1 && guide_closes == 1 && guide_samples == 33402 && guide_pcm);
    rc = xiaotai_media_set_output(37, true);
    assert(!rc);
    click_and_flush();
    assert(guide_loads == 1);
    rc = xiaotai_media_set_output(0, false);
    assert(!rc);
    click_and_flush();
    assert(guide_loads == 1);
    rc = xiaotai_media_set_output(37, false);
    assert(!rc);
    guide_error = XIAOTAI_MEDIA_BUSY;
    click_and_flush();
    assert(guide_loads == 2 && guide_erases == 2 && guide_opens == 1);
    guide_error = XIAOTAI_MEDIA_UNSUPPORTED;
    click_and_flush();
    assert(guide_loads == 3 && guide_erases == 3 && guide_opens == 1);
    guide_error = 0;
    click_and_flush();
    click_and_flush();
    assert(guide_loads == 5 && guide_opens == 3 && guide_closes == 2 && guide_erases == 4);
    err = xiaotai_run(guide_takeover, NULL);
    assert(!err);
    wait_owner_settled();
    click_and_flush();
    err = xiaotai_run(guide_takeover, &guide_hooks);
    assert(!err);
    wait_owner_settled();
    click_and_flush();
    assert(guide_loads == 7 && guide_erases == 7 && guide_closes + 1 == guide_opens);
    reset_harness();
    assert(guide_closes == guide_opens && guide_erases == 8);
}
