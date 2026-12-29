/* SPDX-License-Identifier: MIT
 * Recognition multipart upload. One request and one file for the entire take.
 * A rejected format never triggers a larger PCM upload. */
#include "internal.h"
#include "transport.h"
#include "json_guard.h"
#include "liot_os.h"
#include <stdio.h>
#include <string.h>

#define REQUEST_PATH "/v1/recognition/requests"
#define PART(field) "--" REC_BOUNDARY "\r\nContent-Disposition: form-data; name=\"" field "\"\r\n\r\n"
#define REC_HEAP_RESERVE (768U * 1024U)

typedef struct {
    demo_binding_service_context_t context;
    char device[DEMO_BIND_DEVICE_ID_MAX];
    char *response;
    uint64_t revision, version;
    char scheme[REC_SCHEME_BYTES];
    uint32_t max_bytes;
} upload_t;
static void report(uint32_t sent, uint32_t total)
{
    if (total && sent<=total) rec_progress((unsigned)((uint64_t)100U*sent/total));
}

/* Only unambiguous, complete replies may advance the durable cursor. */
static const cJSON *field(const cJSON *o, const char *name)
{
    const cJSON *item = NULL;
    if (!cJSON_IsObject(o)) return NULL;
    for (const cJSON *p=o->child; p; p=p->next) {
        if (!p->string || strcmp(p->string, name)) continue;
        if (item) return NULL;
        item=p;
    }
    return item;
}

static bool equals(const cJSON *p, const char *value)
{
    return cJSON_IsString(p) && p->valuestring && !strcmp(p->valuestring,value);
}

static bool number(const cJSON *o, uint64_t *value)
{
    if (!cJSON_IsNumber(o) || !(o->valuedouble>=0 && o->valuedouble<=9007199254740991.0))
        return false;
    *value=(uint64_t)o->valuedouble;
    return o->valuedouble==(double)*value;
}

