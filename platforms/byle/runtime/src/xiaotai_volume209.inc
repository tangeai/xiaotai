/* Control task only. Cloud units are percent, local settings are 0..10.
 * Never interpret ASR text as a command and never undo a separate mute. */
static const cJSON *v209_get(const cJSON *p,const char *key)
{
    return cJSON_IsObject(p)?cJSON_GetObjectItemCaseSensitive(p,key):NULL;
}
static int v209_is(const cJSON *v,const char *s)
{
    if(!cJSON_IsString(v) || !v->valuestring)return 0;
    const char *p=v->valuestring;
    while(*s){
        char c=*p++;
        if(c>='A' && c<='Z')c+='a'-'A';
        if(c!=*s++)return 0;
    }
    return !*p;
}
static int v209_dir(const cJSON *v)
{
    if(v209_is(v,"increase") || v209_is(v,"up") || v209_is(v,"raise") ||
       v209_is(v,"add") || v209_is(v,"volume_up") || v209_is(v,"+"))return 1;
    if(v209_is(v,"decrease") || v209_is(v,"down") || v209_is(v,"lower") ||
       v209_is(v,"reduce") || v209_is(v,"subtract") || v209_is(v,"volume_down") ||
       v209_is(v,"-"))return -1;
    return 0;
}
static int v209_number(const cJSON *v,int *n)
{
    if(cJSON_IsNumber(v)){
        double d=v->valuedouble;
        if(!(d>=-100 && d<=100) || (int)d!=d)return 0;
        *n=(int)d;
        return 1;
    }
    if(!cJSON_IsString(v) || !v->valuestring)return 0;
    const char *p=v->valuestring;
    int a=0,k=0,sign=*p=='-'?-1:1;
    if(*p=='-' || *p=='+')p++;
    while(*p>='0' && *p<='9' && k<3){a=10*a+(*p++-'0');k++;}
    if(*p=='%')p++;
    if(!k || *p || a>100)return 0;
    *n=a*sign;
    return 1;
}
static int v209_parse(const cJSON *p,int *dir,int *amount,unsigned *fields)
{
    static const char *const keys[]={"value","volume","level","percent","volume_level",
        "delta","step","direction","operation","mode","type","action","op","adjust","change",NULL};
    int have=0,relative=0;
    if(!cJSON_IsObject(p))return 0;
    for(unsigned i=0;keys[i];i++){
        const cJSON *v=v209_get(p,keys[i]);
        if(!v)continue;
        *fields |= 1U<<i;
        int sign=v209_dir(v);
        if(sign){
            if(*dir && *dir!=sign)return 0;
            *dir=sign;
            continue;
        }
        if(i>=7 && i<=12){
            if(v209_is(v,"set_volume") || v209_is(v,"set") || v209_is(v,"absolute") ||
               v209_is(v,"volume") || v209_is(v,"percent"))continue;
            if(v209_is(v,"relative") || v209_is(v,"adjust")){relative=1;continue;}
            return 0;
        }
        if(have || !v209_number(v,amount))return 0;
        have=1;
        if(i==5 || i>=13)relative=1;
    }
    if(relative && !*dir && have && *amount)*dir=*amount<0?-1:1;
    if(*amount<0){
        if(*dir!=-1)return 0;
        *amount=-*amount;
    }
    if(*dir && !have)*amount=10;
    if(*dir)return *amount>0;
    return have && !relative && !(*fields & (1U<<6));
}

/* Keep only a fingerprint of the last valid set, scoped to this AI session.
 * Do not apply a repeated relative step twice if its reply was lost. */
static struct {unsigned gen,hash;int dir,amount,valid;} v209_last;
static __attribute__((noinline)) int v209_handle(const char *json,unsigned gen)
{
    cJSON *req=cJSON_Parse(json);
    const cJSON *p=v209_get(req,"params");
    const cJSON *a=v209_get(p,"action");
    if(!a)a=v209_get(p,"name");
    if(!a)a=v209_get(p,"tool");
    if(!a)a=v209_get(p,"function");
    static const char *const boxes[]={"data","arguments","args","input","payload","parameters",NULL};
    const cJSON *args=p;
    for(unsigned i=0;boxes[i];i++){
        const cJSON *v=v209_get(p,boxes[i]);
        if(cJSON_IsObject(v)){args=v;break;}
    }
    if(!a)a=v209_get(args,"action");
    int set=v209_is(a,"set_volume");
    if(!v209_is(v209_get(req,"method"),"device_action") ||
       (!set && !v209_is(a,"get_device_status"))){cJSON_Delete(req);return 0;}
    const cJSON *id=v209_get(req,"id");
    char idbuf[96];
    if((!cJSON_IsString(id) && !cJSON_IsNumber(id)) ||
       !cJSON_PrintPreallocated((cJSON *)id,idbuf,sizeof idbuf,0)){
        X202("vol_noid",gen,set);
        cJSON_Delete(req);return 1;
    }
    unsigned hash=2166136261U;
    for(const char *s=idbuf;*s;s++)hash=(hash^(unsigned char)*s)*16777619U;
    int dir=0,amount=0;
    unsigned fields=0;
    int ok=!set || v209_parse(args,&dir,&amount,&fields);
    cJSON_Delete(req);
    if(set)X202("vol_fields",gen,fields);
    int dup=set && ok && v209_last.valid && v209_last.gen==gen &&
        v209_last.hash==hash && v209_last.dir==dir && v209_last.amount==amount;
    unsigned before=s_settings.volume;
    if(set && ok && !dup){
        int step=(amount+5)/10;
        if(amount && !step)step=1;
        int next=dir?(int)before+dir*step:step;
        if(next<0)next=0;
        if(next>10)next=10;
        if(next!=(int)before){
            s_settings.volume=(unsigned)next;
            xiaotai_audio_set_volume(s_settings.volume);
            save_settings();
        }
        v209_last.gen=gen;v209_last.hash=hash;v209_last.dir=dir;
        v209_last.amount=amount;v209_last.valid=1;
    }
    unsigned level=s_settings.volume*10U;
    X202(!ok?"vol_invalid":dup?"vol_dup":set?"vol_set":"vol_get",gen,level);
    if(set && s_settings_save_failed)X202("vol_save_err",gen,1);
    char body[448];
    int n;
    if(ok){
        const char *mute=(s_settings.speaker_muted || !level)?"true":"false";
        n=snprintf(body,sizeof body,
            "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"ok\":true,\"status\":\"ok\","
            "\"volume\":%u,\"muted\":%s,\"data\":{\"volume\":%u,\"muted\":%s},"
            "\"message\":\"当前音量为%u%%%s%s\"}}",
            idbuf,level,mute,level,mute,level,s_settings.speaker_muted?"，扬声器已静音":"",
            s_settings_save_failed?"，设置尚未保存":"");
    }else n=snprintf(body,sizeof body,
        "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":-32602,"
        "\"message\":\"请指定0到100之间的音量百分比或明确的增减方向\"}}",idbuf);
    int rc=n>0 && (unsigned)n<sizeof body?
        xiaotai_tirtc_send_command(XIAOTAI_AI_COMMAND,body,(unsigned)n):-1;
    X202("vol_reply",gen,rc);
    (void)rc;
    return 1;
}
