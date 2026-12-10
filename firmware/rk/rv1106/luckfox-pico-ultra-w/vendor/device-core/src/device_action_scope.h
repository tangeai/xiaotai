#ifndef DEVICE_ACTION_SCOPE_H
#define DEVICE_ACTION_SCOPE_H
#include "device_adapter.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

/* Product-private action envelope. DeviceProductAction and adapter V1 stay
 * unchanged. These values are never sent as an SDK/server reason or target. */
typedef struct {
    uint64_t runtime_epoch, generation, ticket_generation, media_generation;
    unsigned kind, pending;
    char session_id[128];
} DeviceActionScope;
static inline int device_action_scope_valid(const DeviceActionScope *s) {
    return s && s->runtime_epoch && s->generation && s->kind>=DEVICE_BUSINESS_STREAM &&
        s->kind<=DEVICE_BUSINESS_ROOM && s->pending<=1 &&
        memchr(s->session_id,0,sizeof(s->session_id)) &&
        (!s->pending || (s->ticket_generation && s->session_id[0] &&
         (s->kind==DEVICE_BUSINESS_CALL || s->kind==DEVICE_BUSINESS_VOIP)));
}
static inline int device_action_scope_equal(const DeviceActionScope *a,const DeviceActionScope *b) {
    return device_action_scope_valid(a) && device_action_scope_valid(b) &&
        a->runtime_epoch==b->runtime_epoch && a->generation==b->generation &&
        a->ticket_generation==b->ticket_generation && a->kind==b->kind &&
        a->pending==b->pending && !strcmp(a->session_id,b->session_id);
}
static inline int device_action_scope_sensitive(const DeviceProductAction *a) {
    return a->type==DEVICE_ACTION_ACCEPT || a->type==DEVICE_ACTION_REJECT ||
        a->type==DEVICE_ACTION_HANGUP || a->type==DEVICE_ACTION_CANCEL ||
        a->type==DEVICE_ACTION_ROOM_PTT_DOWN || a->type==DEVICE_ACTION_INTERRUPT_AI ||
        (a->type==DEVICE_ACTION_RAW_COMMAND &&
         memchr(a->raw_command,0,sizeof(a->raw_command)) &&
         (!strcmp(a->raw_command,"room leave") || !strcmp(a->raw_command,"ai vision on") ||
          !strcmp(a->raw_command,"ai vision off")));
}
static inline int device_action_scope_pack(DeviceProductAction *a,const DeviceActionScope *s) {
    if(!a || !device_action_scope_valid(s) || !device_action_scope_sensitive(a))return -EINVAL;
    snprintf(a->reason,sizeof(a->reason),"@s1:%016llx:%016llx:%016llx",
        (unsigned long long)s->runtime_epoch,(unsigned long long)s->generation,
        (unsigned long long)s->ticket_generation);
    snprintf(a->target,sizeof(a->target),"%u:%u:%016llx:%s",s->kind,s->pending,
        (unsigned long long)s->media_generation,s->session_id);
    return 0;
}
static inline int device_scope_hex(const char *p,uint64_t *out) {
    uint64_t value=0;
    for(unsigned i=0;i<16;i++) {
        unsigned char c=(unsigned char)p[i];unsigned d;
        if(c>='0'&&c<='9')d=c-'0';else if(c>='a'&&c<='f')d=c-'a'+10;else return -1;
        value=(value<<4)|d;
    }
    *out=value;return 0;
}
/* 0 = CLI/legacy, 1 = scoped, negative = malformed private envelope. */
static inline int device_action_scope_unpack(const DeviceProductAction *a,DeviceActionScope *s) {
    if(!a || !s)return -EINVAL;
    memset(s,0,sizeof(*s));
    if(strncmp(a->reason,"@s",2))return 0;
    if(!memchr(a->reason,0,sizeof(a->reason)) || !memchr(a->target,0,sizeof(a->target)) ||
       strlen(a->reason)!=54 || strncmp(a->reason,"@s1:",4) ||
       a->reason[20]!=':' || a->reason[37]!=':' || strlen(a->target)<21 ||
       a->target[1]!=':' || a->target[3]!=':' || a->target[20]!=':' ||
       a->target[0]<'1'||a->target[0]>'5'||a->target[2]<'0'||a->target[2]>'1' ||
       strlen(a->target+21)>=sizeof(s->session_id) || !device_action_scope_sensitive(a))return -EINVAL;
    s->kind=(unsigned)(a->target[0]-'0');s->pending=(unsigned)(a->target[2]-'0');
    if(device_scope_hex(a->reason+4,&s->runtime_epoch) || device_scope_hex(a->reason+21,&s->generation) ||
       device_scope_hex(a->reason+38,&s->ticket_generation) || device_scope_hex(a->target+4,&s->media_generation))return -EINVAL;
    strcpy(s->session_id,a->target+21);
    return device_action_scope_valid(s)?1:-EINVAL;
}
#endif