static cJSON *reply(upload_t *u, unsigned expected)
{
    if (strstr(u->response, "\\u0000")) return NULL;
    cJSON *root = demo_json_parse_with_length_opts(u->response, strlen(u->response)+1, NULL, 1);
    uint64_t code=0;
    if (!number(field(root,"code"), &code) || code!=expected) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

#define MEETING "audio_asr_llm"

static bool integer_is(const cJSON *p, uint64_t expected)
{
    uint64_t value;
    return number(p,&value) && value==expected;
}

static rec_result_t failure(int status)
{
    switch (status) {
    case 400: return REC_PARAMETER;
    case 410: return REC_CHANGED;
    case 409: return REC_CONFLICT;
    case 413: return REC_LIMIT;
    case 415: return REC_FORMAT;
    case 422: return REC_DAMAGED_FILE;
    case 429: return REC_QUOTA;
    case 503: return REC_UNAVAILABLE;
    default: return REC_REJECTED;
    }
}

static const cJSON *opus_format(const cJSON *list)
{
    const cJSON *item;
    if (cJSON_IsArray(list)) cJSON_ArrayForEach(item,list) {
        if (equals(field(item,"codec"),"opus") && equals(field(item,"container"),"ogg") &&
            integer_is(field(item,"sample_rate_hz"),REC_RATE) &&
            integer_is(field(item,"channels"),1U)) return item;
    }
    return NULL;
}

static bool registered(const cJSON *caps)
{
    const cJSON *pipes=field(caps,"pipelines"), *item;
    if (!cJSON_IsArray(pipes) || !opus_format(field(caps,"audio_formats"))) return false;
    cJSON_ArrayForEach(item,pipes) if (equals(item,MEETING)) return true;
    return false;
}

static const cJSON *scheme_ref(const cJSON *list, const char *id, uint64_t version)
{
    const cJSON *p, *found=NULL;
    if (!cJSON_IsArray(list)) return NULL;
    cJSON_ArrayForEach(p,list) {
        if (!equals(field(p,"scheme_id"),id)) continue;
        if (found || !integer_is(field(p,"scheme_version"),version)) return NULL;
        found=p;
    }
    return found;
}

/* Select one meeting scheme in device-policy order. The negotiated limit
 * spans all matching schemes, so also apply this scheme's own limits. */
static rec_result_t select_scheme(upload_t *u, const cJSON *data, const cJSON *pipe)
{
    const cJSON *schemes=field(pipe,"schemes");
    if (!cJSON_IsArray(schemes) || !cJSON_GetArraySize(schemes)) return REC_DISABLED;
    const cJSON *pick=cJSON_GetArrayItem(schemes,0), *id=field(pick,"scheme_id");
    if (!cJSON_IsString(id) || !id->valuestring || !id->valuestring[0] ||
        strlen(id->valuestring)>=sizeof(u->scheme) ||
        strspn(id->valuestring,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
            !=strlen(id->valuestring) ||
        !number(field(pick,"scheme_version"),&u->version) || !u->version ||
        !scheme_ref(field(field(data,"policy"),"schemes"),id->valuestring,u->version))
        return REC_INVALID;
    const cJSON *item=scheme_ref(field(data,"schemes"),id->valuestring,u->version);
    const cJSON *limits=field(item,"limits");
    uint64_t total,ogg;
    if (!equals(field(item,"pipeline"),MEETING) || !cJSON_IsTrue(field(item,"enabled")) ||
        !number(field(limits,"max_file_bytes"),&total) ||
        !number(field(field(limits,"format_limits"),"ogg"),&ogg)) return REC_INVALID;
    if (!ogg || !total) return REC_FORMAT;
    if (total<ogg) ogg=total;
    u->max_bytes=ogg>REC_POST_MAX ? REC_POST_MAX : (uint32_t)ogg;
    memcpy(u->scheme,id->valuestring,strlen(id->valuestring)+1U);
    return REC_OK;
}

static rec_result_t check_format(upload_t *u, const cJSON *pipe)
{
    const cJSON *schemes=field(pipe,"schemes");
    const cJSON *pick=cJSON_IsArray(schemes) ? cJSON_GetArrayItem(schemes,0) : NULL;
    uint64_t bytes;
    if (!cJSON_IsTrue(field(pipe,"effective_enabled"))) return REC_UNAVAILABLE;
    if (!equals(field(pick,"scheme_id"),u->scheme) ||
        !integer_is(field(pick,"scheme_version"),u->version)) return REC_CONFLICT;
    if (!number(field(opus_format(field(pipe,"accepted")),"max_file_bytes"),&bytes) ||
        !bytes) return REC_FORMAT;
    if (bytes<u->max_bytes) u->max_bytes=(uint32_t)bytes;
    return REC_OK;
}

static rec_result_t config(upload_t *u, uint32_t frames)
{
    int status=0;
    if (rec_http(&u->context,"/v1/recognition/config",NULL,u->response,&status))
        return REC_TRANSPORT;
    if (status!=200) return failure(status);
    cJSON *root=reply(u,200U);
    const cJSON *data=field(root,"data"), *policy=field(data,"policy"), *usage=field(data,"usage");
    /* Top-level effective_enabled and upload_limits apply to audio_direct only. */
    const cJSON *pipe=field(field(data,"pipelines"),MEETING);
    uint64_t limit,used,seconds,elapsed;
    rec_result_t result=REC_INVALID;
    if (!root || !cJSON_IsObject(policy)) goto done;
    if (!cJSON_IsTrue(field(policy,"enabled")) || !cJSON_IsTrue(field(policy,"allowed")) ||
        !cJSON_IsObject(pipe)) { result=REC_DISABLED; goto done; }
    if (!number(field(policy,"revision"),&u->revision) ||
        !number(field(policy,"monthly_limit"),&limit) || !number(field(usage,"used"),&used) ||
        !number(field(policy,"monthly_audio_seconds"),&seconds) ||
        !number(field(usage,"audio_seconds"),&elapsed)) goto done;
    if (used>=limit || elapsed>=seconds || (frames+REC_FPS-1U)/REC_FPS>seconds-elapsed) {
        result=REC_QUOTA;
        goto done;
    }
    result=select_scheme(u,data,pipe);
    if (result!=REC_OK) goto done;
    if (registered(field(data,"capabilities"))) {
        result=check_format(u,pipe);
        goto done;
    }
    /* First use or a new binding. The server remembers these capabilities. */
    cJSON_Delete(root);
    if (rec_http(&u->context,REC_NEGOTIATE_PATH,NULL,u->response,&status)) return REC_TRANSPORT;
    if (status!=200) return failure(status);
    root=reply(u,200U);
    if (!root) return REC_INVALID;
    data=field(root,"data");
    result=integer_is(field(data,"config_revision"),u->revision)
           ? check_format(u,field(field(data,"pipelines"),MEETING)) : REC_CONFLICT;
done:
    cJSON_Delete(root);
    return result;
}

static bool accepted(upload_t *u, const char *id, size_t size)
{
    cJSON *root=reply(u,200U);
    const cJSON *data=field(root,"data"), *status=field(data,"status");
    const cJSON *results=field(data,"results");
    uint64_t revision=0;
    bool ok=equals(field(data,"request_id"),id) && equals(field(data,"device_id"),u->device) &&
            number(field(data,"status_revision"), &revision) && revision>0 &&
            cJSON_IsArray(results) &&
            (equals(status,"queued") || equals(status,"processing") || equals(status,"succeeded"));
    /* A zero size is only used when checking a pre-meeting legacy clip. */
    if (ok && size) {
        const cJSON *scheme=field(data,"primary_scheme_id"), *item=cJSON_GetArrayItem(results,0);
        ok=equals(field(data,"pipeline"),MEETING) && equals(field(data,"media_type"),"audio") &&
           integer_is(field(data,"media_count"),1U) && equals(field(item,"pipeline"),MEETING) &&
           integer_is(field(data,"file_bytes"),size) && cJSON_GetArraySize(results)==1 &&
           cJSON_IsString(scheme) && scheme->valuestring && scheme->valuestring[0] &&
           (!u->scheme[0] || (equals(scheme,u->scheme) &&
                              integer_is(field(item,"scheme_version"),u->version))) &&
           equals(field(item,"scheme_id"),scheme->valuestring);
    }
    cJSON_Delete(root);
    return ok;
}

static rec_result_t submit(upload_t *u, const rec_store_t *s, const char *id, size_t size)
{
    static const char end[]="\r\n--" REC_BOUNDARY "--\r\n";
    char head[REC_FORM_MAX];
    uint64_t revision=u->revision;
    /* The embedded printf may omit long-long support. */
    char decimal[24], *digits=decimal+sizeof(decimal);
    *--digits='\0';
    do {
        *--digits=(char)('0'+revision%10U);
        revision/=10U;
    } while (revision);
    int h=snprintf(head,sizeof(head),
        PART("request_id") "%s\r\n" PART("config_revision") "%s\r\n"
        PART("scheme_id") "%s\r\n" PART("container") "ogg\r\n"
        PART("media_type") "audio\r\n" PART("audio_format") "opus\r\n"
        PART("sample_rate") "16000\r\n" PART("channels") "1\r\n"
        "--" REC_BOUNDARY "\r\nContent-Disposition: form-data; name=\"files\"; filename=\"audio.ogg\"\r\n"
        "Content-Type: audio/ogg\r\n\r\n",id,digits,u->scheme);
    if (h<=0 || (size_t)h>=sizeof(head) || !size || size>REC_POST_MAX-REC_FORM_MAX-sizeof(end))
        return REC_INVALID;
    rec_reader_t reader;
    if (!rec_reader_open(&reader,s)) return REC_IO;
    rec_body_t body={
        .head=(const uint8_t *)head, .tail=(const uint8_t *)end,
        .head_size=(size_t)h, .tail_size=sizeof(end)-1U,
        .file_size=size, .size=(size_t)h+size+sizeof(end)-1U,
        .source=&reader, .next=rec_reader_next, .progress=report
    };
    int status=0;
    rec_progress(0);
    int rc=rec_http(&u->context,REQUEST_PATH,&body,u->response,&status);
    bool complete=reader.offset==s->frames && reader.slot==s->count;
    if (!rec_reader_close(&reader)) return REC_IO;
    if (rc) return REC_TRANSPORT;
    if (status!=200 && status!=202) return failure(status);
    if (!complete || !accepted(u,id,size)) return REC_REJECTED;
    return REC_OK;
}

static bool current(upload_t *u, const rec_store_t *s)
{
    uint8_t owner[REC_OWNER];
    return !rec_cancelled() && demo_binding_service_context_current(&u->context) &&
           rec_binding_hash(owner) && !memcmp(owner,s->owner,sizeof(owner));
}

/* Never send a second job after losing a response. Only an explicit 404
 * permits replay, and the device and request key stay the same. */
static rec_result_t lookup(upload_t *u, const char *id, size_t size, bool *confirmed)
{
    char path[112];
    int status=0;
    *confirmed=false;
    int n=snprintf(path,sizeof(path),REQUEST_PATH "/%s",id);
    if (n<0 || (size_t)n>=sizeof(path)) return REC_INVALID;
    if (rec_http(&u->context,path,NULL,u->response,&status)) return REC_TRANSPORT;
    if (status==404) {
        cJSON *missing=reply(u,40400U);
        if (!missing) return REC_REJECTED;
        cJSON_Delete(missing);
        return REC_OK;
    }
    if (status!=200) return failure(status);
    if (!accepted(u,id,size)) return REC_REJECTED;
    *confirmed=true;
    return REC_OK;
}

/* seq=0 is reserved for a single whole-recording transaction. An earlier
 * release checkpoint (seq>=1) refers to only one independently submitted clip. */
static rec_result_t transfer(upload_t *u, rec_store_t *s)
{
    rec_cursor_t c={0};
    bool resume=false,confirmed=false,corrupt=false;
    if (!rec_read_cursor(&c,&resume,&corrupt)) return REC_IO;
    const rec_file_t *first=s->file;
    if (!s->count || !s->frames) return REC_IO;
    if (corrupt) {
        /* Reconstruct the same whole-take key, never a new recognition
         * job. A missing receipt is not proof the platform rejected it. */
        if (first->legacy || (!first->cache && first->slot!=REC_SLOTS))
            return REC_OLD_PARTIAL;
        memcpy(c.id,first->id,sizeof(c.id));
        c.count=s->frames;
        resume=true;
    }
    if (resume && (memcmp(c.id,first->id,sizeof(c.id)) || !c.count || c.ack>1U))
        return REC_INVALID;
    char id[64];
    snprintf(id,sizeof(id),"r_%08lx%08lx",(unsigned long)first->id[0],(unsigned long)first->id[1]);
    if (resume && c.seq) {
        /* Some older requests may already have been billed. Do not silently
         * drop their data, or bill for those same samples a second time. */
        if (c.seq!=first->seq || c.start || c.count>first->frames) return REC_OLD_PARTIAL;
        char old[64];
        snprintf(old,sizeof(old),"r_%08lx%08lx_%lu_0",(unsigned long)c.id[0],
                 (unsigned long)c.id[1],(unsigned long)c.seq);
        confirmed=c.ack!=0;
        if (!confirmed) {
            rec_result_t r=lookup(u,old,0,&confirmed);
            if (r!=REC_OK) return r;
        }
        if (confirmed && c.count!=s->frames) return REC_OLD_PARTIAL;
        resume=false;
    } else if (resume) {
        if (c.start || (!s->original_bytes &&
            (c.ack ? c.count<s->frames : c.count!=s->frames))) return REC_INVALID;
        confirmed=c.ack!=0;
        if (!confirmed) {
            size_t size=rec_recording_bytes(s);
            if (!size) return REC_IO;
            /* Query against the submitted scheme even if the account has
             * since changed its settings. No config fetch before lookup. */
            memcpy(u->scheme,c.scheme,sizeof(u->scheme));
            u->version=((uint64_t)c.version_hi<<32)|c.version_lo;
            rec_result_t r=lookup(u,id,size,&confirmed);
            if (r!=REC_OK) return r;
        }
    }
    if (!current(u,s)) return REC_CHANGED;
    if (!confirmed) {
        const size_t size=rec_recording_bytes(s);
        if (!size) return REC_IO;
        /* Each join between independent old Ogg clips keeps a drain packet. */
        uint32_t extra=(!first->cache && !first->legacy) ? s->count-1U : 0U;
        rec_result_t r=config(u,s->frames+extra);
        if (r!=REC_OK) return r;
        if (size>u->max_bytes) return REC_LIMIT;
        if (!current(u,s)) return REC_CHANGED;
        /* A timeout is not permission to reuse a task key for another
         * policy. V1 checkpoints did not record the meeting scheme. */
        if (resume && c.scheme[0] && !s->rebound &&
            (u->revision!=(((uint64_t)c.revision_hi<<32)|c.revision_lo) ||
             u->version!=(((uint64_t)c.version_hi<<32)|c.version_lo) ||
             strcmp(u->scheme,c.scheme))) return REC_CONFLICT;
        c=(rec_cursor_t){
            .id={first->id[0],first->id[1]}, .count=s->frames,
            .revision_hi=(uint32_t)(u->revision>>32), .revision_lo=(uint32_t)u->revision,
            .version_hi=(uint32_t)(u->version>>32), .version_lo=(uint32_t)u->version
        };
        memcpy(c.scheme,u->scheme,sizeof(c.scheme));
        if (!rec_checkpoint(&c)) return REC_IO;
        r=submit(u,s,id,size);
        if (r!=REC_OK) return r;
    }
    if (!current(u,s)) return REC_CHANGED;
    if (!resume || !c.ack) {
        c.seq=c.start=0;
        c.count=s->frames;
        c.ack=1;
        if (!rec_checkpoint(&c)) return REC_IO;
    }
    /* Deletion is strictly after a durable, validated whole-take receipt.
     * A reboot halfway through cleanup leaves the receipt as a tombstone. */
    while (s->count) {
        if (!current(u,s)) return REC_CHANGED;
        if (!rec_drop_first(s)) return REC_IO;
    }
    return rec_reset_checkpoint() ? REC_OK : REC_IO;
}

rec_result_t rec_upload(rec_store_t *s)
{
    upload_t u={0};
    demo_binding_snapshot_t snap;
    if (!s || !s->count) return REC_IO;
    if (!demo_binding_service_context(&u.context)) return REC_OFFLINE;
    demo_binding_get_snapshot(&snap);
    if (!current(&u,s) || !snap.device_id[0]) return REC_CHANGED;
    memcpy(u.device,snap.device_id,sizeof(u.device));
    u.device[sizeof(u.device)-1]=0;
    size_t block=s->file[0].legacy ? REC_MINUTE*REC_BYTES : REC_OGG_MAX;
    if (liot_xPortGetFreeHeapSize()<REC_HEAP_RESERVE+block+REC_HTTP_MAX+REC_OGG_MAX ||
        liot_xPortGetMaximumFreeBlockSize()<(block>REC_HTTP_MAX ? block : REC_HTTP_MAX)) return REC_NO_MEMORY;
    u.response=liot_rtos_malloc(REC_HTTP_MAX);
    if (!u.response) return REC_NO_MEMORY;
    rec_result_t result=transfer(&u,s);
    memset(u.response,0,REC_HTTP_MAX);
    liot_rtos_free(u.response);
    return result;
}
