// SPDX-License-Identifier: MIT
/* A deterministic UI contract source. All projection and key checks run on the owner. */
#undef xiaotai_ui_surface_register
#undef xiaotai_mem_calloc
#include "companion_ui_internal.h"
#include "companion_faces.h"
#include "branding_fixture.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_types.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/view.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static xiaotai_ui_snapshot_t snap;
static xiaotai_ui_request_t last;
static xiaotai_signal_t done;
static bool busy_listen;
static unsigned posts, errors, toasts;
static bool notice_visible;
static uint32_t notice_duration;
static char toast[96], payload[144];
static xiaotai_view_t page;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); ++errors; } } while (0)
#define BIT(action) (UINT64_C(1) << (action))

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out) { *out = snap; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    last = *req;
    if (busy_listen && req->action == XIAOTAI_UI_ROOM_LISTEN) {
        busy_listen = false;
        return XIAOTAI_ERR_BUSY;
    }
    return XIAOTAI_OK;
}

static xiaotai_ui_ota_snapshot_t ota;
static xiaotai_timer_fn_t poll_tick, tail_tick;
static bool refuse_tail;
static unsigned tail_arms;

xiaotai_err_t fixture_timer(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    CHECK(delay);
    if (ctx) {
        CHECK(ctx == companion_ui_state());
        CHECK((delay >= 300 && delay <= 400) || delay == 10);
        ++tail_arms;
        if (refuse_tail) return XIAOTAI_ERR_NO_MEM;
        tail_tick = fn;
        *id = UINT32_MAX;
        return XIAOTAI_OK;
    }
    *id = 1;
    poll_tick = fn;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_ota(xiaotai_ui_ota_snapshot_t *out)
{
    assert(out->version == XIAOTAI_UI_OTA_SNAPSHOT_VERSION && out->size == sizeof(*out));
    if (!ota.generation) return XIAOTAI_ERR_NOT_SUPPORTED;
    *out = ota;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_member(uint64_t rev, uint16_t i, xiaotai_ui_room_member_t *out)
{
    assert(rev == snap.revision && i < snap.room_members);
    *out = (xiaotai_ui_room_member_t){0};
    snprintf(out->name, sizeof out->name, "member-%u", (unsigned)i);
    return XIAOTAI_OK;
}

static uint8_t peer_dir;
static unsigned offline_count;
xiaotai_err_t fixture_device(uint64_t book, uint16_t i, xiaotai_ui_contact_t *out)
{
    assert(book == snap.contacts_generation && i < snap.device_count);
    *out = (xiaotai_ui_contact_t){.name = "客厅", .video_dir = peer_dir, .online_known = i < offline_count};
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
    if (v->layer == XIAOTAI_LAYER_TOAST && v->id && !strcmp(v->id, "ai.start.error")) {
        notice_visible = !(v->flags & XIAOTAI_VIEW_DISMISS);
        notice_duration = v->duration_ms;
    }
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

static uint32_t gesture_ms;

static void gesture(uint32_t down, uint32_t up, unsigned clicks, unsigned hold, uint8_t expected)
{
    size_t n;
    posts = 0;
    for (unsigned i = 0; i < clicks; ++i) {
        gesture_ms += 80;
        assert(xiaotai_companion_ui_poll_keys(down, gesture_ms, &n) == XIAOTAI_OK);
        gesture_ms += hold;
        assert(xiaotai_companion_ui_poll_keys(up, gesture_ms, &n) == XIAOTAI_OK);
    }
    gesture_ms += 350;
    assert(xiaotai_companion_ui_poll_keys(0, gesture_ms, &n) == XIAOTAI_OK);
    CHECK(expected ? posts == 1 && last.action == expected : posts == 0);
}

static void main_key(unsigned clicks, uint8_t expected)
{
    gesture(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, clicks, 55, expected);
}

static void verify_faces(void)
{
    CHECK(COMPANION_FACE_COUNT == 21);
    assert(companion_face_at(0) && companion_face_at(11) && companion_face_at(20));
    CHECK(!strcmp(companion_face_at(0)->label, "平静"));
    CHECK(!strcmp(companion_face_at(11)->key, "thinking"));
    CHECK(!strcmp(companion_face_at(11)->label, "思考"));
    CHECK(!strcmp(companion_face_at(20)->key, "confused"));
    CHECK(!companion_face_at(21) && !companion_face_at(22) && !companion_face_at(UINT32_MAX));
    /* Runtime expressions can appear at home but cannot be selected. */
    snap.home_emotion_index = 21;
    sync_page();
    CHECK(!strcmp(page.emotion, "listening"));
    snap.home_emotion_index = 22;
    sync_page();
    CHECK(!strcmp(page.emotion, "ambient"));
    snap.home_emotion_index = UINT8_MAX;
    sync_page();
    CHECK(!strcmp(page.emotion, "neutral"));
    snap.home_emotion_index = 0;
    sync_page();
}

static void verify_provisioning(void)
{
    /* OPENING and OPEN share the same snapshot state. Only OPEN has an address. */
    snap.provisioning = XIAOTAI_UI_SETUP_WAITING;
    sync_page();
    CHECK(page.kind == XIAOTAI_VIEW_PROGRESS && !strcmp(page.id, "setup.progress"));
    CHECK(!strcmp(payload, "正在等待热点就绪…"));
    CHECK(!(page.flags & XIAOTAI_VIEW_QR) && !page.item_count);

    strcpy(snap.setup_name, "Test-AP");
    strcpy(snap.setup_address, "http://10.42.0.1/setup");
    sync_page();
    CHECK(page.kind == XIAOTAI_VIEW_CODE && !strcmp(page.id, "setup.ap"));
    CHECK(!(page.flags & XIAOTAI_VIEW_QR) && !page.image && !payload[0]);
    CHECK(page.title && !strcmp(page.title, "配置网络"));
    CHECK(page.subtitle && !strcmp(page.subtitle, "连接 2.4 GHz Wi-Fi，让设备上线"));
    CHECK(page.item_count == 2 && page.items &&
          !strcmp(page.items[0].label, "1. 手机连接设备热点（无需密码）\n提示“无互联网”是正常的") &&
          !strcmp(page.items[1].label, "2. 选择要连接的 Wi-Fi 并输入密码\n配网页没自动弹出？用浏览器访问"));
    CHECK(page.item_count == 2 && !strcmp(page.items[0].detail, snap.setup_name) &&
          !strcmp(page.items[1].detail, snap.setup_address));

    snap.setup_name[0] = '\0';
    sync_page();
    CHECK(!strcmp(page.id, "setup.progress") && !page.item_count);
    strcpy(snap.setup_name, "Test-AP");
    snap.setup_address[0] = '\0';
    sync_page();
    CHECK(!strcmp(payload, "正在等待热点就绪…") && !(page.flags & XIAOTAI_VIEW_QR) && !page.item_count);
    snap.setup_name[0] = '\0';
    snap.provisioning = XIAOTAI_UI_SETUP_OFF;
}

static void verify_net_fault(void)
{
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
    sync_page();
    CHECK(page.kind == XIAOTAI_VIEW_NOTICE && !strcmp(page.id, "net.fault"));
    CHECK(!strcmp(page.title, "网络模块启动失败") && !strcmp(payload, "请检查联网固件"));
    verify_provisioning();
    snap.bind_reason = XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND;
    sync_page();
    CHECK(!strcmp(payload, "设备已解绑，正在获取绑定码"));
    snap.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    for (uint8_t fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK; fault <= XIAOTAI_LIVE_NET_FAULT_ERROR; ++fault) {
        if (fault == XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED) continue;
        snap.net_fault = fault;
        sync_page();
        CHECK(page.kind == XIAOTAI_VIEW_NOTICE && !strcmp(page.title, "网络模块未就绪"));
        CHECK(!strcmp(payload, "请检查网络模块"));
    }
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_NONE;
    sync_page();
    CHECK(!strcmp(page.id, "startup") && !strcmp(payload, "正在启动并连接网络…"));
}

static void verify_ai_double_click(void)
{
    const unsigned before = toasts;
    snap.actions |= BIT(XIAOTAI_UI_AI_STOP) | BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL) | BIT(XIAOTAI_UI_DIAL) |
                    BIT(XIAOTAI_UI_WECHAT_VIDEO_DIAL) | BIT(XIAOTAI_UI_VIDEO_DIAL);
    snap.device_count = 2;
    offline_count = 1;
    main_key(2, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    CHECK(last.generation == snap.contacts_generation && !last.value);
    snap.ai_phase = XIAOTAI_UI_AI_THINKING;
    snap.actions &= ~BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    main_key(2, XIAOTAI_UI_DIAL);
    CHECK(last.generation == snap.contacts_generation && last.value == 1);
    snap.wechat_count = 0;
    ++snap.contacts_generation;
    snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
    main_key(2, XIAOTAI_UI_DIAL);
    CHECK(last.generation == snap.contacts_generation && last.value == 1);
    snap.actions &= ~BIT(XIAOTAI_UI_DIAL);
    main_key(2, 0);
    snap.actions |= BIT(XIAOTAI_UI_DIAL) | BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    offline_count = 2;
    main_key(2, 0);
    snap.device_count = offline_count = 0;
    sync_page();
    main_key(2, 0);
    CHECK(!strcmp(page.id, "ai.talk") && toasts == before);
    snap.wechat_count = 1;
    snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    main_key(2, 0);
    snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    main_key(2, XIAOTAI_UI_AI_STOP);
    CHECK(last.generation == snap.ai.generation);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
}

static void verify(void *arg)
{
    (void)arg;
    xiaotai_view_set_sink(capture, NULL);
    verify_net_fault();
    verify_provisioning();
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
    CHECK(!strcmp(payload, "012345") && !action("companion.bind.qr_toggle"));
    main_key(1, 0);
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = true;
    snap.contacts_generation = 55;
    snap.wechat_count = 1;
    sync_page();
    CHECK(!strcmp(page.title, "小钛") && page.emotion);
    verify_faces();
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
    snap.wechat_contacts_revision = 3;
    snap.actions = BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    main_key(2, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    gesture(XIAOTAI_LIVE_KEY_PTT_PRESSED, XIAOTAI_LIVE_KEY_PTT_RELEASED, 1, 50, 0);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai.generation = 7;
    snap.actions = BIT(XIAOTAI_UI_AI_SUBMIT) | BIT(XIAOTAI_UI_AI_INTERRUPT);
    sync_page();
    CHECK(!action("companion.ai.submit") && action("companion.ai.interrupt"));
    snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
    main_key(1, 0);
    snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    main_key(1, 0);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    main_key(1, XIAOTAI_UI_AI_INTERRUPT);
    verify_ai_double_click();
    for (unsigned phase = XIAOTAI_UI_AI_LISTENING; phase <= XIAOTAI_UI_AI_SPEAKING; ++phase) {
        snap.ai_phase = phase;
        gesture(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, 1, 700, XIAOTAI_UI_AI_STOP);
        CHECK(last.generation == 7);
    }
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room.generation = 8;
    snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    main_key(2, 0);
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.actions = BIT(XIAOTAI_UI_ROOM_TALK);
    gesture(XIAOTAI_LIVE_KEY_PTT_PRESSED, XIAOTAI_LIVE_KEY_PTT_RELEASED, 1, 50, 0);
    snap.actions |= BIT(XIAOTAI_UI_ROOM_LISTEN);
    posts = 0;
    size_t n;
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, gesture_ms += 50, &n));
        CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK && last.generation == 8);
        snap.ptt = 1;
        CHECK(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_RELEASED, gesture_ms += 50, &n));
        CHECK(posts == 1 && tail_tick);
    }
    if (tail_tick) tail_tick(companion_ui_state());
    CHECK(posts == 2 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 8);
    snap.ptt = 0;
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    main_key(1, XIAOTAI_UI_VIEW_CLOSE);
    snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK;
    snap.call.generation = 9;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    main_key(1, XIAOTAI_UI_ANSWER);
    main_key(2, XIAOTAI_UI_REJECT);
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 2, 50, XIAOTAI_UI_REJECT);
    snap.call.state = XIAOTAI_UI_CALL_DIALING;
    main_key(1, XIAOTAI_UI_HANGUP);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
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
    const xiaotai_view_action_t *rotate = action(COMP_INTENT_CALL_ROTATE);
    CHECK(rotate && !strcmp(rotate->label, "旋转画面") && !action(COMP_INTENT_CALL_CAM_TOGGLE));
    snap.actions &= ~BIT(XIAOTAI_UI_CALL_VIDEO_ROTATE);
    sync_page();
    CHECK(!action(COMP_INTENT_CALL_ROTATE));
    snap.actions |= BIT(XIAOTAI_UI_CALL_VIDEO_ROTATE);
    snap.call.video = false;
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    sync_page();
    CHECK(!action(COMP_INTENT_CALL_ROTATE) && !(page.flags & XIAOTAI_VIEW_VIDEO));
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    snap.call.video = true;
    sync_page();
    CHECK(!strcmp(payload, "单向视频（对方可见画面）") && !(page.flags & XIAOTAI_VIEW_VIDEO));
    CHECK(!action("companion.call.rotate") && action("companion.call.cam_toggle"));
    snap.call_is_wechat = false;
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
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_NONE;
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
    const unsigned before_room = posts;
    strcpy(snap.room_code, "001234");
    snap.room_error = XIAOTAI_UI_ROOM_ERR_FULL;
    sync_page();
    CHECK(page.item_count == 3 && !strcmp(page.status, "房间人数已满"));
    snap.room_error = UINT8_MAX;
    sync_page();
    CHECK(!strcmp(page.status, "房间操作失败"));
    snap.room_error = XIAOTAI_UI_ROOM_ERR_NONE;
    sync_page();
    CHECK(!strcmp(page.status, "001234") && posts == before_room);
    snap.room_code[0] = 0;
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
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 1, 50, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_HOME));
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    ++snap.ai_start_error_seq;
    sync_page();
    CHECK(notice_visible);
    main_key(2, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    CHECK(!last.value && last.generation == snap.contacts_generation);
    sync_page();
    CHECK(!notice_visible);
    /* The key poll can observe a cleared sequence before the next projection. */
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    ++snap.ai_start_error_seq;
    assert(!xiaotai_companion_ui_poll_keys(0, gesture_ms, NULL));
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_CONNECT;
    sync_page();
    CHECK(!notice_visible);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    peer_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    sync_page();
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 1, 50, XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    CHECK(!last.value && last.generation == snap.contacts_generation);
    snap.wechat_count = 0;
    ++snap.contacts_generation;
    snap.actions = BIT(XIAOTAI_UI_DIAL);
    snap.device_count = 2;
    offline_count = 1;
    sync_page();
    main_key(2, XIAOTAI_UI_DIAL);
    CHECK(last.value == 1 && last.generation == snap.contacts_generation);
    offline_count = 2;
    main_key(2, 0);
    offline_count = 0;
    snap.device_count = 0;
    ++snap.contacts_generation;
    sync_page();
    gesture(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED, 1, 50, 0);
    CHECK(!strcmp(page.id, "guide.wechat"));
    snap.wechat_count = 1;
    ++snap.wechat_contacts_revision;
    ++snap.contacts_generation;
    sync_page();
    CHECK(strcmp(page.id, "guide.wechat") && strstr(toast, "微信授权成功"));
    CHECK(!posts || (posts == 1 && last.action == XIAOTAI_UI_CONTACTS_REFRESH));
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

static void verify_camera_denied(void)
{
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_TALKING, .generation = 88,
        .video = 1, .video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY};
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    snap.actions = BIT(XIAOTAI_UI_CALL_CAMERA_TOGGLE);
    operate(NULL, 0);
    const int ticket = action("companion.call.hangup")->value;
    assert(ticket > 0);
    posts = 0;
    operate("companion.call.cam_toggle", ticket);
    CHECK(!posts);
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    snap.actions = 0;
    operate(NULL, 0);
    operate("companion.call.cam_toggle", ticket);
    CHECK(!posts);
    snap.actions = BIT(XIAOTAI_UI_CALL_CAMERA_TOGGLE);
    operate(NULL, 0);
    operate("companion.call.cam_toggle", ticket);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_CALL_CAMERA_TOGGLE && last.generation == 88);
    snap.call = (xiaotai_ui_call_t){0};
    snap.call_video_dir = 0;
    operate(NULL, 0);
}

