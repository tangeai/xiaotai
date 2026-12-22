/* 208D1. Only projected fields enter this ring. No PCM/RTC sender hooks.
 * The control task drains at most one entry per poll, after X202. */
typedef struct { unsigned ms,gen; char text[136]; } rpc208_row;
static struct {
    rpc208_row rows[6];
    unsigned head,count,lost;
} rpc208;

static void rpc208_push(rpc208_row *row)
{
    row->ms=rtos_get_time();
    unsigned key=rtos_enter_critical();
    if(rpc208.count==6)rpc208.lost++;
    else {
        rpc208.rows[(rpc208.head+rpc208.count)%6]=*row;
        rpc208.count++;
    }
    rtos_exit_critical(key);
}

int rpc208_pending(void)
{
    unsigned key=rtos_enter_critical(),count=rpc208.count;
    rtos_exit_critical(key);
    return count!=0;
}

int rpc208_pop(char *line,unsigned cap)
{
    unsigned key=rtos_enter_critical();
    if(!rpc208.count){rtos_exit_critical(key);return 0;}
    rpc208_row row=rpc208.rows[rpc208.head];
    unsigned lost=rpc208.lost;
    rpc208.head=(rpc208.head+1)%6;
    rpc208.count--;
    rtos_exit_critical(key);
    return snprintf(line,cap,"[X208D] %u %u lost=%u %s\n",row.ms,row.gen,lost,row.text);
}

/* Keep a readable command skeleton. Never retain free dictation, names,
 * contact IDs or digit strings. Allow short levels only in volume requests. */
static void rpc208_text(unsigned gen,const char *s)
{
    static const char *const words[]={
        "小钛","微信","电话","联系人","设备","通话","语音","拨打","呼叫","拨通",
        "音量","声音","扬声器","喇叭","百分之","调节","增大","减小","调高",
        "调低","调大","调小","最大","最小","静音","取消","大一点","小一点",
        "现在","多少","设置","给","打","拨","把","到","为","请","帮我","级","档",NULL
    };
    rpc208_row row={.gen=gen};
    strcpy(row.text,"asr ");
    unsigned n=4;
    int volume=strstr(s,"音量") || strstr(s,"声音") || strstr(s,"扬声器");
    while(*s && n+14<sizeof(row.text)){
        unsigned len=0;
        for(unsigned i=0;words[i];i++){
            unsigned k=strlen(words[i]);
            if(!strncmp(s,words[i],k)){len=k;break;}
        }
        if(volume && !len){
            static const char *const digits[]={"零","一","二","两","三","四","五","六","七","八","九","十","百",NULL};
            unsigned k=0,num=0;
            while(s[k]){
                if(s[k]>='0' && s[k]<='9')k++;
                else {
                    unsigned j=0;
                    while(digits[j] && strncmp(s+k,digits[j],3))j++;
                    if(!digits[j])break;
                    k+=3;
                }
                num++;
            }
            if(num>3){s+=k;if(row.text[n-1]!='*')row.text[n++]='*';continue;}
            if(k)len=k+(s[k]=='%');
        }
        if(len){memcpy(row.text+n,s,len);n+=len;s+=len;}
        else {if(row.text[n-1]!='*')row.text[n++]='*';s++;}
    }
    if(*s)row.text[n++]='~';
    row.text[n]=0;
    rpc208_push(&row);
}

static const cJSON *rpc208_get(const cJSON *p,const char *key)
{
    return cJSON_IsObject(p)?cJSON_GetObjectItemCaseSensitive(p,key):NULL;
}
static const char *rpc208_str(const cJSON *p,const char *key)
{
    const cJSON *v=rpc208_get(p,key);
    return cJSON_IsString(v) && v->valuestring && *v->valuestring?v->valuestring:NULL;
}
/* Only protocol identifiers, never arbitrary string values. */
static const char *rpc208_ident(const char *s)
{
    if(!s)return "-";
    unsigned run=0;
    for(unsigned i=0;s[i];i++){
        char c=s[i];
        if(i>=24)return "?";
        if(c>='0' && c<='9'){if(++run>3)return "?";continue;}
        run=0;
        if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c=='.'||c=='-'))return "?";
    }
    return s;
}
/* Flat params.name can also be a contact. Emit only recognized tool names
 * from that slot. Keep other action identifiers in their dedicated slots. */
