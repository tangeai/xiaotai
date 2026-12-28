// SPDX-License-Identifier: MIT
/* Layer-1 pure C11 stateless companion UI projector core.
 *
 * Strictly consumes only frozen ui_contract.h, view.h, framework.h, ui.h,
 * key_gesture.h, ui_live.h, and portable port/ headers. Holds zero
 * authoritative business state, zero raw heap allocations, and zero sync
 * primitives in XIAOTAI_MEM_BULK. When full_ui_capable is false, delegates
 * cleanly to app/status_panel via xiaotai_live_ui_app(). */
#include "companion_ui_internal.h"
#include "companion_faces.h"
#include "companion_room.h"

#include <string.h>

#include "xiaotai/ui_live.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"

static companion_ui_state_t s_state;
static xiaotai_mutex_t s_info_lock;
static atomic_bool s_info_lock_ready;
static atomic_bool s_info_lock_init;
static xiaotai_companion_ui_info_t s_info_snapshot;

static const uint16_t k_auto_sleep_values[5] = {0U, 60U, 300U, 600U, 1800U};

static void ensure_info_lock(void)
{
    if (atomic_load(&s_info_lock_ready)) return;
    if (!atomic_exchange(&s_info_lock_init, true)) {
        if (xiaotai_mutex_init(&s_info_lock) == XIAOTAI_OK) {
            atomic_store(&s_info_lock_ready, true);
        } else {
            atomic_store(&s_info_lock_init, false);
        }
    } else {
        while (atomic_load(&s_info_lock_init) && !atomic_load(&s_info_lock_ready)) {
            xiaotai_delay_ms(1U);
        }
    }
}

static void publish_info(const companion_ui_state_t *st)
{
    ensure_info_lock();
    if (!atomic_load(&s_info_lock_ready)) return;
    (void)xiaotai_mutex_lock(&s_info_lock, XIAOTAI_WAIT_FOREVER);
    s_info_snapshot = (xiaotai_companion_ui_info_t){
        .initialized = st->started,
        .using_status_panel = st->using_status_panel,
        .has_touch = st->cfg.has_touch,
        .active_page = st->active_page,
        .active_group = st->active_group,
        .last_snapshot_rev = st->has_snap ? st->snap.revision : 0U,
        .settings_rev = st->settings_rev,
        .network_rev = st->network_rev,
        .diag_rev = st->diag_rev,
        .wechat_contacts_rev = st->contacts.revision,
        .recent_calls_rev = st->recent_calls_rev,
        .settings_fetches = st->settings_fetches,
        .network_fetches = st->network_fetches,
        .diag_fetches = st->diag_fetches,
        .wechat_contacts_fetches = st->wechat_contacts_fetches,
        .recent_calls_fetches = st->recent_calls_fetches,
        .projections = st->projections,
    };
    companion_copy(s_info_snapshot.page_id, sizeof s_info_snapshot.page_id, st->page_id);
    companion_copy(s_info_snapshot.overlay_id, sizeof s_info_snapshot.overlay_id, st->overlay_id);
    xiaotai_mutex_unlock(&s_info_lock);
}

companion_ui_state_t *companion_ui_state(void) { return &s_state; }

void companion_copy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = 0U;
    while (n + 1U < cap && src[n] != '\0') ++n;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* --------------------------------------- Revision-gated on-demand subviews */

void companion_ensure_settings_cache(companion_ui_state_t *st)
{
    const uint64_t rev = st->snap.settings_revision;
    if (rev == 0U || rev == st->settings_rev) return;
    xiaotai_ui_settings_view_t next = {0};
    if (xiaotai_ui_settings_view(rev, &next) == XIAOTAI_OK) {
        st->settings_cache = next;
        st->settings_rev = rev;
        ++st->settings_fetches;
    }
}

void companion_ensure_network_cache(companion_ui_state_t *st)
{
    const uint64_t rev = st->snap.network_revision;
    if (rev == 0U || rev == st->network_rev) return;
    xiaotai_ui_network_view_t next = {0};
    if (xiaotai_ui_network_view(rev, &next) == XIAOTAI_OK) {
        st->network_cache = next;
        st->network_rev = rev;
        ++st->network_fetches;
    }
}

void companion_ensure_diag_cache(companion_ui_state_t *st)
{
    const uint64_t rev = st->snap.diag_revision;
    if (rev == 0U || rev == st->diag_rev) return;
    xiaotai_ui_diag_view_t next = {0};
    if (xiaotai_ui_diag_view(rev, &next) == XIAOTAI_OK) {
        st->diag_cache = next;
        st->diag_rev = rev;
        ++st->diag_fetches;
    }
}

/* Owner-only static staging buffers to avoid torn caches on mid-fetch BUSY/INVALID_STATE
 * and avoid large stack frames under strict embedded stack budgets. */
static companion_contacts_t s_contacts_stage;
static xiaotai_ui_recent_call_t s_recent_stage[COMPANION_MAX_RECENT];
static xiaotai_ui_room_member_t s_member_stage[COMPANION_MAX_ROOM_MEMBERS];

/* UINT32_MAX is a permanent exhausted state for this UI lifetime. */
static uint32_t next_ticket(uint32_t current, uint32_t limit)
{
    return current < limit ? current + 1U : UINT32_MAX;
}

static void invalidate_dial_inputs(companion_ui_state_t *st)
{
    st->dial_serial = next_ticket(st->dial_serial, COMP_DIAL_SERIAL_MAX);
}

static bool read_contact(const xiaotai_ui_snapshot_t *snap, bool wechat, uint16_t index,
                         companion_contact_t *row)
{
    if (!snap->contacts_generation) return false;
    row->index = index;
    row->wechat = wechat;
    if (wechat) {
        xiaotai_ui_wechat_contact_t item = {0};
        if (!COMP_HAS_WECHAT || !snap->wechat_contacts_revision || index >= snap->wechat_count ||
            xiaotai_ui_wechat_contact(snap->wechat_contacts_revision, index, &item)) return false;
        companion_copy(row->name, sizeof row->name, item.name);
        row->dir = item.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX];
        row->presence = COMP_PRESENCE_UNKNOWN;
    } else {
        xiaotai_ui_contact_t item = {0};
        if (index >= snap->device_count || xiaotai_ui_contact(snap->contacts_generation, index, &item)) return false;
        companion_copy(row->name, sizeof row->name, item.name);
        row->dir = item.video_dir;
        row->presence = companion_device_presence(&item);
    }
    return true;
}

bool companion_current_contacts(const companion_ui_state_t *st)
{
    return st->contacts.generation == st->snap.contacts_generation &&
           st->contacts.revision == (COMP_HAS_WECHAT ? st->snap.wechat_contacts_revision : 0U);
}

bool companion_ensure_contacts_cache(companion_ui_state_t *st, uint32_t position)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const uint32_t wx = COMP_HAS_WECHAT ? snap->wechat_count : 0U;
    const uint32_t total = wx + snap->device_count;
    if (position >= total) position = total ? total - 1U : 0U;
    const uint32_t offset = position / COMPANION_CONTACT_PAGE_SIZE * COMPANION_CONTACT_PAGE_SIZE;
    if (companion_current_contacts(st) && st->contacts.offset == offset && st->contacts.total == total) return true;

    /* Publish a complete page or keep the previous one, including its tickets. */
    companion_contacts_t *next = &s_contacts_stage;
    next->generation = snap->contacts_generation;
    next->revision = COMP_HAS_WECHAT ? snap->wechat_contacts_revision : 0U;
    next->offset = offset;
    next->total = total;
    next->count = 0;
    for (uint32_t pos = offset; pos < total && next->count < COMPANION_CONTACT_PAGE_SIZE; ++pos) {
        const uint16_t index = (uint16_t)(pos < wx ? pos : pos - wx);
        if (!read_contact(snap, pos < wx, index, &next->rows[next->count])) return false;
        ++next->count;
    }
    if (offset < wx) ++st->wechat_contacts_fetches;
    /* A subview refresh can preserve a ticket only for the same target
     * and the same camera direction at the very same position. */
    const uint16_t row = st->detail_row;
    if (st->overlay != COMP_OVERLAY_CONTACT || st->contacts.generation != next->generation ||
        st->contacts.offset + row != position || row >= next->count ||
        st->contacts.rows[row].wechat != next->rows[row].wechat ||
        st->contacts.rows[row].index != next->rows[row].index ||
        st->contacts.rows[row].dir != next->rows[row].dir)
        invalidate_dial_inputs(st);
    st->contacts = *next;
    return true;
}

void companion_ensure_recent_cache(companion_ui_state_t *st)
{
    const uint64_t rev = st->snap.recent_calls_revision;
    if (rev == 0U) {
        st->recent_cache_count = 0U;
        st->recent_calls_rev = 0U;
        st->recent_book_gen = 0U;
        return;
    }
    if (rev == st->recent_calls_rev && st->recent_book_gen == st->snap.contacts_generation) return;
    uint16_t n = 0U;
    const uint16_t lim = st->snap.recent_calls_count < COMPANION_MAX_RECENT
                             ? st->snap.recent_calls_count
                             : (uint16_t)COMPANION_MAX_RECENT;
    bool ok = true;
    for (uint16_t i = 0U; i < lim; ++i) {
        xiaotai_ui_recent_call_t item = {0};
        const xiaotai_err_t e = xiaotai_ui_recent_call(rev, i, &item);
        if (e == XIAOTAI_ERR_NOT_FOUND) break;
        if (e != XIAOTAI_OK) {
            ok = false;
            break;
        }
        s_recent_stage[n++] = item;
    }
    if (ok) {
        invalidate_dial_inputs(st);
        if (n > 0U) memcpy(st->recent_cache, s_recent_stage, (size_t)n * sizeof(st->recent_cache[0]));
        st->recent_cache_count = n;
        st->recent_calls_rev = rev;
        st->recent_book_gen = st->snap.contacts_generation;
        ++st->recent_calls_fetches;
    }
}