static void enter_text(const char *intent, const char *text)
{
    xiaotai_args_t args = {0};
    snprintf(args.text, sizeof args.text, "%s", text);
    assert(!xiaotai_intent_post(intent, &args));
    operate(NULL, 0);
}

static void verify_contact_presence(void)
{
    const uint64_t mask = BIT(XIAOTAI_UI_DIAL) | BIT(XIAOTAI_UI_VIDEO_DIAL) | BIT(XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    const uint8_t dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    xiaotai_ui_contact_t device = {0};
    CHECK(companion_device_presence(&device) == COMP_PRESENCE_UNKNOWN);
    device.online = 1;
    CHECK(companion_device_presence(&device) == COMP_PRESENCE_UNKNOWN);
    device.online_known = 1;
    CHECK(companion_device_presence(&device) == COMP_PRESENCE_ONLINE);
    device.online = 0;
    CHECK(companion_device_presence(&device) == COMP_PRESENCE_OFFLINE);

    CHECK(!companion_dial_action(mask, false, COMP_PRESENCE_OFFLINE, false, dir));
    CHECK(!companion_dial_action(mask, false, COMP_PRESENCE_OFFLINE, true, dir));
    CHECK(companion_dial_action(mask, false, COMP_PRESENCE_UNKNOWN, false, dir) == XIAOTAI_UI_DIAL);
    CHECK(companion_dial_action(mask, false, COMP_PRESENCE_UNKNOWN, true, dir) == XIAOTAI_UI_VIDEO_DIAL);
    CHECK(!companion_dial_action(0, false, COMP_PRESENCE_ONLINE, false, dir));
    CHECK(!companion_dial_action(mask, false, COMP_PRESENCE_ONLINE, true, 0));
    CHECK(companion_dial_action(mask, true, COMP_PRESENCE_OFFLINE, false, dir) == XIAOTAI_UI_WECHAT_AUDIO_DIAL);
}

static void verify_room_inputs(void)
{
    const char *submit = "companion.room.invite_submit";
    const char *key = "companion.room.key";
    operate("companion.room.create_prot", 0);
    posts = 0;
    static const char *const invalid[] = {"", "0", "01", "012", "012x"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        enter_text("companion.room.invite_pass", invalid[i]);
        unsigned before = toasts;
        operate(submit, 0);
        CHECK(!posts && toasts == before + 1 && strstr(toast, "密码"));
    }
    enter_text("companion.room.invite_pass", "0124");
    operate(key, 32 + 10);
    operate(key, 32 + 3);
    operate(submit, 0);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_CREATE_PROTECTED && !last.invite.code[0] &&
          !strcmp(last.invite.password, "0123"));
    operate("companion.nav.room_invite", 0);
    posts = 0;
    enter_text("companion.room.invite_code", "12345x");
    unsigned before = toasts;
    operate(submit, 0);
    CHECK(!posts && toasts == before + 1 && strstr(toast, "房号"));
    enter_text("companion.room.invite_code", "001234");
    operate(key, 12);
    CHECK(!strcmp(page.id, "room.password"));
    operate(key, 12);
    CHECK(!posts);
    operate(key, 16 + 1);
    operate(submit, 0);
    CHECK(!posts);
    operate(key, 16 + 10);
    operate(key, 16 + 12);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_JOIN_INVITE &&
          !strcmp(last.invite.code, "001234") && !last.invite.password[0]);
    const char *exits[] = {"companion.nav.back", "companion.nav.settings", "companion.nav.contacts"};
    for (size_t i = 0; i < sizeof exits / sizeof *exits; ++i) {
        operate("companion.nav.room_invite", 0);
        enter_text("companion.room.invite_code", "000123");
        operate(submit, 0);
        enter_text("companion.room.invite_pass", "0123");
        operate(exits[i], 0);
        const companion_ui_state_t *st = companion_ui_state();
        CHECK(!st->invite_code[0] && !st->invite_password[0] && st->room_input == ROOM_NUMBER);
    }
}

