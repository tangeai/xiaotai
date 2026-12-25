// SPDX-License-Identifier: MIT
#pragma once
#include "companion.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/ui_details.h"
#include "xiaotai/terminal_service.h"
#include "ui_internal.h"
#include "xiaotai/identity.h"
#include "xiaotai/stream.h"
#include "xiaotai/video_canvas.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/clock.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* All mutable fields below are private to the framework owner. UI callers
 * operate on the published snapshot and the bounded action mailbox only. */
typedef struct {
    XtInvite invite;
    uint32_t ticket,busy;
    int64_t expires;
} Ring;
typedef struct {
    AppUiSession kind;
    bool answer,video;
    uint64_t alarm_ticket;
    XtInvite invite;
    XtPerson person;
    uint32_t ticket,busy;
    int64_t deadline;
    uint32_t generation;
    xiaotai_lease_key_t lease;
} Start;
typedef struct {
    char name[104], text[512], last[512];
    bool last_append;
    uint64_t sequence;
    bool final,truncated;
    char retired[4][104];
    unsigned next;
} Caption;
typedef struct {
    char request[128], target[96];
    bool number_id,video,accepted;
    uint32_t reads[2];
    int64_t deadline,dial_at;
    unsigned matches;
    XtPerson match;
} ContactLookup;
typedef struct {
    uint32_t generation,serial,ticket,round;
    xiaotai_lease_key_t lease,camera_lease;
    AppUiSession kind;
    bool video,answer,closing,link,linked,stream,ending,audio_send,video_send,draining;
    bool remote,stop_posted,stop_media,muted,private_video;
    bool active,hold_camera,forced,canvased,defer_ai_start;
    uint64_t alarm_ticket;
    uint32_t busy,elapsed;
    xiaotai_ui_call_reason_t failure;
    int64_t deadline,heartbeat,camera_until,active_since;
    char room[128],call[128],peer[96],session[65];
    XtInvite early;
    uint32_t early_ticket;
    uint64_t room_version;
    Caption captions[2];
    char tools[8][128];
    unsigned next_tool;
    ContactLookup lookup;
} Session;
typedef struct {
    uint64_t version,floor,closed_version;
    char id[128],closed_id[128];
    uint32_t refresh,operation,presence;
    char requested_code[7];
    /* Only a code chosen for a local creation can be shown again. The
     * invitation secret is never saved once its request is enqueued. */
    char creating_password[5],local_password[5];
    int64_t retry,join_retry,expires,ptt_until;
    unsigned lease;
    XtCloudOp operation_kind;
    bool visible,need_refresh,created_here,protected_room,joining_protected;
    AppUiRequest pending;
    XtCloudJob suspend;
    int64_t suspend_retry,suspend_until;
} Room;
typedef struct {
    bool available,authenticated,broker,transport,temporary,reset,unbind,stopping,storage;
    bool reporting,want_erase,saving,bind_blocked,save_failed;
    uint32_t binding_generation,book_generation;
    uint8_t delivery;
    xiaotai_cloud_service_grant_ref grant;
    uint32_t epoch,auth_serial,book_serial[2],recover,barrier;
    int64_t retry,renew,connect_deadline;
    char fingerprint[18];
    XtPerson book[2][XT_C_MAX_PEOPLE];
    unsigned counts[2];
    bool loaded[2];
} Access;
typedef struct {
    XtTerminalConfig config;
    int64_t now;
    uint32_t timer,sequence;
    Access auth;
    Room room;
    Session session;
    Start next;
    AppUiSnapshot view;
    Ring rings[APP_UI_INCOMING_MAX];
    unsigned count;
    struct { char id[128]; int64_t expires; bool wx; } ended[12];
    unsigned next_ended;
    struct { uint32_t serial; char call[128],peer[96]; bool wx; int64_t expires; } abandoned[6];
    unsigned next_abandoned;
    bool dirty,preferences_dirty,listen_requested,speech_enabled,output_muted;
    xiaotai_ui_call_t last_call;
    uint32_t permission_binding;
    unsigned cooldown,wake_level;
    AppVisionAlarmSnapshot alarm;
    int64_t save_after;
} Terminal;
extern Terminal terminal;

