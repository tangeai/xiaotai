// SPDX-License-Identifier: MIT
/* Immutable UI v2 reads. Callers keep their old values on busy/error,
 * except that a secret buffer always fails closed. */
#include "internal.h"

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version!=XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size!=sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    const UiPublication *shared;
    if (!model_try_read(&shared)) return XIAOTAI_ERR_BUSY;
    *out=shared->state;
    model_end_read();
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t generation,uint16_t index,xiaotai_ui_contact_t *out)
{
    if (!generation || !out) return XIAOTAI_ERR_INVALID_ARG;
    const UiPublication *shared;
    if (!model_try_read(&shared)) return XIAOTAI_ERR_BUSY;
    int rc=XIAOTAI_OK;
    if (generation!=shared->state.contacts_generation) rc=XIAOTAI_ERR_INVALID_STATE;
    else if (index>=shared->state.device_count) rc=XIAOTAI_ERR_NOT_FOUND;
    else *out=shared->devices[index].contact;
    model_end_read();
    return rc;
}
xiaotai_err_t xiaotai_ui_find_device(uint64_t generation,const xiaotai_ui_device_id_t *id,
                                     uint16_t *index)
{
    if (!generation || !index || !id || !id->text[0] || !memchr(id->text,0,sizeof(id->text)))
        return XIAOTAI_ERR_INVALID_ARG;
    const UiPublication *shared;
    if (!model_try_read(&shared)) return XIAOTAI_ERR_BUSY;
    int rc=XIAOTAI_ERR_NOT_FOUND;
    if (generation!=shared->state.contacts_generation) rc=XIAOTAI_ERR_INVALID_STATE;
    else for (uint16_t i=0;i<shared->state.device_count;++i) {
        if (strcmp(shared->devices[i].id,id->text)) continue;
        *index=i;
        rc=XIAOTAI_OK;
        break;
    }
    model_end_read();
    return rc;
}
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t generation,xiaotai_ui_room_password_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_identity_wipe(out,sizeof(*out));
    if (!generation) return XIAOTAI_ERR_INVALID_ARG;
    const UiPublication *shared;
    if (!model_try_read(&shared)) return XIAOTAI_ERR_BUSY;
    int rc=XIAOTAI_OK;
    if (generation!=shared->state.room.generation ||
        shared->state.room.state!=XIAOTAI_UI_SESSION_ACTIVE) rc=XIAOTAI_ERR_INVALID_STATE;
    else if (!shared->password.digits[0]) rc=XIAOTAI_ERR_NOT_FOUND;
    else *out=shared->password;
    model_end_read();
    return rc;
}