static void verify_members(void)
{
    posts = 0;
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(!posts);
    snap.room.generation = 73;
    snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    snap.room_members = 0;
    operate(NULL, 0);
    CHECK(!strcmp(page.id, "room.active") && !strstr(page.subtitle, "成员 1 人"));
    CHECK(page.item_count == 1 && !strcmp(page.items[0].label, "正在加入房间"));
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.actions = BIT(XIAOTAI_UI_ROOM_TALK);
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(!posts);
    snap.actions |= BIT(XIAOTAI_UI_ROOM_LISTEN);
    snap.ptt = 1;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(!posts);
    snap.ptt = 0;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK && last.generation == 73);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(posts == 1);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK);
    const unsigned arms = tail_arms;
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    CHECK(posts == 1 && tail_arms == arms);
    snap.ptt = 1;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK);
    refuse_tail = true; /* No owner timer available: fail closed. */
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    refuse_tail = false;
    CHECK(posts == 2 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 73);
    snap.ptt = 0;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    CHECK(posts == 3 && last.action == XIAOTAI_UI_ROOM_TALK);
    ++snap.room.generation;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    CHECK(posts == 3);
    CHECK(strstr(page.subtitle, "成员 1 人") && !strcmp(page.items[0].label, "本机"));
    snap.room_members = 2;
    operate(NULL, 0);
    CHECK(strstr(page.subtitle, "成员 2 人") && page.item_count == 2);
    CHECK(!strcmp(page.items[0].label, "member-0") && !strcmp(page.items[1].label, "member-1"));
    snap.room_members = 7;
    operate(NULL, 0);
    CHECK(strstr(page.title, "1/3") && (action("companion.room.prev")->state & XIAOTAI_STATE_DISABLED));
    operate("companion.room.page_next", 0);
    CHECK(!strcmp(page.items[0].label, "member-3"));
    operate("companion.room.prev", 0);
    CHECK(!strcmp(page.items[0].label, "member-0"));
    operate("companion.room.page_next", 0);
    operate("companion.room.page_next", 0);
    CHECK(page.item_count == 1 && !strcmp(page.items[0].label, "member-6"));
    snap.room_members = 4;
    operate(NULL, 0);
    CHECK(strstr(page.title, "1/2") && !strcmp(page.items[0].label, "member-0"));
    snap.room_members = 0;
    operate(NULL, 0);
    CHECK(page.item_count == 1 && strstr(page.subtitle, "成员 1 人") && !strcmp(page.items[0].label, "本机"));
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    operate(NULL, 0);
    CHECK(strcmp(page.id, "room.active") && (!page.subtitle || !strstr(page.subtitle, "成员 1 人")));
    for (size_t i = 0; i < page.item_count; ++i)
        CHECK(strcmp(page.items[i].label, "本机"));
    operate("companion.nav.home", 0);
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data)
{
    (void)x; (void)y; (void)w; (void)h; (void)data;
    return XIAOTAI_OK;
}

