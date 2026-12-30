// SPDX-License-Identifier: MIT
/* Drive the registered intents from the rows actually projected by the application. */
#include "xiaotai/companion_ui.h"
#include "companion_ui_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/view.h"
#include "xiaotai/ui.h"
#include "frame_theme.h"
#if CONFIG_XIAOTAI_UI_LVGL
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/theme_lcd480.h"
#endif

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static xiaotai_signal_t done;
static xiaotai_timer_fn_t tick;
static unsigned projections;
static xiaotai_ui_snapshot_t snap;
static xiaotai_ui_request_t last;
static unsigned calls, successes, errors, reads;
static bool busy, snapshot_busy;
static uint8_t video_dir;
static char overlay[32], title[80], status[32], page[32];
typedef struct {
    char label[80], intent[48];
    int32_t value;
} row_t;
static row_t rows[XIAOTAI_VIEW_ITEMS_MAX], audio, video;
static size_t count;
static char text[144], subtitle[96];
static int32_t confirmation, leave_room, toggle;
static bool qr, speech_failed;
static unsigned recent_reads;
static unsigned removed, lookups, id_reads;
static xiaotai_err_t id_error, find_error;
static uint8_t account_id, replacement;
static bool moved, offline;
static char detail_status[32];

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); ++errors; } } while (0)