void companion_ensure_members_cache(companion_ui_state_t *st)
{
    if (st->snap.room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        st->member_cache_count = 0U;
        st->member_cache_rev = 0U;
        return;
    }
    const uint64_t rev = st->snap.revision;
    if (rev == 0U || rev == st->member_cache_rev) return;
    uint16_t n = 0U;
    const uint16_t lim = st->snap.room_members < COMPANION_MAX_ROOM_MEMBERS
                             ? st->snap.room_members
                             : (uint16_t)COMPANION_MAX_ROOM_MEMBERS;
    bool ok = true;
    for (uint16_t i = 0U; i < lim; ++i) {
        xiaotai_ui_room_member_t m = {0};
        const xiaotai_err_t e = xiaotai_ui_room_member(rev, i, &m);
        if (e == XIAOTAI_ERR_NOT_FOUND) break;
        if (e != XIAOTAI_OK) {
            ok = false;
            break;
        }
        s_member_stage[n++] = m;
    }
    if (ok) {
        if (n > 0U) memcpy(st->member_cache, s_member_stage, (size_t)n * sizeof(st->member_cache[0]));
        st->member_cache_count = n;
        st->member_cache_rev = rev;
    }
}

/* ----------------------------------------------- View projection helpers */

void companion_show_view(companion_ui_state_t *st, const xiaotai_view_t *view,
                         xiaotai_companion_ui_group_t group)
{
    st->active_group = (uint8_t)group;
    companion_copy(st->page_id, sizeof st->page_id, view->id ? view->id : "");
    ++st->projections;
    publish_info(st);
    xiaotai_view_show(view);
}

void companion_show_overlay(companion_ui_state_t *st, const xiaotai_view_t *view)
{
    companion_copy(st->overlay_id, sizeof st->overlay_id, view->id ? view->id : "");
    publish_info(st);
    xiaotai_view_show(view);
}

void companion_dismiss_overlay(companion_ui_state_t *st)
{
    if (st->overlay_id[0] != '\0') {
        companion_clear_detail(st);
        st->overlay_id[0] = '\0';
        publish_info(st);
        xiaotai_view_dismiss(XIAOTAI_LAYER_OVERLAY, NULL);
    }
}

static void clear_invite_buffers(companion_ui_state_t *st)
{
    st->room_input = ROOM_NUMBER;
    companion_wipe(st->invite_code, sizeof st->invite_code);
    companion_wipe(st->invite_password, sizeof st->invite_password);
}

/* Invalidate rather than rewind serials: a delayed tap can outlive a binding,
 * even if the next account happens to publish the same book revisions. */
static void reset_account_ui(companion_ui_state_t *st)
{
    st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    st->menu = MENU_ROOT;
    st->home = HOME_FACE;
    st->overlay = COMP_OVERLAY_NONE;
    st->bind_show_qr = false;
    companion_clear_detail(st);
    invalidate_dial_inputs(st);
    st->quick_ticket = next_ticket(st->quick_ticket, INT32_MAX);
    st->quick_book_gen = st->quick_revision = 0;
    st->call_ticket = next_ticket(st->call_ticket, INT32_MAX);
    st->projected_call_gen = st->notified_call_gen = 0;
    st->room_ticket = next_ticket(st->room_ticket, INT32_MAX);
    st->room_page_gen = st->room_page_offset = 0;
    st->ptt_generation = 0;
    st->listen_pending = false;
    st->ota_ticket = next_ticket(st->ota_ticket, INT32_MAX);
    st->ota_generation = st->ota_revision = 0;
    clear_invite_buffers(st);
    companion_wipe(st->projected_room_code, sizeof st->projected_room_code);
    companion_wipe(&st->ended, sizeof st->ended);
    companion_wipe(&st->touch_origin, sizeof st->touch_origin);
    xiaotai_key_gesture_init(&st->key_state, st->cfg.declared_keys);

    companion_wipe(&st->contacts, sizeof st->contacts);
    companion_wipe(&s_contacts_stage, sizeof s_contacts_stage);
    companion_wipe(st->recent_cache, sizeof st->recent_cache);
    companion_wipe(s_recent_stage, sizeof s_recent_stage);
    st->recent_calls_rev = st->recent_book_gen = st->recent_cache_count = 0;
    companion_wipe(st->member_cache, sizeof st->member_cache);
    companion_wipe(s_member_stage, sizeof s_member_stage);
    st->member_cache_rev = st->member_cache_count = 0;
    companion_wipe(&st->diag_cache, sizeof st->diag_cache);
    st->diag_rev = 0;
    companion_dismiss_overlay(st);
    xiaotai_view_dismiss(XIAOTAI_LAYER_TOAST, NULL);
}

/* Key polling may observe a transition before the next owner paint. */
static bool accept_snapshot(companion_ui_state_t *st, const xiaotai_ui_snapshot_t *s)
{
    const xiaotai_ui_snapshot_t *old = &st->snap;
    const bool changed = !st->has_snap || s->binding.state != old->binding.state ||
                         s->binding.generation != old->binding.generation || s->bind_reason != old->bind_reason;
    const bool leaving_account = old->binding.state == XIAOTAI_UI_BOUND && s->binding.state != XIAOTAI_UI_BOUND;
    const bool entering_binding = s->binding.state == XIAOTAI_UI_UNBOUND ||
                                  s->binding.state == XIAOTAI_UI_BIND_WAITING;
    const bool reset = leaving_account || (changed && entering_binding);
    if (changed || old->provisioning != s->provisioning) {
        st->bind_ticket = next_ticket(st->bind_ticket, INT32_MAX);
        st->system_ticket = next_ticket(st->system_ticket, INT32_MAX);
        st->bind_show_qr = false;
        if (old->binding.state != XIAOTAI_UI_BOUND) st->overlay = COMP_OVERLAY_NONE;
    }
    st->snap = *s;
    st->has_snap = true;
    if (reset) reset_account_ui(st);
    return reset;
}

static const char *call_result(uint8_t reason)
{
    switch (reason) {
    case XIAOTAI_UI_LOCAL_REJECT: return "已拒接来电";
    case XIAOTAI_UI_LOCAL_HANGUP: return "已挂断";
    case XIAOTAI_UI_PEER_CANCEL: return "对方已取消呼叫";
    case XIAOTAI_UI_PEER_REJECT: return "对方已拒接";
    case XIAOTAI_UI_PEER_HANGUP: return "对方已挂断";
    case XIAOTAI_UI_RING_TIMEOUT: return "未接来电";
    case XIAOTAI_UI_ANSWER_TIMEOUT: return "无人接听";
    case XIAOTAI_UI_HANDOVER_FAILED: return "通话切换失败";
    case XIAOTAI_UI_CLOUD_FAILED: return "通话连接失败";
    case XIAOTAI_UI_MEDIA_FAILED: return "音视频连接失败";
    case XIAOTAI_UI_BUSY_REJECT: return "通话忙线";
    default: return "通话已结束";
    }
}

#if COMP_HAS_ROOM
static bool same_room(const companion_ui_state_t *st, const xiaotai_ui_snapshot_t *s)
{
    return st->room_page_gen == s->room.generation && !strcmp(st->projected_room_code, s->room_code);
}

static bool can_leave_room(const xiaotai_ui_snapshot_t *s)
{
    return s->room.generation && companion_room_uncovered(s) &&
           (s->room.state == XIAOTAI_UI_SESSION_ACTIVE || s->room.state == XIAOTAI_UI_SESSION_CONNECTING) &&
           (s->actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE));
}

static void update_room_context(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    const bool changed = !same_room(st, s);
    if (st->overlay == COMP_OVERLAY_ROOM_LEAVE && (changed || !can_leave_room(s)))
        st->overlay = COMP_OVERLAY_NONE;
    if (st->room_ticket && !changed) return;
    if (changed && st->user_page == XIAOTAI_COMPANION_PAGE_ROOM_INVITE) {
        clear_invite_buffers(st);
        st->user_page = XIAOTAI_COMPANION_PAGE_ROOM_MENU;
    }
    st->room_ticket = next_ticket(st->room_ticket, INT32_MAX);
    st->room_page_gen = s->room.generation;
    companion_copy(st->projected_room_code, sizeof st->projected_room_code, s->room_code);
    st->room_page_offset = 0;
    st->member_cache_rev = 0;
    st->member_cache_count = 0;
}
#endif

static bool wechat_guide(const companion_ui_state_t *st)
{
    return st->overlay == COMP_OVERLAY_WECHAT_OPEN || st->overlay == COMP_OVERLAY_WECHAT_GUIDE ||
           st->overlay == COMP_OVERLAY_WECHAT_WAITING;
}

static void open_wechat_guide(companion_ui_state_t *st)
{
    if (!wechat_guide(st)) st->overlay = COMP_OVERLAY_WECHAT_OPEN;
}

static void update_detail(companion_ui_state_t *st)
{
    if (st->overlay == COMP_OVERLAY_CONTACT && companion_refresh_detail(st) == XIAOTAI_ERR_NOT_FOUND) {
        st->overlay = COMP_OVERLAY_NONE;
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
        xiaotai_view_toast("联系人已移除，请重新选择", 2000U);
    }
    if (st->overlay != COMP_OVERLAY_CONTACT) companion_clear_detail(st);
}

static void update_contact_overlays(companion_ui_state_t *st, bool room_active, bool view_active)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const bool session_active = snap->call.state != XIAOTAI_UI_CALL_IDLE ||
                                snap->ai.state != XIAOTAI_UI_SESSION_IDLE || room_active || view_active ||
                                snap->provisioning != XIAOTAI_UI_SETUP_OFF;
    if (wechat_guide(st) && session_active) {
        st->overlay = COMP_OVERLAY_NONE;
    } else if (st->overlay == COMP_OVERLAY_WECHAT_WAITING && snap->wechat_count &&
               snap->contacts_generation && snap->wechat_contacts_revision) {
        st->overlay = COMP_OVERLAY_NONE;
        companion_dismiss_overlay(st);
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
        /* The newly authorized contacts start on the first page. */
        st->contacts.generation = 0;
        st->contacts.offset = 0;
        xiaotai_view_toast("微信授权成功", 2000U);
    }
    /* Never project the previous peer's choices over another foreground session. */
    if (st->overlay == COMP_OVERLAY_CONTACT &&
        (session_active ||
         (st->user_page != XIAOTAI_COMPANION_PAGE_HOME && st->user_page != XIAOTAI_COMPANION_PAGE_AUTO &&
          st->user_page != XIAOTAI_COMPANION_PAGE_CONTACTS))) {
        st->overlay = COMP_OVERLAY_NONE;
    }
    update_detail(st);
}