static uint32_t now;
int64_t fixture_clock(void) { return (int64_t)now * 1000; }

static size_t requested;
void *fixture_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK) {
        requested = count * size;
        if (requested > 323728U) return NULL;
    }
    return xiaotai_mem_calloc(kind, count, size);
}

static bool acquire(void *ctx, uint32_t seq, xiaotai_live_video_frame_t *frame)
{
    (void)ctx; (void)seq; (void)frame;
    assert(false);
    return false;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx; (void)frame;
    assert(false);
}

static void verify_canvas(void)
{
    const xiaotai_live_display_t d = {.width = 368, .height = 448, .strip_rows = 6, .present = present};
    const xiaotai_live_video_source_t video = {.acquire = acquire, .release = release};
    CHECK(xiaotai_companion_ui_install(&d, &video) == XIAOTAI_OK);
    CHECK(requested == 329856U && companion_live_installed() && !companion_video_available());
    xiaotai_application_t app;
    CHECK(!xiaotai_companion_ui_app(&app) && !strcmp(app.name, "companion_ui"));
    xiaotai_companion_ui_uninstall();
}

static void edge(uint32_t keys, unsigned delta)
{
    now += delta;
    size_t n;
    assert(!xiaotai_companion_ui_poll_keys(keys, now, &n));
}

