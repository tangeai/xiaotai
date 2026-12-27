// SPDX-License-Identifier: MIT
/* A deterministic UI contract source. All projection and key checks run on the owner. */
#include "xiaotai/companion_ui.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/view.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static xiaotai_ui_snapshot_t snap;
static xiaotai_ui_request_t last;
static xiaotai_signal_t done;
static unsigned posts, errors, toasts;
static char toast[96], payload[144];
static xiaotai_view_t page;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); ++errors; } } while (0)
#define BIT(action) (UINT64_C(1) << (action))

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out) { *out = snap; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    last = *req;
    return XIAOTAI_OK;
}

static uint8_t peer_dir;
xiaotai_err_t fixture_device(uint64_t book, uint16_t i, xiaotai_ui_contact_t *out)
{
    assert(book == snap.contacts_generation && i < snap.device_count);
    *out = (xiaotai_ui_contact_t){.name = "客厅", .video_dir = peer_dir};
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_wechat(uint64_t rev, uint16_t i, xiaotai_ui_wechat_contact_t *out)
{
    assert(rev == snap.wechat_contacts_revision && i < snap.wechat_count);
    *out = (xiaotai_ui_wechat_contact_t){.name = "妈妈", .video_capable = 1,
        .reserved = {[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] = peer_dir}};
    return XIAOTAI_OK;
}

static void capture(const xiaotai_view_t *v, void *ctx)
{
    (void)ctx;
    if (v->flags & XIAOTAI_VIEW_DISMISS) return;
    if (v->layer == XIAOTAI_LAYER_TOAST) {
        ++toasts;
        snprintf(toast, sizeof toast, "%s", v->text ? v->text : "");
    } else {
        page = *v;
        snprintf(payload, sizeof payload, "%s", v->text ? v->text : "");
    }
}

static const xiaotai_view_action_t *action(const char *intent)
{
    for (size_t i = 0; i < page.action_count; ++i)
        if (page.actions[i].intent && !strcmp(page.actions[i].intent, intent)) return &page.actions[i];
    return NULL;
}

static void sync_page(void)
{
    ++snap.revision;
    assert(xiaotai_companion_ui_sync() == XIAOTAI_OK);
}

static void gesture(uint32_t down, uint32_t up, unsigned clicks, unsigned hold, uint8_t expected)
{
    static uint32_t ms;
    size_t n;
    posts = 0;
    for (unsigned i = 0; i < clicks; ++i) {
        ms += 80;
        assert(xiaotai_companion_ui_poll_keys(down, ms, &n) == XIAOTAI_OK);
        ms += hold;
        assert(xiaotai_companion_ui_poll_keys(up, ms, &n) == XIAOTAI_OK);
    }
    ms += 350;
    assert(xiaotai_companion_ui_poll_keys(0, ms, &n) == XIAOTAI_OK);
    CHECK(expected ? posts == 1 && last.action == expected : posts == 0);
}

static void main_key(unsigned clicks, uint8_t expected)
{
    gesture(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, clicks, 55, expected);
}

static void verify(void *arg)
{
    (void)arg;
    xiaotai_view_set_sink(capture, NULL);
    sync_page();
    CHECK(!strcmp(page.title, "小钛"));
    snap.binding.generation = 4;
    snap.actions = BIT(XIAOTAI_UI_BIND_RETRY);
    sync_page();
    CHECK(action("companion.bind.retry"));
    CHECK(!action("companion.sys.reprov_ask"));
    snap.actions |= BIT(XIAOTAI_UI_REPROVISION);
    sync_page();
    CHECK(!strcmp(page.id, "bind.cancelled") && action("companion.bind.retry"));
    const xiaotai_view_action_t *reprovision = action("companion.sys.reprov_ask");
    CHECK(reprovision && !strcmp(reprovision->label, "重新配网"));
    snap.binding.state = XIAOTAI_UI_BIND_WAITING;
    strcpy(snap.binding.code, "012345");
    snap.bind_expiry_known = true;
    snap.bind_remaining_s = 60;
    snap.actions = BIT(XIAOTAI_UI_BIND_REPLAY_CODE) | BIT(XIAOTAI_UI_BIND_CANCEL) | BIT(XIAOTAI_UI_REPROVISION);
    sync_page();
    CHECK(page.timer_mode == XIAOTAI_TIMER_NONE && strstr(page.subtitle, "60"));
    CHECK(!action("companion.bind.replay") && action("companion.bind.cancel"));
    CHECK(!strcmp(payload, "012345") && action("companion.bind.qr_toggle"));
    main_key(1, 0);
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = true;
    snap.contacts_generation = 55;
    snap.wechat_count = 1;
    sync_page();
    CHECK(!strcmp(page.title, "小钛") && page.emotion);
    const xiaotai_view_action_t *quick = action("companion.call.quick");
    CHECK(quick && !quick->label && !strcmp(quick->icon, XIAOTAI_ICON_PHONE) && quick->value > 0);
    for (int i = 0; i < 2; ++i) {
        for (size_t j = 0; j < page.item_count; ++j) {
            CHECK(strcmp(page.items[j].intent, "companion.view.start"));
            CHECK(strcmp(page.items[j].intent, "companion.nav.network"));
        }
        assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_MENU) == XIAOTAI_OK);
    }
    snap.mic_muted = true;
    main_key(1, 0);
    CHECK(toasts == 1 && strstr(toast, "麦克风已关闭") && strstr(toast, "设置"));
    snap.mic_muted = false;
    main_key(1, XIAOTAI_UI_AI_START);
    main_key(2, XIAOTAI_UI_ROOM_JOIN_ASSIGNED);
    gesture(XIAOTAI_LIVE_KEY_PTT_PRESSED, XIAOTAI_LIVE_KEY_PTT_RELEASED, 1, 50, XIAOTAI_UI_ROOM_JOIN_ASSIGNED);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai.generation = 7;
    snap.actions = BIT(XIAOTAI_UI_AI_SUBMIT) | BIT(XIAOTAI_UI_AI_INTERRUPT);
    sync_page();
    CHECK(!action("companion.ai.submit") && action("companion.ai.interrupt"));
    main_key(1, XIAOTAI_UI_AI_INTERRUPT);
    main_key(2, XIAOTAI_UI_AI_STOP);
    gesture(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, 1, 700, XIAOTAI_UI_AI_STOP);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room.generation = 8;
    snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    main_key(2, XIAOTAI_UI_ROOM_LEAVE);
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    main_key(2, XIAOTAI_UI_ROOM_LEAVE);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    main_key(1, XIAOTAI_UI_VIEW_CLOSE);
    snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    snap.call.generation = 9;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    main_key(1, XIAOTAI_UI_ANSWER);
    main_key(2, XIAOTAI_UI_REJECT);
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 2, 50, XIAOTAI_UI_REJECT);
    snap.call.video = true;
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    sync_page();
    CHECK(strstr(payload, "接听后对方可见画面"));
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    main_key(1, XIAOTAI_UI_HANGUP);
    snap.actions = BIT(XIAOTAI_UI_CALL_VIDEO_ROTATE) | BIT(XIAOTAI_UI_CALL_CAMERA_TOGGLE);
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    sync_page();
    CHECK(!strcmp(payload, "单向视频（仅看对方画面）") && (page.flags & XIAOTAI_VIEW_VIDEO));
    CHECK(action("companion.call.rotate") && !action("companion.call.cam_toggle"));
    snap.call_is_wechat = true;
    sync_page();
    CHECK(!action("companion.call.rotate"));
    snap.call_is_wechat = false;
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    snap.call.video = true;
    sync_page();
    CHECK(!strcmp(payload, "单向视频（对方可见画面）") && !(page.flags & XIAOTAI_VIEW_VIDEO));
    CHECK(!action("companion.call.rotate") && action("companion.call.cam_toggle"));
    snap.call_camera_off = true;
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    sync_page();
    CHECK(!strcmp(page.title, "单向视频（摄像头已关）"));
    CHECK(!(page.flags & XIAOTAI_VIEW_VIDEO) && !action("companion.call.rotate"));
    const xiaotai_view_action_t *camera = action("companion.call.cam_toggle");
    CHECK(camera && !strcmp(camera->label, "摄像头已关"));
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    sync_page();
    CHECK(!strcmp(payload, "单向视频（仅看对方画面）") && (page.flags & XIAOTAI_VIEW_VIDEO));
    CHECK(!action("companion.call.cam_toggle"));
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    sync_page();
    CHECK(strstr(page.title, "双向视频") && action("companion.call.cam_toggle"));
    snap.actions = 0;
    sync_page();
    CHECK(!action("companion.call.cam_toggle") && strstr(page.title, "摄像头已关"));
    snap.call.video_dir = 255;
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    snap.call_camera_off = false;
    sync_page();
    CHECK(!strcmp(page.title, "视频方向待确认") && !(page.flags & XIAOTAI_VIEW_VIDEO));
    const unsigned before_end = toasts;
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    snap.call.end_reason = XIAOTAI_UI_PEER_REJECT;
    sync_page();
    sync_page();
    CHECK(toasts == before_end + 1 && strstr(toast, "拒接"));
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_SETTINGS) == XIAOTAI_OK);
    CHECK(action("companion.nav.network") && strcmp(page.status, "已同步"));
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_NETWORK) == XIAOTAI_OK);
    CHECK(!page.item_count && strstr(payload, "暂无"));
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_DIAG) == XIAOTAI_OK);
    CHECK(!page.item_count && strstr(payload, "暂无"));
    posts = 0;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_CONTACTS) == XIAOTAI_OK);
    sync_page();
    CHECK(posts == 1 && last.action == XIAOTAI_UI_CONTACTS_REFRESH);
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_ROOM_MENU));
    CHECK(page.item_count == 2 && !strcmp(page.items[0].label, "无密码创建") &&
          !strcmp(page.items[1].label, "有密码创建") && action("companion.nav.room_invite") &&
          !strcmp(action("companion.nav.room_invite")->label, "加入房间"));
    xiaotai_signal_give(&done);
}