static void project_current_state(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const bool room_active = COMP_HAS_ROOM && snap->room.state != XIAOTAI_UI_SESSION_IDLE;
    const bool view_active = COMP_HAS_LIVE_VIEW && snap->view.state != XIAOTAI_UI_SESSION_IDLE;
    if (snap->binding.state == XIAOTAI_UI_BOUND) {
#if COMP_HAS_ROOM
        update_room_context(st);
#endif
        if (snap->call.generation != st->projected_call_gen) {
            st->call_ticket = next_ticket(st->call_ticket, (uint32_t)INT32_MAX);
            st->projected_call_gen = snap->call.generation;
        }
        update_contact_overlays(st, room_active, view_active);
    } else {
        st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    }

    /* Remote revocation takes precedence over a lingering setup status. */
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF &&
        !(snap->binding.state == XIAOTAI_UI_UNBOUND && snap->bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND)) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_project_provisioning(st);
        companion_project_confirm_overlay(st);
        return;
    }

    /* Priority 2: Binding / Startup before BOUND. */
    if (snap->binding.state != XIAOTAI_UI_BOUND) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_project_binding(st);
        companion_project_confirm_overlay(st);
        return;
    }

    /* Priority 3: Active (non-ringing) 1:1 call takes foreground page. */
    if (snap->call.state != XIAOTAI_UI_CALL_IDLE &&
        snap->call.state != XIAOTAI_UI_CALL_RINGING) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        st->overlay = COMP_OVERLAY_NONE;
        companion_dismiss_overlay(st);
        xiaotai_view_dismiss(XIAOTAI_LAYER_TOAST, NULL);
        companion_project_call(st, false);
        return;
    }

    /* Priority 4: Active foreground session (AI / Room / Live View). */
    const bool has_fg = snap->ai.state != XIAOTAI_UI_SESSION_IDLE || room_active || view_active;

    if (snap->call.state == XIAOTAI_UI_CALL_RINGING && !has_fg &&
        st->user_page == XIAOTAI_COMPANION_PAGE_AUTO) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_dismiss_overlay(st);
        companion_project_call(st, false);
        return;
    }

    if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_project_ai_talk(st);
#if COMP_HAS_ROOM
    } else if (room_active) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_project_room_active(st);
#endif
#if COMP_HAS_LIVE_VIEW
    } else if (view_active) {
        st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
        companion_project_live_view(st);
#endif
    } else {
        /* Refresh on entry only, including back navigation, never on each sync. */
        const bool entering_contacts = st->active_page != XIAOTAI_COMPANION_PAGE_CONTACTS;
        st->active_page = (uint8_t)(st->user_page == XIAOTAI_COMPANION_PAGE_AUTO
                                        ? XIAOTAI_COMPANION_PAGE_HOME
                                        : st->user_page);
        switch (st->active_page) {
        case XIAOTAI_COMPANION_PAGE_MENU:
            companion_project_menu(st);
            break;
        case XIAOTAI_COMPANION_PAGE_CONTACTS:
            if (entering_contacts)
                (void)companion_post_action(XIAOTAI_UI_CONTACTS_REFRESH, 0U, 0U, 0U, NULL);
            companion_project_contacts(st);
            break;
        case XIAOTAI_COMPANION_PAGE_RECENT_CALLS:
            companion_project_recent_calls(st);
            break;
#if COMP_HAS_ROOM
        case XIAOTAI_COMPANION_PAGE_ROOM_MENU:
            companion_project_room_menu(st);
            break;
        case XIAOTAI_COMPANION_PAGE_ROOM_INVITE:
            companion_project_room_invite(st);
            break;
#endif
        case XIAOTAI_COMPANION_PAGE_SETTINGS:
            companion_project_settings(st);
            break;
        case XIAOTAI_COMPANION_PAGE_NETWORK:
            companion_project_network(st);
            break;
        case XIAOTAI_COMPANION_PAGE_DIAG:
            companion_project_diag(st);
            break;
        case XIAOTAI_COMPANION_PAGE_HOME:
        default:
            if (!st->quick_ticket || st->quick_book_gen != snap->contacts_generation ||
                st->quick_revision != snap->wechat_contacts_revision) {
                st->quick_ticket = next_ticket(st->quick_ticket, INT32_MAX);
                st->quick_book_gen = snap->contacts_generation;
                st->quick_revision = snap->wechat_contacts_revision;
            }
            companion_project_home(st);
            break;
        }
    }

    /* Incoming RINGING over an active page/session shows as an overlay without
     * preempting the underlying session until user answers. */
    if (snap->call.state == XIAOTAI_UI_CALL_RINGING) {
        companion_project_call(st, true);
    } else {
        companion_project_confirm_overlay(st);
        if (snap->call.end_reason && snap->call.generation != st->notified_call_gen) {
            st->notified_call_gen = snap->call.generation;
            xiaotai_view_toast(call_result(snap->call.end_reason), 2400U);
        }
    }
}

/* Owner poll with an unchanged snapshot. ID capture alone needs no paint. */
void companion_retry_contacts(void)
{
    companion_ui_state_t *st = &s_state;
    if (st->overlay == COMP_OVERLAY_CONTACT) {
        if (!companion_detail_retryable(st)) return;
        const bool pending = st->detail_pending;
        update_detail(st);
        if (pending && !st->detail_pending) project_current_state(st);
    } else if (st->overlay == COMP_OVERLAY_NONE && st->active_page == XIAOTAI_COMPANION_PAGE_CONTACTS &&
               !companion_current_contacts(st) && companion_ensure_contacts_cache(st, st->contacts.offset)) {
        companion_project_contacts(st);
    }
}

/* ------------------------------------------- Intent & event handlers */

static void navigate_back(companion_ui_state_t *st)
{
    if (st->overlay != COMP_OVERLAY_NONE) {
        st->overlay = COMP_OVERLAY_NONE;
        companion_dismiss_overlay(st);
        return;
    }
    if (st->user_page == XIAOTAI_COMPANION_PAGE_MENU && st->menu != MENU_ROOT) {
        st->menu = st->menu == MENU_PREVIEW ? MENU_FACES : MENU_ROOT;
        return;
    }
    if (st->user_page == XIAOTAI_COMPANION_PAGE_ROOM_INVITE) {
        clear_invite_buffers(st);
        st->user_page = XIAOTAI_COMPANION_PAGE_ROOM_MENU;
    } else if (st->user_page == XIAOTAI_COMPANION_PAGE_NETWORK) {
        st->user_page = XIAOTAI_COMPANION_PAGE_SETTINGS;
    } else if (st->user_page == XIAOTAI_COMPANION_PAGE_RECENT_CALLS) {
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
    } else if (st->user_page == XIAOTAI_COMPANION_PAGE_MENU ||
               st->user_page == XIAOTAI_COMPANION_PAGE_HOME ||
               st->user_page == XIAOTAI_COMPANION_PAGE_AUTO) {
        st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    } else {
        st->user_page = XIAOTAI_COMPANION_PAGE_MENU;
    }
}

static uint16_t dial_index(const companion_ui_state_t *st, int32_t value)
{
    if (value <= 0 || !st->dial_serial || (uint32_t)value / COMP_DIAL_ROWS != st->dial_serial)
        return UINT16_MAX;
    return (uint16_t)((uint32_t)value % COMP_DIAL_ROWS);
}

static void open_detail(companion_ui_state_t *st, bool wechat, uint16_t row)
{
    if (st->overlay != COMP_OVERLAY_NONE || st->snap.call.state != XIAOTAI_UI_CALL_IDLE ||
        !companion_current_contacts(st) || row >= st->contacts.count || st->contacts.rows[row].wechat != wechat) return;
    invalidate_dial_inputs(st);
    companion_clear_detail(st);
    st->detail_row = row;
    st->detail_channel = wechat ? XIAOTAI_UI_CONTACT_WECHAT : XIAOTAI_UI_CONTACT_DEVICE;
    (void)companion_refresh_detail(st);
    st->overlay = COMP_OVERLAY_CONTACT;
}

static void turn_contacts_page(companion_ui_state_t *st, bool forward, int32_t value)
{
    const companion_contacts_t *page = &st->contacts;
    if (st->active_page != XIAOTAI_COMPANION_PAGE_CONTACTS || st->overlay != COMP_OVERLAY_NONE ||
        !companion_current_contacts(st) || dial_index(st, value) != 0U) return;
    if (forward ? page->offset + page->count >= page->total : !page->offset) return;
    const uint32_t offset = forward ? page->offset + COMPANION_CONTACT_PAGE_SIZE
                                    : page->offset - COMPANION_CONTACT_PAGE_SIZE;
    if (!companion_ensure_contacts_cache(st, offset)) xiaotai_view_toast("联系人暂不可用，请重试", 2000U);
}

static void open_phone(companion_ui_state_t *st)
{
    const unsigned wechat = COMP_HAS_WECHAT ? st->snap.wechat_count : 0;
    const unsigned count = wechat + st->snap.device_count;
    if (!count && !COMP_HAS_WECHAT) {
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
        return;
    }
    if (!count) {
        open_wechat_guide(st);
    } else if (count > 1) {
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
    } else {
        if (companion_ensure_contacts_cache(st, 0)) open_detail(st, wechat != 0, 0);
        if (st->overlay == COMP_OVERLAY_NONE) xiaotai_view_toast("联系人暂不可用，请重试", 2000U);
    }
}

static bool dial_peer(companion_ui_state_t *st, const companion_contact_t *row, bool video)
{
    const uint8_t action = companion_dial_action(st->snap.actions, row->wechat, row->presence, video, row->dir);
    return action && companion_post_action(action, st->snap.contacts_generation, row->index, 0, NULL) == XIAOTAI_OK;
}