xiaotai_err_t fixture_timer(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(ms && fn && !ctx);
    tick = fn;
    *id = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (snapshot_busy) return XIAOTAI_ERR_BUSY;
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_post(const xiaotai_ui_request_t *request)
{
    if (request->action == XIAOTAI_UI_BIND_REPLAY_CODE) {
        speech_failed = true;
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (request->action != XIAOTAI_UI_CONTACTS_REFRESH) {
        ++calls;
        last = *request;
    }
    return XIAOTAI_OK;
}

/* Swap two rows without changing the channel. The same-name replacement
 * differs only in the last byte of its ID. */
static xiaotai_ui_contact_id_t identity(uint8_t channel, uint16_t i)
{
    if (moved && (i == 1 || i == 14)) i = (uint16_t)(15 - i);
    return (xiaotai_ui_contact_id_t){.opaque = {
        (uint8_t)(i + 1), channel, account_id, [15] = replacement}};
}

xiaotai_err_t fixture_id(uint64_t gen, uint8_t channel, uint16_t i, xiaotai_ui_contact_id_t *out)
{
    assert(gen && gen == snap.contacts_generation && channel <= XIAOTAI_UI_CONTACT_WECHAT);
    assert(i < (channel == XIAOTAI_UI_CONTACT_WECHAT ? snap.wechat_count : snap.device_count));
    ++id_reads;
    if (id_error) return id_error;
    *out = identity(channel, i);
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_find(uint64_t gen, uint8_t channel, const xiaotai_ui_contact_id_t *id, uint16_t *out)
{
    assert(gen && gen == snap.contacts_generation && id->opaque[0] && channel == id->opaque[1]);
    assert(id->opaque[2] == account_id);
    ++lookups;
    if (find_error) return find_error;
    const unsigned n = channel == XIAOTAI_UI_CONTACT_WECHAT ? snap.wechat_count : snap.device_count;
    for (uint16_t i = 0; i < n; ++i) {
        const xiaotai_ui_contact_id_t candidate = identity(channel, i);
        if (!memcmp(id, &candidate, sizeof candidate)) {
            *out = i;
            return XIAOTAI_OK;
        }
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t fixture_wechat(uint64_t rev, uint16_t i, xiaotai_ui_wechat_contact_t *out)
{
    assert(rev && rev == snap.wechat_contacts_revision && i < snap.wechat_count);
    ++reads;
    if (busy && (i == 7 || i == 15)) return XIAOTAI_ERR_BUSY;
    *out = (xiaotai_ui_wechat_contact_t){0};
    out->reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] = video_dir;
    if (moved && i == 14)
        snprintf(out->name, sizeof out->name, "新备注");
    else if (snap.wechat_count == 7 && i > 0 && i < 6)
        memset(out->name, 'A', sizeof out->name - 1); /* Exercise the small arena with long names. */
    else
        snprintf(out->name, sizeof out->name, "W%u", (unsigned)i);
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_device(uint64_t gen, uint16_t i, xiaotai_ui_contact_t *out)
{
    assert(gen && gen == snap.contacts_generation && i < snap.device_count);
    ++reads;
    *out = (xiaotai_ui_contact_t){.online_known = 1, .online = !offline};
    snprintf(out->name, sizeof out->name, "D%u", (unsigned)i);
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_recent(uint64_t rev, uint16_t i, xiaotai_ui_recent_call_t *out)
{
    ++recent_reads;
    assert(rev == snap.recent_calls_revision && !i);
    *out = (xiaotai_ui_recent_call_t){.contact_index_valid = 1, .contact_index = 32, .peer = "D32"};
    return XIAOTAI_OK;
}

static row_t copy_row(const xiaotai_view_item_t *item)
{
    row_t row = {.value = item->value};
    snprintf(row.label, sizeof row.label, "%s", item->label);
    if (item->intent) snprintf(row.intent, sizeof row.intent, "%s", item->intent);
    return row;
}

static void capture(const xiaotai_view_t *v, void *ctx)
{
    (void)ctx;
    ++projections;
    if (v->layer == XIAOTAI_LAYER_TOAST) {
        if (v->text && !strcmp(v->text, "微信授权成功")) ++successes;
        if (v->text && !strcmp(v->text, "联系人已移除，请重新选择")) ++removed;
    } else if (v->layer == XIAOTAI_LAYER_OVERLAY) {
        overlay[0] = 0;
        if (v->flags & XIAOTAI_VIEW_DISMISS) return;
        confirmation = v->action_count ? v->actions[0].value : 0;
        snprintf(overlay, sizeof overlay, "%s", v->id);
        snprintf(title, sizeof title, "%s", v->title);
        snprintf(detail_status, sizeof detail_status, "%s", v->status ? v->status : "");
        audio = v->item_count ? copy_row(v->items) : (row_t){0};
        video = v->item_count > 1 ? copy_row(v->items + 1) : (row_t){0};
    } else if (v->id) {
        snprintf(text, sizeof text, "%s", v->text ? v->text : "");
        snprintf(subtitle, sizeof subtitle, "%s", v->subtitle ? v->subtitle : "");
        qr = (v->flags & XIAOTAI_VIEW_QR) != 0;
        if (!strcmp(v->id, "bind.confirm")) confirmation = v->actions[0].value;
        if (!strcmp(v->id, "room.active")) leave_room = v->actions[0].value;
        if (!strcmp(v->id, "bind.code")) toggle = v->actions[0].value;
        snprintf(page, sizeof page, "%s", v->id);
        snprintf(status, sizeof status, "%s", v->status ? v->status : "");
        count = v->item_count;
        assert(count <= XIAOTAI_VIEW_ITEMS_MAX);
        for (size_t i = 0; i < count; ++i) rows[i] = copy_row(&v->items[i]);
    }
}

static void sync_owner(void *ctx)
{
    if (ctx) xiaotai_view_set_sink(capture, NULL);
    ++snap.revision;
    assert(!xiaotai_companion_ui_sync());
    xiaotai_signal_give(&done);
}

static void send_intent(const char *intent, int32_t value)
{
    if (intent) assert(!xiaotai_intent_post(intent, &(xiaotai_args_t){.value = value}));
    assert(!xiaotai_run(sync_owner, NULL));
    assert(xiaotai_signal_take(&done, 5000));
}

static void choose(row_t row)
{
    assert(row.intent[0]);
    send_intent(row.intent, row.value);
}

/* Drive only the registered timer or a single intent. Neither fence
 * advances the snapshot revision or supplies an extra sync. */
static void poll_owner(void *ctx)
{
    (void)ctx;
    assert(tick);
    tick(NULL);
    xiaotai_signal_give(&done);
}

static void poll_once(void)
{
    const uint64_t revision = snap.revision;
    assert(!xiaotai_run(poll_owner, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    CHECK(revision == snap.revision);
}

static void after_dismiss(void *ctx)
{
    (void)ctx;
    const companion_ui_state_t *st = companion_ui_state();
    CHECK(!st->detail_row && !st->detail_channel && !st->detail_id_valid && !st->detail_pending);
    xiaotai_signal_give(&done);
}

static void dismiss_detail(const char *expected_page)
{
    assert(!xiaotai_intent_post("companion.overlay.dismiss", NULL));
    assert(!xiaotai_run(after_dismiss, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    CHECK(!overlay[0] && !strcmp(page, expected_page));
}

static void replace(unsigned wx, unsigned devices)
{
    snap.wechat_count = (uint16_t)wx;
    snap.device_count = (uint16_t)devices;
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    send_intent(NULL, 0);
}

static void guide(void)
{
    const unsigned before = successes;
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    assert(!strcmp(overlay, "guide.wechat"));
    send_intent("companion.overlay.dismiss", 0);
    replace(1, 0);
    CHECK(!overlay[0] && strcmp(page, "contacts") && successes == before);
    send_intent("companion.call.wx_guide", 0);
    replace(2, 0);
    CHECK(!strcmp(overlay, "guide.wechat") && successes == before);
    send_intent("companion.overlay.dismiss", 0);
    replace(0, 2);
    send_intent("companion.call.wx_guide", 0);
    send_intent("companion.call.wx_guide", 0); /* A second tap is still the same session. */
    replace(0, 3);
    CHECK(!strcmp(overlay, "guide.wechat"));
    replace(1, 3);
    send_intent(NULL, 0);
    CHECK(!overlay[0] && !strcmp(page, "contacts") && successes == before + 1);
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    send_intent("companion.nav.menu", 0);
    replace(1, 0);
    CHECK(!overlay[0] && strcmp(page, "contacts") && successes == before + 1);
    send_intent("companion.nav.contacts", 0);
}

static void leave_while_busy(void *ctx)
{
    (void)ctx;
    snapshot_busy = true;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_HOME) == XIAOTAI_ERR_BUSY);
    snapshot_busy = false;
    xiaotai_signal_give(&done);
}

static void busy_reopen(void)
{
    const unsigned before = successes;
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    assert(!strcmp(overlay, "guide.wechat"));
    assert(!xiaotai_run(leave_while_busy, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    /* Navigation cleared the session, but BUSY left the old code on screen. */
    CHECK(!strcmp(overlay, "guide.wechat"));
    send_intent("companion.call.wx_guide", 0);
    CHECK(!strcmp(overlay, "guide.wechat") && !strcmp(page, "home"));
    replace(1, 0);
    CHECK(!overlay[0] && !strcmp(page, "contacts") && successes == before + 1);
}

static void incoming_during_guide(void)
{
    const unsigned before = successes;
    send_intent("companion.nav.home", 0);
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    assert(!strcmp(overlay, "guide.wechat"));
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "call.incoming"));
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    send_intent(NULL, 0);
    CHECK(!overlay[0]);
    replace(1, 0);
    CHECK(!overlay[0] && strcmp(page, "contacts") && successes == before);
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    CHECK(!strcmp(overlay, "guide.wechat"));
    replace(1, 0);
    CHECK(!overlay[0] && !strcmp(page, "contacts") && successes == before + 1);
}

static void unchanged(void)
{
    replace(1, 1);
    send_intent(rows[1].intent, rows[0].value); /* WeChat row, device intent. */
    CHECK(!overlay[0]);
    choose(rows[0]);
    assert(!strcmp(overlay, "contact.detail"));
    const row_t original = audio;
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "contact.detail") && audio.value == original.value);
    send_intent("companion.contacts.refresh", 0);
    ++snap.wechat_contacts_revision; /* Same book and identical visible data. */
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "contact.detail") && !strcmp(title, "W0") && audio.value == original.value);
    const unsigned before = calls;
    choose(original);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL && !last.value);
    choose(rows[0]);
    const row_t stale = audio;
    const unsigned prior = removed;
    ++replacement;
    replace(1, 1);
    CHECK(!overlay[0] && !strcmp(page, "contacts") && !strcmp(rows[0].label, "W0") && removed == prior + 1);
    choose(stale);
    CHECK(calls == before + 1);
}

static void direction_change(void)
{
    snap.actions |= UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    replace(2, 0);
    choose(rows[1]);
    assert(!strcmp(video.label, "双向视频"));
    const row_t old_audio = audio, old_video = video;
    const unsigned before = calls;
    video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    ++snap.wechat_contacts_revision;
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "contact.detail") && !strcmp(title, "W1"));
    CHECK(!strcmp(video.label, "单向视频（仅看对方画面）"));
    CHECK(audio.value != old_audio.value && video.value != old_video.value);
    const row_t fresh = video;
    choose(old_audio);
    choose(old_video);
    CHECK(calls == before && !strcmp(overlay, "contact.detail"));
    choose(fresh);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL &&
          last.generation == snap.contacts_generation && last.value == 1);
    snap.actions &= ~(UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;

    /* Even an inconsistent subview shrink must not expose a stale cached row. */
    choose(rows[1]);
    assert(!strcmp(overlay, "contact.detail"));
    snap.wechat_count = 1;
    ++snap.wechat_contacts_revision;
    send_intent(NULL, 0);
    CHECK(!overlay[0] && count == 1 && !strcmp(rows[0].label, "W0"));
}

static void relocate_detail(void)
{
    const unsigned before = calls, prior = removed;
    replace(17, 0);
    id_error = XIAOTAI_ERR_BUSY;
    const unsigned ids = id_reads;
    choose(rows[1]);
    CHECK(id_reads > ids && !strcmp(overlay, "contact.detail"));
    id_error = XIAOTAI_ERR_INVALID_STATE;
    send_intent(NULL, 0);
    id_error = XIAOTAI_OK;
    send_intent(NULL, 0);
    const row_t old = audio;
    moved = true;
    video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    snap.actions |= UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const unsigned finds = lookups;
    find_error = XIAOTAI_ERR_BUSY;
    replace(17, 0);
    CHECK(lookups > finds && !strcmp(overlay, "contact.detail") && !strcmp(title, "W1"));
    find_error = XIAOTAI_ERR_INVALID_STATE;
    choose(old);
    CHECK(calls == before && !strcmp(overlay, "contact.detail") && !strcmp(title, "W1"));
    find_error = XIAOTAI_OK;
    busy = true; /* The selected row succeeded, but the next row did not. */
    send_intent(NULL, 0);
    CHECK(!strcmp(title, "W1") && !strcmp(page, "contacts") && !audio.intent[0]);
    busy = false;
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "contact.detail") && !strcmp(title, "新备注"));
    CHECK(!strcmp(video.label, "双向视频") && audio.value != old.value && removed == prior);
    const row_t fresh = video;
    choose(old);
    CHECK(calls == before && !strcmp(overlay, "contact.detail"));
    choose(fresh);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL &&
          last.value == 14 && last.generation == snap.contacts_generation);
    CHECK(!strcmp(page, "contacts.12") && !strcmp(rows[2].label, "新备注"));
    snap.actions &= ~(UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    moved = false;
    replace(1, 0);
}

