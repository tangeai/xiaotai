// SPDX-License-Identifier: MIT
/* Membership belongs to the account. Foreground participation and its
 * short-lived connection token belong to the current activity only. */
#include "internal.h"

static void update(AppUiRoomPhase phase,const char *status,int error,const char *message)
{
    AppUiRoomSnapshot *v=&terminal.view.room;
    ++v->revision;
    v->phase=phase;
    v->error_code=error;
    COPY(v->status,status);
    COPY(v->error,message);
    mark();
}
static void clear_members(void)
{
    AppUiRoomSnapshot *v=&terminal.view.room;
    v->member_count=v->total_members=v->members_truncated=0;
    memset(v->members,0,sizeof(v->members));
    terminal.view.room_members=0;
}
void room_reset(void)
{
    Terminal *t=&terminal;
    bool visible=t->room.visible;
    xiaotai_identity_wipe(&t->room,sizeof(t->room));
    t->room.visible=visible;
    t->view.room=(AppUiRoomSnapshot){.foreground=visible,.action_generation=serial()};
    t->view.room_id[0]=0;
    t->view.room_members=0;
    mark();
}
void room_stop_speaking(void)
{
    Terminal *t=&terminal;
    if (!t->view.room.talking) return;
    t->room.ptt_until=0;
    t->view.room.talking=0;
    if (t->session.kind==APP_UI_ROOM) {
        session_publish();
        session_control(XT_WC_LISTEN,NULL);
    }
    ++t->view.room.revision;
    mark();
}
/* Only a user visit/refresh or an assignment notification can request a
 * read. Reconnecting the transport and renewing presence are independent. */
