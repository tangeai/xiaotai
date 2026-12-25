// SPDX-License-Identifier: MIT
/* Single implementation of the ui_contract.h boundary in core/desk.
 * Each assembly links one owner and provides the static accessors below.
 * Reads are borrowed under one nonblocking owner lock. Never hold it while
 * submitting an intent or invoking another layer. */
typedef struct {
    const xiaotai_ui_snapshot_t *state;
    const DeskSource *source;
    const char *password;
    uint8_t guide;
    uint16_t member_count;
    xiaotai_ui_video_view_t video;
} DeskRead;

static xiaotai_err_t desk_acquire(DeskRead *read);
static void desk_release(void);
static void desk_elapsed(const DeskSource *source, xiaotai_ui_snapshot_t *copy);
static const char *desk_device(const DeskSource *source, uint16_t i, xiaotai_ui_contact_t *out);
static void desk_member(const DeskSource *source, uint16_t i, xiaotai_ui_room_member_t *out);
static xiaotai_err_t desk_submit(const xiaotai_ui_request_t *request, bool external);

/* Older live owners continue to accept their original request set. A
 * companion owner opts in together with its subviews and action handlers. */
#ifdef DESK_UI_COMPANION
static const bool extended_ui = true;
#else
static const bool extended_ui = false;
#endif