static bool zeros(const void *field,size_t n)
{
    const unsigned char *p=field;
    for (size_t i=0;i<n;++i) if (p[i]) return false;
    return true;
}
static bool digits(const char *s,size_t n)
{
    for (size_t i=0;i<n;++i) if (s[i]<'0' || s[i]>'9') return false;
    return !s[n];
}
static int validate(const xiaotai_ui_request_t *q)
{
    if (!q) return XIAOTAI_ERR_INVALID_ARG;
    if (q->version!=XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (q->size!=sizeof(*q)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!zeros(q->reserved,sizeof(q->reserved))) return XIAOTAI_ERR_INVALID_ARG;
    if (!q->action || q->action>XIAOTAI_UI_ROOM_JOIN_INVITE) return XIAOTAI_ERR_NOT_FOUND;
    if (q->action==XIAOTAI_UI_ROOM_JOIN_INVITE) {
        if (!digits(q->invite.code,XIAOTAI_UI_ROOM_CODE_DIGITS) ||
            !digits(q->invite.password,XIAOTAI_UI_ROOM_PASSWORD_DIGITS)) return XIAOTAI_ERR_INVALID_ARG;
    } else if (!zeros(&q->invite,sizeof(q->invite))) return XIAOTAI_ERR_INVALID_ARG;
    if (q->action==XIAOTAI_UI_SET_OUTPUT) {
        if (q->muted>1 || q->value>100) return XIAOTAI_ERR_INVALID_ARG;
    } else if (q->muted || (q->value && q->action!=XIAOTAI_UI_DIAL && q->action!=XIAOTAI_UI_VIDEO_DIAL))
        return XIAOTAI_ERR_INVALID_ARG;
    bool fresh=q->action==XIAOTAI_UI_AI_START || q->action==XIAOTAI_UI_ROOM_JOIN ||
        q->action==XIAOTAI_UI_ROOM_JOIN_INVITE || q->action==XIAOTAI_UI_SET_OUTPUT ||
        q->action==XIAOTAI_UI_VIEW_OPEN;
    if (fresh!=(q->generation==0)) return XIAOTAI_ERR_INVALID_ARG;
    /* Voice activity closes a turn here. Monitoring starts only from a
     * verified inbound stream. Neither is a locally registered start. */
    if (q->action==XIAOTAI_UI_AI_SUBMIT || q->action==XIAOTAI_UI_VIEW_OPEN) return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_OK;
}
static bool enabled(const xiaotai_ui_snapshot_t *s,UiStamp stamp)
{
    if (!(s->actions&(UINT64_C(1)<<stamp.action))) return false;
    switch (stamp.action) {
    case XIAOTAI_UI_DIAL: case XIAOTAI_UI_VIDEO_DIAL: return stamp.generation==s->contacts_generation;
    case XIAOTAI_UI_AI_STOP: return stamp.generation==s->ai.generation;
    case XIAOTAI_UI_ANSWER: case XIAOTAI_UI_REJECT: case XIAOTAI_UI_HANGUP:
        return stamp.generation==s->call.generation;
    case XIAOTAI_UI_ROOM_TALK: case XIAOTAI_UI_ROOM_LISTEN: case XIAOTAI_UI_ROOM_LEAVE:
        return stamp.generation==s->room.generation;
    case XIAOTAI_UI_VIEW_CLOSE: return stamp.generation==s->view.generation;
    case XIAOTAI_UI_BIND_CONFIRM: case XIAOTAI_UI_BIND_CANCEL: case XIAOTAI_UI_BIND_RETRY:
        return stamp.generation==s->binding.generation;
    default: return !stamp.generation;
    }
}
static int translate(const xiaotai_ui_request_t *req,const AppUiSnapshot *v,
                     const UiPublication *shared,AppUiRequest *q)
{
    q->action_scope=v->action_scope;
    q->room_generation=v->room.action_generation;
    COPY(q->expected_room_code,v->room.code);
    q->contact_owner_epoch=v->contact_owner_epoch;
    switch (req->action) {
    case XIAOTAI_UI_AI_START: q->action=APP_UI_ACT_AI_START; break;
    case XIAOTAI_UI_DIAL: case XIAOTAI_UI_VIDEO_DIAL:
        if (req->value>=shared->state.device_count) return XIAOTAI_ERR_NOT_FOUND;
        q->action=APP_UI_ACT_CALL;
        q->index=req->value;
        q->video=req->action==XIAOTAI_UI_VIDEO_DIAL;
        COPY(q->text,shared->devices[req->value].id);
        break;
    case XIAOTAI_UI_ANSWER: q->action=APP_UI_ACT_ACCEPT; break;
    case XIAOTAI_UI_REJECT: q->action=APP_UI_ACT_REJECT; break;
    case XIAOTAI_UI_AI_STOP: case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_HANGUP: q->action=APP_UI_ACT_HANGUP; break;
    case XIAOTAI_UI_ROOM_TALK: q->action=APP_UI_ACT_PTT_START; break;
    case XIAOTAI_UI_ROOM_LISTEN: q->action=APP_UI_ACT_PTT_STOP; break;
    case XIAOTAI_UI_ROOM_LEAVE: q->action=APP_UI_ACT_ROOM_LEAVE; break;
    case XIAOTAI_UI_ROOM_JOIN: q->action=APP_UI_ACT_ROOM_CREATE; break;
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        q->action=APP_UI_ACT_ROOM_JOIN;
        COPY(q->text,req->invite.code);
        COPY(q->secret,req->invite.password);
        break;
    case XIAOTAI_UI_SET_OUTPUT: q->action=APP_UI_ACT_VOLUME; q->value=req->value; break;
    case XIAOTAI_UI_BIND_RETRY: q->action=APP_UI_ACT_RECONNECT; break;
    case XIAOTAI_UI_BIND_CONFIRM: case XIAOTAI_UI_BIND_CANCEL:
        q->action=req->action==XIAOTAI_UI_BIND_CONFIRM?APP_UI_ACT_BIND_CONFIRM:APP_UI_ACT_BIND_DECLINE;
        q->action_scope.ticket_generation=v->binding_ticket;
        break;
    default: return XIAOTAI_ERR_NOT_FOUND;
    }
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request)
{
    int rc=validate(request);
    /* Every registered terminal intent is local-only. No trust bit can
     * be supplied by an untrusted channel or a field in the request. */
    return rc?rc:XIAOTAI_ERR_NOT_ALLOWED;
}
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    int rc=validate(request);
    if (rc) return rc;
    const UiPublication *shared;
    const AppUiSnapshot *v=model_try_read(&shared);
    if (!v) return XIAOTAI_ERR_BUSY;
    UiStamp stamp={.action=request->action,.generation=request->generation,.muted=request->muted};
    AppUiRequest q={0};
    rc=enabled(&shared->state,stamp)?translate(request,v,shared,&q):XIAOTAI_ERR_INVALID_STATE;
    model_end_read();
    if (!rc && intents_versioned(&q,stamp)) rc=XIAOTAI_ERR_BUSY;
    xiaotai_identity_wipe(&q,sizeof(q));
    return rc;
}
void ui_dispatch(const AppUiRequest *q,const UiStamp *stamp)
{
    xiaotai_ui_snapshot_t current;
    ui_describe(&current);
    if (!enabled(&current,*stamp)) return;
    if (stamp->action!=XIAOTAI_UI_SET_OUTPUT &&
        (q->action_scope.runtime_epoch!=terminal.auth.epoch ||
         q->contact_owner_epoch!=terminal.view.contact_owner_epoch)) return;
    if (stamp->action==XIAOTAI_UI_BIND_CANCEL) {
        access_reset(false,NULL);
        return;
    }
    if (stamp->action==XIAOTAI_UI_SET_OUTPUT) {
        model_set_output(q->value,stamp->muted);
        return;
    }
    model_dispatch(q);
}