static void poll_detail(void)
{
    replace(17, 0);
    id_error = XIAOTAI_ERR_BUSY;
    choose(rows[1]);
    const unsigned ids = id_reads, initial = projections;
    id_error = XIAOTAI_OK;
    poll_once();
    CHECK(id_reads == ids + 1 && projections == initial);
    moved = true;
    replace(17, 0);
    CHECK(!strcmp(title, "新备注") && audio.intent[0]);
    dismiss_detail("contacts.12");
    moved = false;
    replace(2, 0);
    choose(rows[1]);
    moved = true;
    find_error = XIAOTAI_ERR_BUSY;
    replace(17, 0);
    CHECK(!strcmp(audio.label, "联系人更新中…") && !audio.intent[0]);
    const unsigned pending = projections, finds = lookups;
    snapshot_busy = true;
    poll_once();
    snapshot_busy = false;
    find_error = XIAOTAI_ERR_INVALID_STATE;
    poll_once();
    poll_once();
    CHECK(lookups == finds + 2 && projections == pending);
    find_error = XIAOTAI_OK;
    busy = true;
    poll_once();
    CHECK(projections == pending && !audio.intent[0]);
    busy = false;
    poll_once();
    CHECK(!strcmp(title, "新备注") && audio.intent[0] && !strcmp(page, "contacts.12"));
    const unsigned ready = projections;
    poll_once();
    CHECK(projections == ready);
    dismiss_detail("contacts.12");
    moved = false;
    replace(2, 0);
    choose(rows[1]);
    const unsigned prior = removed;
    find_error = XIAOTAI_ERR_INVALID_STATE;
    replace(1, 0);
    find_error = XIAOTAI_OK;
    poll_once();
    CHECK(!overlay[0] && removed == prior + 1 && count == 1);
    send_intent("companion.nav.contacts", 0);
}

