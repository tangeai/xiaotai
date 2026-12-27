// SPDX-License-Identifier: MIT
/* Project the public value copies into the existing widgets. Never own a
 * session, a book, hardware, a password store or a media frame here. */
#include "panel_state.h"
#include "companion_actions.h"
#include "ui_expression.h"
#include "panel_private.h"
#include "xiaotai/framework.h"
#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

static atomic_bool exiting;
static atomic_uint shape;

int panel_status(xiaotai_err_t rc)
{
    switch (rc) {
    case XIAOTAI_OK:
        return 0;
    case XIAOTAI_ERR_BUSY:
        return -EAGAIN;
    case XIAOTAI_ERR_NOT_FOUND:
        return -ENOENT;
    case XIAOTAI_ERR_NOT_ALLOWED:
        return -EPERM;
    case XIAOTAI_ERR_INVALID_STATE:
        return -ESTALE;
    case XIAOTAI_ERR_NOT_SUPPORTED:
        return -ENOTSUP;
    case XIAOTAI_ERR_NO_MEM:
        return -ENOMEM;
    default:
        return -EINVAL;
    }
}

int panel_action(uint8_t action, uint64_t generation, uint16_t value)
{
    return panel_status(companion_post_action(action, generation, value, 0, NULL));
}

int panel_peek(xiaotai_ui_snapshot_t *s)
{
    *s = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(*s)};
    return panel_status(xiaotai_ui_snapshot(s));
}

static void text(char *dst, size_t n, const char *src)
{
    if (!n) return;
    size_t len = src ? strlen(src) : 0;
    if (len >= n) {
        len = n - 1;
        while (len && (src[len] & 0xc0) == 0x80) --len;
    }
    if (len) memcpy(dst, src, len);
    dst[len] = 0;
}
#define COPY(dst, src) text((dst), sizeof(dst), (src))

static void room_view(AppUiSnapshot *out)
{
    const xiaotai_ui_snapshot_t *s = &out->live;
    AppUiRoomSnapshot *r = &out->room;
    r->revision = s->revision;
    r->action_generation = s->room.generation;
    r->assigned = s->room_code[0] != 0;
    r->known = r->assigned || s->online;
    r->connected = s->room.state == XIAOTAI_UI_SESSION_ACTIVE;
    r->foreground =
        s->room.state != XIAOTAI_UI_SESSION_IDLE || !!(s->actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN));
    r->pending = s->room.state == XIAOTAI_UI_SESSION_CONNECTING || s->room.state == XIAOTAI_UI_SESSION_ENDING;
    r->talking = s->ptt;
    r->total_members = out->room_members = s->room_members;
    r->member_count = s->room_members > APP_UI_ROOM_MEMBERS_MAX ? APP_UI_ROOM_MEMBERS_MAX : s->room_members;
    r->members_truncated = r->member_count < r->total_members;
    COPY(r->code, s->room_code);
    COPY(out->room_id, s->room_code);
    r->error_code = s->room_error;
    r->phase = r->connected    ? APP_UI_ROOM_CONNECTED
               : r->pending    ? APP_UI_ROOM_CONNECTING
               : r->error_code ? APP_UI_ROOM_ERROR
               : r->assigned   ? APP_UI_ROOM_ASSIGNED
                               : APP_UI_ROOM_IDLE;
    if (r->error_code) {
        static const char *const errors[] = {"",         "房间不存在",   "房间密码不正确", "房间已锁定",
                                             "房间已满", "网络连接失败", "房间已关闭"};
        COPY(r->error,
             r->error_code < (int)(sizeof(errors) / sizeof(errors[0])) ? errors[r->error_code] : "房间操作失败");
    }
}