static inline uint32_t serial(void)
{
    if (!++terminal.sequence) ++terminal.sequence;
    return terminal.sequence;
}
static inline void copy_text(char *dst,size_t size,const char *src)
{
    if (!size) return;
    if (!src) src="";
    size_t n=strlen(src);
    if (n>=size) {
        n=size-1;
        while (n && ((unsigned char)src[n]&0xc0)==0x80) --n;
    }
    memmove(dst,src,n);
    dst[n]=0;
}
#define COPY(dest,src) copy_text((dest),sizeof(dest),(src))
static inline void mark(void) { terminal.dirty=true; }
void notice(const char *status,const char *error);
bool action_matches(const XtActionScope *scope);
XtActionScope active_scope(void);
XtActionScope ring_scope(unsigned i);
int queue_cloud(XtCloudJob *job);
void handle_cloud(const XtCloudEvent *e);
void handle_link(const XtLinkEvent *e);
void access_tick(void);
int approval_start(uint32_t epoch,xiaotai_cloud_service_grant_ref ref);
void approval_poll(void);
void approval_cancel(void);
void access_decision(const AppUiRequest *request);
void access_reset(bool unbind,const char *reason);
void contacts_refresh(void);
void contacts_refresh_wechat(void);
const XtPerson *find_contact(const char *id,bool wx);
void dial_contact(const XtPerson *person,bool video);
void room_tick(void);
void room_visible(bool visible);
void room_cloud(const XtCloudEvent *e);
void room_wire(const XtSessionMessage *e);
void room_action(const AppUiRequest *q);
void room_stop_speaking(void);
void room_session_ready(void);
void room_session_ended(void);
void room_reset(void);
void session_cloud(const XtCloudEvent *e);
void session_link(const XtLinkEvent *e);
void session_tick(void);
void session_action(const AppUiRequest *q);
void session_end(bool remote,const char *error);
bool terminal_acquire(xiaotai_lease_key_t *key,const char *name,uint32_t generation,
                      uint32_t resources,bool preempt);
bool terminal_return_requested(xiaotai_lease_key_t key);
bool terminal_release(xiaotai_lease_key_t *key,uint32_t mask);
void session_cancel_pending(void);
void session_clear_invitations(bool reject);
void session_queue(Start start);
void session_control(XtSessionAction action,const XtSessionMessage *reply);
void session_publish(void);
void session_grant(const XtCloudEvent *e);
void session_invite(const XtInvite *invite);
void session_abandon(void);
void session_mark_ended(bool wx,const char *room);
void session_invitations_tick(void);
void session_invitations_action(const AppUiRequest *q);
void session_notice(const XtCloudEvent *e);
void session_wx(const XtInvite *invite);
void session_conversation(const XtSessionMessage *e);
void conversation_contacts(const XtCloudEvent *e);
void conversation_sent(const char *request);
void conversation_tick(void);
void session_adopt(uint32_t ticket);
void session_refuse(uint32_t ticket);
void session_transport_gone(void);
void model_publish(void);
int monitor_init(void);
void monitor_release(void);
bool monitor_busy(void);
bool monitor_can_call(uint64_t ticket,const char *peer);
void monitor_called(uint64_t ticket,bool success);
void monitor_tick(void);
void monitor_notice(void);
void monitor_reset(void);
void monitor_command(const AppUiRequest *r);
void monitor_refresh_contacts(void);
int preferences_init(void);
void preferences_tick(void);
void preferences_change(void);
void preferences_revoke_consent(void);
void preferences_release(void);

/* Only the 3.0 owner calls model_dispatch and poll. */
bool model_accepting(void);
void model_dispatch(const AppUiRequest *q);
int intents_register(void);
void intents_poll(void);
int intents_quick(const AppUiRequest *q);
void intents_release(void);
int model_quick_wechat(uint64_t owner_epoch);
int monitor_read(const AppUiRead *read);
int provisioning_read(AppNetworkSnapshot *out);
void provisioning_dispatch(const AppUiRequest *q);
void provisioning_reset(void);