static void interrupted_detail(void)
{
    const unsigned before = calls, prior = removed;
    replace(2, 0);
    choose(rows[1]);
    const uint64_t book = snap.contacts_generation;
    snap.contacts_generation = 0;
    send_intent(NULL, 0);
    CHECK(!audio.intent[0] && !strcmp(overlay, "contact.detail"));
    const unsigned waiting = projections;
    poll_once();
    CHECK(projections == waiting);
    snap.contacts_generation = book;
    send_intent(NULL, 0);
    CHECK(audio.intent[0] && !strcmp(title, "W1"));
    send_intent("companion.nav.back", 0);

    /* If the first ID read never succeeded, the new slot cannot identify
     * the original contact, even when the displayed name matches. */
    id_error = XIAOTAI_ERR_INVALID_ARG;
    choose(rows[1]);
    dismiss_detail("contacts");
    choose(rows[1]);
    const unsigned ids = id_reads, finds = lookups;
    const row_t stale = audio;
    id_error = XIAOTAI_OK;
    ++replacement;
    ++snap.contacts_generation;
    choose(stale); /* Replacement arrived between paint and dispatch. */
    CHECK(calls == before && removed == prior && id_reads == ids && lookups == finds);
    CHECK(!strcmp(overlay, "contact.detail") && !audio.intent[0]);
    const unsigned stuck = projections, pages = reads;
    poll_once();
    CHECK(projections == stuck && id_reads == ids && lookups == finds);
    dismiss_detail("contacts");
    CHECK(reads > pages);
    choose(rows[1]);
    CHECK(!strcmp(overlay, "contact.detail") && audio.intent[0]);
    send_intent("companion.nav.back", 0);
    send_intent("companion.nav.contacts", 0);
    choose(rows[1]);
    find_error = XIAOTAI_ERR_BUSY;
    replace(3, 0);
    snapshot_busy = true;
    dismiss_detail("contacts");
    snapshot_busy = false;
    find_error = XIAOTAI_OK;
    poll_once();
    CHECK(count == 3 && !strcmp(rows[2].label, "W2"));
}

static void device_detail(void)
{
    replace(2, 17);
    choose(rows[3]);
    CHECK(!strcmp(title, "D1"));
    moved = offline = true;
    replace(5, 17);
    CHECK(!strcmp(overlay, "contact.detail") && !strcmp(title, "D14") && !strcmp(detail_status, "离线"));
    CHECK(!audio.intent[0] && !strcmp(audio.label, "暂不可呼叫"));
    offline = false;
    replace(5, 17);
    send_intent("companion.nav.back", 0);
    CHECK(!strcmp(page, "contacts.18") && !strcmp(rows[1].label, "D14"));
    choose(rows[1]);
    const unsigned prior = removed;
    find_error = XIAOTAI_ERR_INVALID_STATE;
    replace(5, 0);
    CHECK(!strcmp(overlay, "contact.detail") && removed == prior);
    find_error = XIAOTAI_OK;
    send_intent(NULL, 0);
    CHECK(!overlay[0] && removed == prior + 1 && !strcmp(page, "contacts"));
    moved = false;
}

