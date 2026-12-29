/* HM's binding, contact and token workers own each HTTP request synchronously.
 * Keep the original event contract and error paths. No user payloads in logs. */
#include "air_port.h"
#include "xt_system.h"
#include "liot_http.h"
#include "tirtc_network.h"
#include "recorder/trust.h"
#include <stdio.h>
#include <strings.h>
#if TIRTC_RECORDER
#include "recorder/internal.h"
#include "recorder/transport.h"
#endif

struct air_http{
    liot_httpc_url_s url;
    http_event_fn event;
    void *ctx,*rarg,*warg;
    http_read_fn read;
    http_write_fn write;
    const char *extra,*content;
    int timeout,method,length,status;
    bool running,stop;
};
static bool host_ok(const char *s,size_t n){
    if(!n||n>160)return false;
    for(size_t i=0;i<n;i++){
        char c=s[i];
        if(!(c>='A'&&c<='Z')&&!(c>='a'&&c<='z')&&!(c>='0'&&c<='9')&&c!='.'&&c!='-')return false;
    }
    return true;
}
int liot_httpc_url_parse(char *src,liot_httpc_url_s *url){
    if(!src||!url||strpbrk(src," \t\r\n#"))return 0;
    int tls=!strncmp(src,"https://",8);
    if(!tls&&strncmp(src,"http://",7))return 0;
    const char *host=src+(tls?8:7);
    size_t n=strcspn(host,":/?");
    if(!host_ok(host,n))return 0;
    const char *rest=host+n;
    unsigned port=tls?443:80;
    if(*rest==':'){
        port=0;rest++;
        while(*rest>='0'&&*rest<='9'){
            port=port*10+(*rest++-'0');
            if(port>65535)return 0;
        }
        if(!port)return 0;
    }
    if(*rest&&*rest!='/')return 0;
    url->scheme=tls;url->port=port;
    url->host=strndup(host,n);url->uri=strdup(*rest?rest:"/");
    if(url->host&&url->uri)return 1;
    free(url->host);free(url->uri);memset(url,0,sizeof(*url));return 0;
}
int liot_httpc_new(liot_http_client_t *h,http_event_fn event,void *arg){
    if(!h||!event)return -1;
    *h=calloc(1,sizeof(**h));if(!*h)return -1;
    (*h)->ctx=arg;(*h)->event=event;(*h)->timeout=30000;return 0;
}
int air_http_option(liot_http_client_t *handle,int opt,uintptr_t value){
    if(!handle||!*handle)return -1;
    struct air_http *c=*handle;
    switch(opt){
    case LIOT_HTTP_CLIENT_OPT_METHOD:c->method=(int)value;break;
    case LIOT_HTTP_CLIENT_OPT_URL:if(!value)return -1;c->url=*(liot_httpc_url_s *)value;break;
    case LIOT_HTTP_CLIENT_OPT_WRITE_DATA:c->warg=(void *)value;break;
    case LIOT_HTTP_CLIENT_OPT_WRITE_FUNC:c->write=(http_write_fn)value;break;
    case LIOT_HTTP_CLIENT_OPT_READ_DATA:c->rarg=(void *)value;break;
    case LIOT_HTTP_CLIENT_OPT_READ_FUNC:c->read=(http_read_fn)value;break;
    case LIOT_HTTP_CLIENT_OPT_UPLOAD_LEN:if(value>8192)return -1;c->length=(int)value;break;
    case LIOT_HTTP_CLIENT_OPT_WRITE_HEADER:c->extra=(const char *)value;break;
    case LIOT_HTTP_CLIENT_OPT_REQUEST_HEADER:c->content=(const char *)value;break;
    case LIOT_HTTP_CLIENT_OPT_RECV_TIMEOUT:
    case LIOT_HTTP_CLIENT_OPT_SEND_TIMEOUT:if(!value||value>90)return -1;c->timeout=value*1000;break;
    case LIOT_HTTP_CLIENT_OPT_PDPCID:
    case LIOT_HTTP_CLIENT_OPT_RAW_REQUEST:
    case LIOT_HTTP_CLIENT_OPT_BODY_DATA_TYPE:break;
    default:return -1;
    }
    return 0;
}
int liot_httpc_getinfo(liot_http_client_t *h,int key,int *out){
    if(!h||!*h||!out||key!=LIOT_HTTPC_STATUS_CODE)return -1;
    *out=(*h)->status;return 0;
}
int liot_httpc_is_running(liot_http_client_t *h){return h&&*h&&(*h)->running;}
int liot_httpc_stop(liot_http_client_t *h){if(h&&*h)(*h)->stop=true;return 0;}
int liot_httpc_release(liot_http_client_t *h){
    if(!h||!*h)return 0;
    struct air_http *c=*h;
    if(c->running)return -1;
    free(c->url.host);free(c->url.uri);memset(c,0,sizeof(*c));free(c);*h=NULL;return 0;
}
int liot_httpc_user_notify(liot_http_client_t *h,int op){return h&&*h&&op==LIOT_HTTPC_READ?0:-1;}
typedef struct {
    xt_stream_t *s;
    uint32_t deadline;
    unsigned pos,n;
    uint8_t block[1536];
    char line[1024];
} reader;
static int pull(reader *r){
    if(r->pos<r->n)return r->n-r->pos;
    int32_t dt=(int32_t)(r->deadline-xt->now_ms());
    if(dt<=0)return -1;
    int n=xt_stream_read(r->s,r->block,sizeof(r->block),dt);
    if(n<=0)return n<0?0:-1;
    r->pos=0;r->n=(unsigned)n;return n;
}
static int line(reader *r){
    unsigned n=0;
    for(;;){
        if(pull(r)<=0)return -1;
        unsigned c=r->block[r->pos++];
        if(c=='\n'){
            if(!n||r->line[n-1]!='\r')return -1;
            r->line[--n]=0;return n;
        }
        if(!c||n+1>=sizeof(r->line))return -1;
        r->line[n++]=(char)c;
    }
}
static bool number(const char *v,unsigned base,unsigned *result){
    unsigned out=0;bool digits=false;
    while(*v==' '||*v=='\t')v++;
    while(*v){
        unsigned c=(unsigned char)*v;
        if(c>='0'&&c<='9')c-='0';
        else if(c>='A'&&c<='F')c-='A'-10;
        else if(c>='a'&&c<='f')c-='a'-10;
        else break;
        if(c>=base||out>(65536u-c)/base)return false;
        out=out*base+c;v++;digits=true;
    }
    while(*v==' '||*v=='\t')v++;
    if(!digits||(*v&&!(base==16&&*v==';')))return false;
    *result=out;return true;
}
static int body(reader *r,unsigned n,char *out,unsigned *used,unsigned max){
    if(n>max-*used)return -1;
    while(n){
        int available=pull(r);if(available<=0)return -1;
        unsigned k=(unsigned)available<n?(unsigned)available:n;
        memcpy(out+*used,r->block+r->pos,k);
        *used+=k;r->pos+=k;n-=k;
    }
    return 0;
}
static int reply(xt_stream_t *s,int timeout,int *status,char *out,unsigned max){
    reader *r=calloc(1,sizeof(*r));if(!r)return -1;
    r->s=s;r->deadline=xt->now_ms()+timeout;
    int rc=-1,st=0;
    bool chunked=false,known=false;
    unsigned len=0,used=0,lines=0;
    if(line(r)<12||strncmp(r->line,"HTTP/1.",7)||r->line[8]!=' '||
        r->line[9]<'1'||r->line[9]>'5'||r->line[10]<'0'||r->line[10]>'9'||r->line[11]<'0'||r->line[11]>'9')goto done;
    st=(r->line[9]-'0')*100+(r->line[10]-'0')*10+r->line[11]-'0';
    while(++lines<=80){
        int n=line(r);if(n<0)goto done;if(!n)break;
        if(!strncasecmp(r->line,"Content-Length:",15)){
            if(known||!number(r->line+15,10,&len))goto done;
            known=true;
        }else if(!strncasecmp(r->line,"Transfer-Encoding:",18)){
            const char *v=r->line+18;while(*v==' '||*v=='\t')v++;
            if(chunked||strlen(v)!=7||strncasecmp(v,"chunked",7))goto done;
            chunked=true;
        }
    }
    if(lines>80||(known&&chunked))goto done;
    if(chunked){
        for(;;){
            if(line(r)<=0||!number(r->line,16,&len))goto done;
            if(!len){
                unsigned trailers=0;
                for(;;){int n=line(r);if(n<0||++trailers>24)goto done;if(!n)break;}
                break;
            }
            if(body(r,len,out,&used,max)||line(r)!=0)goto done;
        }
    }else if(known){
        if(body(r,len,out,&used,max))goto done;
    }else if(st!=204&&st!=304){
        for(;;){
            int n=pull(r);if(n<0)goto done;if(!n)break;
            if(body(r,(unsigned)n,out,&used,max))goto done;
        }
    }
    for(unsigned i=0;i<used;i++)if(!out[i])goto done;
    out[used]=0;*status=st;rc=(int)used;
done:
    memset(r,0,sizeof(*r));free(r);return rc;
}
int liot_httpc_perform(liot_http_client_t *h){
    if(!h||!*h||!tirtc_network_is_ready())return -1;
    struct air_http *c=*h;
    if(!c->url.host||!c->write||c->running||c->method>LIOT_HTTPC_METHOD_PUT)return -1;
    int error=0,result=-1;
    char *buf=malloc(32769);
    if(!buf)return -1;
    c->running=true;
    xt_stream_t *s=xt_stream_open(c->url.host,(uint16_t)c->url.port,c->timeout,c->url.scheme?recorder_root_pem:NULL,&error);
    c->event(h,LIOT_HTTPC_SESSION_OPEN,s?0:LIOT_HTTPC_ERR_SOCKET_FAILURE,c->ctx);
    if(!s)goto done;
    const char *content=c->content?c->content:"",*extra=c->extra?c->extra:"";
    size_t ex_len=strlen(extra);
    bool terminated=ex_len>=2&&!strcmp(extra+ex_len-2,"\r\n");
    if(strstr(extra,"\r\n\r\n")||strpbrk(content,"\r\n"))goto done;
    const char *method=c->method==LIOT_HTTPC_METHOD_POST?"POST":c->method==LIOT_HTTPC_METHOD_PUT?"PUT":"GET";
    int n=snprintf(buf,4096,"%s %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\nAccept: application/json\r\n"
        "Accept-Encoding: identity\r\n%s%s%s%sContent-Length: %d\r\n\r\n",method,c->url.uri,c->url.host,(unsigned)c->url.port,
        content,*content?"\r\n":"",extra,*extra&&!terminated?"\r\n":"",c->length);
    if(n<=0||n>=4096||xt_stream_write(s,buf,n,c->timeout))goto done;
    if(c->length){
        c->event(h,LIOT_HTTPC_UPLOAD_START,0,c->ctx);
        if(!c->read||c->read(h,c->rarg,buf,c->length)!=c->length||xt_stream_write(s,buf,c->length,c->timeout))goto done;
    }
    if(c->stop)goto done;
    int size=reply(s,c->timeout,&c->status,buf,32768);
    if(size<0)goto done;
    c->event(h,LIOT_HTTPC_RESPONSE_STATUS,0,c->ctx);
    if(size&&c->write(h,c->warg,buf,size,1)!=size)goto done;
    result=0;
done:
    if(s)xt_stream_close(s);
    xt->report("live.http.status",result?(error?error:-5):c->status);
    c->event(h,LIOT_HTTPC_RESPONSE_COMPLETE,result,c->ctx);
    c->running=false;
    c->event(h,LIOT_HTTPC_SESSION_CLOSE,result,c->ctx);
    memset(buf,0,32769);free(buf);
    return 0;
}
#if TIRTC_RECORDER
static bool live_request(const demo_binding_service_context_t *id){
    return !rec_cancelled()&&tirtc_network_is_ready()&&demo_binding_service_context_current(id);
}
int rec_exchange(const demo_binding_service_context_t *id,const char *path,const char *token,uint8_t cid,
                 const rec_body_t *form,char *response,int *status){
    (void)cid;
    static const char caps[]="{\"pipelines\":[\"audio_asr_llm\"],\"audio_formats\":[{\"codec\":\"opus\","
        "\"container\":\"ogg\",\"sample_rate_hz\":16000,\"channels\":1}]}";
    if(!id||!path||*path!='/'||!token||!*token||strpbrk(token,"\r\n")||strpbrk(path," \r\n")||
       !status||!response||!live_request(id))return -1;
    bool negotiate=!form&&!strcmp(path,REC_NEGOTIATE_PATH);
    if(form&&(form->file_size>REC_POST_MAX||form->head_size>REC_FORM_MAX||form->tail_size>REC_FORM_MAX||
       !form->next||form->size!=form->head_size+form->tail_size+form->file_size))return -1;
    int err=0,rc=-1;
    xt_stream_t *s=xt_stream_open(REC_HOST,443,20000,recorder_root_pem,&err);
    if(!s)return -1;
    char hdr[2048];unsigned length=negotiate?sizeof(caps)-1:form?form->size:0;
    int n=snprintf(hdr,sizeof(hdr),"%s %s HTTP/1.1\r\nHost: " REC_HOST "\r\nAuthorization: Bearer %s\r\n"
        "Accept: application/json\r\nAccept-Encoding: identity\r\nConnection: close\r\nContent-Type: %s\r\nContent-Length: %u\r\n\r\n",
        (form||negotiate)?"POST":"GET",path,token,form?"multipart/form-data; boundary=" REC_BOUNDARY:"application/json",length);
    if(n<0||(size_t)n>=sizeof(hdr)||!live_request(id)||xt_stream_write(s,hdr,n,10000))goto done;
    if(negotiate&&xt_stream_write(s,caps,sizeof(caps)-1,10000))goto done;
    if(form){
        if(xt_stream_write(s,form->head,form->head_size,10000))goto done;
        size_t uploaded=0;
        while(uploaded<form->file_size){
            const uint8_t *p=NULL;size_t nbytes=0;
            if(!live_request(id)||!form->next(form->source,&p,&nbytes)||!p||!nbytes||
                nbytes>form->file_size-uploaded||xt_stream_write(s,p,nbytes,12000))goto done;
            uploaded+=nbytes;
            if(form->progress)form->progress(uploaded,form->file_size);
        }
        if(!live_request(id)||xt_stream_write(s,form->tail,form->tail_size,10000))goto done;
    }
    if(reply(s,30000,status,response,REC_HTTP_MAX-1)>=0&&live_request(id))rc=0;
done:
    if(rc)response[0]=0;
    memset(hdr,0,sizeof(hdr));xt_stream_close(s);return rc;
}
#endif