static void dial_detail(companion_ui_state_t *st, int32_t value, bool video)
{
    if (st->overlay != COMP_OVERLAY_CONTACT || st->snap.call.state != XIAOTAI_UI_CALL_IDLE ||
        dial_index(st, value) != st->detail_row || st->detail_pending ||
        !companion_current_contacts(st) || st->detail_row >= st->contacts.count) return;
    if (dial_peer(st, &st->contacts.rows[st->detail_row], video)) st->overlay = COMP_OVERLAY_NONE;
    else xiaotai_view_toast("暂不可呼叫", 2000U);
}

/* Shortcuts and recent calls refer to global indices, independent of the page. */
static bool quick_call(companion_ui_state_t *st)
{
    if (!st->snap.wechat_count) {
        open_wechat_guide(st);
        return true;
    }
    companion_contact_t *row = &s_contacts_stage.rows[0];
    if (!read_contact(&st->snap, true, 0, row)) return false;
    const bool video = companion_dial_action(st->snap.actions, true, row->presence, true, row->dir) != 0;
    return dial_peer(st, row, video);
}

static bool handle_navigation(companion_ui_state_t *st, const char *n)
{
    const xiaotai_companion_ui_page_t previous = st->user_page;
    if (!strcmp(n, COMP_INTENT_ABOUT) || !strcmp(n, COMP_INTENT_FACES)) {
        if (st->active_page != XIAOTAI_COMPANION_PAGE_MENU) return true;
        st->menu = !strcmp(n, COMP_INTENT_ABOUT) ? MENU_ABOUT : MENU_FACES;
    } else if (!strcmp(n, COMP_INTENT_CLOCK)) {
        if (st->active_page == XIAOTAI_COMPANION_PAGE_HOME && !st->overlay_id[0]) st->home = HOME_CLOCK;
    } else if (strcmp(n, COMP_INTENT_NAV_HOME) == 0) {
        st->home = HOME_FACE;
        st->overlay = COMP_OVERLAY_NONE;
        st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    } else if (strcmp(n, COMP_INTENT_NAV_MENU) == 0) {
        st->menu = MENU_ROOT;
        st->user_page = XIAOTAI_COMPANION_PAGE_MENU;
    } else if (strcmp(n, COMP_INTENT_NAV_CONTACTS) == 0) {
        st->overlay = COMP_OVERLAY_NONE;
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
    } else if (strcmp(n, COMP_INTENT_NAV_RECENT) == 0) {
        st->user_page = XIAOTAI_COMPANION_PAGE_RECENT_CALLS;
#if COMP_HAS_ROOM
    } else if (strcmp(n, COMP_INTENT_NAV_ROOM_MENU) == 0) {
        st->user_page = XIAOTAI_COMPANION_PAGE_ROOM_MENU;
        /* Profile §6.4: explicit entry into Room page refreshes room assignment. */
        (void)companion_post_action(XIAOTAI_UI_ROOM_SYNC, 0U, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_NAV_ROOM_INVITE) == 0) {
        clear_invite_buffers(st);
        st->user_page = XIAOTAI_COMPANION_PAGE_ROOM_INVITE;
#endif
    } else if (strcmp(n, COMP_INTENT_NAV_SETTINGS) == 0) {
        st->user_page = XIAOTAI_COMPANION_PAGE_SETTINGS;
    } else if (strcmp(n, COMP_INTENT_NAV_NETWORK) == 0) {
        st->user_page = XIAOTAI_COMPANION_PAGE_NETWORK;
    } else if (strcmp(n, COMP_INTENT_NAV_DIAG) == 0) {
        st->user_page = XIAOTAI_COMPANION_PAGE_DIAG;
    } else if (strcmp(n, COMP_INTENT_NAV_BACK) == 0) {
        navigate_back(st);
    } else {
        return false;
    }
    if (previous != st->user_page) {
        if (previous == XIAOTAI_COMPANION_PAGE_ROOM_INVITE) clear_invite_buffers(st);
        if (wechat_guide(st)) st->overlay = COMP_OVERLAY_NONE;
    }
    return true;
}

static bool start_ai(const xiaotai_ui_snapshot_t *snap)
{
    if (snap->mic_muted) {
        xiaotai_view_toast("麦克风已关闭，请在设置中开启", 0U);
        return true;
    }
    return companion_post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U, NULL) == XIAOTAI_OK;
}

/* Release belongs to the hold, even when a call takes over the controls.
 * A queued TALK need not be visible in the snapshot yet. */
static bool release_ptt(companion_ui_state_t *st)
{
    if (!st->ptt_generation) return false;
    const xiaotai_err_t err = companion_post_action(XIAOTAI_UI_ROOM_LISTEN, st->ptt_generation, 0, 0, NULL);
    st->listen_pending = err == XIAOTAI_ERR_BUSY;
    if (!st->listen_pending) st->ptt_generation = 0;
    return err == XIAOTAI_OK;
}

void companion_retry_listen(void)
{
    if (s_state.listen_pending) (void)release_ptt(&s_state);
}

static bool update_ptt(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    if (st->ptt_generation != s->room.generation || s->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        st->ptt_generation = 0;
        st->listen_pending = false;
    }
    /* A ringing overlay can remove a touch target before its release.
     * Physical holds receive HOLD_END from the gesture classifier. */
    const bool preempted = (!companion_room_uncovered(s) || strcmp(st->projected_room_code, s->room_code)) &&
                           !xiaotai_key_gesture_room_hold_active(&st->key_state);
    return (st->listen_pending || preempted) && release_ptt(st);
}

static void update_end_guard(companion_ui_state_t *st, uint32_t now)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    if (!st->ended.generation) return;
    const bool live = st->ended.ai ?
        s->ai.state != XIAOTAI_UI_SESSION_IDLE && s->ai.generation == st->ended.generation :
        s->call.state != XIAOTAI_UI_CALL_IDLE && s->call.generation == st->ended.generation;
    if (live) st->ended.gone = false;
    else if (!st->ended.gone) {
        st->ended.gone = true;
        st->ended.gone_ms = now;
    } else if (now - st->ended.gone_ms >= XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        st->ended.generation = 0;
    }
}

/* Physical gestures and touch intents share the same session controls.
 * Touch call tickets are checked separately against the projected view. */
static bool dispatch_control(companion_ui_state_t *st, uint8_t action, uint32_t key)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    uint64_t generation = 0;
    switch (action) {
    case XIAOTAI_UI_AI_START:
        return start_ai(s);
    case XIAOTAI_UI_AI_INTERRUPT:
        if (!(s->actions & (UINT64_C(1) << action))) return false;
        generation = s->ai.generation;
        break;
    case XIAOTAI_UI_AI_STOP:
        generation = s->ai.generation;
        break;
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
        generation = s->call.generation;
        break;
#if COMP_HAS_ROOM
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
        break;
    case XIAOTAI_UI_ROOM_LEAVE:
        generation = s->room.generation;
        break;
    case XIAOTAI_UI_ROOM_TALK:
        generation = s->room.generation;
        if (st->ptt_generation || s->call.state != XIAOTAI_UI_CALL_IDLE || !companion_room_can_press(s)) return false;
        if (companion_post_action(action, generation, 0, 0, NULL) != XIAOTAI_OK) return false;
        st->ptt_generation = generation;
        return true;
#endif
    default:
        return false;
    }
    if (companion_post_action(action, generation, 0, 0, NULL) != XIAOTAI_OK) return false;
    if (action == XIAOTAI_UI_AI_STOP || action == XIAOTAI_UI_REJECT || action == XIAOTAI_UI_HANGUP) {
        st->ended.generation = generation;
        st->ended.ai = action == XIAOTAI_UI_AI_STOP;
        st->ended.key = key;
        st->ended.touch = st->touch_origin;
        st->touch_origin.pressed = false;
        st->ended.gone = false;
    }
    return true;
}

#if COMP_HAS_ROOM
static void room_submit(companion_ui_state_t *st)
{
    if (st->active_page != XIAOTAI_COMPANION_PAGE_ROOM_INVITE) return;
    const bool create = st->room_input == ROOM_NEW_SECRET;
    if (!create && (!companion_room_length_ok(ROOM_NUMBER, strlen(st->invite_code)) ||
                    strspn(st->invite_code, "0123456789") != XIAOTAI_UI_ROOM_CODE_DIGITS)) {
        xiaotai_view_toast("请输入6位数字房号", 2000);
        return;
    }
    if (st->room_input == ROOM_NUMBER) {
        st->room_input = ROOM_SECRET;
        return;
    }
    const size_t length = strlen(st->invite_password);
    if (!companion_room_length_ok(st->room_input, length) ||
        strspn(st->invite_password, "0123456789") != length) {
        xiaotai_view_toast(create ? "请设置4位数字密码" : "密码应为4位数字或留空", 2000);
        return;
    }
    xiaotai_ui_room_invite_t invite = {0};
    if (!create) companion_copy(invite.code, sizeof invite.code, st->invite_code);
    companion_copy(invite.password, sizeof invite.password, st->invite_password);
    const uint8_t action = create ? XIAOTAI_UI_ROOM_CREATE_PROTECTED : XIAOTAI_UI_ROOM_JOIN_INVITE;
    const xiaotai_err_t err = companion_post_action(action, 0, 0, 0, &invite);
    companion_wipe(&invite, sizeof invite);
    if (err) xiaotai_view_toast("房间请求未受理", 2000);
    else {
        clear_invite_buffers(st);
        st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    }
}

static void room_key(companion_ui_state_t *st, int32_t value)
{
    if (st->active_page != XIAOTAI_COMPANION_PAGE_ROOM_INVITE || value < 1 ||
        value / 16 != (int)st->room_input) return;
    const int key = value % 16;
    const bool number = st->room_input == ROOM_NUMBER;
    char *digits = number ? st->invite_code : st->invite_password;
    const size_t length = strlen(digits);
    const char digit = companion_room_digit(key);
    if (key == ROOM_KEY_SUBMIT) room_submit(st);
    else if (key == ROOM_KEY_DELETE && length) digits[length - 1] = 0;
    else if (digit && length < (number ? XIAOTAI_UI_ROOM_CODE_DIGITS : XIAOTAI_UI_ROOM_PASSWORD_DIGITS)) {
        digits[length] = digit;
        digits[length + 1] = 0;
    }
}

