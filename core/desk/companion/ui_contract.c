// SPDX-License-Identifier: MIT
/* Project the richer companion state into the same desk API as live_screen.
 * No separate UI lock, contact lookup rules or external request path. */
#include "internal.h"

typedef UiPublication DeskSource;
#include "live_ui.inc"

static xiaotai_err_t desk_acquire(DeskRead *read)
{
    const UiPublication *shared;
    if (!model_try_read(&shared)) return XIAOTAI_ERR_BUSY;
    *read=(DeskRead){.state=&shared->state,.source=shared,.guide=shared->guide,
        .password=shared->password.digits,.member_count=shared->member_count,.video=shared->video};
    return XIAOTAI_OK;
}

static void desk_release(void) { model_end_read(); }

static void desk_elapsed(const DeskSource *source,xiaotai_ui_snapshot_t *copy)
{
    /* The owner publishes elapsed counters together with the media state. */
    (void)source;
    (void)copy;
}

static const char *desk_device(const DeskSource *source,uint16_t i,xiaotai_ui_contact_t *out)
{
    if (out) *out=source->devices[i].contact;
    return source->devices[i].id;
}

static void desk_member(const DeskSource *source,uint16_t i,xiaotai_ui_room_member_t *out)
{
    *out=source->members[i];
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
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL: case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if (!shared->first_wechat[0]) return XIAOTAI_ERR_NOT_FOUND;
        q->action=APP_UI_ACT_WXCALL;
        q->video=req->action==XIAOTAI_UI_WECHAT_VIDEO_DIAL;
        COPY(q->text,shared->first_wechat);
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL: case XIAOTAI_UI_VIDEO_DIAL:
        if (req->value>=shared->state.device_count) return XIAOTAI_ERR_NOT_FOUND;
        q->action=APP_UI_ACT_CALL;
        q->index=req->value;
        q->video=req->action!=XIAOTAI_UI_DIAL;
        COPY(q->text,shared->devices[req->value].id);
        break;
    case XIAOTAI_UI_ANSWER: q->action=APP_UI_ACT_ACCEPT; break;
    case XIAOTAI_UI_REJECT: q->action=APP_UI_ACT_REJECT; break;
    case XIAOTAI_UI_AI_STOP: case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_HANGUP: q->action=APP_UI_ACT_HANGUP; break;
    case XIAOTAI_UI_ROOM_SYNC: q->action=APP_UI_ACT_ROOM_REFRESH; break;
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
static xiaotai_err_t desk_submit(const xiaotai_ui_request_t *request,bool external)
{
    /* The local model exposes no external intents. */
    if (external) return XIAOTAI_ERR_NOT_ALLOWED;
    switch (request->action) {
    case XIAOTAI_UI_VIEW_OPEN: case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY: case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
    case XIAOTAI_UI_REPROVISION: case XIAOTAI_UI_FACTORY_RESET:
        return XIAOTAI_ERR_NOT_FOUND;
    }
    const UiPublication *shared;
    const AppUiSnapshot *v=model_try_read(&shared);
    if (!v) return XIAOTAI_ERR_BUSY;
    UiStamp stamp={.action=request->action,.generation=request->generation,.muted=request->muted};
    AppUiRequest q={0};
    int rc=desk_target(&shared->state,request);
    if (!rc) rc=translate(request,v,shared,&q);
    model_end_read();
    if (!rc && intents_versioned(&q,stamp)) rc=XIAOTAI_ERR_BUSY;
    xiaotai_identity_wipe(&q,sizeof(q));
    return rc;
}
void ui_dispatch(const AppUiRequest *q,const UiStamp *stamp)
{
    xiaotai_ui_snapshot_t current;
    ui_describe(&current);
    xiaotai_ui_request_t target={.action=stamp->action,.generation=stamp->generation,.value=(uint16_t)q->index};
    if (desk_target(&current,&target)) return;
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
