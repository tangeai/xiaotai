// SPDX-License-Identifier: MIT
#include "internal.h"

/* ASR may replace an interim hypothesis. An assistant may send a sequence
 * of deltas or the accumulated text. A zero sequence carries no ordering. */
static void caption(const XtSessionMessage *e)
{
    if ((unsigned)e->speaker>=2 || !e->utterance[0] || !e->text[0]) return;
    Caption *c=&terminal.session.captions[e->speaker];
    if (strcmp(e->utterance,c->name)) {
        for (unsigned i=0;i<4;++i) if (!strcmp(e->utterance,c->retired[i])) return;
        if (c->name[0]) {
            unsigned slot=c->next++%4;
            COPY(c->retired[slot],c->name);
        }
        COPY(c->name,e->utterance);
        c->text[0]=c->last[0]=0;
        c->sequence=0;
        c->truncated=c->final=false;
    } else if (c->sequence && e->sequence<=c->sequence) return;
    else if (!e->sequence && c->last_append==e->append && c->final==e->final && !strcmp(c->last,e->text)) return;
    bool append=e->speaker && e->append && !c->final && strncmp(e->text,c->text,strlen(c->text));
    COPY(c->last,e->text);
    c->sequence=e->sequence;
    c->last_append=e->append;
    c->final=e->final;
    if (!append) {
        COPY(c->text,e->text);
        c->truncated=false;
    } else if (!c->truncated) {
        size_t n=strlen(c->text);
        c->truncated=n+strlen(e->text)>=sizeof(c->text);
        copy_text(c->text+n,sizeof(c->text)-n,e->text);
    }
    terminal.view.live.ai_speaker=e->speaker?XIAOTAI_UI_SPEAKER_ASSISTANT:XIAOTAI_UI_SPEAKER_USER;
    ++terminal.view.live.ai_caption_seq;
    COPY(terminal.view.ai_text,c->text);
    mark();
}
/* A voice command is resolved against fresh lists. A cached display name
 * is insufficient for authorization and cannot prove uniqueness. */
static bool can_call(void)
{
    Terminal *t=&terminal;
    Session *s=&t->session;
    return s->kind==APP_UI_AI && s->active && s->linked && !s->closing && !s->ending &&
        t->view.live.online && !t->auth.reset && !t->count && !t->next.kind;
}
static void reply_to_call(ContactLookup *lookup,bool accept)
{
    XtSessionMessage reply={.number_id=lookup->number_id,.video=lookup->video};
    COPY(reply.request,lookup->request);
    COPY(reply.target,lookup->target);
    if (accept) COPY(reply.source,lookup->match.wx?"wechat":"device");
    session_control(accept?XT_WC_DIAL_OK:XT_WC_DIAL_FAILED,&reply);
    if (accept) {
        lookup->accepted=true;
        lookup->deadline=terminal.now+3000;
    } else {
        notice(NULL,lookup->matches>1?"联系人重名，请手动选择":"无法确认联系人，请手动选择");
        *lookup=(ContactLookup){0};
    }
}
static void call_contact(const XtSessionMessage *e)
{
    Session *s=&terminal.session;
    ContactLookup *p=&s->lookup;
    if (!e->request[0] || !strcmp(p->request,e->request)) return;
    for (unsigned i=0;i<8;++i) if (!strcmp(s->tools[i],e->request)) return;
    unsigned slot=s->next_tool++%8;
    COPY(s->tools[slot],e->request);
    if (p->request[0] || !can_call() || !e->target[0]) {
        session_control(XT_WC_DIAL_FAILED,e);
        return;
    }
    *p=(ContactLookup){.video=e->video,.number_id=e->number_id,.deadline=terminal.now+15000};
    COPY(p->request,e->request);
    COPY(p->target,e->target);
    for (unsigned k=0;k<2;++k) {
        if (e->source[0] && strcmp(e->source,k?"wechat":"device")) continue;
        XtCloudJob q={.op=k?XT_C_WX_CONTACTS:XT_C_CONTACTS};
        COPY(q.contact_query,p->target);
        if (queue_cloud(&q)) { reply_to_call(p,false); return; }
        p->reads[k]=q.serial;
    }
    if (!p->reads[0] && !p->reads[1]) reply_to_call(p,false);
}
void conversation_contacts(const XtCloudEvent *e)
{
    ContactLookup *p=&terminal.session.lookup;
    unsigned k=e->type==XT_C_WX_CONTACTS;
    if (!e->serial || e->serial!=p->reads[k] || !can_call()) return;
    p->reads[k]=0;
    if (e->error || terminal.now>=p->deadline || e->count>XT_C_MAX_PEOPLE) {
        reply_to_call(p,false);
        return;
    }
    if (e->count) {
        p->matches+=e->count;
        p->match=e->people[0];
        if (p->match.wx!=k) { reply_to_call(p,false); return; }
    }
    if (p->reads[0] || p->reads[1]) return;
    XtPerson *m=&p->match;
    bool authorized=m->wx?(m->app[0] && m->model[0]):(!m->online_known || m->online);
    reply_to_call(p,p->matches==1 && m->id[0] && authorized);
}
void conversation_sent(const char *request)
{
    ContactLookup *p=&terminal.session.lookup;
    /* Give the reliable control reply time to leave before releasing AI. */
    if (p->accepted && !p->dial_at && !strcmp(request,p->request)) p->dial_at=terminal.now+250;
}
void conversation_tick(void)
{
    ContactLookup *p=&terminal.session.lookup;
    if (!p->request[0]) return;
    if (!can_call() || terminal.now>=p->deadline) {
        if (!p->accepted) reply_to_call(p,false);
        else *p=(ContactLookup){0};
        return;
    }
    if (p->dial_at && terminal.now>=p->dial_at) {
        ContactLookup done=*p;
        *p=(ContactLookup){0};
        dial_contact(&done.match,done.video);
    }
}
void session_conversation(const XtSessionMessage *e)
{
    Session *s=&terminal.session;
    switch (e->type) {
    case XT_W_DIAL: call_contact(e); break;
    case XT_W_CAPTION: caption(e); break;
    case XT_W_INTERRUPT:
        xt_stream_interrupt(s->generation);
        s->draining=false;
        terminal.view.talking=0;
        notice("请说话",NULL);
        break;
    case XT_W_BEGIN:
        xt_stream_round_begin(s->generation);
        s->draining=false;
        terminal.view.talking=1;
        notice("正在回复",NULL);
        break;
    case XT_W_ENDED:
    case XT_W_END:
        s->ending=e->type==XT_W_ENDED;
        xt_stream_round_end(s->generation);
        s->draining=true;
        break;
    default: break;
    }
}