static bool handle_room_intent(companion_ui_state_t *st, const char *n, const xiaotai_args_t *a)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    if (!strcmp(n, COMP_INTENT_ROOM_JOIN_ASSIGNED)) {
        /* A new assignment can arrive between painting and owner delivery. */
        xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(fresh)};
        if (a->value > 0 && (uint32_t)a->value == st->room_ticket &&
            st->active_page == XIAOTAI_COMPANION_PAGE_ROOM_MENU && !st->overlay_id[0] &&
            !xiaotai_ui_snapshot(&fresh) && same_room(st, &fresh) && companion_room_can_connect(&fresh))
            (void)dispatch_control(st, XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
        return true;
    }
    if (!strcmp(n, COMP_INTENT_ROOM_PTT)) {
        if (a->value && ((uint32_t)a->value != st->room_ticket || !same_room(st, &st->snap))) return true;
        if (!strcmp(a->text, XIAOTAI_ARG_PRESS)) (void)dispatch_control(st, XIAOTAI_UI_ROOM_TALK, 0);
        if (!strcmp(a->text, XIAOTAI_ARG_RELEASE)) (void)release_ptt(st);
        return true;
    }
    if (strcmp(n, COMP_INTENT_ROOM_CREATE_OPEN) == 0) {
        (void)companion_post_action(XIAOTAI_UI_ROOM_CREATE_OPEN, 0U, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_ROOM_CREATE_PROT) == 0) {
        clear_invite_buffers(st);
        st->room_input = ROOM_NEW_SECRET;
        st->user_page = XIAOTAI_COMPANION_PAGE_ROOM_INVITE;
    } else if (strcmp(n, COMP_INTENT_ROOM_INVITE_CODE) == 0 && st->room_input == ROOM_NUMBER) {
        companion_copy(st->invite_code, sizeof st->invite_code, a->text);
    } else if (strcmp(n, COMP_INTENT_ROOM_INVITE_PASS) == 0 && st->room_input != ROOM_NUMBER) {
        companion_copy(st->invite_password, sizeof st->invite_password, a->text);
    } else if (strcmp(n, COMP_INTENT_ROOM_INVITE_SUBMIT) == 0) {
        room_submit(st);
    } else if (!strcmp(n, COMP_INTENT_ROOM_KEY)) {
        room_key(st, a->value);
    } else if (!strcmp(n, COMP_INTENT_ROOM_PREV)) {
        if (st->room_page_offset >= COMPANION_ROOM_PAGE_SIZE) st->room_page_offset -= COMPANION_ROOM_PAGE_SIZE;
    } else if (strcmp(n, COMP_INTENT_ROOM_PAGE_NEXT) == 0) {
        if (st->room_page_offset + COMPANION_ROOM_PAGE_SIZE < st->member_cache_count)
            st->room_page_offset += COMPANION_ROOM_PAGE_SIZE;
    } else if (strcmp(n, COMP_INTENT_ROOM_DISCONNECT) == 0) {
        if (!a->value || ((uint32_t)a->value == st->room_ticket && same_room(st, snap)))
            (void)companion_post_action(XIAOTAI_UI_ROOM_DISCONNECT, snap->room.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_ROOM_LEAVE_ASK) == 0) {
        if (a->value > 0 && (uint32_t)a->value == st->room_ticket && same_room(st, snap) &&
            can_leave_room(snap)) st->overlay = COMP_OVERLAY_ROOM_LEAVE;
    } else if (strcmp(n, COMP_INTENT_ROOM_LEAVE_CONFIRM) == 0) {
        if (st->overlay == COMP_OVERLAY_ROOM_LEAVE && a->value > 0 &&
            (uint32_t)a->value == st->room_ticket && same_room(st, snap)) {
            st->overlay = COMP_OVERLAY_NONE;
            companion_dismiss_overlay(st);
            xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(fresh)};
            if (!xiaotai_ui_snapshot(&fresh) && same_room(st, &fresh) && can_leave_room(&fresh))
                (void)dispatch_control(st, XIAOTAI_UI_ROOM_LEAVE, 0);
        }
    } else {
        return false;
    }
    return true;
}
#endif

static bool handle_touch_control(companion_ui_state_t *st, const char *intent, const xiaotai_args_t *args)
{
    static const struct {
        const char *intent;
        uint8_t action;
        bool call_ticket;
    } routes[] = {
        {COMP_INTENT_AI_START, XIAOTAI_UI_AI_START, false},
        {COMP_INTENT_AI_INTERRUPT, XIAOTAI_UI_AI_INTERRUPT, false},
        {COMP_INTENT_AI_STOP, XIAOTAI_UI_AI_STOP, false},
        {COMP_INTENT_CALL_ANSWER, XIAOTAI_UI_ANSWER, true},
        {COMP_INTENT_CALL_REJECT, XIAOTAI_UI_REJECT, true},
        {COMP_INTENT_CALL_HANGUP, XIAOTAI_UI_HANGUP, true},
        {COMP_INTENT_CALL_MIC_TOGGLE, XIAOTAI_UI_CALL_MIC_TOGGLE, true},
        {COMP_INTENT_CALL_CAM_TOGGLE, XIAOTAI_UI_CALL_CAMERA_TOGGLE, true},
        {COMP_INTENT_CALL_ROTATE, XIAOTAI_UI_CALL_VIDEO_ROTATE, true},
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; ++i) {
        if (strcmp(intent, routes[i].intent)) continue;
        /* Key polling can replace snap without projecting a new call view. */
        if (routes[i].call_ticket && (args->value <= 0 || (uint32_t)args->value != st->call_ticket ||
            !st->projected_call_gen || st->projected_call_gen != st->snap.call.generation)) return true;
        if (routes[i].action == XIAOTAI_UI_ANSWER || routes[i].action == XIAOTAI_UI_REJECT) {
            /* Withdrawal can precede both the next poll and the next paint. */
            xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(fresh)};
            if (xiaotai_ui_snapshot(&fresh) || fresh.call.state != XIAOTAI_UI_CALL_RINGING ||
                fresh.call.generation != st->projected_call_gen) return true;
        }
        if (routes[i].action == XIAOTAI_UI_CALL_CAMERA_TOGGLE && !companion_camera_control(&st->snap)) return true;
        /* Injected taps can reach us without a physical pointer sample. */
        if (routes[i].action == XIAOTAI_UI_AI_START && !st->touch_origin.pressed) {
            const uint32_t now = (uint32_t)(xiaotai_time_us() / 1000);
            if (companion_guard_touch(st, now)) {
                st->ended.gone_ms = now;
                return true;
            }
        }
        (void)dispatch_control(st, routes[i].action, 0);
        return true;
    }
    return false;
}

static void handle_system_intent(companion_ui_state_t *st, const char *intent, int32_t value)
{
    const bool reset = !strcmp(intent, COMP_INTENT_SYS_RESET_ASK) || !strcmp(intent, COMP_INTENT_SYS_RESET_GO);
    const companion_overlay_kind_t expected = reset ? COMP_OVERLAY_FACTORY_RESET : COMP_OVERLAY_REPROVISION;
    if (!strcmp(intent, COMP_INTENT_SYS_REPROVISION_ASK) || !strcmp(intent, COMP_INTENT_SYS_RESET_ASK)) {
        st->system_ticket = next_ticket(st->system_ticket, INT32_MAX);
        st->overlay = expected;
        return;
    }
    /* The provisioning error page also offers a direct retry. */
    if (strcmp(intent, COMP_INTENT_SYS_REPROVISION_GO) && strcmp(intent, COMP_INTENT_SYS_RESET_GO)) return;
    if (value <= 0 || (uint32_t)value != st->system_ticket ||
        (st->overlay != expected && (reset || strcmp(st->page_id, "setup.notice")))) return;
    st->overlay = COMP_OVERLAY_NONE;
    companion_dismiss_overlay(st);
    (void)companion_post_action(reset ? XIAOTAI_UI_FACTORY_RESET : XIAOTAI_UI_REPROVISION, 0U, 0U, 0U, NULL);
}