static void click(unsigned delay)
{
    edge(XIAOTAI_LIVE_KEY_PRESSED, delay);
    edge(XIAOTAI_LIVE_KEY_RELEASED, 50);
}

static void verify_keys(void *arg)
{
    (void)arg;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room.generation = 81;
    snap.actions = BIT(XIAOTAI_UI_ROOM_TALK) | BIT(XIAOTAI_UI_ROOM_LISTEN);
    posts = 0;
    edge(XIAOTAI_LIVE_KEY_PRESSED, 500);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK);
    edge(0, 260);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    snap.call.generation = 52;
    busy_listen = true;
    edge(XIAOTAI_LIVE_KEY_RELEASED, 20);
    CHECK(posts == 2 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 81);
    edge(0, 20);
    CHECK(posts == 3 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 81);
    busy_listen = false;
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.actions = BIT(XIAOTAI_UI_AI_START);
    for (unsigned i = 0; i < 3; ++i) {
        snap.call.state = i == 0 ? XIAOTAI_UI_CALL_TALKING : i == 1 ? XIAOTAI_UI_CALL_RINGING : XIAOTAI_UI_CALL_IDLE;
        snap.ai.state = i == 2 ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE;
        snap.ai.generation = 63;
        ++snap.call.generation;
        posts = 0;
        if (i == 2) {
            edge(XIAOTAI_LIVE_KEY_PRESSED, 500);
            edge(XIAOTAI_LIVE_KEY_RELEASED, 700);
        } else {
            click(500);
            if (i) click(100);
        }
        CHECK(posts == 1 && last.action == (i == 0 ? XIAOTAI_UI_HANGUP : i == 1 ? XIAOTAI_UI_REJECT : XIAOTAI_UI_AI_STOP));
        snap.call.state = XIAOTAI_UI_CALL_IDLE;
        snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        edge(0, 500); /* The old page can linger after the end request. */
        click(319);
        CHECK(posts == 1);
        click(269); /* 50 ms held + 269 ms up, still inside the renewed window. */
        CHECK(posts == 1);
        click(270); /* Exactly 320 ms from the discarded down edge. */
        edge(0, 350);
        CHECK(posts == 2 && last.action == XIAOTAI_UI_AI_START);
    }
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    click(500);
    CHECK(last.action == XIAOTAI_UI_HANGUP);
    ++snap.call.generation;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    click(100);
    edge(0, 350);
    CHECK(last.action == XIAOTAI_UI_ANSWER);
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    click(100);
    CHECK(last.action == XIAOTAI_UI_HANGUP);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.actions = BIT(XIAOTAI_UI_ROOM_TALK) | BIT(XIAOTAI_UI_ROOM_LISTEN);
    edge(XIAOTAI_LIVE_KEY_PRESSED, 100);
    edge(0, 260);
    CHECK(last.action == XIAOTAI_UI_ROOM_TALK);
    edge(XIAOTAI_LIVE_KEY_RELEASED, 20);
    CHECK(last.action == XIAOTAI_UI_ROOM_TALK && tail_tick);
    busy_listen = true;
    if (tail_tick) tail_tick(companion_ui_state());
    CHECK(last.action == XIAOTAI_UI_ROOM_LISTEN && !busy_listen);
    const unsigned attempts = posts;
    if (tail_tick) tail_tick(companion_ui_state());
    edge(0, 20);
    CHECK(posts == attempts + 1 && last.action == XIAOTAI_UI_ROOM_LISTEN);
    xiaotai_signal_give(&done);
}

static xiaotai_ui_pointer_ops_t pointer;
static xiaotai_live_input_t input;

xiaotai_err_t fixture_surface(const xiaotai_ui_surface_t *surface,
                              const xiaotai_ui_pointer_ops_t *ops, uint8_t *index)
{
    if (ops) pointer = *ops;
    return xiaotai_ui_surface_register(surface, ops, index);
}

static xiaotai_err_t input_poll(xiaotai_live_input_t *out)
{
    *out = input;
    return XIAOTAI_OK;
}

static void read_contact(void *arg)
{
    (void)arg;
    poll_tick(NULL);
    xiaotai_signal_give(&done);
}

static void contact(unsigned delta, unsigned x, bool expected)
{
    now += delta;
    for (int down = 1; down >= 0; --down) {
        input = (xiaotai_live_input_t){.down = down, .x = x, .y = 188};
        assert(!xiaotai_run(read_contact, NULL));
        assert(xiaotai_signal_take(&done, 5000));
        xiaotai_ui_pointer_sample_t sample;
        assert(!pointer.read(pointer.ctx, &sample));
        CHECK(sample.pressed == (down && expected));
    }
}