static void call_key(void *ctx)
{
    (void)ctx;
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_CALL_PRESSED, 100, NULL));
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_CALL_RELEASED, 150, NULL));
    assert(!xiaotai_companion_ui_poll_keys(0, 550, NULL));
    xiaotai_signal_give(&done);
}

static row_t find_row(const char *label)
{
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(rows[i].label, label)) return rows[i];
    return (row_t){0};
}

static void browse(unsigned wx, unsigned devices)
{
    send_intent("companion.nav.home", 0);
    replace(wx, devices);
    reads = 0;
    send_intent("companion.nav.contacts", 0);
    CHECK(reads < wx + devices);
    unsigned seen = 0;
    const unsigned pages = (wx + devices + 5U) / 6U;
    for (unsigned p = 1; p <= pages; ++p) {
        char expected[32];
        snprintf(expected, sizeof expected, "%u/%u", p, pages);
        CHECK(!strcmp(status, expected));
        CHECK((find_row("上一页").intent[0] != 0) == (p > 1));
        for (size_t i = 0; i < count; ++i) {
            if (rows[i].label[0] != 'W' && rows[i].label[0] != 'D') continue;
            const bool wechat = seen < wx;
            const unsigned index = wechat ? seen : seen - wx;
            char name[24];
            snprintf(name, sizeof name, "%c%u", wechat ? 'W' : 'D', index);
            CHECK(!strcmp(rows[i].label, name));
            ++seen;
            if (seen != 25 && seen != 33 && seen != wx + devices) continue;
            choose(rows[i]);
            assert(!strcmp(overlay, "contact.detail") && !strcmp(title, name));
            send_intent("companion.nav.back", 0);
            CHECK(!overlay[0] && !strcmp(rows[i].label, name));
            choose(rows[i]);
            const unsigned before = calls;
            choose(audio);
            CHECK(calls == before + 1 && last.generation == snap.contacts_generation && last.value == index);
            CHECK(last.action == (wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL));
        }
        const row_t next = find_row("下一页");
        CHECK((next.intent[0] != 0) == (p < pages));
        if (!next.intent[0]) break;
        const row_t old = rows[wx ? 0 : 1];
        choose(next);
        choose(old);
        CHECK(!overlay[0]);
    }
    CHECK(seen == wx + devices);
    choose(find_row("上一页"));
    choose(find_row("下一页"));
    replace(7, 0);
    CHECK(!strcmp(status, "2/2") && !strcmp(rows[0].label, "W6") && !find_row("下一页").intent[0]);
    replace(1, 1);
    CHECK(count == 2 && !strcmp(rows[0].label, "W0") && !strcmp(rows[1].label, "D0"));
}

static void poll_first(void *ctx)
{
    (void)ctx;
    assert(!xiaotai_companion_ui_poll_keys(0, 900, NULL));
    xiaotai_signal_give(&done);
}

static void remote_unbind(uint64_t generation)
{
    snap = (xiaotai_ui_snapshot_t){
        .binding = {.state = XIAOTAI_UI_UNBOUND, .generation = generation},
        .bind_reason = XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND,
        .actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY,
    };
    if (!generation) {
        assert(!xiaotai_run(poll_first, NULL));
        assert(xiaotai_signal_take(&done, 5000));
        CHECK(!overlay[0] && !strcmp(text, "设备已解绑，正在获取绑定码"));
    }
    send_intent(NULL, 0);
    xiaotai_companion_ui_info_t info;
    assert(!xiaotai_companion_ui_inspect(&info));
    CHECK(!info.wechat_contacts_rev && !info.recent_calls_rev);
    CHECK(!overlay[0] && !info.overlay_id[0]);
    CHECK(!strcmp(text, "设备已解绑，正在获取绑定码"));
}

static void rebind(xiaotai_ui_snapshot_t account)
{
    snap = account;
    send_intent(NULL, 0);
    CHECK(!strcmp(page, "home") && !overlay[0]);
}

