// SPDX-License-Identifier: MIT
/* Owner-only contact paging, selection and dial tickets. */
#include "companion_ui_internal.h"
#include <string.h>

#if COMPANION_PHONE
/* Owner-only static staging buffers to avoid torn caches on mid-fetch BUSY/INVALID_STATE
 * and avoid large stack frames under strict embedded stack budgets. */
static companion_contacts_t s_contacts_stage;
static xiaotai_ui_recent_call_t s_recent_stage[COMPANION_MAX_RECENT];

static void invalidate_dial_inputs(companion_ui_state_t *st)
{
    st->dial_serial = st->dial_serial < COMP_DIAL_SERIAL_MAX ? st->dial_serial + 1U : UINT32_MAX;
}

static bool read_contact(const xiaotai_ui_snapshot_t *snap, bool wechat, uint16_t index,
                         companion_contact_t *row)
{
    if (!snap->contacts_generation) return false;
    row->index = index;
    row->wechat = wechat;
    if (wechat) {
#if XIAOTAI_FEATURE_WECHAT
        xiaotai_ui_wechat_contact_t item = {0};
        if (!snap->wechat_contacts_revision || index >= snap->wechat_count ||
            xiaotai_ui_wechat_contact(snap->wechat_contacts_revision, index, &item)) return false;
        companion_copy(row->name, sizeof row->name, item.name);
        row->dir = item.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX];
        row->presence = COMP_PRESENCE_UNKNOWN;
#else
        return false;
#endif
    } else {
#if COMPANION_DEVICE_CALL
        xiaotai_ui_contact_t item = {0};
        if (index >= snap->device_count || xiaotai_ui_contact(snap->contacts_generation, index, &item)) return false;
        companion_copy(row->name, sizeof row->name, item.name);
        row->dir = item.video_dir;
        row->presence = companion_device_presence(&item);
#else
        return false;
#endif
    }
    return true;
}

bool companion_current_contacts(const companion_ui_state_t *st)
{
    return st->contacts.generation == st->snap.contacts_generation &&
           st->contacts.revision == st->snap.wechat_contacts_revision;
}

bool companion_ensure_contacts_cache(companion_ui_state_t *st, uint32_t position)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const uint32_t wx = snap->wechat_count;
    const uint32_t total = wx + snap->device_count;
    if (position >= total) position = total ? total - 1U : 0U;
    const uint32_t offset = position / COMPANION_CONTACT_PAGE_SIZE * COMPANION_CONTACT_PAGE_SIZE;
    if (companion_current_contacts(st) && st->contacts.offset == offset && st->contacts.total == total) return true;

    /* Publish a complete page or keep the previous one, including its tickets. */
    companion_contacts_t *next = &s_contacts_stage;
    next->generation = snap->contacts_generation;
    next->revision = snap->wechat_contacts_revision;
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

void companion_reset_contacts(companion_ui_state_t *st)
{
    companion_clear_detail(st);
    invalidate_dial_inputs(st);
    companion_wipe(&st->contacts, sizeof st->contacts);
    companion_wipe(&s_contacts_stage, sizeof s_contacts_stage);
    companion_wipe(st->recent_cache, sizeof st->recent_cache);
    companion_wipe(s_recent_stage, sizeof s_recent_stage);
    st->recent_calls_rev = st->recent_book_gen = st->recent_cache_count = 0;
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
    const unsigned wechat = st->snap.wechat_count;
    const unsigned count = wechat + st->snap.device_count;
    if (!count) {
#if XIAOTAI_FEATURE_WECHAT
        companion_open_wechat_guide(st);
#else
        st->user_page = XIAOTAI_COMPANION_PAGE_CONTACTS;
#endif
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

/* Physical shortcuts use platform order, independent of the visible page.
 * Stop on a stale or busy read rather than selecting a different peer. */
bool companion_quick_call(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    companion_contact_t *row = &s_contacts_stage.rows[0];
#if XIAOTAI_FEATURE_WECHAT
    if (snap->wechat_count && (snap->actions & (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)))
        return read_contact(snap, true, 0, row) && dial_peer(st, row, false);
    if (!snap->wechat_count && !snap->device_count && snap->ai.state == XIAOTAI_UI_SESSION_IDLE) {
        companion_open_wechat_guide(st);
        return true;
    }
#endif
    if (!(snap->actions & (UINT64_C(1) << XIAOTAI_UI_DIAL))) return false;
    for (uint16_t i = 0; i < snap->device_count; ++i) {
        if (!read_contact(snap, false, i, row)) return false;
        if (row->presence != COMP_PRESENCE_OFFLINE) return dial_peer(st, row, false);
    }
    return false;
}

bool companion_detail_intent(const char *intent)
{
#if XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_WECHAT
    if (!strcmp(intent, COMP_INTENT_DETAIL_AUDIO)) return true;
#endif
#if XIAOTAI_FEATURE_VIDEO_CALL
    if (!strcmp(intent, COMP_INTENT_DETAIL_VIDEO)) return true;
#endif
    (void)intent;
    return false;
}

bool companion_contact_intent(companion_ui_state_t *st, const char *n, const xiaotai_args_t *a)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    if (strcmp(n, COMP_INTENT_CALL_QUICK) == 0) {
        if (st->active_page == XIAOTAI_COMPANION_PAGE_HOME && st->overlay == COMP_OVERLAY_NONE &&
            snap->call.state == XIAOTAI_UI_CALL_IDLE && a->value > 0 && (uint32_t)a->value == st->quick_ticket &&
            st->quick_book_gen == snap->contacts_generation && st->quick_revision == snap->wechat_contacts_revision)
            open_phone(st);
    } else if (companion_detail_intent(n)) {
        dial_detail(st, a->value, XIAOTAI_FEATURE_VIDEO_CALL && !strcmp(n, COMP_INTENT_DETAIL_VIDEO));
    } else if ((XIAOTAI_FEATURE_WECHAT && !strcmp(n, COMP_INTENT_CALL_WECHAT)) ||
               (COMPANION_DEVICE_CALL && !strcmp(n, COMP_INTENT_CALL_DEVICE))) {
        if (st->active_page == XIAOTAI_COMPANION_PAGE_CONTACTS)
            open_detail(st, XIAOTAI_FEATURE_WECHAT && !strcmp(n, COMP_INTENT_CALL_WECHAT), dial_index(st, a->value));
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
    } else {
        return false;
    }
    return true;
}
#endif