static int project(AppUiSnapshot *out)
{
    const xiaotai_ui_snapshot_t *s = &out->live;
    out->bound = s->binding.state == XIAOTAI_UI_BOUND;
    out->binding_saving = s->binding.state == XIAOTAI_UI_BIND_SAVING;
    if (s->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) out->binding_ticket = s->binding.generation;
    if (s->bind_expiry_known) out->binding_expires = (int64_t)time(NULL) + s->bind_remaining_s;
    out->phase = out->bound                               ? (s->online ? APP_UI_ONLINE : APP_UI_CONNECTING)
                 : s->binding.state || s->binding.code[0] ? APP_UI_BINDING
                                                          : APP_UI_OFFLINE;
    out->ai_session_epoch = s->ai.generation;
    out->ai_vision_enabled = s->ai_vision_active;
    out->contact_owner_epoch = s->contacts_generation;
    unsigned total = (unsigned)s->device_count + s->wechat_count;
    out->contact_count = total > APP_UI_CONTACTS_MAX ? APP_UI_CONTACTS_MAX : (int)total;
    out->microphone_muted = s->mic_muted || s->call_mic_muted;
    out->camera_muted = s->call_camera_off;
    COPY(out->ai_text, s->ai_text);
    unsigned face = s->home_emotion_index;
    const char *key = ui_expression_key_at(face);
    COPY(out->expression_key, key ? key : "neutral");
    unsigned selected = atomic_load(&shape);
    out->expression_variant = (selected >> 1) == face ? (selected & 1u) : 0;
    room_view(out);
    XtActionScope *scope = &out->action_scope;
    const xiaotai_ui_session_t *session = NULL;
    if (s->call.state != XIAOTAI_UI_CALL_IDLE) {
        out->session = s->call_is_wechat ? APP_UI_WECHAT : APP_UI_CALL;
        out->incoming = s->call.state == XIAOTAI_UI_CALL_RINGING;
        out->answering = s->call.state == XIAOTAI_UI_CALL_ANSWERING;
        out->connected = s->call.state == XIAOTAI_UI_CALL_TALKING;
        out->talking = out->connected;
        scope->generation = scope->ticket_generation = s->call.generation;
        COPY(out->peer, s->call.peer);
    } else if (s->ai.state) {
        session = &s->ai;
        out->session = APP_UI_AI;
        out->talking = s->ai_phase == XIAOTAI_UI_AI_SPEAKING;
        COPY(out->peer, "AI 对讲");
    } else if (s->view.state) {
        session = &s->view;
        out->session = APP_UI_STREAM;
        COPY(out->peer, "实时查看");
    } else if (s->room.state) {
        session = &s->room;
        out->session = APP_UI_ROOM;
        out->talking = s->ptt;
    }
    if (session) {
        scope->generation = session->generation;
        out->connected = session->state == XIAOTAI_UI_SESSION_ACTIVE;
    }
    scope->kind = out->session;
    scope->runtime_epoch = s->binding.generation;
    /* This is a widget invalidation key. Only the renderer resolves the
     * current media generation, on every copy, including after reconnect. */
    out->media_generation = scope->media_generation = scope->generation;
    if (out->incoming) {
        for (uint16_t i = 0; i < sizeof out->ringing / sizeof out->ringing[0]; ++i) {
            xiaotai_ui_call_t call;
            uint8_t wechat;
            xiaotai_err_t err = xiaotai_ui_ringing_call(s->revision, i, &call, &wechat);
            if (i && err == XIAOTAI_ERR_NOT_FOUND) break;
            if (err) return panel_status(err);
            AppRinging *r = &out->ringing[i];
            *r = (AppRinging){.scope = *scope, .wechat = wechat, .video = call.video};
            r->scope.generation = r->scope.media_generation = r->scope.ticket_generation = call.generation;
            r->scope.kind = wechat ? APP_UI_WECHAT : APP_UI_CALL;
            COPY(r->peer, call.peer);
            ++out->incoming_count;
        }
    }
    return 0;
}

int panel_companion_read(const AppUiRead *read)
{
    if (!read) return -EINVAL;
    xiaotai_ui_snapshot_t s;
    int rc = panel_peek(&s);
    if (rc) return rc;
    if (read->state) {
        AppUiSnapshot out = {.live = s};
        if (s.settings_revision) {
            rc = panel_status(xiaotai_ui_settings_view(s.settings_revision, &out.settings));
            if (rc) return rc;
        } else
            out.settings.volume_percent = s.volume_percent;
        rc = project(&out);
        if (rc) return rc;
        *read->state = out;
    }
    if (read->network && (rc = panel_network(&s, read->network))) return rc;
    if (read->video && (rc = panel_video(&s, read->video))) return rc;
    return panel_sensors(&s, read);
}