static void fence(void *arg)
{
    (void)arg;
    sync_page();
    xiaotai_signal_give(&done);
}

static void operate(const char *intent, int value)
{
    if (intent) assert(!xiaotai_intent_post(intent, &(xiaotai_args_t){.value = value}));
    assert(!xiaotai_run(fence, NULL));
    assert(xiaotai_signal_take(&done, 5000));
}

static void verify_detail(bool wechat, uint8_t dir, bool audio, bool video, const char *label)
{
    const uint8_t voice = wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL;
    const uint8_t camera = wechat ? XIAOTAI_UI_WECHAT_VIDEO_DIAL : XIAOTAI_UI_VIDEO_DIAL;
    peer_dir = dir;
    snap.wechat_count = wechat;
    snap.device_count = !wechat;
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    snap.actions = (audio ? BIT(voice) : 0) | (video ? BIT(camera) : 0);
    operate("companion.nav.home", 0);
    posts = 0;
    operate("companion.call.quick", action("companion.call.quick")->value);
    assert(!posts && !strcmp(page.id, "contact.detail"));
    assert(page.item_count == (audio && label ? 2U : 1U));
    if (!audio && !label) {
        assert(!page.items[0].intent && (page.items[0].state & XIAOTAI_STATE_DISABLED));
        assert(strstr(page.items[0].label, "不可呼叫"));
        return;
    }
    if (audio) assert(!strcmp(page.items[0].label, "语音通话"));
    int ticket = page.items[0].value;
    if (label) assert(!strcmp(page.items[page.item_count - 1].label, label));
    if (!audio) operate("companion.detail.audio", ticket);
    if (!label) operate("companion.detail.video", ticket);
    assert(!posts);
    operate(label ? "companion.detail.video" : "companion.detail.audio", ticket);
    assert(posts == 1 && last.action == (label ? camera : voice) && !last.value &&
           last.generation == snap.contacts_generation);
}