static void request_assignment(void)
{
    Terminal *t=&terminal;
    if (!t->view.live.online || t->auth.reset) return;
    Room *r=&t->room;
    r->need_refresh=true;
    r->retry=0;
    if (!t->view.room.connected && !r->operation) {
        t->view.room.known=0;
        t->view.room.action_generation=serial();
        update(APP_UI_ROOM_RECOVERING,"正在同步房间",0,NULL);
    }
}
void room_visible(bool visible)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    if (r->visible==visible) return;
    t->view.room.foreground=r->visible=visible;
    if (!visible) {
        room_stop_speaking();
        if (t->session.kind==APP_UI_ROOM) session_end(false,NULL);
        if (t->next.kind==APP_UI_ROOM) session_cancel_pending();
    } else request_assignment();
    ++t->view.room.revision;
    mark();
}
static XtCloudJob presence_job(xiaotai_cloud_service_state state)
{
    Session *s=&terminal.session;
    XtCloudJob q={.op=XT_C_PRESENCE,.version=s->room_version};
    COPY(q.room,s->room);
    COPY(q.session,s->session);
    q.presence=state;
    return q;
}
static void release_presence(void)
{
    Room *r=&terminal.room;
    if (!r->suspend.op) return;
    if (terminal.now>=r->suspend_until) {
        r->suspend=(XtCloudJob){0};
        return;
    }
    if (r->suspend.serial || terminal.now<r->suspend_retry) return;
    if (queue_cloud(&r->suspend)) {
        r->suspend.serial=0;
        r->suspend_retry=terminal.now+1000;
    }
}
void room_session_ready(void)
{
    Room *r=&terminal.room;
    r->expires=terminal.now+1000LL*r->lease;
    r->join_retry=0;
    r->presence=0;
    terminal.view.room.connected=1;
    update(APP_UI_ROOM_CONNECTED,"已连接",0,NULL);
}
void room_session_ended(void)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    AppUiRoomSnapshot *v=&t->view.room;
    room_stop_speaking();
    v->connected=0;
    clear_members();
    r->suspend=presence_job(XIAOTAI_CLOUD_SERVICE_LEFT);
    r->suspend_until=r->expires>t->now?r->expires:t->now+45000;
    r->suspend_retry=0;
    release_presence();
    r->presence=0;
    r->expires=0;
    r->retry=t->now+2000;
    if (v->known && !v->pending) update(v->assigned?APP_UI_ROOM_PAUSED:APP_UI_ROOM_IDLE,
        v->assigned?"对讲已暂停":"未加入房间",0,NULL);
}
static void unknown(int error)
{
    Terminal *t=&terminal;
    if (t->session.kind==APP_UI_ROOM) session_end(false,NULL);
    t->room.created_here=t->room.protected_room=false;
    xiaotai_identity_wipe(t->room.local_password,sizeof(t->room.local_password));
    t->view.room.known=0;
    t->view.room.action_generation=serial();
    update(APP_UI_ROOM_ERROR,"房间状态未确认",error,"请返回后重新进入对讲");
}
static void set_membership(const char *id,const char *code,uint64_t version)
{
    Terminal *t=&terminal;
    AppUiRoomSnapshot *v=&t->view.room;
    Room *r=&t->room;
    bool changed=version!=r->version || strcmp(id,r->id) || strcmp(code,v->code);
    if (changed && t->session.kind==APP_UI_ROOM) session_end(false,NULL);
    if (changed) {
        r->created_here=r->protected_room=false;
        xiaotai_identity_wipe(r->local_password,sizeof(r->local_password));
        clear_members();
    }
    if (changed || !v->known || !v->action_generation) v->action_generation=serial();
    r->version=version;
    r->floor=version;
    r->need_refresh=false;
    COPY(r->id,id);
    COPY(v->code,code);
    COPY(t->view.room_id,code);
    v->assigned=id[0]!=0;
    v->known=1;
    if (v->connected) update(APP_UI_ROOM_CONNECTED,"已连接",0,NULL);
    else update(v->assigned?APP_UI_ROOM_ASSIGNED:APP_UI_ROOM_IDLE,
        v->assigned?"已加入房间":"未加入房间",0,NULL);
}
static bool apply_assignment(const XtCloudEvent *e)
{
    Room *r=&terminal.room;
    if (e->version<r->floor || e->version<r->version ||
        (e->assigned && e->version<=r->closed_version && !strcmp(e->room,r->closed_id))) {
        if (r->version<r->floor || !terminal.view.room.known) unknown(-ESTALE);
        return false;
    }
    const char *id=e->assigned?e->room:"";
    const char *code=e->assigned?e->room_code:"";
    if (r->version && e->version==r->version &&
        (strcmp(id,r->id) || strcmp(code,terminal.view.room.code))) {
        unknown(-ESTALE);
        return false;
    }
    set_membership(id,code,e->version);
    return true;
}
static void close_notice(const char *id,uint64_t version)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    if (version<r->version || version<r->floor) return;
    /* Record late closes without changing an unrelated live assignment. */
    if (version>=r->closed_version) {
        COPY(r->closed_id,id);
        r->closed_version=version;
    }
    if (!strcmp(r->id,id)) {
        set_membership("","",version);
        update(APP_UI_ROOM_IDLE,"房间已关闭",0,NULL);
    }
}
static int send_operation(XtCloudOp op,const AppUiRequest *q)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    XtCloudJob job={.op=op};
    if (op==XT_C_LEAVE) {
        COPY(job.room,r->id);
        job.version=r->version;
    } else {
        COPY(job.code,q->text);
        COPY(job.password,q->secret);
    }
    int rc=queue_cloud(&job);
    xiaotai_identity_wipe(job.password,sizeof(job.password));
    if (rc) {
        update(APP_UI_ROOM_ERROR,"请求未发送",rc,"网络繁忙，请重试");
        return rc;
    }
    if (op==XT_C_JOIN) COPY(r->requested_code,q->text);
    if (op==XT_C_CREATE) COPY(r->creating_password,q->secret);
    r->joining_protected=op==XT_C_JOIN && q->secret[0];
    r->operation=job.serial;
    r->operation_kind=op;
    t->view.room.pending=1;
    update(APP_UI_ROOM_PENDING,"正在处理房间请求",0,NULL);
    return 0;
}
void room_action(const AppUiRequest *q)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    AppUiRoomSnapshot *v=&t->view.room;
    if (q->action==APP_UI_ACT_PTT_STOP) { room_stop_speaking(); return; }
    if (!r->visible || !t->view.live.online || t->auth.reset || r->operation) return;
    if (q->action==APP_UI_ACT_ROOM_REFRESH) {
        request_assignment();
        return;
    }
    if (!v->known || r->floor>r->version) return;
    if (q->action==APP_UI_ACT_PTT_START) {
        if (!v->connected || t->session.kind!=APP_UI_ROOM || t->session.closing ||
            !action_matches(&q->action_scope) || t->count) return;
        r->ptt_until=t->now+850;
        if (v->talking) return;
        session_control(XT_WC_TALK,NULL);
        if (t->session.closing) return;
        v->talking=1;
        session_publish();
        ++v->revision;
        mark();
        return;
    }
    if (q->room_generation!=v->action_generation || strcmp(q->expected_room_code,v->code)) {
        update(APP_UI_ROOM_ERROR,"房间已更新",-ESTALE,"请重新确认房间");
        return;
    }
    bool leave=q->action==APP_UI_ACT_ROOM_LEAVE;
    bool change=q->action==APP_UI_ACT_ROOM_SWITCH;
    bool create=q->action==APP_UI_ACT_ROOM_CREATE;
    if (!!v->assigned!=(leave || change) || (!leave &&
        ((!create && (strlen(q->text)!=6 || strspn(q->text,"0123456789")!=6)) ||
        (q->secret[0] && (strlen(q->secret)!=4 || strspn(q->secret,"0123456789")!=4))))) {
        update(APP_UI_ROOM_ERROR,"房间请求无效",-EINVAL,"请检查房间号和密码");
        return;
    }
    if (leave || change) {
        room_stop_speaking();
        if (t->session.kind==APP_UI_ROOM) session_end(false,NULL);
    }
    if (!send_operation(leave || change?XT_C_LEAVE:create?XT_C_CREATE:XT_C_JOIN,q) && change)
        r->pending=*q;
}
static void operation_result(const XtCloudEvent *e)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    if (!r->operation || r->operation!=e->serial) return;
    r->operation=0;
    t->view.room.pending=0;
    bool change=r->operation_kind==XT_C_LEAVE && r->pending.action==APP_UI_ACT_ROOM_SWITCH;
    if (e->type!=r->operation_kind) {
        unknown(-ESTALE);
    } else if (e->error) {
        if (e->status>=400 && e->status<500 && e->status!=408)
            update(APP_UI_ROOM_ERROR,"房间操作未完成",e->code?e->code:e->error,"请重新确认房间号和密码");
        else unknown(e->code?e->code:e->error);
    } else if (e->type==XT_C_LEAVE) {
        if (e->version<=r->version || e->version<r->floor || (e->room[0] && strcmp(e->room,r->id))) {
            unknown(-ESTALE);
        } else {
            set_membership("","",e->version);
            if (change) (void)send_operation(XT_C_JOIN,&r->pending);
        }
    } else if (!e->assigned || !e->room[0] || !e->room_code[0] ||
               (e->type==XT_C_JOIN && strcmp(e->room_code,r->requested_code))) {
        unknown(-ESTALE);
    } else if (apply_assignment(e)) {
        r->created_here=e->type==XT_C_CREATE;
        r->protected_room=r->created_here?r->creating_password[0]!=0:r->joining_protected;
        if (r->created_here) COPY(r->local_password,r->creating_password);
    }
    if (e->type==XT_C_JOIN) r->requested_code[0]=0;
    xiaotai_identity_wipe(r->creating_password,sizeof(r->creating_password));
    xiaotai_identity_wipe(&r->pending,sizeof(r->pending));
}
void room_cloud(const XtCloudEvent *e)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    switch (e->type) {
    case XT_C_ROOM_CLOSED: close_notice(e->room,e->version); break;
    case XT_C_ROOM_CHANGE:
        if (e->version && e->version>=r->floor &&
            (e->version>r->version || (!t->view.room.known && e->version==r->version))) {
            r->floor=e->version;
            if (t->session.kind==APP_UI_ROOM) session_end(false,NULL);
            request_assignment();
        }
        break;
    case XT_C_ASSIGNMENT:
        if (!r->refresh || r->refresh!=e->serial) return;
        r->refresh=0;
        if (r->operation) return;
        if (e->error) unknown(e->code?e->code:e->error);
        else (void)apply_assignment(e);
        break;
    case XT_C_LEAVE: case XT_C_JOIN: case XT_C_CREATE: operation_result(e); break;
    case XT_C_PRESENCE:
        if (e->serial && e->serial==r->suspend.serial) {
            if (!e->error || e->code==40400 || e->code==40921) r->suspend=(XtCloudJob){0};
            else {
                r->suspend.serial=0;
                r->suspend_retry=t->now+2000;
            }
        } else if (e->serial && e->serial==r->presence) {
            /* The service retains this serial for all renewals. */
            if (!e->error) r->expires=t->now+1000LL*r->lease;
            else if (e->code==40400 || e->code==40921) unknown(e->code);
        }
        break;
    default: break;
    }
}
static void member(const XtSessionMember *m,XtSessionMessageKind kind)
{
    AppUiRoomSnapshot *v=&terminal.view.room;
    int i=0;
    while (i<v->member_count && strcmp(v->members[i].id,m->id)) ++i;
    if (kind==XT_W_LEFT) {
        if (i==v->member_count) return;
        --v->member_count;
        memmove(v->members+i,v->members+i+1,(size_t)(v->member_count-i)*sizeof(v->members[0]));
        v->members[v->member_count]=(AppUiRoomMember){0};
        if (v->total_members) --v->total_members;
        return;
    }
    if (kind==XT_W_TALK) {
        if (i<v->member_count) v->members[i].speaking=m->speaking;
        return;
    }
    if (i==v->member_count) {
        if (v->member_count==APP_UI_ROOM_MEMBERS_MAX) { v->members_truncated=1; return; }
        ++v->member_count;
        ++v->total_members;
    }
    AppUiRoomMember *a=&v->members[i];
    COPY(a->id,m->id);
    COPY(a->name,m->name);
    char id[65];
    a->online=m->online;
    a->speaking=m->speaking;
    a->is_self=!xiaotai_identity_device_id(id,sizeof(id)) && !strcmp(id,m->device);
}
void room_wire(const XtSessionMessage *e)
{
    Room *r=&terminal.room;
    if (e->type==XT_W_CLOSED) { close_notice(r->id,r->version); return; }
    AppUiRoomSnapshot *v=&terminal.view.room;
    if (e->type==XT_W_SNAPSHOT) clear_members();
    for (unsigned i=0;i<e->count && i<APP_UI_ROOM_MEMBERS_MAX;++i) member(&e->members[i],e->type);
    if (e->type==XT_W_SNAPSHOT && e->total>e->count) {
        v->members_truncated=1;
        v->total_members=(int)e->total;
    }
    terminal.view.room_members=v->total_members;
    ++v->revision;
    mark();
}
void room_tick(void)
{
    Terminal *t=&terminal;
    Room *r=&t->room;
    AppUiRoomSnapshot *v=&t->view.room;
    if (v->talking && (t->now>=r->ptt_until || !t->view.live.online)) room_stop_speaking();
    if (v->connected && r->expires && t->now>=r->expires) unknown(-ETIMEDOUT);
    if (!t->view.live.online || t->auth.reset) return;
    release_presence();
    if (v->connected && !r->presence && t->now>=r->join_retry) {
        XtCloudJob q=presence_job(XIAOTAI_CLOUD_SERVICE_JOINED);
        if (!queue_cloud(&q)) {
            r->presence=q.serial;
        } else r->join_retry=t->now+1000;
    }
    if (r->operation) return;
    if (r->need_refresh && !r->refresh) {
        r->need_refresh=false;
        XtCloudJob q={.op=XT_C_ASSIGNMENT};
        int rc=queue_cloud(&q);
        if (rc) unknown(rc);
        else r->refresh=q.serial;
    }
    if (t->now<r->retry || !r->visible || !v->known || !v->assigned ||
        r->suspend.op || r->refresh || r->need_refresh ||
        r->version<r->floor || t->count || t->next.kind || t->session.generation) return;
    update(APP_UI_ROOM_CONNECTING,"正在连接房间",0,NULL);
    session_queue((Start){.kind=APP_UI_ROOM});
}
