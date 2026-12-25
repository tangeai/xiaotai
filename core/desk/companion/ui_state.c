// SPDX-License-Identifier: MIT
/* Version 2 is a projection of the existing owner, not a second session
 * machine. The native view can additionally list all pending invitations. */
#include "internal.h"
#include "xiaotai/media_control.h"

#define ENABLE(id) (out->actions|=UINT64_C(1)<<XIAOTAI_UI_##id)

void ui_call_result(uint64_t ticket,xiaotai_ui_call_reason_t reason)
{
    if (!ticket) return;
    terminal.last_call=(xiaotai_ui_call_t){.generation=ticket,.end_reason=reason};
    mark();
}
static void describe_call(xiaotai_ui_snapshot_t *out)
{
    const Terminal *t=&terminal;
    const Session *s=&t->session;
    xiaotai_ui_call_t *call=&out->call;
    if (t->next.answer) {
        const Start *n=&t->next;
        out->call_is_wechat=n->kind==APP_UI_WECHAT;
        call->generation=n->ticket;
        call->incoming=call->ringing=1;
        call->video=n->video;
        call->state=XIAOTAI_UI_CALL_ANSWERING;
        call->busy_rejects=n->busy;
        COPY(call->peer,n->invite.name[0]?n->invite.name:n->invite.from);
        ENABLE(HANGUP);
    } else if (t->count) {
        const Ring *first=&t->rings[0];
        const XtInvite *r=&first->invite;
        out->call_is_wechat=r->wx;
        call->generation=first->ticket;
        call->incoming=call->ringing=1;
        call->video=r->video;
        call->state=XIAOTAI_UI_CALL_RINGING;
        call->busy_rejects=first->busy;
        COPY(call->peer,r->name[0]?r->name:r->from);
        if (t->view.live.online && t->now<first->expires) ENABLE(ANSWER);
        ENABLE(REJECT);
    } else if (!s->closing && (s->kind==APP_UI_CALL || s->kind==APP_UI_WECHAT)) {
        call->generation=s->answer?s->ticket:s->generation;
        call->incoming=s->answer;
        call->ringing=s->answer && !s->active;
        call->previous_released=1;
        call->cloud_connected=s->linked;
        call->media_ready=s->active;
        call->video=s->video;
        call->busy_rejects=s->busy;
        call->talking_s=s->elapsed;
        call->state=s->active?XIAOTAI_UI_CALL_TALKING:
            (s->answer || s->linked)?XIAOTAI_UI_CALL_CONNECTING:XIAOTAI_UI_CALL_DIALING;
        COPY(call->peer,t->view.peer);
        out->call_is_wechat=s->kind==APP_UI_WECHAT;
        out->call_mic_muted=s->muted;
        out->call_camera_off=s->private_video;
        if (s->video)
            out->call_video_dir=!s->video_send?XIAOTAI_UI_CALL_VIDEO_RECVONLY:
                s->canvased?XIAOTAI_UI_CALL_VIDEO_SENDRECV:XIAOTAI_UI_CALL_VIDEO_SENDONLY;
        if (s->active) {
            ENABLE(CALL_MIC_TOGGLE);
            if (s->video && s->video_send) ENABLE(CALL_CAMERA_TOGGLE);
        }
        ENABLE(HANGUP);
    } else *call=t->last_call;
    if (call->busy_rejects) call->second_reason=XIAOTAI_UI_BUSY_REJECT;
}
static void describe_binding(xiaotai_ui_snapshot_t *out)
{
    const Terminal *t=&terminal;
    const Access *a=&t->auth;
    const AppUiSnapshot *v=&t->view;
    xiaotai_ui_binding_t *b=&out->binding;
    b->generation=a->binding_generation;
    b->delivery=a->delivery;
    if (v->bound && !a->unbind) b->state=XIAOTAI_UI_BOUND;
    else if (a->saving) b->state=XIAOTAI_UI_BIND_SAVING;
    else if (a->save_failed) b->state=XIAOTAI_UI_BIND_SAVE_FAILED;
    else if (v->phase==APP_UI_BINDING && a->temporary && !a->reset) {
        if (v->binding_ticket) {
            b->state=XIAOTAI_UI_BIND_PENDING_CONFIRM;
            if (a->broker && !a->storage && !a->bind_blocked &&
                (!a->renew || t->now<a->renew)) ENABLE(BIND_CONFIRM);
        } else {
            b->state=XIAOTAI_UI_BIND_WAITING;
            COPY(b->code,v->live.binding.code);
            if (v->binding_expires>0 && a->renew>t->now) {
                out->bind_expiry_known=1;
                out->bind_remaining_s=(uint32_t)((a->renew-t->now+999)/1000);
            }
        }
        ENABLE(BIND_CANCEL);
    } else if (v->phase==APP_UI_ERROR && b->generation) b->state=XIAOTAI_UI_BIND_FAILED;
    if ((b->state==XIAOTAI_UI_BIND_SAVE_FAILED || b->state==XIAOTAI_UI_BIND_FAILED) &&
        !a->storage && !a->auth_serial && a->available && b->generation) ENABLE(BIND_RETRY);
}
static void describe_room(xiaotai_ui_snapshot_t *out)
{
    const Terminal *t=&terminal;
    const AppUiRoomSnapshot *r=&t->view.room;
    const Session *s=&t->session;
    out->ptt=!!r->talking;
    out->room_members=r->member_count>0?(uint16_t)r->member_count:0;
    if (t->view.live.online && !t->auth.reset && !r->pending && !t->room.refresh) ENABLE(ROOM_SYNC);
    if (r->known) {
        COPY(out->room_code,r->code);
        out->room_has_password=t->room.protected_room;
        out->room_created_locally=t->room.created_here;
    }
    if (s->kind==APP_UI_ROOM && !s->closing) ENABLE(ROOM_DISCONNECT);
    if (t->view.live.online && !t->auth.reset && !r->pending && !t->room.refresh &&
        !s->generation && !t->count && !t->next.kind) ENABLE(ROOM_JOIN_ASSIGNED);
    for (int i=0;i<r->member_count;++i)
        if (r->members[i].speaking) { COPY(out->talker,r->members[i].name); break; }
    if (s->kind==APP_UI_ROOM && s->active && !s->closing) ENABLE(ROOM_LISTEN);
    if (!t->view.live.online || t->auth.reset || !r->foreground || r->pending ||
        !r->known || t->room.refresh || t->room.need_refresh || t->room.floor>t->room.version) return;
    if (!r->assigned) {
        if (!t->count && !t->next.kind && !s->generation) {
            ENABLE(ROOM_JOIN);
            ENABLE(ROOM_JOIN_INVITE);
            ENABLE(ROOM_CREATE_OPEN);
            ENABLE(ROOM_CREATE_PROTECTED);
        }
    } else if (!s->generation && !t->count && !t->next.kind) {
        ENABLE(ROOM_JOIN);
    } else if (s->kind==APP_UI_ROOM && !s->closing) {
        ENABLE(ROOM_LEAVE);
        if (r->connected && !t->count && !t->next.kind) ENABLE(ROOM_TALK);
    }
}
void ui_describe(xiaotai_ui_snapshot_t *out)
{
    const Terminal *t=&terminal;
    const Session *s=&t->session;
    const AppUiSnapshot *v=&t->view;
    *out=(xiaotai_ui_snapshot_t){.version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(*out),
        .revision=v->live.revision,.volume_percent=v->live.volume_percent,.muted=t->output_muted,.online=!!v->live.online,
        .contacts_generation=t->auth.book_generation,.device_count=t->auth.counts[0],
        .wechat_count=t->auth.counts[1]};
    ENABLE(SET_OUTPUT);
    ENABLE(SETTING_SET);
    if (v->live.online && !t->auth.reset) ENABLE(CONTACTS_REFRESH);
    if (v->live.online && !t->auth.reset && !s->closing && !t->count && !t->next.kind &&
        s->kind!=APP_UI_CALL && s->kind!=APP_UI_WECHAT) {
        if (s->kind!=APP_UI_AI) ENABLE(AI_START);
        if (out->device_count) { ENABLE(DIAL); ENABLE(VIDEO_DIAL); ENABLE(DEVICE_VIDEO_SENDRECV); }
        if (t->auth.loaded[1] && out->contacts_generation) { ENABLE(WECHAT_AUDIO_DIAL); ENABLE(WECHAT_VIDEO_DIAL); }
    }
    xiaotai_ui_session_t active={.generation=s->generation,.elapsed_s=s->elapsed,
        .state=s->closing?XIAOTAI_UI_SESSION_ENDING:s->active?
               XIAOTAI_UI_SESSION_ACTIVE:XIAOTAI_UI_SESSION_CONNECTING};
    if (s->kind==APP_UI_AI) {
        out->ai=active;
        COPY(out->ai_text,v->ai_text);
        out->ai_speaker=v->live.ai_speaker;
        out->ai_caption_seq=v->live.ai_caption_seq;
        out->ai_phase=!s->active?XIAOTAI_UI_AI_IDLE:v->talking?XIAOTAI_UI_AI_SPEAKING:XIAOTAI_UI_AI_LISTENING;
        out->ai_vision_active=!!v->ai_vision_enabled;
        if (!s->closing && !t->count && !t->next.kind) ENABLE(AI_STOP);
    } else if (s->kind==APP_UI_ROOM) out->room=active;
    else if (s->kind==APP_UI_STREAM) {
        out->view=active;
        out->view_video=s->video && !s->private_video && !s->closing;
        out->view_talkback=s->active && s->audio_send && !s->muted && !s->closing;
        if (!s->closing && !t->count && !t->next.kind) {
            ENABLE(VIEW_CLOSE);
            if (out->view_talkback) ENABLE(VIEW_TALKBACK_STOP);
        }
    }
    describe_call(out);
    describe_binding(out);
    describe_room(out);
}
void ui_publish(UiPublication *shared)
{
    const Access *a=&terminal.auth;
    uint64_t old_book=shared->cached_book;
    ui_describe(&shared->details.live);
    xiaotai_ui_snapshot_t *state=&shared->details.live;
    state->settings_revision=state->network_revision=state->diag_revision=state->revision;
    state->recent_calls_revision=state->revision; /* no local call log */
    state->wechat_contacts_revision=state->contacts_generation;
    state->wifi_signal_bars=shared->network.signal_bars;
    shared->network.cloud_connected=state->online;
    shared->details.settings=(xiaotai_ui_settings_view_t){
        .supported_mask=(1u<<XIAOTAI_UI_SETTING_VOLUME)|(1u<<XIAOTAI_UI_SETTING_SPEAKER_ENABLED)|
                        (1u<<XIAOTAI_UI_SETTING_BRIGHTNESS),
        .volume_percent=state->volume_percent,.speaker_enabled=!state->muted,
        .brightness_percent=terminal.view.settings.brightness_percent,.saving_pending=terminal.preferences_dirty};
    shared->diag=(xiaotai_ui_diag_view_t){.uptime_s=(uint32_t)(terminal.now/1000),
        .bound=state->binding.state==XIAOTAI_UI_BOUND,.audio_ready=terminal.session.active,
        .camera_ready=terminal.session.active && terminal.session.video_send && !terminal.session.private_video};
    const Session *s=&terminal.session;
    const AppUiRoomSnapshot *room=&terminal.view.room;
    shared->member_count=shared->details.live.room_members;
    for (uint16_t i=0;i<shared->member_count;++i) {
        COPY(shared->members[i].name,room->members[i].name);
        shared->members[i].speaking=!!room->members[i].speaking;
    }
    /* Capabilities of the compiled encoder and decoder, not camera handles. */
    shared->video=(xiaotai_ui_video_view_t){.up_mask=1u<<XIAOTAI_VIDEO_H264,
        .down_mask=1u<<XIAOTAI_VIDEO_MJPEG,
        .duplex_mask=1u<<(2*(XIAOTAI_VIDEO_H264-1)+XIAOTAI_VIDEO_MJPEG-1)};
    if (s->active && !s->closing && s->video && !terminal.count) {
        if (!s->private_video && s->video_send) shared->video.up_video=XIAOTAI_VIDEO_H264;
        if (s->canvased) shared->video.down_video=XIAOTAI_VIDEO_MJPEG;
    }
    shared->guide=terminal.view.live.online && a->loaded[1] && !a->counts[1]?
        XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM:XIAOTAI_UI_WECHAT_NO_GUIDE;
    if (a->book_generation!=old_book) {
        shared->cached_book=a->book_generation;
        memset(shared->wechat,0,sizeof(shared->wechat));
        for (unsigned i=0;i<a->counts[1];++i) {
            const XtPerson *p=&a->book[1][i];
            COPY(shared->wechat[i].id,p->id);
            COPY(shared->wechat[i].contact.name,p->name);
            shared->wechat[i].contact.video_capable=1;
        }
        memset(shared->devices,0,sizeof(shared->devices));
        for (unsigned i=0;i<a->counts[0];++i) {
            const XtPerson *p=&a->book[0][i];
            xiaotai_ui_contact_t *contact=&shared->devices[i].contact;
            contact->online_known=p->online_known;
            contact->online=p->online;
            COPY(contact->name,p->name);
            COPY(shared->devices[i].id,p->id);
        }
    }
    xiaotai_identity_wipe(&shared->password,sizeof(shared->password));
    if (shared->details.live.room.state==XIAOTAI_UI_SESSION_ACTIVE && terminal.view.room.connected)
        COPY(shared->password.digits,terminal.room.local_password);
}
