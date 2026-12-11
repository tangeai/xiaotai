/* Application protocol guards. MIT; see ../LICENSE. */
#include "device_protocol.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const cJSON *item(const cJSON *o, const char *key) {
    return cJSON_GetObjectItemCaseSensitive(o, key);
}
static const char *string(const cJSON *o) {
    return cJSON_IsString(o) ? o->valuestring : NULL;
}
static int text_ok(const char *s, size_t limit) {
    if (!s || !*s || strlen(s) >= limit) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (*p < 32 || *p == 127) return 0;
    return 1;
}
static int unique_keys(const cJSON *o) {
    for (const cJSON *a = o->child; a; a = a->next) {
        if (cJSON_IsObject(o))
            for (const cJSON *b = a->next; b; b = b->next)
                if (a->string && b->string && !strcmp(a->string, b->string))
                    return 0;
        if ((cJSON_IsObject(a) || cJSON_IsArray(a)) && !unique_keys(a)) return 0;
    }
    return 1;
}
cJSON *device_protocol_parse(const char *data, size_t length) {
    if (!data || !length || length > DEVICE_PROTOCOL_MAX_JSON ||
        memchr(data, '\0', length)) return NULL;
    /* Bound parser recursion before cJSON allocates a tree; reject embedded
     * NUL escapes, which otherwise silently truncate C string comparisons. */
    int depth = 0, quoted = 0, escape = 0;
    for (size_t i = 0; i < length; ++i) {
        char c = data[i];
        if (quoted) {
            if (escape) {
                if (c == 'u' && i + 4 < length && !memcmp(data+i+1,"0000",4)) return NULL;
                escape = 0;
            } else if (c == '\\') escape = 1;
            else if (c == '"') quoted = 0;
        } else if (c == '"') quoted = 1;
        else if (c == '{' || c == '[') { if (++depth > 16) return NULL; }
        else if (c == '}' || c == ']') { if (--depth < 0) return NULL; }
    }
    if (depth || quoted || escape) return NULL;
    char *copy = malloc(length + 1);
    if (!copy) return NULL;
    memcpy(copy, data, length); copy[length] = 0;
    const char *end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(copy, length + 1, &end, 1);
    free(copy);
    if (root && (!cJSON_IsObject(root) || !unique_keys(root))) {
        cJSON_Delete(root); root = NULL;
    }
    return root;
}
int device_protocol_rpc(const cJSON *root) {
    const char *version = string(item(root, "jsonrpc"));
    return cJSON_IsObject(root) && version && !strcmp(version,"2.0");
}
static int json_unsigned_integer(const cJSON *value, uint64_t *out) {
    if(!cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
       value->valuedouble<0 || value->valuedouble>9007199254740991.0 ||
       floor(value->valuedouble)!=value->valuedouble) return 0;
    *out=(uint64_t)value->valuedouble;return 1;
}
int64_t device_protocol_assignment_version(const cJSON *object) {
    uint64_t version;
    return json_unsigned_integer(item(object, "assignment_version"), &version) ? (int64_t)version : -1;
}
static int caption_utf8(const char *text) {
    const unsigned char *p=(const unsigned char *)text;
    while(*p) {
        unsigned count=0;uint32_t code=0,minimum=0;
        if(*p<0x80) { if((*p<32 && *p!='\n' && *p!='\t') || *p==127) return 0; ++p;continue; }
        if(*p>=0xc2 && *p<=0xdf) { count=1;code=*p&31;minimum=0x80; }
        else if(*p>=0xe0 && *p<=0xef) { count=2;code=*p&15;minimum=0x800; }
        else if(*p>=0xf0 && *p<=0xf4) { count=3;code=*p&7;minimum=0x10000; }
        else return 0;
        ++p;
        for(unsigned i=0;i<count;++i,++p) { if((*p&0xc0)!=0x80) return 0;code=(code<<6)|(*p&63); }
        if(code<minimum || code>0x10ffff || (code>=0xd800 && code<=0xdfff)) return 0;
    }
    return 1;
}
static void caption_merge(DeviceAiCaptionGroup *group, const char *text, int mode) {
    if(!mode) { group->text[0]=0;group->truncated=0; }
    if(group->truncated) return;
    size_t used=strlen(group->text),length=strlen(text),available=sizeof(group->text)-1-used;
    if(length<=available) { memcpy(group->text+used,text,length+1);return; }
    /* Reserve one UTF-8 ellipsis and never append later deltas after dropping
     * a middle fragment. Sequence numbers still advance until the next full
     * replacement or utterance. */
    size_t total=sizeof(group->text)-1-3;
    if(used>total) {
        while(total && ((unsigned char)group->text[total]&0xc0)==0x80) --total;
        used=total;
    }
    size_t take=total-used;
    while(take && ((unsigned char)text[take]&0xc0)==0x80) --take;
    memcpy(group->text+used,text,take);
    memcpy(group->text+used+take,"\xe2\x80\xa6",4);group->truncated=1;
}
static uint64_t caption_fingerprint(const char *text,int mode,int final) {
    uint64_t hash=1469598103934665603ULL;
    for(const unsigned char *p=(const unsigned char *)text;*p;++p) { hash^=*p;hash*=1099511628211ULL; }
    hash^=(unsigned)mode;hash*=1099511628211ULL;hash^=(unsigned)final;
    return hash;
}
int device_protocol_caption_diagnostic(const cJSON *root, DeviceAiCaptionState *state,
                            int *caption_type, const char **text, const char **reason) {
    if(reason) *reason="unrelated";
    const char *method=string(item(root,"method"));
    if(!method || strcmp(method,"caption")) return 0;
    if(reason) *reason="invalid_fields";
    const cJSON *params=item(root,"params");
    const char *body=string(item(params,"text"));
    const cJSON *final=item(params,"is_final"),*utterance=item(params,"utterance_id");
    uint64_t type,mode,sequence,id_number;
    if(!state || !caption_type || !text || !device_protocol_rpc(root) || item(root,"id") ||
       !cJSON_IsObject(params) || !body || !caption_utf8(body) ||
       !json_unsigned_integer(item(params,"caption_type"),&type) || type>1 ||
       !json_unsigned_integer(item(params,"mode"),&mode) || mode>1 || !cJSON_IsBool(final) ||
       !json_unsigned_integer(item(params,"seq_num"),&sequence)) return -1;
    char key[100];
    if(json_unsigned_integer(utterance,&id_number)) snprintf(key,sizeof(key),"n:%.0f",utterance->valuedouble);
    else {
        const char *id=string(utterance);
        if(!text_ok(id,sizeof(key)-2) || !caption_utf8(id)) return -1;
        snprintf(key,sizeof(key),"s:%s",id);
    }
    DeviceAiCaptionGroup *group=&state->group[type];
    uint64_t fingerprint=caption_fingerprint(body,(int)mode,cJSON_IsTrue(final));
    if(!group->present || strcmp(group->utterance,key)) {
        for(unsigned i=0;i<DEVICE_AI_CAPTION_HISTORY;++i)
            if(!strcmp(state->retired[type][i],key)) { if(reason)*reason="retired_utterance"; return 0; }
        if(group->present) {
            unsigned slot=state->retired_next[type]++%DEVICE_AI_CAPTION_HISTORY;
            memcpy(state->retired[type][slot],group->utterance,sizeof(group->utterance));
        }
        memset(group,0,sizeof(*group));memcpy(group->utterance,key,strlen(key)+1);group->present=1;
    } else {
        /* Live service sends seq_num=0 on every ASR hypothesis and TTS
         * sentence. It is an unavailable counter, not a duplicate marker.
         * Preserve ordering when the service supplies positive counters. */
        if(group->sequence && sequence<=group->sequence) {
            if(reason) *reason="duplicate_or_old_sequence";
            return 0;
        }
        if(!sequence && group->last_fingerprint==fingerprint) {
            if(reason) *reason="duplicate_payload";
            return 0;
        }
    }
    /* Official ESP32 integration treats ASR mode=1 as the latest complete
     * hypothesis. A final TTS sentence does not close its utterance ID: more
     * sentences with the same ID and seq=0 follow in the actual service.
     * https://github.com/tangeai/xiaotai/blob/main/firmware/esp-idf/esp32p4/
     * waveshare-touch-lcd-43c/main/services/ai_chat.c */
    if(!group->segment || group->final) {
        /* Internal sentence identity distinguishes an updated hypothesis from
         * the next final sentence even when the service reuses UID/seq=0. */
        if(state->next_segment==UINT64_MAX) { if(reason)*reason="segment_exhausted"; return 0; }
        group->segment=++state->next_segment;
    }
    if(group->final) { group->text[0]=0;group->truncated=0; }
    int merge_mode=type==0?0:(int)mode;
    if(merge_mode && !strncmp(body,group->text,strlen(group->text))) merge_mode=0;
    group->sequence=sequence;group->final=cJSON_IsTrue(final);group->last_fingerprint=fingerprint;
    caption_merge(group,body,merge_mode);
    *caption_type=(int)type;*text=group->text;
    if(reason) *reason=group->truncated?"accepted_truncated":"accepted";
    return 1;
}
int device_protocol_caption(const cJSON *root, DeviceAiCaptionState *state,
                            int *caption_type, const char **text) {
    return device_protocol_caption_diagnostic(root,state,caption_type,text,NULL);
}
int device_protocol_id(const cJSON *root, char *out, size_t capacity) {
    const cJSON *id = item(root,"id");
    if (!id || !out || !capacity) return 0;
    if (cJSON_IsNumber(id)) {
        if (!isfinite(id->valuedouble) || fabs(id->valuedouble) > 9007199254740991.0 ||
            floor(id->valuedouble) != id->valuedouble) return 0;
    } else if (!text_ok(string(id), 96)) return 0;
    char *json = cJSON_PrintUnformatted(id);
    if (!json) return 0;
    int valid = strlen(json) < capacity;
    if (valid) memcpy(out, json, strlen(json)+1);
    free(json);
    return valid;
}
static int audio_equal(const cJSON *audio, const char *expected, int rate) {
    const char *codec = string(item(audio,"codec"));
    const cJSON *sr = item(audio,"sample_rate"), *ch = item(audio,"channels");
    if (!codec || !expected) return 0;
    if (!strcmp(codec,"g711a")) codec = "alaw";
    return cJSON_IsObject(audio) && !strcmp(codec,expected) &&
        cJSON_IsNumber(sr) && sr->valuedouble == rate &&
        cJSON_IsNumber(ch) && ch->valuedouble == 1;
}
int device_protocol_start_reply(const cJSON *root, const char *request_id,
    const char *up, const char *down, int rate, char *sid, size_t cap) {
    const char *id = string(item(root,"id"));
    if (!request_id || !*request_id || !id || strcmp(id,request_id)) return 0;
    const cJSON *result = item(root,"result");
    if (!device_protocol_rpc(root) || item(root,"method") || item(root,"error") ||
        !cJSON_IsObject(result)) return -1;
    const char *session = string(item(result,"session_id"));
    if (!text_ok(session,cap) ||
        !audio_equal(item(result,"input_audio"),up,rate) ||
        !audio_equal(item(result,"output_audio"),down,rate)) return -1;
    memcpy(sid,session,strlen(session)+1);
    return 1;
}
const char *device_protocol_call_request(const cJSON *root, AiCallRequest *out) {
    memset(out,0,sizeof(*out));
    if (!device_protocol_rpc(root) || !device_protocol_id(root,out->id_json,sizeof(out->id_json)))
        return "invalid_params";
    const char *method = string(item(root,"method"));
    const cJSON *params = item(root,"params");
    const char *action = string(item(params,"action"));
    if (!method || strcmp(method,"device_action") || !cJSON_IsObject(params)) return "invalid_params";
    if (!action || strcmp(action,"call_contact")) return "unsupported";
    const cJSON *data = item(params,"data");
    if (!cJSON_IsObject(data)) return "invalid_params";
    const char *target = string(item(data,"target"));
    const cJSON *ct = item(data,"contact_type"), *mt = item(data,"call_type");
    const char *scope = ct ? string(ct) : "", *media = mt ? string(mt) : "video";
    if (!text_ok(target,sizeof(out->target)) || !scope || !media ||
        (*scope && strcmp(scope,"wechat") && strcmp(scope,"device")) ||
        (strcmp(media,"video") && strcmp(media,"audio"))) return "invalid_params";
    memcpy(out->target,target,strlen(target)+1);
    memcpy(out->contact_type,scope,strlen(scope)+1);
    memcpy(out->call_type,media,strlen(media)+1);
    return NULL;
}
const char *device_protocol_resolve_contact(const cJSON *contacts,
    const AiCallRequest *request, cJSON **contact_out) {
    *contact_out = NULL;
    if (!cJSON_IsArray(contacts) || cJSON_GetArraySize(contacts) > 256)
        return "contacts_unavailable";
    const cJSON *selected = NULL;
    for (const cJSON *c = contacts->child; c; c = c->next) {
        const char *wx = string(item(c,"wx_open_id"));
        int wechat = wx && *wx;
        if (*request->contact_type &&
            strcmp(request->contact_type,wechat?"wechat":"device")) continue;
        const char *id = wechat ? wx : string(item(c,"device_id"));
        if (!text_ok(id,256)) continue;
        int match = !strcmp(id,request->target);
        static const char *names[] = {"remark","device_name","name","nickname","nick_name"};
        for (size_t i=0; i<sizeof(names)/sizeof(names[0]); ++i) {
            const char *name = string(item(c,names[i]));
            if (name && !strcmp(name,request->target)) match = 1;
        }
        if (!match) continue;
        if (selected) return "ambiguous_contact";
        selected = c;
    }
    if (!selected) return "contact_not_found";
    const cJSON *online = item(selected,"online");
    if (!item(selected,"wx_open_id") && online && !cJSON_IsTrue(online))
        return "contact_offline";
    *contact_out = cJSON_Duplicate(selected,1);
    return *contact_out ? NULL : "out_of_memory";
}
static int b64val(char c) {
    if (c>='A'&&c<='Z') return c-'A';
    if (c>='a'&&c<='z') return c-'a'+26;
    if (c>='0'&&c<='9') return c-'0'+52;
    return c=='-'?62:c=='_'?63:-1;
}
int64_t device_protocol_token_expiry(const char *token) {
    if (!token || strlen(token)>4096) return 0;
    const char *begin = strchr(token,'.');
    const char *end = begin ? strchr(begin+1,'.') : NULL;
    if (!begin || !end || end-begin>2048) return 0;
    unsigned value=0, bits=0; char decoded[2048]; size_t n=0;
    for (const char *p=begin+1;p<end;++p) {
        int v=b64val(*p); if(v<0) return 0;
        value=(value<<6)|(unsigned)v; bits+=6;
        if(bits>=8) { bits-=8; decoded[n++]=(char)(value>>bits); }
    }
    cJSON *payload=device_protocol_parse(decoded,n);
    if(!payload) return 0;
    const cJSON *exp=item(payload,"exp");
    int64_t expiry=0;
    if(cJSON_IsNumber(exp) && isfinite(exp->valuedouble) && exp->valuedouble>0 &&
       exp->valuedouble<32503680000.0 && floor(exp->valuedouble)==exp->valuedouble) {
        expiry=(int64_t)exp->valuedouble;
    }
    cJSON_Delete(payload);
    return expiry;
}
int64_t device_protocol_refresh_delay(const char *token, int64_t now) {
    int64_t expiry=device_protocol_token_expiry(token);
    if(!expiry) return 3600;
    int64_t delay=expiry-now-300;
    return delay<1?1:delay>86400?86400:delay;
}
int device_protocol_temp_wait(const char *token, int64_t now, int requested) {
    int64_t expiry=device_protocol_token_expiry(token);
    int64_t remaining=expiry?expiry-now-2:188;
    if(requested<=0) requested=190;
    if(requested>3600) requested=3600;
    return remaining<1?0:remaining<requested?(int)remaining:requested;
}
int device_protocol_binding_backoff(int retry_after) {
    return retry_after<30?30:retry_after>3600?3600:retry_after;
}