static void verify_start_errors(void)
{
    static const struct {
        uint8_t reason;
        const char *text;
    } cases[] = {
        {XIAOTAI_UI_AI_START_ERROR_NO_MEMORY, "内存不足，AI 启动失败"},
        {XIAOTAI_UI_AI_START_ERROR_CONNECT, "AI 连接失败，请重试"},
        {XIAOTAI_UI_AI_START_ERROR_TIMEOUT, "AI 启动超时，请重试"},
        {XIAOTAI_UI_AI_START_ERROR_MEDIA, "音频启动失败，请重试"},
        {XIAOTAI_UI_AI_START_ERROR_RESOURCE, "音视频繁忙，请稍后重试"},
        {XIAOTAI_UI_AI_START_ERROR_OTHER, "AI 启动失败，请重试"},
        {XIAOTAI_UI_AI_START_ERROR_OFFLINE, "设备未联网，请检查网络"},
    };
    unsigned count = toasts;
    ota = (xiaotai_ui_ota_snapshot_t){0};
    operate(NULL, 0);
    snap.ai_start_error_seq = 0;
    operate(NULL, 0);
    CHECK(!notice_visible && toasts == count);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    snap.ai_start_error_seq = 254;
    operate(NULL, 0);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_OTHER;
    operate(NULL, 0);
    CHECK(!notice_visible && toasts == count);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        snap.ai_start_error = cases[i].reason;
        snap.ai_start_error_seq = i ? i : 255;
        operate(NULL, 0);
        ++count;
        CHECK(notice_visible && toasts == count && !strcmp(toast, cases[i].text));
        CHECK(notice_duration == 4000 && !strcmp(page.id, "home"));
        now += 3999;
        operate(NULL, 0);
        CHECK(notice_visible && toasts == count);
        ++now;
        /* The owner tick must expire the notice even on a quiet snapshot. */
        assert(!xiaotai_run(read_contact, NULL));
        assert(xiaotai_signal_take(&done, 5000));
        CHECK(!notice_visible);
        operate(NULL, 0);
        CHECK(!notice_visible && toasts == count);
    }
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(notice_visible);
    contact(20, 40, true);
    operate(NULL, 0);
    CHECK(!notice_visible && toasts == count + 1);
    posts = 0;
    operate(COMP_INTENT_AI_START, 0);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_AI_START);
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(notice_visible);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    operate(NULL, 0);
    CHECK(!notice_visible);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    operate(NULL, 0);
    CHECK(!notice_visible);
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(notice_visible);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    ++snap.call.generation;
    operate(NULL, 0);
    CHECK(!notice_visible && action(COMP_INTENT_CALL_ANSWER));
    posts = 0;
    assert(action(COMP_INTENT_CALL_ANSWER));
    operate(COMP_INTENT_CALL_ANSWER, action(COMP_INTENT_CALL_ANSWER)->value);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ANSWER);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(!notice_visible);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    operate(NULL, 0);
    CHECK(!notice_visible);
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(notice_visible);
    ota = (xiaotai_ui_ota_snapshot_t){.revision = 1, .generation = 1, .stage = XIAOTAI_UI_OTA_DOWNLOADING};
    assert(!xiaotai_run(read_contact, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    CHECK(!notice_visible);
    ota.stage = XIAOTAI_UI_OTA_IDLE;
    operate(NULL, 0);
    CHECK(!notice_visible);
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(notice_visible);
    snap.provisioning = XIAOTAI_UI_SETUP_WAITING;
    operate(NULL, 0);
    CHECK(!notice_visible);
    snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    ++snap.ai_start_error_seq;
    operate(NULL, 0);
    CHECK(!notice_visible && !strcmp(page.id, "bind.confirm"));
    snap.binding.state = XIAOTAI_UI_BOUND;
    operate(NULL, 0);
    CHECK(!notice_visible);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    operate(NULL, 0);
}

static void verify_repeat_touch(void)
{
    const char *ends[] = {COMP_INTENT_CALL_REJECT, COMP_INTENT_CALL_HANGUP, COMP_INTENT_AI_STOP};
    for (unsigned i = 0; i < 3; ++i) {
        snap.call.state = i == 0 ? XIAOTAI_UI_CALL_RINGING : i == 1 ? XIAOTAI_UI_CALL_TALKING : XIAOTAI_UI_CALL_IDLE;
        snap.ai.state = i == 2 ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE;
        ++snap.ai.generation;
        ++snap.call.generation;
        operate(NULL, 0);
        contact(500, 210, true);
        assert(action(ends[i]));
        operate(ends[i], action(ends[i])->value);
        const unsigned ended_posts = posts;
        /* The owner accepted the end request but still shows the old session. */
        contact(80, 212, false);
        operate(COMP_INTENT_AI_START, 0);
        CHECK(posts == ended_posts);
        snap.call.state = XIAOTAI_UI_CALL_IDLE;
        snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        operate(NULL, 0);
        /* A delayed tap intent must not open the mic on the new home page. */
        operate(COMP_INTENT_AI_START, 0);
        CHECK(posts == ended_posts);
        contact(100, 40, true);
        contact(219, 212, false);
        contact(319, 210, false);
        contact(320, 210, true);
    }
}

static void verify_touch(void)
{
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.actions = BIT(XIAOTAI_UI_ROOM_TALK) | BIT(XIAOTAI_UI_ROOM_LISTEN);
    operate(NULL, 0);
    posts = 0;
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_PRESS);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_ROOM_TALK);
    /* Cover both a held touch and a pending release when the overlay arrives. */
    if (companion_ui_state()->cfg.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN) {
        enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
        CHECK(posts == 1);
    }
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    ++snap.call.generation;
    busy_listen = true;
    operate(NULL, 0);
    enter_text(COMP_INTENT_ROOM_PTT, XIAOTAI_ARG_RELEASE);
    operate(NULL, 0);
    CHECK(posts == 3 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 81);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.actions = BIT(XIAOTAI_UI_REJECT) | BIT(XIAOTAI_UI_AI_START);
    operate(NULL, 0);
    posts = 0;
    assert(action(COMP_INTENT_CALL_REJECT));
    operate(COMP_INTENT_CALL_REJECT, action(COMP_INTENT_CALL_REJECT)->value);
    CHECK(posts == 1 && last.action == XIAOTAI_UI_REJECT);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    now += 500;
    operate(NULL, 0);
    now += 319;
    operate(COMP_INTENT_AI_START, 0);
    CHECK(posts == 1);
    now += 319;
    operate(COMP_INTENT_AI_START, 0);
    CHECK(posts == 1);
    now += 320;
    operate(COMP_INTENT_AI_START, 0);
    CHECK(posts == 2 && last.action == XIAOTAI_UI_AI_START);
}

