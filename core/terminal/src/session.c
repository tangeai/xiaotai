// SPDX-License-Identifier: MIT
/* Single owner for interactive sessions. No synchronous wait for network,
 * capture, playback or shutdown from the framework's scheduling task. */
#include "internal.h"
#include "xiaotai/port/sys.h"

static XtSessionKind wire_kind(AppUiSession kind)
{
    switch (kind) {
    case APP_UI_AI: return XT_W_AI;
    case APP_UI_CALL: return XT_W_CALL;
    case APP_UI_WECHAT: return XT_W_WECHAT;
    case APP_UI_ROOM: return XT_W_ROOM;
    case APP_UI_STREAM: return XT_W_VIEW;
    default: return XT_W_NONE;
    }
}
static const char *activity(AppUiSession kind)
{
    switch (kind) {
    case APP_UI_AI: return "ai";
    case APP_UI_CALL: return "call";
    case APP_UI_WECHAT: return "wechat";
    case APP_UI_ROOM: return "room";
    case APP_UI_STREAM: return "view";
    default: return "";
    }
}
static uint32_t resources(bool camera)
{
    return XIAOTAI_RESOURCE_AUDIO_IN|XIAOTAI_RESOURCE_AUDIO_OUT|XIAOTAI_RESOURCE_LINK|
        XIAOTAI_RESOURCE_SCREEN|(camera?XIAOTAI_RESOURCE_CAMERA:0);
}
static void revoked(uint32_t id,xiaotai_revoke_t reason,void *ctx)
{
    (void)reason;
    (void)ctx;
    if (id==terminal.session.lease) session_end(false,NULL);
}
void session_publish(void)
{
    Session *s=&terminal.session;
    if (!s->stream) return;
    bool on=s->linked && s->active && !s->closing;
    bool send=s->kind!=APP_UI_ROOM || terminal.view.room.talking;
    xt_stream_publish(s->generation,on && send && s->audio_send,on && s->video_send && s->video);
}
void session_control(XtSessionAction action,const XtSessionMessage *reply)
{
    Session *s=&terminal.session;
    if (!s->linked || s->closing) return;
    XtLinkJob j={.op=XT_LINK_CONTROL,.epoch=terminal.auth.epoch,.generation=s->generation,.action=action};
    if (reply) {
        j.number_id=reply->number_id;
        j.video=reply->video;
        COPY(j.request,reply->request);
        COPY(j.source,reply->source);
        COPY(j.target,reply->target);
    }
    if (xt_link_submit(&j)) session_end(false,"控制通道繁忙");
}
void session_refuse(uint32_t ticket)
{
    if (ticket) (void)xt_link_submit(&(XtLinkJob){.op=XT_LINK_REFUSE,.epoch=terminal.auth.epoch,.ticket=ticket});
}
void session_adopt(uint32_t ticket)
{
    Session *s=&terminal.session;
    XtLinkJob j={.op=XT_LINK_ADOPT,.epoch=terminal.auth.epoch,.generation=s->generation,
        .ticket=ticket,.kind=wire_kind(s->kind),.video=s->video};
    COPY(j.room,s->room);
    if (xt_link_submit(&j)) {
        session_refuse(ticket);
        if (!s->link) session_end(false,"连接繁忙");
    } else s->link=true;
}
static void inbound(uint32_t ticket)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (!ticket) return;
    if (t->auth.reset || !t->view.online || s->closing) { session_refuse(ticket); return; }
    if (s->kind==APP_UI_CALL && !s->answer && !s->link && !s->early_ticket) {
        if (s->room[0]) session_adopt(ticket);
        else s->early_ticket=ticket;
        return;
    }
    if (s->kind==APP_UI_STREAM) { session_adopt(ticket); return; }
    if (s->generation || t->next.kind || t->count) { session_refuse(ticket); return; }
    session_queue((Start){.kind=APP_UI_STREAM,.video=true,.ticket=ticket,.deadline=t->now+3000});
}
static void open_peer(XtAccessRef access)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (s->closing || s->link) return;
    if (s->answer && t->now>=s->deadline) { session_end(false,"接听超时"); return; }
    if (!access.opaque[0] || !access.opaque[1]) { session_end(false,"缺少连接凭据"); return; }
    XtLinkJob j={.op=XT_LINK_OPEN,.epoch=t->auth.epoch,.generation=s->generation,
        .kind=wire_kind(s->kind),.video=s->video || s->kind==APP_UI_AI};
    /* Dial in parallel with device handoff. The greeting is requested only
     * after the media worker has opened and primed the output. */
    s->defer_ai_start=s->kind==APP_UI_AI && xt_stream_phase()!=XT_STREAM_READY;
    j.defer_ai_start=s->defer_ai_start;
    j.access=access;
    COPY(j.room,s->room);
    int rc=xt_link_submit(&j);
    xiaotai_identity_wipe(&j,sizeof(j));
    if (rc) session_end(false,"实时连接繁忙");
    else s->link=true;
}
void session_wx(const XtInvite *v)
{
    Session *s=&terminal.session;
    COPY(s->room,v->room);
    COPY(s->call,v->call);
    /* The returned invitation may downgrade a video request to voice. */
    s->video=s->video && v->video;
    open_peer(v->access);
    mark();
}
void session_grant(const XtCloudEvent *e)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (s->kind==APP_UI_ROOM) {
        if (s->room_version!=t->room.version || strcmp(s->room,t->room.id) ||
            !t->room.visible || !t->view.room.known || !t->view.room.assigned) {
            session_end(false,NULL);
            return;
        }
        t->room.lease=e->lease_seconds?e->lease_seconds:45;
        t->room.expires=t->now+1000LL*t->room.lease;
    }
    open_peer(e->access.ref);
}
void session_cloud(const XtCloudEvent *e)
{
    Session *s=&terminal.session;
    if (!s->generation || s->closing || !e->serial || e->serial!=s->serial) {
        session_notice(e);
        return;
    }
    s->serial=0;
    if (s->alarm_ticket && e->type==XT_C_DIAL_WX) {
        monitor_called(s->alarm_ticket,!e->error);
        s->alarm_ticket=0;
    }
    if (e->error) { session_end(false,"对方未响应或服务不可用"); return; }
    switch (e->type) {
    case XT_C_DIAL_WX:
        COPY(s->call,e->invite.call);
        if (s->early.room[0]) {
            XtInvite early=s->early;
            xiaotai_identity_wipe(&s->early,sizeof(s->early));
            session_invite(&early);
            xiaotai_identity_wipe(&early,sizeof(early));
        }
        break;
    case XT_C_CALL:
        COPY(s->room,e->room);
        if (s->early_ticket) {
            uint32_t ticket=s->early_ticket;
            s->early_ticket=0;
            session_adopt(ticket);
        }
        break;
    case XT_C_ANSWER: case XT_C_AI: case XT_C_ROOM_TOKEN: session_grant(e); break;
    default: session_end(false,"会话响应异常"); break;
    }
    mark();
}
void session_queue(Start start)
{
    Terminal *t=&terminal;
    if (t->auth.reset || !t->view.online || !start.kind || t->next.answer) return;
    if (t->next.kind==APP_UI_STREAM) session_refuse(t->next.ticket);
    if (!start.deadline) start.deadline=t->now+6000;
    t->next=start;
    t->auth.recover=0;
    if (t->session.generation) session_end(false,NULL);
    mark();
}
void dial_contact(const XtPerson *person,bool video)
{
    if (!person || !person->id[0] || (person->wx && (!person->app[0] || !person->model[0]))) {
        notice(NULL,"联系人资料不完整");
        return;
    }
    session_queue((Start){.kind=person->wx?APP_UI_WECHAT:APP_UI_CALL,.person=*person,.video=video});
}
static void start_media(void);
static void begin(const Start *start,uint32_t lease,uint32_t generation)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    AppUiSnapshot *v=&t->view;
    *s=(Session){.generation=generation,.lease=lease,.kind=start->kind,.video=start->video,
        .hold_camera=start->video,.answer=start->answer,.alarm_ticket=start->alarm_ticket,
        .ticket=start->ticket,.busy=start->busy,.deadline=start->answer?start->deadline:t->now+30000};
    v->session=s->kind;
    v->media_generation=s->generation;
    v->connected=v->talking=v->microphone_muted=v->camera_muted=0;
    v->peer[0]=0;
    notice("正在连接",NULL);
    XtCloudJob q={.video=s->video,.person=start->person};
    switch (s->kind) {
    case APP_UI_AI:
        v->ai_session_epoch=s->generation;
        v->ai_text[0]=0;
        v->ai_speaker=APP_UI_SPEAKER_NONE;
        /* The lease is ours. Open audio in parallel with access and dialing.
         * Both transmit gates stay shut until the confirmed link is active. */
        start_media();
        if (s->closing) return;
        q.op=XT_C_AI;
        break;
    case APP_UI_ROOM:
        COPY(s->room,t->room.id);
        s->room_version=t->room.version;
        snprintf(s->session,sizeof(s->session),"%08x%08x%08x%08x",(unsigned)xiaotai_random(),
            (unsigned)xiaotai_random(),(unsigned)xiaotai_random(),(unsigned)generation);
        COPY(q.session,s->session);
        COPY(q.room,s->room);
        q.version=s->room_version;
        q.op=XT_C_ROOM_TOKEN;
        break;
    case APP_UI_STREAM:
        session_adopt(start->ticket);
        return;
    case APP_UI_CALL: case APP_UI_WECHAT:
        if (start->answer) {
            const XtInvite *invite=&start->invite;
            COPY(v->peer,invite->name[0]?invite->name:invite->from);
            COPY(s->peer,invite->from);
            if (invite->wx) { session_wx(invite); return; }
            COPY(s->room,invite->room);
            COPY(q.room,invite->room);
            COPY(q.person.id,invite->from);
            q.op=XT_C_ANSWER;
        } else {
            COPY(v->peer,start->person.name);
            COPY(s->peer,start->person.id);
            q.op=s->kind==APP_UI_WECHAT?XT_C_DIAL_WX:XT_C_CALL;
            notice("正在呼叫",NULL);
        }
        break;
    default: session_end(false,"无效的会话"); return;
    }
    if (queue_cloud(&q)) session_end(false,"网络繁忙，请稍后重试");
    else s->serial=q.serial;
}
static void start_pending(void)
{
    Terminal *t=&terminal;
    Start *n=&t->next;
    if (!n->kind || !t->view.online || t->auth.reset || t->session.generation) return;
    if (n->kind==APP_UI_ROOM && (!t->room.visible || !t->view.room.known || !t->view.room.assigned ||
        t->room.operation || t->count)) { *n=(Start){0}; return; }
    if (n->alarm_ticket && !monitor_can_call(n->alarm_ticket,n->person.id)) {
        monitor_called(n->alarm_ticket,false);
        session_cancel_pending();
        return;
    }
    uint32_t lease=0,generation=serial();
    xiaotai_activity_t intent={.name=activity(n->kind),.resources=resources(n->video),
        .generation=generation,.revoked=revoked};
    if (xiaotai_activity_begin(&intent,&lease)) return;
    Start start=*n;
    xiaotai_identity_wipe(n,sizeof(*n));
    begin(&start,lease,generation);
    xiaotai_identity_wipe(&start,sizeof(start));
}
static void media_ready(void)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    s->deadline=0;
    s->active=true;
    s->active_since=t->now;
    s->heartbeat=t->now+15000;
    t->view.connected=1;
    if (s->kind==APP_UI_ROOM) room_session_ready();
    session_publish();
    if (s->video) xt_stream_key(s->generation);
    if (s->kind!=APP_UI_AI || !t->view.talking)
        notice(s->kind==APP_UI_AI?"请说话":s->kind==APP_UI_ROOM?"已加入对讲":"已连接",NULL);
}
static int canvas_kind(const Session *s)
{
    return s->kind==APP_UI_WECHAT?XT_VIDEO_WECHAT:XT_VIDEO_CALL;
}
static void start_media(void)
{
    Session *s=&terminal.session;
    if (s->stream || s->closing) return;
    if (s->answer && terminal.now>=s->deadline) { session_end(false,"接听超时"); return; }
    if (s->video && (s->kind==APP_UI_WECHAT || s->kind==APP_UI_CALL)) {
        bool wx=s->kind==APP_UI_WECHAT;
        if (app_video_reset_fitted(canvas_kind(s),s->generation,wx?90:0,wx?APP_VIDEO_FIT_COVER:APP_VIDEO_FIT_CONTAIN)) {
            s->failure=XIAOTAI_UI_MEDIA_FAILED;
            session_end(false,"视频画面不可用");
            return;
        }
        s->canvased=true;
    }
    xt_stream_config_t config={.generation=s->generation,.volume=terminal.output_muted?0:terminal.view.volume,
        .opus=s->kind==APP_UI_AI,.buffered=s->kind==APP_UI_AI,
        .four_three=s->kind==APP_UI_WECHAT};
    if (xt_stream_begin(&config)) {
        s->failure=XIAOTAI_UI_MEDIA_FAILED;
        session_end(false,"无法启动音视频");
        return;
    }
    s->stream=true;
    /* Keep the full connection budget while AI is still dialing. */
    if (s->linked && !s->answer) s->deadline=terminal.now+9000;
}
void session_link(const XtLinkEvent *e)
{
    Session *s=&terminal.session;
    if (e->type==XT_LE_INBOUND) { inbound(e->ticket); return; }
    if (!s->generation || s->generation!=e->generation) return;
    if (e->type==XT_LE_RELEASED) {
        s->link=false;
        if (!s->closing) session_end(true,NULL);
        return;
    }
    if (s->closing) return;
    switch (e->type) {
    case XT_LE_READY: case XT_LE_SUBSCRIPTION:
        if (s->defer_ai_start) return;
        s->audio_send=e->audio;
        s->video_send=e->video;
        if (e->type==XT_LE_READY) {
            if (!s->linked && s->kind==APP_UI_AI && s->deadline>terminal.now+9000)
                s->deadline=terminal.now+9000;
            s->linked=true;
            start_media();
            mark();
        }
        session_publish();
        break;
    case XT_LE_KEY: if (s->stream) xt_stream_key(s->generation); break;
    case XT_LE_DIAL_REPLY_SENT:
        if (s->kind==APP_UI_AI && s->linked) conversation_sent(e->wire.request);
        break;
    case XT_LE_FAILED: session_end(true,"实时连接已断开"); break;
    case XT_LE_MESSAGE:
        /* READY, the entire greeting and END can precede the next tick
         * that marks the running stream active. Let that stream drain. */
        if (e->wire.type==XT_W_ENDED && !(s->kind==APP_UI_AI && s->linked && s->stream)) session_end(true,NULL);
        else if (s->kind==APP_UI_ROOM) room_wire(&e->wire);
        else if (s->kind==APP_UI_AI && s->linked) {
            /* A queued BEGIN from before a local interrupt cannot reopen
             * playout. Both owners count each local and peer cut once. */
            XtSessionMessageKind type=e->wire.type;
            if (type==XT_W_INTERRUPT) {
                ++s->round;
                session_conversation(&e->wire);
                XtLinkJob ack={.op=XT_LINK_ROUND_APPLIED,.epoch=terminal.auth.epoch,
                               .generation=s->generation,.round=e->round};
                if (xt_link_submit(&ack)) session_end(false,"控制通道繁忙");
            } else if (type==XT_W_ENDED || e->round==s->round) {
                session_conversation(&e->wire);
            }
        }
        break;
    default: break;
    }
}
void session_transport_gone(void)
{
    Session *s=&terminal.session;
    if (!s->generation) return;
    s->link=false;
    session_end(true,NULL);
}
void session_end(bool remote,const char *error)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (!s->generation || s->closing) return;
    if (s->kind==APP_UI_CALL || s->kind==APP_UI_WECHAT) {
        xiaotai_ui_call_reason_t reason=s->failure;
        if (!reason && s->answer && s->deadline && t->now>=s->deadline) reason=XIAOTAI_UI_ANSWER_TIMEOUT;
        if (!reason && error) reason=XIAOTAI_UI_CLOUD_FAILED;
        if (!reason && remote) reason=s->active?XIAOTAI_UI_PEER_HANGUP:
            s->answer?XIAOTAI_UI_PEER_CANCEL:XIAOTAI_UI_PEER_REJECT;
        ui_call_result(s->answer?s->ticket:s->generation,reason?reason:XIAOTAI_UI_LOCAL_HANGUP);
        t->last_call.busy_rejects=s->busy;
    }
    s->closing=true;
    if (s->alarm_ticket) monitor_called(s->alarm_ticket,false);
    s->remote=remote;
    s->deadline=t->now+5500;
    session_publish();
    if (s->early_ticket) session_refuse(s->early_ticket);
    session_abandon();
    if (s->kind==APP_UI_CALL && s->room[0] && !remote) {
        XtCloudJob q={.op=s->linked?XT_C_HANGUP:s->answer?XT_C_REJECT:XT_C_CANCEL};
        COPY(q.room,s->room);
        if (queue_cloud(&q) && !error) error="未能通知对方挂断";
    }
    if (s->kind==APP_UI_CALL || s->kind==APP_UI_WECHAT)
        session_mark_ended(s->kind==APP_UI_WECHAT,s->room);
    if (s->kind==APP_UI_ROOM) room_session_ended();
    t->view.connected=t->view.talking=0;
    t->view.ai_vision_enabled=0;
    notice("正在结束",error);
}
static void release(void)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (s->link) {
        if (!s->stop_posted) {
            XtLinkJob q={.op=XT_LINK_CLOSE,.epoch=t->auth.epoch,.generation=s->generation,.remote=s->remote};
            s->stop_posted=!xt_link_submit(&q);
        }
        if (t->now>=s->deadline && !s->forced) {
            if (!xt_link_submit(&(XtLinkJob){.op=XT_LINK_LOGOUT,.epoch=t->auth.epoch})) {
                s->forced=true;
                access_reset(false,"实时连接释放超时");
            }
        }
        return;
    }
    /* The transport no longer holds a loan on any packet. */
    if (!s->stop_media) {
        if (s->canvased) app_video_flush(canvas_kind(s),s->generation);
        if (s->stream) xt_stream_end(s->generation);
        s->stop_media=true;
    }
    if (s->stream && xt_stream_phase()!=XT_STREAM_IDLE) return;
    if (s->camera_lease) xiaotai_activity_end(s->camera_lease);
    uint32_t lease=s->lease;
    xiaotai_identity_wipe(s,sizeof(*s));
    t->view.session=APP_UI_IDLE;
    t->view.media_generation=0;
    t->view.microphone_muted=t->view.camera_muted=0;
    t->view.peer[0]=0;
    if (!t->auth.reset) COPY(t->view.status,t->view.online?"设备已在线":"正在重新连接");
    xiaotai_activity_end(lease);
    mark();
}
static void stop_ai_camera(void)
{
    Session *s=&terminal.session;
    s->camera_until=0;
    terminal.view.ai_vision_enabled=s->video=false;
    session_publish();
    mark();
}
static void camera_revoked(uint32_t id,xiaotai_revoke_t reason,void *ctx)
{
    (void)reason;
    (void)ctx;
    if (id==terminal.session.camera_lease) stop_ai_camera();
}
static void ai_camera_tick(void)
{
    Session *s=&terminal.session;
    if (s->camera_until) {
        if (terminal.now>=s->camera_until) {
            s->camera_until=0;
            notice(NULL,"视频识别暂不可用");
            return;
        }
        /* The audio lease survives. Let the arbiter revoke any lower-priority
         * camera lease and wait for the previous worker to return its frame. */
        if (!s->hold_camera && !s->camera_lease) {
            xiaotai_activity_t capture={.name="ai-camera",.generation=s->generation,
                .resources=XIAOTAI_RESOURCE_CAMERA,.revoked=camera_revoked};
            if (xiaotai_activity_begin(&capture,&s->camera_lease)) return;
        }
        s->camera_until=0;
        terminal.view.ai_vision_enabled=s->video=true;
        session_publish();
        xt_stream_key(s->generation);
        mark();
    } else if (!s->video && (s->camera_lease || s->hold_camera) && xt_stream_camera_idle(s->generation)) {
        if (s->camera_lease) {
            xiaotai_activity_end(s->camera_lease);
            s->camera_lease=0;
        }
        if (s->hold_camera && !xiaotai_activity_resize(s->lease,resources(false))) s->hold_camera=false;
    }
}
void session_tick(void)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    session_invitations_tick();
    if (s->generation && !s->closing) {
        if (s->deadline && t->now>=s->deadline) session_end(false,s->answer?"接听超时":"连接超时");
        else if (s->stream && xt_stream_phase()==XT_STREAM_FAILED) {
            s->failure=XIAOTAI_UI_MEDIA_FAILED;
            session_end(false,"音视频设备异常");
        }
        else if (s->defer_ai_start && s->link && xt_stream_phase()==XT_STREAM_READY) {
            XtLinkJob start={.op=XT_LINK_CONTROL,.epoch=t->auth.epoch,.generation=s->generation,
                .kind=XT_W_AI,.action=XT_WC_START};
            /* A busy owner can be retried within the existing connect budget. */
            if (!xt_link_submit(&start)) s->defer_ai_start=false;
        }
        else if (s->linked && s->stream && !s->active && xt_stream_phase()==XT_STREAM_READY) media_ready();
        else if (s->active && s->kind==APP_UI_AI) {
            ai_camera_tick();
            if (t->now>=s->heartbeat) {
                session_control(XT_WC_PING,NULL);
                s->heartbeat=t->now+15000;
            }
            if (s->draining && xt_stream_drained(s->generation)) {
                s->draining=false;
                t->view.talking=0;
                if (s->ending) session_end(true,NULL);
                else notice("请说话",NULL);
            }
            if (!s->closing) conversation_tick();
        }
    }
    if (s->active && !s->closing) {
        uint32_t elapsed=(uint32_t)((t->now-s->active_since)/1000);
        if (elapsed!=s->elapsed) { s->elapsed=elapsed; mark(); }
    }
    if (s->closing) release();
    start_pending();
}
static void privacy(const AppUiRequest *q)
{
    Session *s=&terminal.session;
    if (s->kind!=APP_UI_CALL && s->kind!=APP_UI_WECHAT && s->kind!=APP_UI_STREAM) return;
    if (!s->active || s->closing || q->media_generation!=s->generation) return;
    bool mic=q->action==APP_UI_ACT_MICROPHONE_MUTE?!!q->value:s->muted;
    bool camera=q->action==APP_UI_ACT_CAMERA_MUTE?!!q->value:s->private_video;
    if (camera && !s->video) return;
    if (xt_stream_privacy(s->generation,mic,camera)) { notice(NULL,"静音操作失败"); return; }
    terminal.view.microphone_muted=s->muted=mic;
    terminal.view.camera_muted=s->private_video=camera;
    mark();
}
void session_action(const AppUiRequest *q)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (q->action==APP_UI_ACT_ACCEPT || q->action==APP_UI_ACT_REJECT) {
        session_invitations_action(q);
        return;
    }
    if (q->action==APP_UI_ACT_HANGUP) {
        const XtActionScope *a=&q->action_scope;
        if (a->pending==2 && a->runtime_epoch==t->auth.epoch && t->next.answer &&
            t->next.ticket==a->ticket_generation && !strcmp(t->next.invite.room,a->session_id)) session_cancel_pending();
        else if (action_matches(a)) session_end(false,NULL);
        return;
    }
    if (q->action==APP_UI_ACT_CAMERA_MUTE || q->action==APP_UI_ACT_MICROPHONE_MUTE) {
        privacy(q);
        return;
    }
    if (t->count || t->next.kind || t->auth.reset || !t->view.online || s->closing) return;
    switch (q->action) {
    case APP_UI_ACT_AI_START:
        if (s->kind==APP_UI_IDLE || s->kind==APP_UI_ROOM || s->kind==APP_UI_STREAM)
            session_queue((Start){.kind=APP_UI_AI});
        break;
    case APP_UI_ACT_AI_INTERRUPT:
        if (s->kind==APP_UI_AI && s->active && action_matches(&q->action_scope)) {
            ++s->round;
            xt_stream_interrupt(s->generation);
            /* A terminal end has no next turn. Cut the tail and release. */
            if (s->ending) { session_end(true,NULL); break; }
            s->draining=false;
            t->view.talking=0;
            session_control(XT_WC_INTERRUPT,NULL);
            notice("请说话",NULL);
        }
        break;
    case APP_UI_ACT_AI_VISION:
        if (s->kind!=APP_UI_AI || !s->active || !action_matches(&q->action_scope)) break;
        if (!q->value) stop_ai_camera();
        else if (!s->video && !s->camera_until) s->camera_until=t->now+4000;
        break;
    case APP_UI_ACT_CALL: case APP_UI_ACT_WXCALL: {
        bool wx=q->action==APP_UI_ACT_WXCALL;
        if (s->kind==APP_UI_CALL || s->kind==APP_UI_WECHAT) break;
        if (q->contact_owner_epoch!=t->view.contact_owner_epoch || q->index<0 ||
            (unsigned)q->index>=t->auth.counts[wx] || !q->text[0] ||
            strcmp(t->auth.book[wx][q->index].id,q->text)) {
            notice(NULL,"联系人有变化，请重新选择");
            return;
        }
        dial_contact(find_contact(q->text,wx),q->video!=0);
        break;
    }
    default: break;
    }
}