static void verify_physical_call(void *arg)
{
    (void)arg;
    snap.device_count = 1;
    snap.wechat_count = 2;
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    peer_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    snap.actions = BIT(XIAOTAI_UI_WECHAT_VIDEO_DIAL) | BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    sync_page();
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 1, 50, XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    CHECK(!last.value && last.generation == snap.contacts_generation);
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    peer_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    sync_page();
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 1, 50, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    CHECK(!last.value && last.generation == snap.contacts_generation);
    xiaotai_signal_give(&done);
}

static void verify_modes(void)
{
    for (int wx = 0; wx <= 1; ++wx) {
        verify_detail(wx, 255, false, true, NULL);
        verify_detail(wx, XIAOTAI_UI_CALL_VIDEO_NONE, true, true, NULL);
        verify_detail(wx, XIAOTAI_UI_CALL_VIDEO_SENDRECV, true, false, NULL);
        verify_detail(wx, XIAOTAI_UI_CALL_VIDEO_RECVONLY, false, true, "单向视频（仅看对方画面）");
        verify_detail(wx, XIAOTAI_UI_CALL_VIDEO_SENDONLY, true, true, "单向视频（对方可见画面）");
        verify_detail(wx, XIAOTAI_UI_CALL_VIDEO_SENDRECV, true, true, "双向视频");
    }
}

int main(void)
{
    xiaotai_application_t app;
    const xiaotai_application_t *apps[] = {&app};
    assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
    assert(xiaotai_companion_ui_app(&app) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);
    assert(xiaotai_run(verify, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&done, 5000));
    verify_modes();
    assert(!xiaotai_run(verify_physical_call, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&done);
    return errors != 0;
}
