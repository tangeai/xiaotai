/* SPDX-License-Identifier: MIT
 * Bounded recognition HTTP/JSON boundary. No audio, UI, MQTT or SDK ownership. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "recognition_internal.h"
#include <curl/curl.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint64_t rec_millis(void) {
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now)) return 0;
    return (uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
}
void rec_erase(void *data,size_t bytes) { volatile unsigned char *p=data; while(bytes--) *p++=0; }
int rec_id_valid(const char *text) {
    if(!text) return 0;
    size_t n=strlen(text); if(!n || n>64) return 0;
    for(size_t i=0;i<n;++i) if(!((text[i]>='a'&&text[i]<='z') ||
        (text[i]>='A'&&text[i]<='Z') || (text[i]>='0'&&text[i]<='9') ||
        text[i]=='_' || text[i]=='-')) return 0;
    return 1;
}
int rec_utf8_valid(const char *text,size_t *characters) {
    if(!text) return 0;
    const unsigned char *p=(const unsigned char *)text; size_t count=0;
    while(*p) {
        unsigned more=0; uint32_t code=0,min=0;
        if(*p<0x80) { if((*p<32&&*p!='\n'&&*p!='\t'&&*p!='\r') || *p==127)return 0; ++p;++count;continue; }
        if(*p>=0xc2&&*p<=0xdf){more=1;code=*p&31;min=0x80;}
        else if(*p>=0xe0&&*p<=0xef){more=2;code=*p&15;min=0x800;}
        else if(*p>=0xf0&&*p<=0xf4){more=3;code=*p&7;min=0x10000;}
        else return 0;
        ++p;
        for(unsigned i=0;i<more;++i,++p){if((*p&0xc0)!=0x80)return 0;code=(code<<6)|(*p&63);}
        if(code<min || code>0x10ffff || (code>=0xd800&&code<=0xdfff)) return 0;
        ++count;
    }
    if(characters)*characters=count;
    return 1;
}
static int tree_valid(const cJSON *o,unsigned *nodes) {
    unsigned fields=0;
    for(const cJSON *a=o->child;a;a=a->next) {
        if(++*nodes>8192 || ++fields>256)return 0;
        if(a->string && !rec_utf8_valid(a->string,NULL))return 0;
        if(cJSON_IsString(a)&&!rec_utf8_valid(a->valuestring,NULL))return 0;
        if(cJSON_IsNumber(a)&&!isfinite(a->valuedouble))return 0;
        if(cJSON_IsObject(o)) for(const cJSON *b=a->next;b;b=b->next)
            if(a->string&&b->string&&!strcmp(a->string,b->string))return 0;
        if((cJSON_IsObject(a)||cJSON_IsArray(a))&&!tree_valid(a,nodes))return 0;
    }
    return 1;
}
cJSON *rec_json_parse(const char *data,size_t bytes,size_t maximum) {
    if(!data||!bytes||bytes>maximum||memchr(data,0,bytes))return NULL;
    int depth=0,quoted=0,escape=0;unsigned nodes=0;
    for(size_t i=0;i<bytes;++i) {
        char c=data[i];
        if(quoted){if(escape){if(c=='u'&&i+4<bytes&&!memcmp(data+i+1,"0000",4))return NULL;escape=0;}
            else if(c=='\\')escape=1;else if(c=='"')quoted=0;}
        else if(c=='"')quoted=1;
        else if(c=='{'||c=='['){if(++depth>16||++nodes>8192)return NULL;}
        else if(c=='}'||c==']'){if(--depth<0)return NULL;}
        else if(c==','&&++nodes>8192)return NULL;
    }
    if(depth||quoted||escape)return NULL;
    char *copy=malloc(bytes+1);if(!copy)return NULL;
    memcpy(copy,data,bytes);copy[bytes]=0;
    const char *end=NULL;
    cJSON *root=cJSON_ParseWithLengthOpts(copy,bytes+1,&end,1);
    free(copy);nodes=0;
    if(root&&(!cJSON_IsObject(root)||!tree_valid(root,&nodes))){cJSON_Delete(root);root=NULL;}
    return root;
}
static const cJSON *field(const cJSON *o,const char *key){return cJSON_GetObjectItemCaseSensitive(o,key);}
static const char *str(const cJSON *o){return cJSON_IsString(o)?o->valuestring:NULL;}
static int number(const cJSON *o,uint64_t *out) {
    if(!cJSON_IsNumber(o)||!isfinite(o->valuedouble)||o->valuedouble<0||
       o->valuedouble>9007199254740991.0||floor(o->valuedouble)!=o->valuedouble)return 0;
    *out=(uint64_t)o->valuedouble;return 1;
}
static int text(char *out,size_t capacity,const cJSON *value,int required) {
    const char *s=str(value);if(!s)return required?-EPROTO:0;
    if(strlen(s)>=capacity || !rec_utf8_valid(s,NULL))return -E2BIG;
    memcpy(out,s,strlen(s)+1);return 0;
}
static int object_text(char *out,size_t capacity,const cJSON *value) {
    if(!value||cJSON_IsNull(value)){out[0]=0;return 0;}
    if(cJSON_IsString(value))return text(out,capacity,value,1);
    return cJSON_PrintPreallocated((cJSON *)value,out,(int)capacity,0)?0:-E2BIG;
}
static int failure(char *out,size_t capacity,const char *message,int code){if(out&&capacity)snprintf(out,capacity,"%s",message);return code;}
int rec_parse_config(const cJSON *root,RecConfig *out,char *error,size_t capacity) {
    if(!root||!out)return -EINVAL;
    RecConfig c={0};uint64_t code=0,limit=0,used=0,file_bytes=0;double seconds=0;int disabled_scheme=0;
    const cJSON *data=field(root,"data"),*policy=field(data,"policy"),*schemes=field(data,"schemes");
    const cJSON *chosen=field(policy,"schemes"),*limits=field(data,"upload_limits"),*usage=field(data,"usage");
    if(!number(field(root,"code"),&code)||code!=200||!cJSON_IsObject(data)||!cJSON_IsObject(policy)||
       !cJSON_IsBool(field(policy,"enabled"))||!cJSON_IsBool(field(policy,"allowed"))||
       !cJSON_IsBool(field(data,"effective_enabled"))||!number(field(policy,"revision"),&c.revision)||!c.revision||
       !number(field(policy,"monthly_limit"),&limit)||limit>1000000||!number(field(usage,"used"),&used)||used>INT64_MAX||
       !cJSON_IsArray(schemes)||!cJSON_IsArray(chosen))
        return failure(error,capacity,"识别配置结构无效",-EPROTO);
    int n=cJSON_GetArraySize(chosen);
    if(n<0||n>8||cJSON_GetArraySize(schemes)!=n)
        return failure(error,capacity,"识别类型超过本机8项容量或配置不完整",-E2BIG);
    c.scheme_count=(unsigned)n;c.monthly_limit=(int64_t)limit;c.used=(int64_t)used;
    for(int i=0;i<n;++i) {
        const cJSON *pick=cJSON_GetArrayItem(chosen,i);const char *id=str(field(pick,"scheme_id"));uint64_t version=0;
        if(!rec_id_valid(id)||!number(field(pick,"scheme_version"),&version)||!version)
            return failure(error,capacity,"识别类型版本无效",-EPROTO);
        for(int j=0;j<i;++j)if(!strcmp(c.schemes[j].id,id))return failure(error,capacity,"识别类型重复",-EPROTO);
        const cJSON *detail=NULL;
        for(int j=0;j<n;++j){const cJSON *candidate=cJSON_GetArrayItem(schemes,j);const char *s=str(field(candidate,"scheme_id"));if(s&&!strcmp(s,id)){if(detail)return failure(error,capacity,"识别类型详情重复",-EPROTO);detail=candidate;}}
        uint64_t actual=0;
        if(!detail||!number(field(detail,"scheme_version"),&actual)||actual!=version||
           !cJSON_IsBool(field(detail,"enabled"))||text(c.schemes[i].name,sizeof(c.schemes[i].name),field(detail,"name"),1)||
           text(c.schemes[i].output_mode,sizeof(c.schemes[i].output_mode),field(detail,"output_mode"),1))
            return failure(error,capacity,"识别类型详情无效或过长",-EPROTO);
        snprintf(c.schemes[i].id,sizeof(c.schemes[i].id),"%s",id);c.schemes[i].version=version;
        if(!cJSON_IsTrue(field(detail,"enabled")))disabled_scheme=1;
        const char *mode=c.schemes[i].output_mode;
        if(!strcmp(mode,"text")||!strcmp(mode,"text_audio"))c.text_capable=1;
        else if(strcmp(mode,"audio"))return failure(error,capacity,"不支持的识别返回方式",-EPROTO);
    }
    c.effective_enabled=cJSON_IsTrue(field(data,"effective_enabled"));
    if(!cJSON_IsTrue(field(policy,"enabled")))snprintf(c.reason,sizeof(c.reason),"网页端识别开关未开启");
    else if(!cJSON_IsTrue(field(policy,"allowed")))snprintf(c.reason,sizeof(c.reason),"管理员未允许识别");
    else if(!n)snprintf(c.reason,sizeof(c.reason),"尚未选择识别类型");
    else if(disabled_scheme)snprintf(c.reason,sizeof(c.reason),"识别类型已停用");
    else if(used>limit || limit-used<(uint64_t)n)snprintf(c.reason,sizeof(c.reason),"识别额度不足");
    else if(!c.effective_enabled)snprintf(c.reason,sizeof(c.reason),"识别类型或模型服务不可用");
    if(c.effective_enabled&&c.reason[0])return failure(error,capacity,"识别有效开关与配置不一致",-EPROTO);
    const cJSON *secs=field(limits,"max_audio_seconds");
    if(cJSON_IsNumber(secs)&&isfinite(secs->valuedouble)&&secs->valuedouble>=0)seconds=secs->valuedouble;
    if(number(field(limits,"max_file_bytes"),&file_bytes)&&file_bytes>44&&seconds>0) {
        if(seconds>60)seconds=60;
        if(file_bytes>5u*1024u*1024u)file_bytes=5u*1024u*1024u;
        uint64_t cap=(uint64_t)floor(seconds*REC_RATE),by_size=(file_bytes-44)/2u;
        if(cap>by_size)cap=by_size;
        if(cap>REC_CAP_MAX)cap=REC_CAP_MAX;
        c.cap_samples=(unsigned)cap;
    }
    if(c.effective_enabled&&c.cap_samples<2u*REC_RATE)
        return failure(error,capacity,"有效单段限制不足2秒，本机分段模式不兼容",-ERANGE);
    c.valid=1;*out=c;if(error&&capacity)error[0]=0;return 0;
}
static int status_valid(const char *s) {
    return s&&(!strcmp(s,"queued")||!strcmp(s,"processing")||!strcmp(s,"succeeded")||
        !strcmp(s,"partial_failed")||!strcmp(s,"failed")||!strcmp(s,"unknown")||!strcmp(s,"cancelled"));
}
int rec_parse_task(const cJSON *root,const char *device_id,AppRecognitionTask *out,char *error,size_t capacity) {
    if(!root||!device_id||!out)return -EINVAL;
    AppRecognitionTask *task=calloc(1,sizeof(*task));if(!task)return -ENOMEM;
    int result=-EPROTO;uint64_t code=0;
    const cJSON *data=field(root,"data"),*results=field(data,"results");
    const char *did=str(field(data,"device_id")),*rid=str(field(data,"request_id")),*status=str(field(data,"status"));
    if(!number(field(root,"code"),&code)||code!=200||!did||strcmp(did,device_id)||!rec_id_valid(rid)||
       !status_valid(status)||!number(field(data,"status_revision"),&task->status_revision)||!task->status_revision||!cJSON_IsArray(results))goto done;
    snprintf(task->request_id,sizeof(task->request_id),"%s",rid);snprintf(task->status,sizeof(task->status),"%s",status);
    task->terminal=strcmp(status,"queued")&&strcmp(status,"processing");
    if(object_text(task->error,sizeof(task->error),field(data,"error"))){result=-E2BIG;goto done;}
    int count=cJSON_GetArraySize(results);if(count<0||count>8){result=-E2BIG;goto done;}task->result_count=(unsigned)count;
    for(int i=0;i<count;++i) {
        AppRecognitionResult *item=&task->results[i];const cJSON *obj=cJSON_GetArrayItem(results,i),*speech=field(obj,"speech"),*value=field(obj,"result");
        uint64_t order=0;
        if(text(item->item_id,sizeof(item->item_id),field(obj,"item_id"),1)||!rec_id_valid(item->item_id)||
           text(item->scheme_id,sizeof(item->scheme_id),field(obj,"scheme_id"),1)||!rec_id_valid(item->scheme_id)||
           !number(field(obj,"order"),&order)||!order||order>UINT_MAX||
           !number(field(obj,"scheme_version"),&item->scheme_version)||!item->scheme_version||
           text(item->output_mode,sizeof(item->output_mode),field(obj,"output_mode"),1)||
           text(item->status,sizeof(item->status),field(obj,"status"),1)||!status_valid(item->status)||
           text(item->speech_status,sizeof(item->speech_status),field(speech,"status"),1))goto done;
        item->order=(unsigned)order;
        if(strcmp(item->output_mode,"text")&&strcmp(item->output_mode,"audio")&&strcmp(item->output_mode,"text_audio"))goto done;
        const char *sp=item->speech_status;
        if(strcmp(sp,"pending")&&strcmp(sp,"synthesizing")&&strcmp(sp,"ready")&&strcmp(sp,"failed")&&strcmp(sp,"unknown")&&strcmp(sp,"skipped"))goto done;
        item->speech_ready=!strcmp(sp,"ready");
        for(int j=0;j<i;++j)if(task->results[j].order==item->order||!strcmp(task->results[j].item_id,item->item_id))goto done;
        if(object_text(item->error,sizeof(item->error),field(obj,"error"))||object_text(item->speech_error,sizeof(item->speech_error),field(speech,"error"))){result=-E2BIG;goto done;}
        if(cJSON_IsObject(value)) {
            size_t characters=0;const char *summary=str(field(value,"summary"));
            if(!summary||!rec_utf8_valid(summary,&characters)||characters>500||text(item->summary,sizeof(item->summary),field(value,"summary"),1)||!cJSON_IsBool(field(value,"alarm"))){result=-E2BIG;goto done;}
            item->has_result=item->has_alarm=1;item->alarm=cJSON_IsTrue(field(value,"alarm"));
            const cJSON *labels=field(value,"labels"),*details=field(value,"details");
            if(!cJSON_IsArray(labels)||cJSON_GetArraySize(labels)>16){result=-E2BIG;goto done;}
            item->label_count=(unsigned)cJSON_GetArraySize(labels);
            for(unsigned j=0;j<item->label_count;++j)if(text(item->labels[j],sizeof(item->labels[j]),cJSON_GetArrayItem(labels,(int)j),1)){result=-E2BIG;goto done;}
            if(details&&!cJSON_IsNull(details)&&!cJSON_IsObject(details))goto done;
            if(object_text(item->details,sizeof(item->details),details)||object_text(item->uncertainty,sizeof(item->uncertainty),field(details,"uncertainty"))){result=-E2BIG;goto done;}
        } else if(value&&!cJSON_IsNull(value))goto done;
    }
    for(unsigned i=1;i<task->result_count;++i)for(unsigned j=i;j>0&&task->results[j].order<task->results[j-1].order;--j){AppRecognitionResult temp=task->results[j];task->results[j]=task->results[j-1];task->results[j-1]=temp;}
    *out=*task;result=0;
done:
    rec_erase(task,sizeof(*task));free(task);
    if(result)failure(error,capacity,result==-E2BIG?"识别结果超过本机显示容量":"识别任务结构或身份无效",result);
    else if(error&&capacity)error[0]=0;
    return result;
}

typedef struct { char *data;size_t length;int overflow; } Response;
typedef struct { const RecHttpControl *control;const unsigned char *data;size_t bytes,position; } Transfer;
static int cancelled(const RecHttpControl *control) {
    return control&&((control->stop&&atomic_load(control->stop))||
        (control->submission_enabled&&!atomic_load(control->submission_enabled))||
        (control->cancel_epoch&&atomic_load(control->cancel_epoch)!=control->expected_epoch)||
        (control->binding_epoch&&atomic_load(control->binding_epoch)!=control->expected_binding));
}
static size_t receive_data(char *data,size_t size,size_t count,void *context) {
    Response *out=context;if(size&&count>SIZE_MAX/size)return 0;size_t bytes=size*count;
    if(bytes>APP_RECOGNITION_HTTP_JSON_MAX-out->length){out->overflow=1;return 0;}
    memcpy(out->data+out->length,data,bytes);out->length+=bytes;out->data[out->length]=0;return bytes;
}
static size_t supply_data(char *destination,size_t size,size_t count,void *context) {
    Transfer *transfer=context;if(cancelled(transfer->control))return CURL_READFUNC_ABORT;
    if(size&&count>SIZE_MAX/size)return CURL_READFUNC_ABORT;
    size_t bytes=size*count;
    if(bytes>transfer->bytes-transfer->position)bytes=transfer->bytes-transfer->position;
    memcpy(destination,transfer->data+transfer->position,bytes);transfer->position+=bytes;return bytes;
}
static int seek_data(void *context,curl_off_t offset,int origin) {
    Transfer *transfer=context;if(cancelled(transfer->control)||origin!=SEEK_SET||offset<0||(uint64_t)offset>transfer->bytes)return CURL_SEEKFUNC_FAIL;
    transfer->position=(size_t)offset;return CURL_SEEKFUNC_OK;
}
static int progress(void *context,curl_off_t down_total,curl_off_t down_now,curl_off_t up_total,curl_off_t up_now) {
    (void)down_total;(void)down_now;Transfer *transfer=context;
    if(cancelled(transfer->control))return 1;
    if(transfer->control&&transfer->control->progress)transfer->control->progress(transfer->control->progress_context,
        up_now>0?(size_t)up_now:0,up_total>0?(size_t)up_total:0);
    return 0;
}
static int server_valid(const char *server) {
    if(!server||strncmp(server,"https://",8)||strlen(server)>450)return 0;
    CURLU *url=curl_url();if(!url)return 0;char *host=NULL,*user=NULL,*query=NULL,*fragment=NULL;
    int valid=curl_url_set(url,CURLUPART_URL,server,0)==CURLUE_OK&&curl_url_get(url,CURLUPART_HOST,&host,0)==CURLUE_OK&&host&&*host;
    if(curl_url_get(url,CURLUPART_USER,&user,0)==CURLUE_OK||curl_url_get(url,CURLUPART_QUERY,&query,0)==CURLUE_OK||curl_url_get(url,CURLUPART_FRAGMENT,&fragment,0)==CURLUE_OK)valid=0;
    curl_free(host);curl_free(user);curl_free(query);curl_free(fragment);curl_url_cleanup(url);return valid;
}
static int mime_text(curl_mime *mime,const char *name,const char *value) {
    curl_mimepart *part=curl_mime_addpart(mime);return !part||curl_mime_name(part,name)||curl_mime_data(part,value,CURL_ZERO_TERMINATED)?-ENOMEM:0;
}
static int request(const RecCredentials *credentials,const char *path,const RecSegment *segment,
                    const RecHttpControl *control,RecHttpResult *out) {
    if(!out)return -EINVAL;
    memset(out,0,sizeof(*out));
    if(!credentials||!path||path[0]!='/'||!server_valid(credentials->server)||!credentials->token[0]||
       strchr(credentials->token,'\r')||strchr(credentials->token,'\n'))return -EINVAL;
    if(cancelled(control)){out->cancelled=1;return -ECANCELED;}
    char url[768],auth[2100];size_t base=strlen(credentials->server);
    while(base&&credentials->server[base-1]=='/')--base;
    if(snprintf(url,sizeof(url),"%.*s%s",(int)base,credentials->server,path)>=(int)sizeof(url))return -ENAMETOOLONG;
    snprintf(auth,sizeof(auth),"Authorization: Bearer %s",credentials->token);
    Response response={.data=calloc(1,APP_RECOGNITION_HTTP_JSON_MAX+1)};
    CURL *curl=curl_easy_init();curl_mime *mime=NULL;struct curl_slist *headers=NULL;
    Transfer transfer={.control=control};int result=-ENOMEM;
    if(!response.data||!curl)goto cleanup;
    headers=curl_slist_append(headers,auth);if(!headers)goto cleanup;
    struct curl_slist *next=curl_slist_append(headers,"Accept: application/json");if(!next)goto cleanup;headers=next;
    char curl_error[CURL_ERROR_SIZE]={0};
    curl_easy_setopt(curl,CURLOPT_URL,url);curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(curl,CURLOPT_SSL_VERIFYPEER,1L);curl_easy_setopt(curl,CURLOPT_SSL_VERIFYHOST,2L);
    if(credentials->ca_file[0])curl_easy_setopt(curl,CURLOPT_CAINFO,credentials->ca_file);
    curl_easy_setopt(curl,CURLOPT_FOLLOWLOCATION,0L);curl_easy_setopt(curl,CURLOPT_PROTOCOLS_STR,"https");
    curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT_MS,REC_CONNECT_TIMEOUT_MS);curl_easy_setopt(curl,CURLOPT_TIMEOUT_MS,REC_HTTP_TIMEOUT_MS);
    curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(curl,CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(curl,CURLOPT_XFERINFOFUNCTION,progress);curl_easy_setopt(curl,CURLOPT_XFERINFODATA,&transfer);
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,receive_data);curl_easy_setopt(curl,CURLOPT_WRITEDATA,&response);
    curl_easy_setopt(curl,CURLOPT_ERRORBUFFER,curl_error);curl_easy_setopt(curl,CURLOPT_USERAGENT,"Luckfox-Recognition/1");
    if(segment) {
        if(!segment->pcm||segment->samples<REC_RATE||segment->samples>REC_CAP_MAX||!rec_id_valid(segment->request_id)){result=-EINVAL;goto cleanup;}
        const uint16_t endian=1;if(*(const unsigned char *)&endian!=1){result=-ENOTSUP;goto cleanup;}
        mime=curl_mime_init(curl);if(!mime)goto cleanup;
        char revision[32];snprintf(revision,sizeof(revision),"%llu",(unsigned long long)segment->config_revision);
        if(mime_text(mime,"request_id",segment->request_id)||mime_text(mime,"config_revision",revision)||
           mime_text(mime,"media_type","audio")||mime_text(mime,"audio_format","pcm_s16le")||
           mime_text(mime,"sample_rate","16000")||mime_text(mime,"channels","1"))goto cleanup;
        transfer.data=(const unsigned char *)segment->pcm;transfer.bytes=segment->samples*2;
        curl_mimepart *part=curl_mime_addpart(mime);
        if(!part||curl_mime_name(part,"files")||curl_mime_filename(part,"audio.pcm")||
           curl_mime_type(part,"application/octet-stream")||curl_mime_data_cb(part,(curl_off_t)transfer.bytes,supply_data,seek_data,NULL,&transfer))goto cleanup;
        curl_easy_setopt(curl,CURLOPT_MIMEPOST,mime);
    }
    out->request_started=1;
    out->curl_code=(int)curl_easy_perform(curl);curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&out->http_status);
    out->uploaded=transfer.position;out->response_overflow=response.overflow;out->cancelled=cancelled(control);
    if(out->curl_code){snprintf(out->error,sizeof(out->error),"%s",response.overflow?"识别HTTP响应超过256KiB容量":out->cancelled?"识别请求已取消":curl_error[0]?curl_error:curl_easy_strerror((CURLcode)out->curl_code));result=response.overflow?-E2BIG:out->cancelled?-ECANCELED:-EIO;goto cleanup;}
    out->json=rec_json_parse(response.data,response.length,APP_RECOGNITION_HTTP_JSON_MAX);
    if(!out->json){snprintf(out->error,sizeof(out->error),"识别响应不是完整有界JSON对象");result=-EPROTO;goto cleanup;}
    uint64_t code=0;if(number(field(out->json,"code"),&code)&&code<=INT_MAX)out->business_code=(int)code;
    result=0;
cleanup:
    if(mime)curl_mime_free(mime);
    if(curl)curl_easy_cleanup(curl);
    if(headers&&headers->data)rec_erase(headers->data,strlen(headers->data));
    curl_slist_free_all(headers);
    rec_erase(auth,sizeof(auth));if(response.data){rec_erase(response.data,response.length);free(response.data);}return result;
}
int rec_http_get(const RecCredentials *c,const char *path,const RecHttpControl *control,RecHttpResult *out){return request(c,path,NULL,control,out);}
int rec_http_post(const RecCredentials *c,const RecSegment *segment,const RecHttpControl *control,RecHttpResult *out){return request(c,"/v1/recognition/requests",segment,control,out);}
void rec_http_result_clear(RecHttpResult *result){if(!result)return;cJSON_Delete(result->json);rec_erase(result,sizeof(*result));}
