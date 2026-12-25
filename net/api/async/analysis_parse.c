// SPDX-License-Identifier: MIT
#include "xiaotai/port/mem.h"
#include "analysis_internal.h"
#include <cjson/cJSON.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define REC_RATE 16000u
#define REC_CAP_MAX (60u*REC_RATE)
static void rec_erase(void *data,size_t bytes) { volatile unsigned char *p=data; while(bytes--) *p++=0; }
bool xt_analysis_id(const char *text) {
    if(!text) return 0;
    size_t n=strlen(text); if(!n || n>64) return 0;
    for(size_t i=0;i<n;++i) if(!((text[i]>='a'&&text[i]<='z') ||
        (text[i]>='A'&&text[i]<='Z') || (text[i]>='0'&&text[i]<='9') ||
        text[i]=='_' || text[i]=='-')) return 0;
    return 1;
}
static int rec_utf8_valid(const char *text,size_t *characters) {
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
static cJSON *rec_json_parse(const char *data,size_t bytes,size_t maximum) {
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
    char *copy=xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes+1);if(!copy)return NULL;
    memcpy(copy,data,bytes);copy[bytes]=0;
    const char *end=NULL;
    cJSON *root=cJSON_ParseWithLengthOpts(copy,bytes+1,&end,1);
    xiaotai_mem_free(copy);nodes=0;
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
static int rec_parse_config(const cJSON *root,XtAnalysisConfig *out,char *error,size_t capacity) {
    if(!root||!out)return -EINVAL;
    XtAnalysisConfig c={0};uint64_t code=0,limit=0,used=0,file_bytes=0;double seconds=0;int disabled_scheme=0;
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
        if(!xt_analysis_id(id)||!number(field(pick,"scheme_version"),&version)||!version)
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
static int rec_parse_task(const cJSON *root,const char *device_id,XtAnalysisTask *out,char *error,size_t capacity) {
    if(!root||!device_id||!out)return -EINVAL;
    XtAnalysisTask *task=xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1,sizeof(*task));if(!task)return -ENOMEM;
    int result=-EPROTO;uint64_t code=0;
    const cJSON *data=field(root,"data"),*results=field(data,"results");
    const char *did=str(field(data,"device_id")),*rid=str(field(data,"request_id")),*status=str(field(data,"status"));
    if(!number(field(root,"code"),&code)||code!=200||!did||strcmp(did,device_id)||!xt_analysis_id(rid)||
       !status_valid(status)||!number(field(data,"status_revision"),&task->status_revision)||!task->status_revision||!cJSON_IsArray(results))goto done;
    snprintf(task->request_id,sizeof(task->request_id),"%s",rid);snprintf(task->status,sizeof(task->status),"%s",status);
    task->terminal=strcmp(status,"queued")&&strcmp(status,"processing");
    if(object_text(task->error,sizeof(task->error),field(data,"error"))){result=-E2BIG;goto done;}
    int count=cJSON_GetArraySize(results);if(count<0||count>8){result=-E2BIG;goto done;}task->result_count=(unsigned)count;
    for(int i=0;i<count;++i) {
        XtAnalysisResult *item=&task->results[i];const cJSON *obj=cJSON_GetArrayItem(results,i),*speech=field(obj,"speech"),*value=field(obj,"result");
        uint64_t order=0;
        if(text(item->item_id,sizeof(item->item_id),field(obj,"item_id"),1)||!xt_analysis_id(item->item_id)||
           text(item->scheme_id,sizeof(item->scheme_id),field(obj,"scheme_id"),1)||!xt_analysis_id(item->scheme_id)||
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
    for(unsigned i=1;i<task->result_count;++i)for(unsigned j=i;j>0&&task->results[j].order<task->results[j-1].order;--j){XtAnalysisResult temp=task->results[j];task->results[j]=task->results[j-1];task->results[j-1]=temp;}
    *out=*task;result=0;
done:
    rec_erase(task,sizeof(*task));xiaotai_mem_free(task);
    if(result)failure(error,capacity,result==-E2BIG?"识别结果超过本机显示容量":"识别任务结构或身份无效",result);
    else if(error&&capacity)error[0]=0;
    return result;
}
int xt_analysis_parse(const char *data,size_t size,const char *device,const char *request,XtAnalysisEvent *e)
{
    cJSON *root=rec_json_parse(data,size,256u*1024);
    if (!root) return -EPROTO;
    uint64_t code=0;
    if (number(field(root,"code"),&code) && code<=INT_MAX) e->code=(int)code;
    int rc=-EPROTO;
    if (e->code==200 && e->status==200) {
        if (e->op==XT_ANALYSIS_CONFIG) rc=rec_parse_config(root,&e->config,e->message,sizeof(e->message));
        else {
            rc=rec_parse_task(root,device,&e->task,e->message,sizeof(e->message));
            if (!rc && strcmp(request,e->task.request_id)) rc=-ESTALE;
        }
    } else {
        (void)text(e->message,sizeof(e->message),field(root,"message"),0);
    }
    cJSON_Delete(root);
    return rc;
}