static void verify_replacement_call(void)
{
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    ++snap.call.generation;
    operate(NULL, 0);
    contact(500, 210, true);
    operate(COMP_INTENT_CALL_REJECT, action(COMP_INTENT_CALL_REJECT)->value);
    CHECK(last.action == XIAOTAI_UI_REJECT);
    ++snap.call.generation; /* No intervening idle snapshot. */
    operate(NULL, 0);
    contact(100, 210, true);
    operate(COMP_INTENT_CALL_ANSWER, action(COMP_INTENT_CALL_ANSWER)->value);
    CHECK(last.action == XIAOTAI_UI_ANSWER && last.generation == snap.call.generation);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    operate(NULL, 0);
}

static void poll_about(void *arg)
{
    (void)arg;
    const uint64_t hot = snap.revision;
    ota.stage = XIAOTAI_UI_OTA_DOWNLOADING;
    ota.progress_percent = 47;
    ota.actions = BIT(XIAOTAI_UI_OTA_CANCEL);
    ++ota.generation;
    ++ota.revision;
    assert(poll_tick);
    poll_tick(NULL);
    CHECK(snap.revision == hot && strstr(payload, "47%"));
    CHECK(action("companion.ota.submit") && !strcmp(action("companion.ota.submit")->label, "取消下载"));
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
    sync_page();
    CHECK(strstr(payload, "47%") && action("companion.ota.submit"));
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_NONE;
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_MENU));
    CHECK(!strcmp(page.id, "menu"));
    xiaotai_signal_give(&done);
}

static void attach_capture(void *arg)
{
    (void)arg;
    xiaotai_view_set_sink(capture, NULL);
    xiaotai_signal_give(&done);
}

static void verify_about(void)
{
    ota = (xiaotai_ui_ota_snapshot_t){.revision = 1, .generation = UINT64_C(1) << 35,
        .stage = XIAOTAI_UI_OTA_AVAILABLE, .actions = BIT(XIAOTAI_UI_OTA_CONFIRM_INSTALL),
        .current_version = "3.0", .candidate_version = "3.1"};
    operate("companion.nav.menu", 0);
    operate("companion.nav.about", 0);
    assert(!strcmp(page.id, "about") && strstr(payload, "3.1"));
    const char *submit = "companion.ota.submit";
    int old = action(submit)->value;
    posts = 0;
    ++ota.generation;
    ++ota.revision;
    operate(submit, old);
    CHECK(!posts && action(submit)->value != old);
    operate(submit, old);
    operate(submit, 0);
    CHECK(!posts);
    operate(submit, action(submit)->value);
    CHECK(posts == 1 && last.generation == ota.generation && last.action == XIAOTAI_UI_OTA_CONFIRM_INSTALL);
    assert(!xiaotai_run(poll_about, NULL));
    assert(xiaotai_signal_take(&done, 5000));
}

static const xiaotai_product_policy_t omitted;
const xiaotai_product_policy_t *fixture_policy = &omitted;
static int16_t timezone_minutes;

void fixture_timezone(int16_t minutes) { timezone_minutes = minutes; }

static void verify_brand(const xiaotai_product_policy_t *policy, const char *override,
                         const char *name, const char *url, const char *expected_root)
{
    xiaotai_application_t app;
    const xiaotai_application_t *apps[] = {&app};
    fixture_policy = policy;
    timezone_minutes = INT16_MIN;
    snap = (xiaotai_ui_snapshot_t){0};
    if (override) assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .full_ui_capable = true, .bind_url = override}));
    assert(!xiaotai_companion_ui_app(&app));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1}));
    assert(!xiaotai_run(attach_capture, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    operate(NULL, 0);
    CHECK(!strcmp(page.title, name));
    const xiaotai_network_defaults_t *net = &policy->branding.network_defaults;
    CHECK(timezone_minutes == (net->has_timezone_offset ? net->timezone_offset_min : INT16_MIN));
    snap.binding = (xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING, .generation = 4, .code = "004219"};
    operate(NULL, 0);
    const xiaotai_view_action_t *toggle = action("companion.bind.qr_toggle");
    if (url) {
        char expected[144];
        snprintf(expected, sizeof expected, "打开 %s", url);
        CHECK(page.item_count && !strcmp(page.items[0].label, expected));
        assert(toggle);
        operate(toggle->intent, toggle->value);
        snprintf(expected, sizeof expected, "%s/bind/qr/open?code=004219", expected_root);
        CHECK((page.flags & XIAOTAI_VIEW_QR) && !strcmp(payload, expected));
        strcpy(snap.binding.code, "123456");
        operate(NULL, 0);
        snprintf(expected, sizeof expected, "%s/bind/qr/open?code=123456", expected_root);
        CHECK((page.flags & XIAOTAI_VIEW_QR) && !strcmp(payload, expected));
        static const char *const invalid[] = {"", "12345", "1234567", "12a456", "１２"};
        for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
            strcpy(snap.binding.code, invalid[i]);
            operate(NULL, 0);
            CHECK(!action("companion.bind.qr_toggle") && !(page.flags & XIAOTAI_VIEW_QR));
        }
    } else {
        CHECK(!toggle && !(page.flags & XIAOTAI_VIEW_QR) && !strcmp(payload, "004219"));
    }
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = true;
    operate(NULL, 0);
    CHECK(!strcmp(page.title, name));
    xiaotai_framework_reset();
    xiaotai_companion_ui_reset();
    snap = (xiaotai_ui_snapshot_t){0};
    fixture_policy = &omitted;
}