static void on_intent(const xiaotai_args_t *args, void *ctx)
{
    if (!ctx) return;
    companion_ui_state_t *st = &s_state;
    const char *n = (const char *)ctx;
    const xiaotai_args_t empty_args = {0};
    const xiaotai_args_t *a = args ? args : &empty_args;

    /* A new code or revocation can arrive between paint and dispatch. */
    const bool binding = !strncmp(n, "companion.bind.", sizeof "companion.bind." - 1);
    const bool system = !strncmp(n, "companion.sys.", sizeof "companion.sys." - 1);
    const bool detail = !strcmp(n, COMP_INTENT_DETAIL_AUDIO) || !strcmp(n, COMP_INTENT_DETAIL_VIDEO);
    if ((!st->has_snap || st->snap.binding.state != XIAOTAI_UI_BOUND || binding || system || detail) &&
        xiaotai_companion_ui_sync() != XIAOTAI_OK) return;
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    if (strcmp(n, COMP_INTENT_OVERLAY_DISMISS) == 0) {
        const bool contact = st->overlay == COMP_OVERLAY_CONTACT;
        st->overlay = COMP_OVERLAY_NONE;
        companion_dismiss_overlay(st);
        if (contact) (void)xiaotai_companion_ui_sync();
        return;
    }
    if (snap->bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND &&
        (snap->binding.state == XIAOTAI_UI_UNBOUND || !snap->binding.code[0])) return;
    if (snap->binding.state != XIAOTAI_UI_BOUND && !binding &&
        strcmp(n, COMP_INTENT_SYS_REPROVISION_ASK) && strcmp(n, COMP_INTENT_SYS_REPROVISION_GO)) return;
    if (system) {
        handle_system_intent(st, n, a->value);
        (void)xiaotai_companion_ui_sync();
        return;
    }
    if (!strcmp(n, COMP_INTENT_BIND_CONFIRM) || !strcmp(n, COMP_INTENT_BIND_CANCEL) ||
        !strcmp(n, COMP_INTENT_BIND_RETRY)) {
        if (a->value <= 0 || (uint32_t)a->value != st->bind_ticket) return;
    }
    bool handled = handle_navigation(st, n) || handle_touch_control(st, n, a);
#if COMP_HAS_ROOM
    if (!handled) handled = handle_room_intent(st, n, a);
#endif
    if (handled) {
        /* A refused release changed no snapshot. Let the next owner tick
         * retry it instead of resubmitting from the same intent. */
        if (st->listen_pending && !strcmp(n, COMP_INTENT_ROOM_PTT) &&
            !strcmp(a->text, XIAOTAI_ARG_RELEASE)) return;
        (void)xiaotai_companion_ui_sync();
        return;
    }
    if (st->active_page == XIAOTAI_COMPANION_PAGE_MENU && !strcmp(n, COMP_INTENT_UPGRADE)) {
        if (st->menu == MENU_ABOUT && a->value > 0 && (uint32_t)a->value == st->ota_ticket &&
            !companion_ota_submit(st->ota_generation, st->ota_action)) xiaotai_view_toast("请重新检查升级状态", 2000);
    } else if (st->active_page == XIAOTAI_COMPANION_PAGE_MENU && !strcmp(n, COMP_INTENT_PREVIEW)) {
        if (st->menu == MENU_FACES && a->value >= 1 && a->value <= COMPANION_FACE_COUNT) {
            st->face = (uint8_t)(a->value - 1);
            st->menu = MENU_PREVIEW;
        }
    } else if (st->active_page == XIAOTAI_COMPANION_PAGE_MENU && !strcmp(n, COMP_INTENT_APPLY)) {
        companion_ensure_settings_cache(st);
        if (st->menu == MENU_PREVIEW && a->value == st->face + 1 &&
            st->settings_rev == snap->settings_revision &&
            (st->settings_cache.supported_mask & (1U << XIAOTAI_UI_SETTING_HOME_EMOTION)) &&
            !companion_post_action(XIAOTAI_UI_SETTING_SET, 0, st->face, XIAOTAI_UI_SETTING_HOME_EMOTION, NULL)) {
            st->menu = MENU_ROOT;
            st->home = HOME_FACE;
            st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
        }
    } else if (strcmp(n, COMP_INTENT_CALL_WECHAT_GUIDE) == 0) {
        open_wechat_guide(st);
    } else if (strcmp(n, COMP_INTENT_CALL_QUICK) == 0) {
        if (st->active_page == XIAOTAI_COMPANION_PAGE_HOME && st->overlay == COMP_OVERLAY_NONE &&
            snap->call.state == XIAOTAI_UI_CALL_IDLE && a->value > 0 && (uint32_t)a->value == st->quick_ticket &&
            st->quick_book_gen == snap->contacts_generation && st->quick_revision == snap->wechat_contacts_revision)
            open_phone(st);
    } else if (detail) {
        dial_detail(st, a->value, !strcmp(n, COMP_INTENT_DETAIL_VIDEO));
    } else if (!strcmp(n, COMP_INTENT_CALL_WECHAT) || !strcmp(n, COMP_INTENT_CALL_DEVICE)) {
        if (st->active_page == XIAOTAI_COMPANION_PAGE_CONTACTS)
            open_detail(st, !strcmp(n, COMP_INTENT_CALL_WECHAT), dial_index(st, a->value));
    } else if (strcmp(n, COMP_INTENT_CALL_REDIAL) == 0) {
        const uint16_t ridx = dial_index(st, a->value);
        if (st->active_page == XIAOTAI_COMPANION_PAGE_RECENT_CALLS &&
            ridx < st->recent_cache_count && st->recent_cache[ridx].contact_index_valid &&
            st->recent_book_gen != 0U) {
            const xiaotai_ui_recent_call_t *rc = &st->recent_cache[ridx];
            companion_contact_t *row = &s_contacts_stage.rows[0];
            if (st->recent_book_gen != snap->contacts_generation ||
                !read_contact(snap, rc->is_wechat, rc->contact_index, row) || !dial_peer(st, row, rc->video))
                xiaotai_view_toast("暂不可呼叫", 2000U);
        }
    } else if (!strcmp(n, COMP_INTENT_CONTACTS_NEXT) || !strcmp(n, COMP_INTENT_CONTACTS_PREV)) {
        turn_contacts_page(st, !strcmp(n, COMP_INTENT_CONTACTS_NEXT), a->value);
    } else if (strcmp(n, COMP_INTENT_CONTACTS_REFRESH) == 0) {
        if (st->overlay != COMP_OVERLAY_CONTACT) invalidate_dial_inputs(st);
        (void)companion_post_action(XIAOTAI_UI_CONTACTS_REFRESH, 0U, 0U, 0U, NULL);
        xiaotai_view_toast("正在刷新联系人…", 0U);
#if COMP_HAS_LIVE_VIEW
    } else if (strcmp(n, COMP_INTENT_VIEW_TB_STOP) == 0) {
        (void)companion_post_action(XIAOTAI_UI_VIEW_TALKBACK_STOP, snap->view.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_VIEW_CLOSE) == 0) {
        (void)companion_post_action(XIAOTAI_UI_VIEW_CLOSE, snap->view.generation, 0U, 0U, NULL);
#endif
    } else if (strcmp(n, COMP_INTENT_BIND_REPLAY) == 0) {
        (void)companion_post_action(XIAOTAI_UI_BIND_REPLAY_CODE, snap->binding.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_BIND_CONFIRM) == 0) {
        (void)companion_post_action(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_BIND_RETRY) == 0) {
        (void)companion_post_action(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_BIND_CANCEL) == 0) {
        st->bind_show_qr = false;
        (void)companion_post_action(XIAOTAI_UI_BIND_CANCEL, snap->binding.generation, 0U, 0U, NULL);
    } else if (strcmp(n, COMP_INTENT_BIND_QR_TOGGLE) == 0) {
        if ((!a->value || (uint32_t)a->value == st->bind_ticket) &&
            snap->binding.state == XIAOTAI_UI_BIND_WAITING && snap->binding.code[0])
            st->bind_show_qr = !st->bind_show_qr;
    } else if (strcmp(n, COMP_INTENT_SETTING_VOLUME) == 0) {
        const uint16_t v = (a->value < 0) ? 0U : (a->value > 100 ? 100U : (uint16_t)a->value);
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, v, (uint8_t)XIAOTAI_UI_SETTING_VOLUME, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_SPEAKER) == 0) {
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, a->value ? 1U : 0U,
                                    (uint8_t)XIAOTAI_UI_SETTING_SPEAKER_ENABLED, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_MIC) == 0) {
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, a->value ? 1U : 0U,
                                    (uint8_t)XIAOTAI_UI_SETTING_MIC_ENABLED, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_MIC_SENS) == 0) {
        const uint16_t v = (a->value < 1) ? 1U : (a->value > 5 ? 5U : (uint16_t)a->value);
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, v, (uint8_t)XIAOTAI_UI_SETTING_MIC_SENSITIVITY, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_VOICE_GUIDE) == 0) {
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, a->value ? 1U : 0U,
                                    (uint8_t)XIAOTAI_UI_SETTING_VOICE_GUIDE, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_VOICE_WAKE) == 0) {
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, a->value ? 1U : 0U,
                                    (uint8_t)XIAOTAI_UI_SETTING_VOICE_WAKE, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_BRIGHTNESS) == 0) {
        const uint16_t v = (a->value < 10) ? 10U : (a->value > 100 ? 100U : (uint16_t)a->value);
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, v, (uint8_t)XIAOTAI_UI_SETTING_BRIGHTNESS, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_AUTO_SLEEP) == 0) {
        const size_t idx = (a->value >= 0 && a->value < 5) ? (size_t)a->value : 0U;
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, k_auto_sleep_values[idx],
                                    (uint8_t)XIAOTAI_UI_SETTING_AUTO_SLEEP_S, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_ACK_TONE) == 0) {
        const uint16_t v = (a->value >= 0 && a->value <= 2) ? (uint16_t)a->value : 0U;
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, v, (uint8_t)XIAOTAI_UI_SETTING_ACK_TONE, NULL);
    } else if (strcmp(n, COMP_INTENT_SETTING_AI_VISION) == 0) {
        (void)companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, a->value ? 1U : 0U,
                                    (uint8_t)XIAOTAI_UI_SETTING_AI_VISION, NULL);
    }

    (void)xiaotai_companion_ui_sync();
}

static void on_ui_state_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    (void)xiaotai_companion_ui_sync();
}