static bool is_ascii_digits(const char *s, size_t n)
{
    if (s[n] != '\0') return false;
    for (size_t i = 0U; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static bool invite_is_zero(const xiaotai_ui_room_invite_t *inv)
{
    const unsigned char *p = (const unsigned char *)inv;
    for (size_t i = 0U; i < sizeof(*inv); ++i) {
        if (p[i] != 0U) return false;
    }
    return true;
}

static bool password_valid(const xiaotai_ui_room_invite_t *inv)
{
    const char empty[sizeof(inv->password)] = {0};
    return is_ascii_digits(inv->password, XIAOTAI_UI_ROOM_PASSWORD_DIGITS) ||
           (extended_ui && !memcmp(inv->password, empty, sizeof(empty)));
}

static bool setting_valid(uint8_t key, uint16_t value)
{
    switch (key) {
    case XIAOTAI_UI_SETTING_VOLUME: case XIAOTAI_UI_SETTING_BRIGHTNESS: return value <= 100;
    case XIAOTAI_UI_SETTING_SPEAKER_ENABLED: case XIAOTAI_UI_SETTING_MIC_ENABLED:
    case XIAOTAI_UI_SETTING_VOICE_GUIDE: case XIAOTAI_UI_SETTING_VOICE_WAKE:
    case XIAOTAI_UI_SETTING_AI_VISION: return value <= 1;
    case XIAOTAI_UI_SETTING_MIC_SENSITIVITY: return value >= 1 && value <= 5;
    case XIAOTAI_UI_SETTING_AUTO_SLEEP_S:
        return !value || value == 60 || value == 300 || value == 600 || value == 1800;
    case XIAOTAI_UI_SETTING_ACK_TONE: return value <= XIAOTAI_UI_ACK_TONE_MALE;
    case XIAOTAI_UI_SETTING_HOME_EMOTION: return value <= 22;
    default: return false;
    }
}

static bool action_is_local_only(uint8_t action)
{
    return action == XIAOTAI_UI_BIND_CONFIRM ||
           action == XIAOTAI_UI_BIND_RETRY ||
           action == XIAOTAI_UI_BIND_CANCEL ||
           action == XIAOTAI_UI_BIND_REPLAY_CODE ||
           action == XIAOTAI_UI_REPROVISION ||
           action == XIAOTAI_UI_FACTORY_RESET;
}

static xiaotai_err_t validate_request(const xiaotai_ui_request_t *req)
{
    if (!req) return XIAOTAI_ERR_INVALID_ARG;
    if (req->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (req->size != sizeof(*req)) return XIAOTAI_ERR_INVALID_SIZE;
    for (size_t i = 0U; i < sizeof(req->reserved); ++i) {
        if (req->reserved[i] != 0U) return XIAOTAI_ERR_INVALID_ARG;
    }
    if (req->action < XIAOTAI_UI_AI_START || req->action >
        (extended_ui ? XIAOTAI_UI_VIEW_TALKBACK_STOP : XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    switch (req->action) {
    case XIAOTAI_UI_AI_START:
    case XIAOTAI_UI_ROOM_SYNC:
    case XIAOTAI_UI_CONTACTS_REFRESH:
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
    case XIAOTAI_UI_VIEW_OPEN:
    case XIAOTAI_UI_REPROVISION:
    case XIAOTAI_UI_FACTORY_RESET:
        if (req->generation != 0U || req->value != 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_SETTING_SET:
        if (req->generation || !setting_valid(req->muted, req->value) || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_ROOM_CREATE_PROTECTED: {
        const char empty[sizeof(req->invite.code)] = {0};
        if (req->generation || req->value || req->muted || memcmp(req->invite.code, empty, sizeof(empty)) ||
            !password_valid(&req->invite)) return XIAOTAI_ERR_INVALID_ARG;
        break;
    }
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        if (req->generation != 0U || req->value != 0U || req->muted != 0U)
            return XIAOTAI_ERR_INVALID_ARG;
        if (!is_ascii_digits(req->invite.code, XIAOTAI_UI_ROOM_CODE_DIGITS) ||
            !password_valid(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_SET_OUTPUT:
        if (req->generation != 0U || req->value > 100U || req->muted > 1U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if ((!extended_ui && req->value) || !req->generation || req->muted || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
        if (req->generation == 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_DISCONNECT:
    case XIAOTAI_UI_ROOM_LEAVE:
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
    case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_REPLAY_CODE:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
        if (req->generation == 0U || req->value != 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t desk_target(const xiaotai_ui_snapshot_t *state, const xiaotai_ui_request_t *req)
{
    const uint64_t bit = UINT64_C(1) << req->action;
    if ((state->actions & bit) == 0U) return XIAOTAI_ERR_INVALID_STATE;
    switch (req->action) {
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if (req->generation != state->contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
        if (extended_ui && req->value && req->value >= state->wechat_count) return XIAOTAI_ERR_NOT_FOUND;
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
        if (state->contacts_generation == 0U || req->generation != state->contacts_generation)
            return XIAOTAI_ERR_INVALID_STATE;
        if (req->value >= state->device_count) return XIAOTAI_ERR_NOT_FOUND;
        break;
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
        if (req->generation != state->ai.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_DISCONNECT:
    case XIAOTAI_UI_ROOM_LEAVE:
        if (req->generation != state->room.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
    case XIAOTAI_UI_VIEW_CLOSE:
        if (req->generation != state->view.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
    case XIAOTAI_UI_HANGUP:
        if (req->generation != state->call.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_REPLAY_CODE:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
        if (req->generation != state->binding.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    default:
        break;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t post_impl(const xiaotai_ui_request_t *request, bool external)
{
    const xiaotai_err_t v = validate_request(request);
    if (v != XIAOTAI_OK) return v;
    if (external && action_is_local_only(request->action)) return XIAOTAI_ERR_NOT_ALLOWED;
    return desk_submit(request, external);
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request) { return post_impl(request, false); }
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request) { return post_impl(request, true); }

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    DeskRead r;
    xiaotai_err_t e = desk_acquire(&r);
    if (e) return e;
    xiaotai_ui_snapshot_t copy = *r.state;
    desk_elapsed(r.source, &copy);
    desk_release();
    copy.version = XIAOTAI_UI_CONTRACT_VERSION;
    copy.size = sizeof(copy);
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    if (!out || !generation) return XIAOTAI_ERR_INVALID_ARG;
    DeskRead r;
    xiaotai_err_t e = desk_acquire(&r);
    if (e) return e;
    if (generation != r.state->contacts_generation) e = XIAOTAI_ERR_INVALID_STATE;
    else if (index >= r.state->device_count) e = XIAOTAI_ERR_NOT_FOUND;
    else (void)desk_device(r.source, index, out);
    desk_release();
    return e;
}

xiaotai_err_t xiaotai_ui_find_device(uint64_t generation, const xiaotai_ui_device_id_t *id, uint16_t *index)
{
    if (!id || !index || !generation || !id->text[0] || !memchr(id->text, 0, sizeof(id->text)))
        return XIAOTAI_ERR_INVALID_ARG;
    DeskRead r;
    xiaotai_err_t e = desk_acquire(&r);
    if (e) return e;
    if (generation != r.state->contacts_generation) e = XIAOTAI_ERR_INVALID_STATE;
    else {
        e = XIAOTAI_ERR_NOT_FOUND;
        for (uint16_t i = 0; i < r.state->device_count; ++i) {
            if (!strcmp(desk_device(r.source, i, NULL), id->text)) {
                *index = i;
                e = XIAOTAI_OK;
                break;
            }
        }
    }
    desk_release();
    return e;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t generation, xiaotai_ui_room_password_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    volatile unsigned char *bytes = (volatile unsigned char *)out;
    for (size_t i = 0; i < sizeof(*out); ++i) bytes[i] = 0;
    if (!generation) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_intent_from_external()) return XIAOTAI_ERR_NOT_ALLOWED;
    DeskRead r;
    xiaotai_err_t e = desk_acquire(&r);
    if (e) return e;
    if (r.state->room.state != XIAOTAI_UI_SESSION_ACTIVE || generation != r.state->room.generation)
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!r.password || !*r.password) e = XIAOTAI_ERR_NOT_FOUND;
    else memcpy(out->digits, r.password, sizeof(out->digits));
    desk_release();
    return e;
}

static xiaotai_err_t lock_revision(uint64_t revision, const void *out, DeskRead *read)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = desk_acquire(read);
    if (e) return e;
    if (read->state->revision == revision) return XIAOTAI_OK;
    desk_release();
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_ui_wechat_view(uint64_t revision, xiaotai_ui_wechat_view_t *out)
{
    DeskRead r;
    xiaotai_err_t e = lock_revision(revision, out, &r);
    if (e) return e;
    out->guide = r.guide;
    desk_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_video_view(uint64_t revision, xiaotai_ui_video_view_t *out)
{
    DeskRead r;
    xiaotai_err_t e = lock_revision(revision, out, &r);
    if (e) return e;
    *out = r.video;
    desk_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out)
{
    DeskRead r;
    xiaotai_err_t e = lock_revision(revision, out, &r);
    if (e) return e;
    if (index >= r.member_count || index >= r.state->room_members) e = XIAOTAI_ERR_NOT_FOUND;
    else desk_member(r.source, index, out);
    desk_release();
    return e;
}