xiaotai_err_t panel_contact_meta(uint64_t generation, uint16_t row, AppUiContactMeta *out)
{
    xiaotai_ui_snapshot_t s;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (panel_peek(&s) || s.contacts_generation != generation) return XIAOTAI_ERR_INVALID_STATE;
    /* The UI groups the WeChat directory first. Never dial by a display name. */
    bool wx = row < s.wechat_count;
    if (!wx && row - s.wechat_count >= s.device_count) return XIAOTAI_ERR_NOT_FOUND;
    *out = (AppUiContactMeta){
        .index = wx ? row : row - s.wechat_count, .wechat = wx, .online = wx, .token = (uint64_t)row + 1};
    return XIAOTAI_OK;
}

xiaotai_err_t panel_room_member_meta(uint64_t revision, uint16_t index, AppUiMemberMeta *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_ui_snapshot_t s;
    if (panel_peek(&s) || s.revision != revision) return XIAOTAI_ERR_INVALID_STATE;
    if (index >= s.room_members) return XIAOTAI_ERR_NOT_FOUND;
    *out = (AppUiMemberMeta){.online = 1};
    return XIAOTAI_OK;
}

int panel_quick_wechat(uint64_t epoch)
{
    xiaotai_ui_snapshot_t s;
    int rc = panel_peek(&s);
    if (rc) return rc;
    if (s.contacts_generation != epoch) return -ESTALE;
    if (!s.online) return -ENETDOWN;
    if (!s.contacts_generation) {
        rc = panel_action(XIAOTAI_UI_CONTACTS_REFRESH, 0, 0);
        return rc ? rc : -ENODATA;
    }
    if (!s.wechat_count) return -ENOENT;
    return panel_action(XIAOTAI_UI_WECHAT_VIDEO_DIAL, s.contacts_generation, 0);
}

int panel_decide_other_ring(const XtActionScope *shown, bool answer)
{
    if (!shown || !shown->ticket_generation) return -EINVAL;
    return panel_action(answer ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_REJECT, shown->ticket_generation, 0);
}

int panel_interrupt(const XtActionScope *shown)
{
    if (!shown || shown->kind != APP_UI_AI || !shown->generation) return -ESTALE;
    return panel_action(XIAOTAI_UI_AI_INTERRUPT, shown->generation, 0);
}

int panel_ai_camera(const XtActionScope *shown, bool active)
{
    xiaotai_ui_snapshot_t s;
    if (!shown || shown->kind != APP_UI_AI || !shown->generation || panel_peek(&s) ||
        s.ai.generation != shown->generation || !s.ai.state)
        return -ESTALE;
    return panel_status(
        companion_post_action(XIAOTAI_UI_SETTING_SET, 0, active, XIAOTAI_UI_SETTING_AI_VISION, NULL));
}

int panel_set_privacy(const XtActionScope *shown, uint64_t generation, bool camera, bool muted)
{
    xiaotai_ui_snapshot_t s;
    if (!shown || !generation || generation != shown->media_generation || panel_peek(&s) ||
        s.call.state != XIAOTAI_UI_CALL_TALKING || s.call.generation != shown->generation)
        return -ESTALE;
    const uint8_t action = camera ? XIAOTAI_UI_CALL_CAMERA_TOGGLE : XIAOTAI_UI_CALL_MIC_TOGGLE;
    if (camera && !s.call.video) return -ENOTSUP;
    if (!(s.actions & (UINT64_C(1) << action))) return -EBUSY;
    if ((camera ? s.call_camera_off : s.call_mic_muted) == muted) return 0;
    return panel_action(action, s.call.generation, 0);
}

/* Only the presentation knows the names of the installed expressions.
 * Retain deployed textual keys when a different theme reorders its table. */
#define FACE_NAME "companion.expression"
#define FACE_VARIANT "companion.variant"

