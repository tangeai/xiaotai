/* MQTT 3.1.1 transport for the HM temporary and formal channels.
 * Each client has one reader; writes (including PUBACK) are serialized.
 * Disconnect retires the reader before HM reuses a slot. */
#include "air_port.h"
#include "xt_system.h"
#include "liot_mqtt_client.h"
#include "tirtc_mqtt_compat.h"
#include "tirtc_network.h"
#include "recorder/trust.h"
typedef struct air_mqtt client;
enum { MAX_PAYLOAD=12288,MAX_TOPIC=512 };
static uint32_t clock_ms(void){return liot_rtos_get_running_time();}
static void signal_event(liot_mqtt_client_t *handle,int event,int status){
    client *m=*handle;m->event(handle,event,m->event_arg,&status);
}
static bool field(uint8_t *p,unsigned cap,unsigned *n,const char *s){
    if(!s)return false;
    size_t len=strlen(s);
    if(len>65535u||*n+len+2>cap)return false;
    p[(*n)++]=len>>8;p[(*n)++]=len;
    memcpy(p+*n,s,len);*n+=len;return true;
}
static unsigned word(const uint8_t *p){return ((unsigned)p[0]<<8)|p[1];}
static int packet(client *m,uint8_t type,const void *bytes,unsigned len){
    uint8_t hdr[5]={type};unsigned n=1,remaining=len;
    do{
        uint8_t v=remaining&127;remaining>>=7;
        hdr[n++]=v|(remaining?128:0);
    }while(remaining&&n<sizeof(hdr));
    if(remaining||liot_rtos_mutex_lock(m->lock,5000))return -1;
    int rc=-1;
    if(m->transport&&(!m->stop||type==0xe0)){
        rc=xt_stream_write(m->transport,hdr,n,4000);
        if(!rc&&len)rc=xt_stream_write(m->transport,bytes,len,4000);
        if(!rc)m->last_io=clock_ms();
    }
    if(rc&&type!=0xe0)m->stop=2;
    liot_rtos_mutex_unlock(m->lock);
    return rc;
}
static int readn(client *m,uint8_t *p,unsigned n,unsigned limit){
    uint32_t start=clock_ms();
    while(n&&!m->stop&&clock_ms()-start<limit){
        int k=xt_stream_read(m->transport,p,n,350);
        if(k<0)return -1;
        p+=k;n-=k;
    }
    return n?-1:0;
}
static int dispatch(liot_mqtt_client_t *handle,uint8_t head,uint8_t *p,unsigned n){
    client *m=*handle;
    switch(head>>4){
    case 3:{
        int qos=(head>>1)&3;
        if(n<2||qos>1)return -1;
        unsigned len=word(p),start=len+2;
        if(!len||len>MAX_TOPIC||start+(qos?2u:0u)>n||memchr(p+2,0,len))return -1;
        char topic[MAX_TOPIC+1];memcpy(topic,p+2,len);topic[len]=0;
        unsigned id=0;
        if(qos){id=word(p+start);if(!id)return -1;start+=2;}
        if(m->incoming)m->incoming(handle,m->msg_arg,id,topic,p+start,(unsigned short)(n-start));
        if(qos){uint8_t ack[2]={id>>8,id};return packet(m,0x40,ack,2);}
        return 0;
    }
    case 4:
        if(n!=2)return -1;
        if(word(p)==m->pub_id)signal_event(handle,LIOT_MQTT_PUB_EVENT,0);
        return 0;
    case 9:
        if(n<3||word(p)!=m->sub_id)return -1;
        signal_event(handle,LIOT_MQTT_SUB_EVENT,p[2]<=1?0:-1);return 0;
    case 11:return n==2?0:-1;
    case 13:return n? -1:0;
    default:return -1;
    }
}
static int loop(liot_mqtt_client_t *handle,uint8_t *p){
    client *m=*handle;uint32_t ping=0;
    while(!m->stop&&tirtc_network_is_ready()){
        uint32_t now=clock_ms();
        if(ping&&now-ping>10000)return -1;
        if(!ping&&now-m->last_io>30000u){
            if(packet(m,0xc0,NULL,0))return -1;
            ping=now;
        }
        uint8_t head;
        int first=xt_stream_read(m->transport,&head,1,240);
        if(first<0)return -1;
        if(!first)continue;
        uint32_t n=0;
        for(unsigned count=0;count<4;count++){
            uint8_t byte=0;if(readn(m,&byte,1,2500))return -1;
            n|=(unsigned)(byte&127)<<(count*7);
            if(n>MAX_PAYLOAD)return -1;
            if(!(byte&128))break;
            if(count>=3)return -1;
        }
        if(readn(m,p,n,8000))return -1;
        p[n]=0;
        if(head==0xd0)ping=0;
        if(dispatch(handle,head,p,n))return -1;
    }
    return m->stop==1?0:-1;
}
static int start(client *m,uint8_t *p){
    bool tls=!strncmp(m->endpoint,"mqtts://",8);
    char *host=m->endpoint+(tls?8:7);
    char *colon=strchr(host,':');unsigned port=tls?8883:1883;
    if(colon){
        *colon++=0;port=0;
        while(*colon){
            if(*colon<'0'||*colon>'9')return -1;
            port=port*10+(*colon++-'0');
            if(port>65535)return -1;
        }
    }
    if(!port||!*host||strpbrk(host," \r\n\t/#?@"))return -1;
    int err=-1;
    m->transport=xt_stream_open(host,(uint16_t)port,15000,tls?recorder_root_pem:NULL,&err);
    if(!m->transport)return err;
    static const uint8_t init[]={0,4,'M','Q','T','T',4,0xc2,0,60};
    unsigned n=sizeof(init);
    memcpy(p,init,n);
    if(!field(p,MAX_PAYLOAD,&n,m->cfg.client_id)||!field(p,MAX_PAYLOAD,&n,m->cfg.client_user)||
       !field(p,MAX_PAYLOAD,&n,m->cfg.client_pass))return -2;
    int rc=packet(m,0x10,p,n);memset(p,0,n);
    if(rc||readn(m,p,4,10000)||p[0]!=0x20||p[1]!=2||p[2]!=0)return -3;
    return p[3];
}
static void worker(void *arg){
    liot_mqtt_client_t *handle=arg;
    client *m=*handle;
    uint8_t *buf=malloc(MAX_PAYLOAD+1u);
    int rc=buf?start(m,buf):-1;
    xt->report("live.mqtt.conn",rc);
    m->state=rc?MQTT_CONN_CONNECT_FAIL:MQTT_CONN_CONNECTED;
    signal_event(handle,LIOT_MQTT_CONNECT_EVENT,rc);
    if(!rc){
        int fail=loop(handle,buf);
        if(m->stop==1)packet(m,0xe0,NULL,0);
        m->state=MQTT_CONN_DISCONNECTED;
        signal_event(handle,LIOT_MQTT_DISCONNECT_EVENT,fail);
        if(fail&&m->stop!=1&&m->exception)m->exception(handle);
    }
    liot_rtos_mutex_lock(m->lock,LIOT_WAIT_FOREVER);
    if(m->transport){xt_stream_close(m->transport);m->transport=NULL;}
    liot_rtos_mutex_unlock(m->lock);
    if(buf){memset(buf,0,MAX_PAYLOAD+1u);free(buf);}
    liot_rtos_enter_critical();m->active=0;liot_rtos_exit_critical();
    liot_rtos_task_delete(NULL);
}
int liot_mqtt_client_init_ex(liot_mqtt_client_t *h,int cid,mqtt_event_fn fn,void *arg){
    (void)cid;
    if(!h||*h||!fn)return -1;
    client *m=calloc(1,sizeof(*m));
    if(!m)return -1;
    if(liot_rtos_mutex_create(&m->lock)){free(m);return -1;}
    m->event=fn;m->event_arg=arg;m->state=MQTT_CONN_DEFAULT;*h=m;return 0;
}
int liot_mqtt_set_inpub_callback(liot_mqtt_client_t *h,mqtt_publish_fn cb,void *arg){
    if(!h||!*h||(*h)->active)return -1;
    (*h)->incoming=cb;(*h)->msg_arg=arg;return 0;
}
int liot_mqtt_connect(liot_mqtt_client_t *h,const char *url,void *a,void *b,const liot_mqtt_client_option *opt,mqtt_exception_fn lost){
    (void)a;(void)b;
    if(!h||!*h||!url||!opt||(*h)->active||!tirtc_network_is_ready()||
       (strncmp(url,"mqtt://",7)&&strncmp(url,"mqtts://",8))||strlen(url)>=sizeof((*h)->endpoint))return -1;
    client *m=*h;
    strcpy(m->endpoint,url);m->cfg=*opt;m->exception=lost;
    m->state=MQTT_CONN_CONNECTING;m->active=1;m->stop=0;
    void *task;
    if(liot_rtos_task_create(&task,24*1024,10,"air_mqtt",worker,h)){
        m->state=MQTT_CONN_CONNECT_FAIL;m->active=0;return -1;
    }
    return LIOT_MQTTCLIENT_WOUNDBLOCK;
}
int liot_mqtt_client_state(const liot_mqtt_client_t *h){return h&&*h?(*h)->state:MQTT_CONN_CLOSED;}
static uint16_t next_id(client *m){
    liot_rtos_enter_critical();
    if(!++m->seq)++m->seq;
    uint16_t id=m->seq;liot_rtos_exit_critical();return id;
}
int liot_mqtt_sub_unsub(liot_mqtt_client_t *h,const char *topic,int qos,void *a,void *b,int subscribe){
    (void)a;(void)b;
    if(liot_mqtt_client_state(h)!=MQTT_CONN_CONNECTED||!topic||qos<0||qos>1)return -1;
    client *m=*h;
    uint8_t p[MAX_TOPIC+5];unsigned n=2;
    if(!field(p,sizeof(p)-1,&n,topic))return -1;
    uint16_t id=next_id(m);m->sub_id=id;
    p[0]=id>>8;p[1]=id;
    if(subscribe)p[n++]=qos;
    return packet(m,subscribe?0x82:0xa2,p,n)?-1:LIOT_MQTTCLIENT_WOUNDBLOCK;
}
int liot_mqtt_publish(liot_mqtt_client_t *h,const char *topic,const void *bytes,unsigned short len,int qos,int retain,void *a,void *b){
    (void)a;(void)b;
    if(liot_mqtt_client_state(h)!=MQTT_CONN_CONNECTED||!topic||(!bytes&&len)||qos<0||qos>1)return -1;
    client *m=*h;unsigned cap=strlen(topic)+4+len;
    if(cap>MAX_PAYLOAD)return -1;
    uint8_t *p=malloc(cap);if(!p)return -1;
    unsigned n=0;
    if(!field(p,cap,&n,topic)){free(p);return -1;}
    if(qos){
        uint16_t id=next_id(m);m->pub_id=id;
        p[n++]=id>>8;p[n++]=id;
    }
    if(len)memcpy(p+n,bytes,len);
    int rc=packet(m,0x30|(qos<<1)|!!retain,p,n+len);
    memset(p,0,cap);free(p);return rc?-1:LIOT_MQTTCLIENT_SUCCESS;
}
int liot_mqtt_disconnect(liot_mqtt_client_t *h,void *a,void *b){
    (void)a;(void)b;
    if(!h||!*h)return 0;
    client *m=*h;
    liot_rtos_enter_critical();
    if(m->active){
        if(m->state==MQTT_CONN_CONNECTED)m->state=MQTT_CONN_IS_DISCONNECTING;
        m->stop=1;
    }
    liot_rtos_exit_critical();
    return m->active?LIOT_MQTTCLIENT_WOUNDBLOCK:0;
}
int liot_mqtt_client_deinit(liot_mqtt_client_t *h){
    if(!h||!*h)return 0;
    client *m=*h;
    m->stop=1;
    uint32_t started=clock_ms();
    while(m->active&&clock_ms()-started<500u)liot_rtos_task_sleep_ms(10);
    if(m->active)return -1;
    m->state=MQTT_CONN_CLOSED;
    signal_event(h,LIOT_MQTT_CLOSE_EVENT,0);
    liot_rtos_mutex_delete(m->lock);
    *h=NULL;memset(m,0,sizeof(*m));free(m);return 0;
}
bool tirtc_mqtt_cleanup_complete(const liot_mqtt_client_t *h){return !h||!*h;}