static void unbind_during_contacts(void)
{
    const xiaotai_ui_snapshot_t account = snap;
    const unsigned prior_recent = recent_reads;
    send_intent("companion.nav.contacts", 0);
    assert(!strcmp(page, "contacts.6"));
    choose(rows[1]);
    assert(!strcmp(overlay, "contact.detail"));
    const row_t stale = audio;
    find_error = XIAOTAI_ERR_BUSY;
    ++snap.wechat_contacts_revision;
    send_intent(NULL, 0);
    CHECK(!strcmp(overlay, "contact.detail"));
    remote_unbind(0);
    ++account_id;
    find_error = XIAOTAI_OK;
    rebind(account); /* Reuse all revision numbers and counts. */
    const unsigned prior_reads = reads;
    send_intent("companion.nav.contacts", 0);
    CHECK(reads > prior_reads && !strcmp(page, "contacts") && !strcmp(rows[0].label, "W0"));
    choose(rows[1]);
    const unsigned before = calls;
    choose(stale);
    CHECK(calls == before && !strcmp(overlay, "contact.detail"));
    const unsigned finds = lookups;
    ++snap.contacts_generation;
    send_intent(NULL, 0);
    CHECK(lookups > finds && !strcmp(overlay, "contact.detail") && !strcmp(title, "W1"));
    send_intent("companion.overlay.dismiss", 0);
    send_intent("companion.nav.recent", 0);
    CHECK(recent_reads > prior_recent);
    replace(0, 0);
    send_intent("companion.call.wx_guide", 0);
    assert(!strcmp(overlay, "guide.wechat"));
    const unsigned prior_success = successes;
    remote_unbind(3);
    rebind(account);
    CHECK(prior_success == successes);
}

static void unbind_during_confirmation(void)
{
    const xiaotai_ui_snapshot_t account = snap;
    send_intent("companion.nav.settings", 0);
    send_intent("companion.sys.reset_ask", 0);
    assert(!strcmp(overlay, "confirm.factory_reset"));
    const int32_t old = confirmation;
    remote_unbind(4);
    const unsigned before = calls;
    send_intent("companion.sys.reset_go", old);
    CHECK(calls == before);
    rebind(account);
    send_intent("companion.sys.reset_ask", 0);
    send_intent("companion.sys.reset_go", old);
    CHECK(calls == before && !strcmp(overlay, "confirm.factory_reset"));
    send_intent("companion.sys.reset_go", confirmation);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_FACTORY_RESET);
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .generation = 7};
    send_intent(NULL, 0);
    assert(overlay[0]);
    const int32_t answer = confirmation;
    remote_unbind(0);
    rebind(account);
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .generation = 7};
    send_intent(NULL, 0);
    CHECK(confirmation > 0 && confirmation != answer);
    send_intent("companion.call.answer", answer);
    CHECK(calls == before + 1);
    snap = account;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room.generation = 9;
    snap.actions = UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE;
    send_intent(NULL, 0);
    send_intent("companion.room.leave_ask", leave_room);
    assert(!strcmp(overlay, "confirm.room_leave"));
    const int32_t leave = confirmation;
    remote_unbind(0);
    send_intent("companion.room.leave_confirm", leave);
    CHECK(calls == before + 1);
    rebind(account);
}

static void unbind_during_binding(void)
{
    const xiaotai_ui_snapshot_t account = snap;
    snap.binding = (xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING, .generation = 5, .code = "123456"};
    snap.actions = UINT64_C(1) << XIAOTAI_UI_REPROVISION;
    send_intent(NULL, 0);
    const int32_t old_toggle = toggle;
    send_intent("companion.bind.qr_toggle", old_toggle);
    assert(qr && !strcmp(text, "https://xiaotai.chat/bind/qr/open?code=123456"));
    send_intent("companion.sys.reprov_ask", 0);
    assert(!strcmp(overlay, "confirm.reprovision"));
    remote_unbind(5);
    snap.actions = 0;
    send_intent(NULL, 0);
    CHECK(!strcmp(text, "设备已解绑，正在获取绑定码"));
    snap.binding = (xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING, .generation = 6, .code = "004219"};
    snap.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    snap.bind_expiry_known = 1;
    snap.bind_remaining_s = 91;
    send_intent(NULL, 0);
    CHECK(!qr && !strcmp(text, "004219") && strstr(subtitle, "91 秒"));
    send_intent("companion.bind.qr_toggle", old_toggle);
    CHECK(!qr && !strcmp(text, "004219"));
    snap.actions = UINT64_C(1) << XIAOTAI_UI_BIND_REPLAY_CODE;
    --snap.bind_remaining_s;
    speech_failed = false;
    send_intent("companion.bind.replay", 0);
    CHECK(speech_failed && !strcmp(text, "004219") && strstr(subtitle, "90 秒"));
    send_intent("companion.bind.qr_toggle", toggle);
    CHECK(qr && !strcmp(text, "https://xiaotai.chat/bind/qr/open?code=004219") && strstr(subtitle, "90 秒"));
    snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    send_intent(NULL, 0);
    const int32_t stale = confirmation;
    remote_unbind(6);
    snap.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    send_intent(NULL, 0);
    CHECK(!strcmp(page, "bind.cancelled") && strstr(text, "已取消绑定"));
    snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    send_intent(NULL, 0);
    const unsigned before = calls;
    send_intent("companion.bind.confirm", stale);
    CHECK(calls == before);
    send_intent("companion.bind.confirm", confirmation);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_BIND_CONFIRM);
    rebind(account);
}

