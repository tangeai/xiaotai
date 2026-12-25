// SPDX-License-Identifier: MIT
/* Pending invitations have no media lease. Their stable tickets survive
 * reordering, withdrawals and retries, but never a new identity epoch. */
#include "internal.h"

static bool ended(bool wx,const char *room)
{
    Terminal *t=&terminal;
    if (!room || !*room) return false;
    for (unsigned i=0;i<12;++i)
        if (t->ended[i].expires>t->now && t->ended[i].wx==wx && !strcmp(t->ended[i].id,room)) return true;
    return false;
}
void session_mark_ended(bool wx,const char *room)
{
    Terminal *t=&terminal;
    if (!room || !*room || ended(wx,room)) return;
    unsigned i=t->next_ended++%12;
    COPY(t->ended[i].id,room);
    t->ended[i].wx=wx;
    t->ended[i].expires=t->now+120000;
}
static void decline(const XtInvite *invite,const char *reason)
{
    if (ended(invite->wx,invite->room)) return;
    session_mark_ended(invite->wx,invite->room);
    int rc;
    if (invite->wx) {
        XtLinkJob j={.op=XT_LINK_REJECT,.epoch=terminal.auth.epoch,.invite=*invite,
                     .reason=XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED};
        rc=xt_link_submit(&j);
        xiaotai_identity_wipe(&j,sizeof(j));
    } else {
        XtCloudJob q={.op=XT_C_REJECT};
        COPY(q.room,invite->room);
        COPY(q.reason,reason);
        rc=queue_cloud(&q);
    }
    if (rc) notice(NULL,"未能向对方确认拒接");
}
static void remove_ring(unsigned i)
{
    Terminal *t=&terminal;
    if (i>=t->count) return;
    --t->count;
    memmove(t->rings+i,t->rings+i+1,(t->count-i)*sizeof(Ring));
    xiaotai_identity_wipe(t->rings+t->count,sizeof(Ring));
    mark();
}
void session_cancel_pending(void)
{
    Start *n=&terminal.next;
    if (n->answer) {
        ui_call_result(n->ticket,XIAOTAI_UI_LOCAL_HANGUP);
        decline(&n->invite,"decline");
    }
    if (n->kind==APP_UI_STREAM) session_refuse(n->ticket);
    terminal_release(&n->lease,XIAOTAI_LEASE_ALL);
    xiaotai_identity_wipe(n,sizeof(*n));
    mark();
}
void session_clear_invitations(bool reject)
{
    while (terminal.count) {
        if (reject) decline(&terminal.rings[0].invite,"busy");
        remove_ring(0);
    }
}
void session_abandon(void)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (s->answer || (s->kind!=APP_UI_WECHAT && s->kind!=APP_UI_CALL)) return;
    unsigned i=t->next_abandoned++%6;
    t->abandoned[i].serial=s->serial;
    t->abandoned[i].wx=s->kind==APP_UI_WECHAT;
    COPY(t->abandoned[i].peer,s->peer);
    COPY(t->abandoned[i].call,s->call);
    t->abandoned[i].expires=t->now+120000;
    if (s->early.room[0]) decline(&s->early,"decline");
}
static bool originated_here(const XtInvite *v)
{
    char id[65];
    if (!v->wx || !v->call[0] || !v->from[0]) return false;
    return !v->sender[0] || !strcmp(v->sender,"device") ||
        (!xiaotai_identity_device_id(id,sizeof(id)) && !strcmp(v->sender,id));
}
void session_invite(const XtInvite *v)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    AppUiSession kind=v->wx?APP_UI_WECHAT:APP_UI_CALL;
    if (!v->room[0] || ended(v->wx,v->room) ||
        (s->kind==kind && !strcmp(s->room,v->room)) ||
        (t->next.kind==kind && !strcmp(t->next.invite.room,v->room))) return;
    if (originated_here(v)) {
        for (unsigned i=0;i<6;++i) {
            if (!t->abandoned[i].wx || t->abandoned[i].expires<=t->now ||
                strcmp(t->abandoned[i].peer,v->from)) continue;
            if (!strcmp(t->abandoned[i].call,v->call)) { decline(v,"decline"); return; }
        }
        if (s->kind==APP_UI_WECHAT && !s->answer && !s->closing && !s->room[0] &&
            !strcmp(s->peer,v->from)) {
            if (!s->call[0] && (!s->early.call[0] || !strcmp(s->early.call,v->call))) {
                s->early=*v;
                return;
            }
            if (!strcmp(s->call,v->call)) { session_wx(v); return; }
        }
        /* A device echo has no authority to start or replace a session. */
        if (v->sender[0]) { decline(v,"decline"); return; }
    }
    for (unsigned i=0;i<t->count;++i)
        if (v->wx==t->rings[i].invite.wx && !strcmp(v->room,t->rings[i].invite.room)) return;
    if (!t->view.live.online || t->count>=APP_UI_INCOMING_MAX || t->next.answer) {
        if (t->next.answer) ++t->next.busy;
        else if (t->count) ++t->rings[0].busy;
        mark();
        decline(v,"busy");
        return;
    }
    t->rings[t->count++]=(Ring){.invite=*v,.ticket=serial(),.expires=t->now+t->config.ring_timeout_ms};
    mark();
}
void session_invitations_action(const AppUiRequest *q)
{
    Terminal *t=&terminal;
    const XtActionScope *a=&q->action_scope;
    if (!a->pending || a->runtime_epoch!=t->auth.epoch) return;
    for (unsigned i=0;i<t->count;++i) {
        Ring *r=&t->rings[i];
        if (a->ticket_generation!=r->ticket || a->kind!=ring_scope(i).kind ||
            strcmp(a->session_id,r->invite.room)) continue;
        if (q->action==APP_UI_ACT_REJECT || r->expires<=t->now || !t->view.live.online) {
            ui_call_result(r->ticket,t->now>=r->expires?XIAOTAI_UI_RING_TIMEOUT:XIAOTAI_UI_LOCAL_REJECT);
            decline(&r->invite,"decline");
            remove_ring(i);
            return;
        }
        Start next={.kind=r->invite.wx?APP_UI_WECHAT:APP_UI_CALL,.ticket=r->ticket,
            .video=r->invite.video,.answer=true,.invite=r->invite,
            .deadline=t->now+t->config.answer_timeout_ms,.busy=r->busy+t->count-1};
        remove_ring(i);
        session_clear_invitations(true);
        session_queue(next);
        xiaotai_identity_wipe(&next,sizeof(next));
        return;
    }
}
void session_invitations_tick(void)
{
    Terminal *t=&terminal;
    for (unsigned i=t->count;i;--i) if (t->rings[i-1].expires<=t->now) {
        ui_call_result(t->rings[i-1].ticket,XIAOTAI_UI_RING_TIMEOUT);
        decline(&t->rings[i-1].invite,"timeout");
        remove_ring(i-1);
    }
    if (t->next.kind && t->next.deadline<=t->now) {
        if (t->next.answer) {
            ui_call_result(t->next.ticket,XIAOTAI_UI_ANSWER_TIMEOUT);
            decline(&t->next.invite,"timeout");
        }
        if (t->next.kind==APP_UI_STREAM) session_refuse(t->next.ticket);
        terminal_release(&t->next.lease,XIAOTAI_LEASE_ALL);
        xiaotai_identity_wipe(&t->next,sizeof(t->next));
        notice(NULL,"等待设备释放超时");
    }
}
static void withdraw(const XtInvite *v)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    if (!v->room[0]) return;
    session_mark_ended(v->wx,v->room);
    for (unsigned i=t->count;i;--i) {
        const XtInvite *r=&t->rings[i-1].invite;
        if (r->wx==v->wx && !strcmp(r->room,v->room)) {
            ui_call_result(t->rings[i-1].ticket,XIAOTAI_UI_PEER_CANCEL);
            remove_ring(i-1);
        }
    }
    if (t->next.answer && t->next.invite.wx==v->wx && !strcmp(t->next.invite.room,v->room)) {
        uint32_t ticket=t->next.ticket;
        session_cancel_pending();
        ui_call_result(ticket,XIAOTAI_UI_PEER_CANCEL);
    }
    if (s->kind==(v->wx?APP_UI_WECHAT:APP_UI_CALL) && (!strcmp(v->room,s->room) ||
        (v->wx && !strcmp(v->room,s->early.room)))) session_end(true,NULL);
}
void session_notice(const XtCloudEvent *e)
{
    Terminal *t=&terminal;
    if (e->type==XT_C_INCOMING && !e->error) session_invite(&e->invite);
    else if (e->type==XT_C_CALL_END) withdraw(&e->invite);
    else if (e->type==XT_C_RECOVER && t->auth.recover && e->serial==t->auth.recover) {
        t->auth.recover=0;
        if (!e->error && !e->caller && e->invite.room[0]) session_invite(&e->invite);
    } else if ((e->type==XT_C_CALL || e->type==XT_C_DIAL_WX) && !e->error && e->serial) {
        for (unsigned i=0;i<6;++i) {
            if (t->abandoned[i].expires<=t->now || t->abandoned[i].serial!=e->serial) continue;
            t->abandoned[i].serial=0;
            if (e->type==XT_C_DIAL_WX) COPY(t->abandoned[i].call,e->invite.call);
            else if (*e->room && !ended(false,e->room)) {
                XtCloudJob q={.op=XT_C_CANCEL};
                COPY(q.room,e->room);
                session_mark_ended(false,q.room);
                if (queue_cloud(&q)) notice(NULL,"呼叫取消失败");
            }
            break;
        }
    } else if (e->type==XT_C_REJECT && e->error) notice(NULL,"未能向对方确认拒接");
}