static const char *rpc208_name(const char *s)
{
    if(!s)return NULL;
    static const char *const names[]={
        "call_device","device_call","start_device_call","call_contact","call",
        "call_wechat","wechat_call","call_wechat_contact","call_voip_contact","voip_call",
        "get_device_status","set_volume","adjust_volume","change_volume","get_volume","volume_up","volume_down",
        "increase_volume","decrease_volume","setvolume","adjustvolume","getvolume",
        "volume","set_speaker_volume","set_device_volume","set_audio_volume",
        "set_mute","mute","unmute",NULL
    };
    for(unsigned i=0;names[i];i++){
        unsigned k=0;
        for(;names[i][k];k++){
            char c=s[k];
            if(c>='A' && c<='Z')c+='a'-'A';
            if(c!=names[i][k])break;
        }
        if(!names[i][k] && !s[k])return s;
    }
    return "?";
}
static int rpc208_level(const cJSON *v,int *out)
{
    if(cJSON_IsNumber(v) && v->valuedouble>=-100 && v->valuedouble<=100 &&
       v->valuedouble==(int)v->valuedouble){*out=(int)v->valuedouble;return 1;}
    if(!cJSON_IsString(v) || !v->valuestring)return 0;
    const char *p=v->valuestring;
    int sign=*p=='-'?-1:1;
    if(*p=='-' || *p=='+')p++;
    unsigned n=0,a=0;
    while(*p>='0' && *p<='9' && n<3){a=a*10+(*p++-'0');n++;}
    if(!n || *p || a>100)return 0;
    *out=(int)a*sign;
    return 1;
}
static void rpc208_object(unsigned gen,const cJSON *root)
{
    const cJSON *p=rpc208_get(root,"params"),*args=p;
    const char *method=rpc208_str(root,"method");
    static const char *const nested[]={"data","arguments","args","input","payload","parameters",NULL};
    const char *shape="flat";
    for(unsigned i=0;nested[i];i++){
        const cJSON *v=rpc208_get(p,nested[i]);
        if(cJSON_IsObject(v)){args=v;shape=nested[i];break;}
    }
    const char *action=rpc208_str(p,"action");
    if(!action && method && !strcmp(method,"device_action"))action=rpc208_name(rpc208_str(p,"name"));
    if(!action)action=rpc208_str(p,"tool");
    if(!action)action=rpc208_str(p,"function");
    if(!action)action=rpc208_str(args,"action");
    if(!action)action=rpc208_str(args,"tool");
    if(!action)action=rpc208_str(args,"function");
    static const char *const channels[]={"channel","contact_type","target_type","contact_source","route",NULL};
    const char *ch=NULL;
    for(unsigned i=0;channels[i] && !ch;i++){
        ch=rpc208_str(args,channels[i]);
        if(!ch)ch=rpc208_str(p,channels[i]);
    }
    if(ch && (!strcmp(ch,"微信联系人") || !strcmp(ch,"微信")))ch="wx";
    if(ch && (!strcmp(ch,"设备联系人") || !strcmp(ch,"设备")))ch="device";
    const char *route="-";
    if(ch){
        static const char *const safe[]={"wx","wechat","wechat_voip","voip","device","call","device_call","tirtc",NULL};
        route="?";
        for(unsigned i=0;safe[i];i++)if(!strcmp(ch,safe[i]))route=safe[i];
    }
    static const char *const levels[]={"volume","level","percent","value","delta","step","volume_level",NULL};
    const char *field="-"; int val=0;
    for(unsigned i=0;levels[i];i++){
        const cJSON *v=rpc208_get(args,levels[i]);
        if(!v)v=rpc208_get(p,levels[i]);
        if(!v)continue;
        field=levels[i];
        if(!rpc208_level(v,&val))field="masked";
        break;
    }
    rpc208_row row={.gen=gen};
    int n=snprintf(row.text,sizeof row.text,"rpc m=%s a=%s box=%s ch=%s id=%u %s=%d",
        rpc208_ident(method),rpc208_ident(action),shape,route,
        (unsigned)(rpc208_get(root,"id")!=NULL),field,val);
    if(n<0 || (unsigned)n>=sizeof row.text)strcpy(row.text,"rpc overflow");
    rpc208_push(&row);
}
static void rpc208_json(unsigned gen,const char *json,unsigned length)
{
    /* Executed by the media event consumer, never by the network callback. */
    cJSON *root=length<=2048?cJSON_ParseWithLength(json,length):NULL;
    if(cJSON_IsObject(root))rpc208_object(gen,root);
    else {
        rpc208_row row={.gen=gen};
        strcpy(row.text,length>2048?"rpc oversize":"rpc bad_json");
        rpc208_push(&row);
    }
    cJSON_Delete(root);
}