xiaotai_err_t panel_choices_init(void)
{
    const xiaotai_setting_t face = {
        .name = FACE_NAME, .key = "expression", .kind = XIAOTAI_SETTING_TEXT, .default_text = "neutral"};
    const xiaotai_setting_t variant = {
        .name = FACE_VARIANT, .key = "variant", .kind = XIAOTAI_SETTING_BOOL, .max = 1};
    atomic_store(&shape, 0);
    xiaotai_err_t err = xiaotai_setting_register_text(&face, XIAOTAI_SETTING_TEXT_MAX - 1);
    return err ? err : xiaotai_setting_register(&variant);
}

void panel_choices_start(void)
{
    char name[XIAOTAI_SETTING_TEXT_MAX] = {0};
    int32_t variant = 0;
    if (xiaotai_setting_get_text(FACE_NAME, name, sizeof name)) return;
    (void)xiaotai_setting_get_int(FACE_VARIANT, &variant);
    for (unsigned i = 0; i < ui_expression_count(); ++i) {
        if (strcmp(name, ui_expression_key_at(i))) continue;
        if (!i || !companion_post_action(XIAOTAI_UI_SETTING_SET, 0, i, XIAOTAI_UI_SETTING_HOME_EMOTION, NULL))
            atomic_store(&shape, (i << 1) | (variant == 1));
        return;
    }
}

static void save_expression_owner(void *unused)
{
    (void)unused;
    unsigned id = atomic_load(&shape);
    const char *key = ui_expression_key_at(id >> 1);
    if (key && !xiaotai_setting_set_text(FACE_NAME, key)) (void)xiaotai_setting_set_int(FACE_VARIANT, id & 1U);
}

int panel_expression(const char *key, int variant)
{
    if (!key || (unsigned)variant > 1) return -EINVAL;
    for (unsigned i = 0; i < ui_expression_count(); ++i) {
        if (strcmp(key, ui_expression_key_at(i))) continue;
        int rc =
            panel_status(companion_post_action(XIAOTAI_UI_SETTING_SET, 0, i, XIAOTAI_UI_SETTING_HOME_EMOTION, NULL));
        if (!rc) {
            atomic_store(&shape, (i << 1) | (unsigned)variant);
            rc = panel_status(xiaotai_run(save_expression_owner, NULL));
        }
        return rc;
    }
    return -ENOENT;
}

int panel_reconnect(void)
{
    return panel_action(XIAOTAI_UI_NETWORK_RETRY, 0, 0);
}
void panel_request_exit(void)
{
    atomic_store(&exiting, true);
}
bool xt_live_ui_exit_requested(void)
{
    return atomic_load(&exiting);
}

int panel_release_ptt(void)
{
    xiaotai_ui_snapshot_t s;
    int rc = panel_peek(&s);
    if (rc || !s.room.generation) return rc;
    return panel_action(XIAOTAI_UI_ROOM_LISTEN, s.room.generation, 0);
}

int panel_room_page(bool visible)
{
    xiaotai_ui_snapshot_t s;
    int rc = panel_peek(&s);
    if (rc) return rc;
    if (!visible) {
        /* The renderer releases media against the generation shown on screen.
         * A fresh snapshot here may already belong to another session. */
        if (s.room.state && s.ptt) return panel_action(XIAOTAI_UI_ROOM_LISTEN, s.room.generation, 0);
        return 0;
    }
    if (s.room.state || !s.online) return 0;
    return panel_action(XIAOTAI_UI_ROOM_SYNC, 0, 0);
}

int panel_change_assignment(uint64_t generation, const char *code, const xiaotai_ui_room_invite_t *invite)
{
    xiaotai_ui_snapshot_t s;
    if (!code || panel_peek(&s) || s.room.generation != generation || strcmp(code, s.room_code)) return -ESTALE;
    if (!invite) return panel_action(XIAOTAI_UI_ROOM_LEAVE, generation, 0);
    return panel_status(companion_post_action(XIAOTAI_UI_ROOM_JOIN_INVITE, 0, 0, 0, invite));
}