static const char *const k_intents[] = {
    COMP_INTENT_CLOCK, COMP_INTENT_ABOUT, COMP_INTENT_UPGRADE, COMP_INTENT_FACES, COMP_INTENT_PREVIEW, COMP_INTENT_APPLY,
    COMP_INTENT_AI_START, COMP_INTENT_AI_INTERRUPT, COMP_INTENT_AI_STOP,
    COMP_INTENT_NAV_HOME, COMP_INTENT_NAV_MENU, COMP_INTENT_NAV_CONTACTS,
    COMP_INTENT_NAV_RECENT,
#if COMP_HAS_ROOM
    COMP_INTENT_NAV_ROOM_MENU, COMP_INTENT_NAV_ROOM_INVITE,
#endif
    COMP_INTENT_NAV_SETTINGS, COMP_INTENT_NAV_NETWORK, COMP_INTENT_NAV_DIAG,
    COMP_INTENT_NAV_BACK,
    COMP_INTENT_CALL_DEVICE, COMP_INTENT_CALL_REDIAL,
#if COMP_HAS_WECHAT
    COMP_INTENT_CALL_WECHAT, COMP_INTENT_CALL_WECHAT_GUIDE,
#endif
    COMP_INTENT_CALL_ANSWER, COMP_INTENT_CALL_REJECT, COMP_INTENT_CALL_HANGUP,
    COMP_INTENT_CALL_MIC_TOGGLE, COMP_INTENT_CALL_CAM_TOGGLE, COMP_INTENT_CALL_ROTATE,
    COMP_INTENT_CONTACTS_REFRESH, COMP_INTENT_CONTACTS_PREV, COMP_INTENT_CONTACTS_NEXT,
#if COMP_HAS_ROOM
    COMP_INTENT_ROOM_CREATE_OPEN, COMP_INTENT_ROOM_CREATE_PROT, COMP_INTENT_ROOM_JOIN_ASSIGNED,
    COMP_INTENT_ROOM_INVITE_CODE, COMP_INTENT_ROOM_INVITE_PASS, COMP_INTENT_ROOM_INVITE_SUBMIT,
    COMP_INTENT_ROOM_KEY, COMP_INTENT_ROOM_PREV, COMP_INTENT_ROOM_PTT, COMP_INTENT_ROOM_PAGE_NEXT, COMP_INTENT_ROOM_DISCONNECT,
    COMP_INTENT_ROOM_LEAVE_ASK, COMP_INTENT_ROOM_LEAVE_CONFIRM,
#endif
    COMP_INTENT_DETAIL_AUDIO, COMP_INTENT_DETAIL_VIDEO,
    COMP_INTENT_CALL_QUICK,
#if COMP_HAS_LIVE_VIEW
    COMP_INTENT_VIEW_TB_STOP, COMP_INTENT_VIEW_CLOSE,
#endif
    COMP_INTENT_BIND_REPLAY, COMP_INTENT_BIND_CONFIRM, COMP_INTENT_BIND_RETRY,
    COMP_INTENT_BIND_CANCEL, COMP_INTENT_BIND_QR_TOGGLE,
    COMP_INTENT_SETTING_VOLUME, COMP_INTENT_SETTING_SPEAKER, COMP_INTENT_SETTING_MIC,
    COMP_INTENT_SETTING_MIC_SENS, COMP_INTENT_SETTING_VOICE_GUIDE, COMP_INTENT_SETTING_VOICE_WAKE,
    COMP_INTENT_SETTING_BRIGHTNESS, COMP_INTENT_SETTING_AUTO_SLEEP, COMP_INTENT_SETTING_ACK_TONE,
    COMP_INTENT_SETTING_AI_VISION,
    COMP_INTENT_SYS_REPROVISION_ASK, COMP_INTENT_SYS_REPROVISION_GO,
    COMP_INTENT_SYS_RESET_ASK, COMP_INTENT_SYS_RESET_GO,
    COMP_INTENT_OVERLAY_DISMISS,
};

static const uint32_t k_default_declared_keys =
    XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
    XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |
    XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL;

static xiaotai_err_t companion_app_init(void)
{
    companion_ui_state_t *st = &s_state;
    if (!st->configured) {
        st->cfg = (xiaotai_companion_ui_config_t){
            .display = 0U,
            .full_ui_capable = true,
            .has_touch = true,
            .declared_keys = k_default_declared_keys,
        };
        companion_copy(st->bind_url, sizeof st->bind_url, COMPANION_BIND_URL_DEFAULT);
        companion_copy(st->wechat_qr, sizeof st->wechat_qr, COMPANION_WECHAT_QR_DEFAULT);
        st->configured = true;
    }
    st->using_status_panel = false;
    st->user_page = XIAOTAI_COMPANION_PAGE_HOME;
    st->overlay = COMP_OVERLAY_NONE;
    xiaotai_key_gesture_init(&st->key_state, st->cfg.declared_keys);

    for (size_t i = 0U; i < sizeof(k_intents) / sizeof(k_intents[0]); ++i) {
        const xiaotai_err_t err = xiaotai_intent_handle(k_intents[i], on_intent, (void *)k_intents[i]);
        if (err != XIAOTAI_OK) return err;
    }
    xiaotai_err_t serr = companion_register_wechat_code(st);
    if (serr != XIAOTAI_OK) return serr;
    serr = xiaotai_event_subscribe(XIAOTAI_EVENT_ACTIVITY, on_ui_state_event, NULL);
    if (serr == XIAOTAI_OK) {
        serr = xiaotai_event_subscribe(XIAOTAI_EVENT_STARTED, on_ui_state_event, NULL);
    }
    if (serr != XIAOTAI_OK) return serr;

    st->started = true;
    publish_info(st);
    return XIAOTAI_OK;
}

static void companion_app_foreground(bool foreground)
{
    companion_live_foreground(foreground);
    if (foreground) {
        (void)xiaotai_companion_ui_sync();
    } else {
        if (wechat_guide(&s_state)) s_state.overlay = COMP_OVERLAY_NONE;
        if (s_state.ptt_generation) (void)release_ptt(&s_state);
        xiaotai_key_gesture_cancel_room_hold(&s_state.key_state);
        clear_invite_buffers(&s_state);
    }
}

/* ------------------------------------------- Key gesture mapping (3.0) */

static xiaotai_key_ctx_t key_ctx_from_snapshot(const xiaotai_ui_snapshot_t *snap)
{
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) return XIAOTAI_KEY_CTX_PROVISIONING;
    if (snap->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) return XIAOTAI_KEY_CTX_BIND_CONFIRM;
    if (snap->call.state == XIAOTAI_UI_CALL_RINGING) return XIAOTAI_KEY_CTX_RINGING;
    if (snap->call.state != XIAOTAI_UI_CALL_IDLE) return XIAOTAI_KEY_CTX_IN_CALL;
    if (COMP_HAS_ROOM && snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) return XIAOTAI_KEY_CTX_ROOM_ACTIVE;
    if (COMP_HAS_ROOM && snap->room.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_KEY_CTX_ROOM_CONNECTING;
    if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_KEY_CTX_AI;
    return XIAOTAI_KEY_CTX_IDLE;
}

typedef struct {
    uint8_t ctx, keys, gesture, action;
} key_route_t;

enum {
    MAIN_KEY = 1U << XIAOTAI_KEY_ID_MAIN,
    CALL_KEYS = MAIN_KEY | (1U << XIAOTAI_KEY_ID_CALL),
    PTT_KEY = 1U << XIAOTAI_KEY_ID_PTT,
};

static const key_route_t key_routes[] = {
    {XIAOTAI_KEY_CTX_IDLE, MAIN_KEY, XIAOTAI_KEY_GESTURE_SHORT, XIAOTAI_UI_AI_START},
    {XIAOTAI_KEY_CTX_AI, MAIN_KEY, XIAOTAI_KEY_GESTURE_SHORT, XIAOTAI_UI_AI_INTERRUPT},
    {XIAOTAI_KEY_CTX_AI, MAIN_KEY, XIAOTAI_KEY_GESTURE_DOUBLE, XIAOTAI_UI_AI_STOP},
    {XIAOTAI_KEY_CTX_AI, MAIN_KEY, XIAOTAI_KEY_GESTURE_LONG_700, XIAOTAI_UI_AI_STOP},
    {XIAOTAI_KEY_CTX_RINGING, CALL_KEYS, XIAOTAI_KEY_GESTURE_SHORT, XIAOTAI_UI_ANSWER},
    {XIAOTAI_KEY_CTX_RINGING, CALL_KEYS, XIAOTAI_KEY_GESTURE_DOUBLE, XIAOTAI_UI_REJECT},
    {XIAOTAI_KEY_CTX_RINGING, CALL_KEYS, XIAOTAI_KEY_GESTURE_LONG_700, XIAOTAI_UI_REJECT},
    {XIAOTAI_KEY_CTX_IN_CALL, CALL_KEYS, XIAOTAI_KEY_GESTURE_SHORT, XIAOTAI_UI_HANGUP},
#if COMP_HAS_ROOM
    {XIAOTAI_KEY_CTX_IDLE, MAIN_KEY, XIAOTAI_KEY_GESTURE_DOUBLE, XIAOTAI_UI_ROOM_JOIN_ASSIGNED},
    {XIAOTAI_KEY_CTX_IDLE, PTT_KEY, XIAOTAI_KEY_GESTURE_SHORT, XIAOTAI_UI_ROOM_JOIN_ASSIGNED},
    {XIAOTAI_KEY_CTX_ROOM_ACTIVE, MAIN_KEY, XIAOTAI_KEY_GESTURE_DOUBLE, XIAOTAI_UI_ROOM_LEAVE},
    {XIAOTAI_KEY_CTX_ROOM_CONNECTING, MAIN_KEY, XIAOTAI_KEY_GESTURE_DOUBLE, XIAOTAI_UI_ROOM_LEAVE},
    {XIAOTAI_KEY_CTX_ROOM_ACTIVE, MAIN_KEY | PTT_KEY, XIAOTAI_KEY_GESTURE_HOLD_START, XIAOTAI_UI_ROOM_TALK},
#endif
};