static xiaotai_err_t live_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    return XIAOTAI_OK;
}

static xiaotai_err_t live_poll(xiaotai_live_input_t *input)
{
    *input = (xiaotai_live_input_t){0};
    return XIAOTAI_OK;
}

static void exercise(bool touch)
{
    snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND,
        .actions = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)};
    xiaotai_application_t app;
    const xiaotai_application_t *apps[] = {&app};
    assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .bind_url = "https://xiaotai.chat", .full_ui_capable = true, .has_touch = touch,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_CALL}));
    assert(!xiaotai_companion_ui_install(&(xiaotai_live_display_t){
        .width = 320, .height = 240, .strip_rows = 6,
        .present = live_present, .poll = touch ? live_poll : NULL}, NULL));
    assert(!xiaotai_companion_ui_app(&app));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1}));
    assert(!xiaotai_run(sync_owner, &app));
    assert(xiaotai_signal_take(&done, 5000));
    guide();
    busy_reopen();
    incoming_during_guide();
    unchanged();
    direction_change();
    relocate_detail();
    poll_detail();
    interrupted_detail();
    device_detail();
    browse(35, 0);
    browse(0, 35);
    browse(25, 25);
    replace(35, 35);
    const row_t next = find_row("下一页");
    busy = true;
    choose(next);
    CHECK(!strcmp(rows[0].label, "W0"));
    busy = false;
    choose(next);
    CHECK(!strcmp(rows[0].label, "W6"));
    choose(next); /* A delayed second tap must not advance another page. */
    CHECK(!strcmp(rows[0].label, "W6"));
    const unsigned prior = calls;
    assert(!xiaotai_run(call_key, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    CHECK(calls == prior + 1 && last.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL &&
          last.generation == snap.contacts_generation && !last.value);
    CHECK(!strcmp(rows[0].label, "W6"));
    snap.recent_calls_count = snap.recent_calls_revision = 1;
    send_intent("companion.nav.recent", 0);
    const unsigned before = calls;
    choose(rows[0]);
    CHECK(calls == before + 1 && last.action == XIAOTAI_UI_DIAL && last.value == 32);
    unbind_during_contacts();
    unbind_during_confirmation();
    unbind_during_binding();
    xiaotai_framework_reset();
    xiaotai_companion_ui_uninstall();
}

static int present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *buf)
{
    (void)ctx;
    assert(rect && buf && buf->pixels);
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_err_t pointer_read(void *ctx, xiaotai_ui_pointer_sample_t *sample)
{
    (void)ctx;
    *sample = (xiaotai_ui_pointer_sample_t){0};
    return XIAOTAI_OK;
}

static xiaotai_ui_control_t wait_for(const char *label, unsigned focus)
{
    for (unsigned attempt = 0; attempt < 300; ++attempt) {
        xiaotai_ui_control_t controls[16];
        size_t n;
        /* A focus change can scroll the list between the two queries.
         * Request clipped geometry only after observing the target focus. */
        xiaotai_ui_info_t info;
        assert(!xiaotai_ui_inspect(0, &info) && !info.truncated);
        assert(!xiaotai_ui_controls(0, controls, 16, &n, 5000) && n <= 16);
        if (attempt == 299) {
            fprintf(stderr, "page=%s focus=%u posted=%u ignored=%u\n", info.page, info.focus, info.posted, info.ignored);
            for (size_t i = 0; i < n; ++i)
                fprintf(stderr, "%s y=%d h=%u\n", controls[i].text, controls[i].y, (unsigned)controls[i].height);
        }
        for (size_t i = 0; i < n; ++i) {
            if (focus && info.focus != focus) continue;
            if (label ? !strcmp(controls[i].text, label) :
                controls[i].element == XIAOTAI_UI_ELEMENT_ITEM && controls[i].index + 1U == focus)
                return controls[i];
        }
        xiaotai_delay_ms(5);
    }
    fprintf(stderr, "missing control %s at focus %u\n", label ? label : "row", focus);
    assert(false);
    return (xiaotai_ui_control_t){0};
}

static void turn_display_pages(bool touch)
{
    if (touch) {
        /* Stop with the finger down so release carries no inertial scroll
         * into the tap. Three strokes reach the end even without momentum. */
        for (int stroke = 0; stroke < 3; ++stroke) {
            for (int y = 350; y >= 150; y -= 25) {
                assert(!xiaotai_ui_pointer(0, 400, (int16_t)y, true));
                xiaotai_delay_ms(25);
            }
            xiaotai_delay_ms(120);
            assert(!xiaotai_ui_pointer(0, 400, 150, false));
            xiaotai_delay_ms(100);
        }
        const xiaotai_ui_control_t next = wait_for("下一页", 0);
        assert(!xiaotai_ui_tap(0, next.x + next.width / 2, next.y + next.height / 2));
    } else {
        assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_PREVIOUS, NULL));
        wait_for("下一页", 7);
        assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_CONFIRM, NULL));
    }
    wait_for("W6", 1);
    if (touch) {
        const xiaotai_ui_control_t prev = wait_for("上一页", 0);
        assert(!xiaotai_ui_tap(0, prev.x + prev.width / 2, prev.y + prev.height / 2));
    } else {
        assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_NEXT, NULL));
        wait_for("上一页", 2);
        assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_CONFIRM, NULL));
    }
    wait_for("W0", 1);
}