int main(void)
{
    xiaotai_application_t app;
    const xiaotai_application_t *apps[] = {&app};
    assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
    static const xiaotai_product_policy_t door = {.branding = {
        .network_defaults = {.has_timezone_offset = true, .timezone_offset_min = -210},
        .display_name = "智能门铃", .bind_base_url = "https://doorbell.example.org///"}};
    static const xiaotai_product_policy_t empty = {.branding = {.display_name = "", .bind_base_url = ""}};
    static const xiaotai_product_policy_t companion = {.branding = {
        .network_defaults = {.has_timezone_offset = true, .timezone_offset_min = 480},
        .display_name = "小钛", .bind_base_url = "https://xiaotai.chat"}};
    static const xiaotai_product_policy_t invalid = {.branding = {
        .network_defaults = {.has_timezone_offset = true, .timezone_offset_min = 0},
        .display_name = "Care", .bind_base_url = "https://care.example.org/"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}};
    verify_brand(&door, NULL, "智能门铃", "https://doorbell.example.org", "https://doorbell.example.org");
    verify_brand(&door, "https://local.test/path/", "智能门铃", "https://local.test/path", "https://local.test/path");
    verify_brand(&companion, NULL, "小钛", "https://xiaotai.chat", "https://xiaotai.chat");
    verify_brand(&empty, "", "小钛", NULL, NULL);
    verify_brand(&door, "https://d.test/bind", "智能门铃", "https://d.test/bind", "https://d.test");
    verify_brand(&door, "https://d.test/bind/", "智能门铃", "https://d.test/bind", "https://d.test");
    verify_brand(&door, "https://d.test/bind/qr", "智能门铃", "https://d.test/bind/qr", "https://d.test");
    verify_brand(&door, "https://d.test/bind/qr/open", "智能门铃", "https://d.test/bind/qr/open", "https://d.test");
    verify_brand(&door, "https://d.test/bind/qr/open/", "智能门铃", "https://d.test/bind/qr/open", "https://d.test");
    verify_brand(&door, "https://d.test/binding", "智能门铃", "https://d.test/binding", "https://d.test/binding");
    verify_brand(&door, "https://d.test/bind-foo", "智能门铃", "https://d.test/bind-foo", "https://d.test/bind-foo");
    verify_brand(&door, "https://d.test/bind/qr2", "智能门铃", "https://d.test/bind/qr2", "https://d.test/bind/qr2");
    verify_brand(&door, "https://d.test/bind/qr/opening", "智能门铃", "https://d.test/bind/qr/opening", "https://d.test/bind/qr/opening");
    verify_brand(&door, "https://d.test/app/bind", "智能门铃", "https://d.test/app/bind", "https://d.test/app");
    verify_brand(&door, "https://d.test/app/bind/qr/open", "智能门铃", "https://d.test/app/bind/qr/open", "https://d.test/app");
    verify_brand(&door, "https://bind", "智能门铃", "https://bind", "https://bind");
    verify_brand(&door, "https://bind/", "智能门铃", "https://bind", "https://bind");
    verify_brand(&door, "https://bind/qr", "智能门铃", "https://bind/qr", "https://bind");
    verify_brand(&door, "https://bind/qr/open", "智能门铃", "https://bind/qr/open", "https://bind");
    static const char limit[] = "https://care.example.org/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    verify_brand(&door, limit, "智能门铃", limit, limit);
    verify_brand(&door, "https://care.example.org/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "智能门铃", NULL, NULL);
    verify_brand(&door, "https://d.test//path", "智能门铃", NULL, NULL);
    verify_brand(&invalid, NULL, "Care", NULL, NULL);
    verify_brand(&door, "http://local.test", "智能门铃", NULL, NULL);
    assert(xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .bind_url = invalid.branding.bind_base_url}) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_companion_ui_app(&app) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);
    assert(xiaotai_run(verify, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&done, 5000));
    verify_camera_denied();
    verify_contact_presence();
    verify_room_inputs();
    verify_members();
    verify_modes();
    assert(!xiaotai_run(verify_physical_call, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    xiaotai_framework_reset();
    xiaotai_companion_ui_reset();
    verify_canvas();
    for (unsigned width = 320; width <= 480; width += 160) {
        const bool main_key_only = width == 320;
        snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND, .online = true,
            .resident = true, .room.generation = 81, .actions = UINT64_MAX,
            .ai_start_error = XIAOTAI_UI_AI_START_ERROR_TIMEOUT, .ai_start_error_seq = 253};
        assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
            .full_ui_capable = true, .has_touch = true,
            .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | (main_key_only ? XIAOTAI_LIVE_KEY_CAP_MAIN : 0)}));
        assert(!xiaotai_companion_ui_install(&(xiaotai_live_display_t){
            .width = width, .height = width == 320 ? 240 : 320, .strip_rows = 6,
            .present = present, .poll = input_poll}, NULL));
        assert(!xiaotai_companion_ui_app(&app));
        assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1}));
        assert(!xiaotai_run(attach_capture, NULL));
        assert(xiaotai_signal_take(&done, 5000));
        verify_start_errors();
        if (main_key_only) {
            verify_about();
            operate("companion.nav.home", 0);
            assert(!xiaotai_run(verify_keys, NULL));
            assert(xiaotai_signal_take(&done, 5000));
        }
        verify_touch();
        verify_repeat_touch();
        verify_replacement_call();
        xiaotai_framework_reset();
        xiaotai_companion_ui_uninstall();
    }
    xiaotai_signal_deinit(&done);
    return errors != 0;
}