static bool dispatch_key_event(companion_ui_state_t *st, const xiaotai_key_gesture_event_t *ev)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;

    if (ev->kind == XIAOTAI_KEY_GESTURE_HOLD_END) return release_ptt(st);
    if (ev->kind == XIAOTAI_KEY_GESTURE_REPROVISION) {
        return companion_post_action(XIAOTAI_UI_REPROVISION, 0U, 0U, 0U, NULL) == XIAOTAI_OK;
    }
    if (ev->kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET) {
        return companion_post_action(XIAOTAI_UI_FACTORY_RESET, 0U, 0U, 0U, NULL) == XIAOTAI_OK;
    }

    switch (ev->key) {
    case XIAOTAI_KEY_ID_VOL_UP:
    case XIAOTAI_KEY_ID_VOL_DOWN:
        if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
            int vol = (int)snap->volume_percent + (ev->key == XIAOTAI_KEY_ID_VOL_UP ? 10 : -10);
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            return companion_post_action(XIAOTAI_UI_SETTING_SET, 0U, (uint16_t)vol,
                                         (uint8_t)XIAOTAI_UI_SETTING_VOLUME, NULL) == XIAOTAI_OK;
        }
        return false;

    case XIAOTAI_KEY_ID_PTT:
    case XIAOTAI_KEY_ID_CALL:
    case XIAOTAI_KEY_ID_MAIN:
        break;
    default:
        return false;
    }

    const bool main = ev->key == XIAOTAI_KEY_ID_MAIN;
    const bool short_press = ev->kind == XIAOTAI_KEY_GESTURE_SHORT;
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) return false;
    if (snap->binding.state != XIAOTAI_UI_BOUND) {
        if (!main || !short_press) return false;
        if (snap->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM)
            return companion_post_action(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U, NULL) == XIAOTAI_OK;
        if (snap->bind_reason != XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND &&
            (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)))
            return companion_post_action(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U, NULL) == XIAOTAI_OK;
        return false;
    }
    const xiaotai_key_ctx_t ctx = key_ctx_from_snapshot(snap);
    if (COMP_HAS_LIVE_VIEW && ctx == XIAOTAI_KEY_CTX_IDLE && snap->view.state != XIAOTAI_UI_SESSION_IDLE) {
        return main && short_press &&
               companion_post_action(snap->view_talkback ? XIAOTAI_UI_VIEW_TALKBACK_STOP : XIAOTAI_UI_VIEW_CLOSE,
                                     snap->view.generation, 0U, 0U, NULL) == XIAOTAI_OK;
    }
    /* The physical shortcut dials the first WeChat peer. The home phone
     * button instead opens the appropriate contact picker (#759). */
    if (COMP_HAS_WECHAT && ctx == XIAOTAI_KEY_CTX_IDLE && ev->key == XIAOTAI_KEY_ID_CALL && short_press) {
        const bool handled = quick_call(st);
        if (wechat_guide(st)) project_current_state(st);
        return handled;
    }
    for (size_t i = 0; i < sizeof key_routes / sizeof key_routes[0]; ++i) {
        const key_route_t *route = &key_routes[i];
        if (ctx == route->ctx && (route->keys & (1U << ev->key)) && ev->kind == route->gesture)
            return dispatch_control(st, route->action, main ? XIAOTAI_LIVE_KEY_PRESSED : XIAOTAI_LIVE_KEY_CALL_PRESSED);
    }
    return false;
}

/* ----------------------------------------------------------- Public API */

bool xiaotai_companion_ui_should_use_status_panel(const xiaotai_companion_ui_config_t *config)
{
    if (!config) return false;
    return !config->full_ui_capable;
}

static void configure(const xiaotai_companion_ui_config_t *config)
{
    companion_ui_state_t *st = &s_state;
    if (!config) {
        st->cfg = (xiaotai_companion_ui_config_t){
            .display = 0U,
            .full_ui_capable = true,
            .has_touch = true,
            .declared_keys = k_default_declared_keys,
        };
        companion_copy(st->bind_url, sizeof st->bind_url, COMPANION_BIND_URL_DEFAULT);
        companion_copy(st->wechat_qr, sizeof st->wechat_qr, COMPANION_WECHAT_QR_DEFAULT);
    } else {
        st->cfg = *config;
        companion_copy(st->bind_url, sizeof st->bind_url,
                       (config->bind_url && config->bind_url[0]) ? config->bind_url : COMPANION_BIND_URL_DEFAULT);
        companion_copy(st->wechat_qr, sizeof st->wechat_qr,
                       (config->wechat_qr && config->wechat_qr[0]) ? config->wechat_qr : COMPANION_WECHAT_QR_DEFAULT);
    }
    st->using_status_panel = xiaotai_companion_ui_should_use_status_panel(&st->cfg);
    st->configured = true;
    publish_info(st);
}

xiaotai_err_t xiaotai_companion_ui_configure(const xiaotai_companion_ui_config_t *config)
{
    if (s_state.started || companion_live_installed()) return XIAOTAI_ERR_INVALID_STATE;
    configure(config);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_companion_ui_install(const xiaotai_live_display_t *display,
                                          const xiaotai_live_video_source_t *video)
{
    return companion_ui_install(display, video, NULL, NULL);
}

xiaotai_err_t companion_ui_install(const xiaotai_live_display_t *display,
                                   const xiaotai_live_video_source_t *video,
                                   const xiaotai_ui_surface_accel_t *accel, void *accel_ctx)
{
    if (xiaotai_framework_active() || s_state.started || companion_live_installed())
        return XIAOTAI_ERR_INVALID_STATE;
    if (s_state.using_status_panel || s_state.cfg.display) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool touch = !s_state.configured || s_state.cfg.has_touch;
    const xiaotai_err_t err = companion_live_install(display, video, touch, accel, accel_ctx);
    if (err) return err;
    if (!s_state.configured) configure(NULL);
    if (display->declared_keys) s_state.cfg.declared_keys = display->declared_keys;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_companion_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    companion_ui_state_t *st = &s_state;
    if (st->configured && xiaotai_companion_ui_should_use_status_panel(&st->cfg)) {
        /* Preserve full app/status_panel fallback when full_ui_capable is false. */
        st->using_status_panel = true;
        publish_info(st);
        return xiaotai_live_ui_app(out);
    }
    st->using_status_panel = false;
    *out = (xiaotai_application_t){
        .name = "companion_ui",
        .init = companion_app_init,
        .start = companion_live_start,
        .foreground = companion_app_foreground,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_companion_ui_sync(void)
{
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    companion_ui_state_t *st = &s_state;
    if (!st->started) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_ui_snapshot_t snap = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = (uint16_t)sizeof(snap),
    };
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;

    companion_live_sync(&snap);
    (void)accept_snapshot(st, &snap);
    (void)update_ptt(st);
    update_end_guard(st, (uint32_t)(xiaotai_time_us() / 1000));
    project_current_state(st);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_companion_ui_navigate(xiaotai_companion_ui_page_t page)
{
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    if (!COMP_HAS_ROOM && (page == XIAOTAI_COMPANION_PAGE_ROOM_MENU ||
                           page == XIAOTAI_COMPANION_PAGE_ROOM_INVITE)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (page > XIAOTAI_COMPANION_PAGE_DIAG) return XIAOTAI_ERR_INVALID_ARG;
    companion_ui_state_t *st = &s_state;
    if (!st->started) return XIAOTAI_ERR_INVALID_STATE;
    if (st->user_page == XIAOTAI_COMPANION_PAGE_ROOM_INVITE && page != XIAOTAI_COMPANION_PAGE_ROOM_INVITE) {
        clear_invite_buffers(st);
    }
    st->overlay = COMP_OVERLAY_NONE;
    if (page == XIAOTAI_COMPANION_PAGE_HOME) st->home = HOME_FACE;
    if (page == XIAOTAI_COMPANION_PAGE_MENU) st->menu = MENU_ROOT;
    st->user_page = page;
    if (COMP_HAS_ROOM && page == XIAOTAI_COMPANION_PAGE_ROOM_MENU) {
        (void)companion_post_action(XIAOTAI_UI_ROOM_SYNC, 0U, 0U, 0U, NULL);
    }
    return xiaotai_companion_ui_sync();
}

xiaotai_err_t xiaotai_companion_ui_poll_keys(uint32_t raw_keys, uint32_t now_ms, size_t *out_actions)
{
    if (out_actions) *out_actions = 0U;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    companion_ui_state_t *st = &s_state;
    if (!st->started) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_ui_snapshot_t snap = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = (uint16_t)sizeof(snap),
    };
    const xiaotai_err_t serr = xiaotai_ui_snapshot(&snap);
    if (serr == XIAOTAI_ERR_BUSY) {
        const uint32_t filtered = xiaotai_key_gesture_filter_keys(st->cfg.declared_keys, raw_keys);
        if (xiaotai_key_gesture_consume_busy(&st->key_state, filtered, now_ms) || st->listen_pending) {
            (void)release_ptt(st);
        }
        return XIAOTAI_ERR_BUSY;
    }
    if (serr != XIAOTAI_OK) return serr;

    if (accept_snapshot(st, &snap)) {
        companion_live_sync(&snap);
        project_current_state(st);
    }

    const xiaotai_key_ctx_t ctx = key_ctx_from_snapshot(&snap);
    size_t dispatched = update_ptt(st);
    update_end_guard(st, now_ms);
    /* Reject the down edge before the classifier starts a delayed single click. */
    if (st->ended.generation && ctx == XIAOTAI_KEY_CTX_IDLE &&
        snap.view.state == XIAOTAI_UI_SESSION_IDLE && (raw_keys & st->ended.key)) {
        raw_keys &= ~st->ended.key;
        st->ended.gone_ms = now_ms;
    }
    xiaotai_key_gesture_event_t events[XIAOTAI_KEY_EVENTS_MAX];
    const size_t n = xiaotai_key_gesture_step(&st->key_state, raw_keys, now_ms, ctx,
                                              events, XIAOTAI_KEY_EVENTS_MAX);
    for (size_t i = 0U; i < n; ++i) {
        if (dispatch_key_event(st, &events[i])) ++dispatched;
    }
    if (out_actions) *out_actions = dispatched;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_companion_ui_inspect(xiaotai_companion_ui_info_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    ensure_info_lock();
    if (!atomic_load(&s_info_lock_ready)) {
        memset(out, 0, sizeof(*out));
        return XIAOTAI_OK;
    }
    (void)xiaotai_mutex_lock(&s_info_lock, XIAOTAI_WAIT_FOREVER);
    *out = s_info_snapshot;
    xiaotai_mutex_unlock(&s_info_lock);
    return XIAOTAI_OK;
}

void xiaotai_companion_ui_reset(void)
{
    clear_invite_buffers(&s_state);
    companion_wipe(&s_state, sizeof s_state);
    ensure_info_lock();
    if (atomic_load(&s_info_lock_ready)) {
        (void)xiaotai_mutex_lock(&s_info_lock, XIAOTAI_WAIT_FOREVER);
        memset(&s_info_snapshot, 0, sizeof s_info_snapshot);
        xiaotai_mutex_unlock(&s_info_lock);
    }
}