static void follow_focus(unsigned height)
{
    /* Controls are clipped to the scroller. Check the entire row height,
     * including the shorter single-line pager at the bottom. */
    const int contact = height == 240 ? 58 : 48;
    const int pager = height == 240 ? 52 : 44;
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_PREVIOUS, NULL));
    CHECK(wait_for("下一页", 7).height == pager * height / 240);
    for (int step = 1; step <= 12; ++step) {
        const unsigned focus = (unsigned)(step <= 6 ? 7 - step : step - 5);
        assert(!xiaotai_intent_post(step <= 6 ? XIAOTAI_INTENT_UI_PREVIOUS : XIAOTAI_INTENT_UI_NEXT, NULL));
        const xiaotai_ui_control_t row = wait_for(NULL, focus);
        CHECK(row.height == (focus == 7 ? pager : contact) * height / 240);
        CHECK(row.y >= 0 && row.y + row.height <= (int)height);
    }
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_NEXT, NULL));
    CHECK(wait_for("W0", 1).height == contact * height / 240);
}

static void navigate_display(bool touch, uint16_t width, uint16_t height)
{
    const bool color = width != 128;
    snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND, .contacts_generation = 1,
        .wechat_contacts_revision = 1, .wechat_count = 7};
    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof surface, .ops.present = present,
        .width = width, .height = height,
        .pixel_format = width == height ? XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 :
                        color ? XIAOTAI_UI_SURFACE_PIXEL_RGB565 : XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB,
        .mode = color ? XIAOTAI_UI_SURFACE_PARTIAL : XIAOTAI_UI_SURFACE_FULL,
        .strip_rows = color ? 32 : 0, .flags = touch ? XIAOTAI_UI_SURFACE_HAS_TOUCH : 0,
    };
    const xiaotai_ui_pointer_ops_t pointer = {.read = pointer_read};
    assert(!xiaotai_ui_surface_register(&surface, touch ? &pointer : NULL, NULL));
    assert(!xiaotai_ui_configure(&(xiaotai_ui_config_t){.layer_bytes = 1536}));
    assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .bind_url = "https://xiaotai.chat", .full_ui_capable = true, .has_touch = touch}));
    xiaotai_application_t app;
    assert(!xiaotai_companion_ui_app(&app));
    const xiaotai_application_t *apps[] = {&app};
    const xiaotai_module_t engine = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    xiaotai_module_t theme = {.name = "theme", .init = frame_theme_init};
#if CONFIG_XIAOTAI_UI_LVGL
    if (color) theme.init = width == 320 ? xiaotai_engine_theme_lcd320_init : xiaotai_engine_theme_lcd480_init;
#endif
    const xiaotai_module_t *modules[] = {&engine, &theme};
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .applications = apps, .application_count = 1, .modules = modules, .module_count = 2}));
    send_intent("companion.nav.contacts", 0);
    wait_for("W0", 1);
    if (color && !touch) follow_focus(height);
    turn_display_pages(touch);
    if (color) {
        send_intent("companion.sys.reset_ask", 0);
        wait_for("确认重置", 0);
        snap = (xiaotai_ui_snapshot_t){.bind_reason = XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND,
                                      .actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY};
        send_intent(NULL, 0);
        xiaotai_ui_control_t controls[4];
        size_t n;
        assert(!xiaotai_ui_controls(0, controls, 4, &n, 5000) && !n);
        xiaotai_ui_info_t info;
        assert(!xiaotai_ui_inspect(0, &info) && !info.truncated && !info.overlay[0]);
        CHECK(!strcmp(info.page, "startup"));
        snap = (xiaotai_ui_snapshot_t){.binding = {.state = XIAOTAI_UI_BIND_WAITING, .code = "004219"},
                                      .bind_expiry_known = 1, .bind_remaining_s = 91};
        send_intent(NULL, 0);
        wait_for("显示二维码", 0);
    }
    xiaotai_framework_reset();
    xiaotai_ui_reset();
    xiaotai_companion_ui_reset();
}

int main(void)
{
    assert(!xiaotai_signal_init(&done));
    exercise(true);
    exercise(false);
    navigate_display(false, 128, 64);
#if CONFIG_XIAOTAI_UI_LVGL
    navigate_display(true, 800, 480);
    navigate_display(false, 320, 240);
    navigate_display(false, 480, 320);
    navigate_display(false, 720, 720);
    navigate_display(false, 800, 480);
#endif
    xiaotai_signal_deinit(&done);
    return errors != 0;
}
