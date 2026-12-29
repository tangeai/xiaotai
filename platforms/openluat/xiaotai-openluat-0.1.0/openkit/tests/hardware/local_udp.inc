/* Only compiled into the isolated hardware test for the pinned 2.6.3
 * EC71x mini ABI. No modem or server is needed. At the SDK boundary allow
 * only UDP datagrams between the two loopback ports owned by this process.
 * The port whitelist is cleared when each descriptor is released. */
#if !AIR_CALLTEST || AIR_ONLINE || AIR_SELFTEST
#error Hardware loopback cannot run in a product build
#endif
#include "tirtc/tgtrp.h"
typedef struct {uint8_t len,fam;uint16_t port;uint32_t ip;uint8_t zero[8];} ct_addr;
typedef struct {const ct_addr *name;uint32_t len;void *vec;int count;void *ctrl;uint32_t n;int flags;} ct_msg;
_Static_assert(sizeof(ct_addr)==16 && sizeof(ct_msg)==28,"EC71x lwIP address ABI");
#define CT_LOOP_IP 0x0100007fu
extern int __real_lwip_socket(int,int,int);
extern int __real_lwip_bind(int,const ct_addr*,uint32_t);
extern int __real_lwip_connect(int,const ct_addr*,uint32_t);
extern int __real_lwip_close(int);
extern int __real_lwip_sendto(int,const void*,unsigned,int,const ct_addr*,uint32_t);
extern int __real_lwip_sendmsg(int,const ct_msg*,int);
extern int __real_lwip_getaddrinfo(const char*,const char*,const void*,void*);
extern int lwip_getsockname(int,ct_addr*,uint32_t*);
extern int lwip_recvfrom(int,void*,unsigned,int,ct_addr*,uint32_t*);
static struct {uint16_t port;int fd;} ct_ports[12];
static volatile unsigned ct_denied,ct_packets,ct_ports_used,ct_socket_errors,ct_connects;
static int ct_block(void){ct_denied++;return -1;}
int __wrap_lwip_socket(int family,int type,int proto){
    if(family!=2||type!=2||(proto&&proto!=17))return ct_block();
    int fd=__real_lwip_socket(family,type,proto);
    if(fd<0)ct_socket_errors++;
    return fd;
}
int __wrap_lwip_getaddrinfo(const char *h,const char *service,const void *hints,void *r){
    if(h&&strcmp(h,"127.0.0.1")&&strcmp(h,"localhost"))return ct_block();
    return __real_lwip_getaddrinfo("127.0.0.1",service,hints,r);
}
int __wrap_lwip_close(int fd){
    liot_rtos_enter_critical();
    for(unsigned i=0;i<12;i++)if(ct_ports[i].port&&ct_ports[i].fd==fd){ct_ports[i].port=0;ct_ports_used--;}
    liot_rtos_exit_critical();
    return __real_lwip_close(fd);
}
int __wrap_lwip_bind(int fd,const ct_addr *name,uint32_t len){
    if(!name||len<16||name->fam!=2)return ct_block();
    ct_addr local={16,2,name->port,CT_LOOP_IP,{0}};
    int rc=__real_lwip_bind(fd,&local,16);
    if(rc){ct_socket_errors++;return rc;}
    uint32_t n=sizeof(local);
    if(lwip_getsockname(fd,&local,&n)||n<8||local.ip!=CT_LOOP_IP||!local.port)return ct_block();
    bool done=false;
    liot_rtos_enter_critical();
    for(unsigned i=0;i<12;i++)if(!ct_ports[i].port){
        ct_ports[i].fd=fd;ct_ports[i].port=local.port;ct_ports_used++;done=true;break;
    }
    liot_rtos_exit_critical();
    return done?0:ct_block();
}
static bool local_addr(const ct_addr *d,unsigned n){
    if(!d||n<8||d->fam!=2||!d->port||d->ip!=CT_LOOP_IP)return false;
    bool ok=false;
    liot_rtos_enter_critical();
    for(unsigned i=0;i<12;i++)if(ct_ports[i].port==d->port){ok=true;break;}
    liot_rtos_exit_critical();return ok;
}
int __wrap_lwip_connect(int fd,const ct_addr *d,uint32_t n){
    ct_connects++;
    if(!local_addr(d,n))return ct_block();
    return __real_lwip_connect(fd,d,n);
}
int __wrap_lwip_sendto(int fd,const void *p,unsigned size,int flags,const ct_addr *d,uint32_t n){
    if(!local_addr(d,n))return ct_block();
    int ret=__real_lwip_sendto(fd,p,size,flags,d,n);
    if(ret<0)ct_socket_errors++;else ct_packets++;
    return ret;
}
/* On-board latency fixture. Both directions stay on the local port allowlist.
 * Queue complete UDP datagrams (including the SDK's control/ACK packets), not
 * JPEG callbacks. A 25 ms one-way delay is active in the middle of round 2.
 * The only retained data are synthetic loopback packets, cleared on dequeue.
 * The actual socket write and the peer's byte checks remain mandatory. */
enum { CT_DELAY_SLOTS=40, CT_PAYLOAD=1536, CT_ONE_WAY=25 };
typedef struct {const uint8_t *base;unsigned len;} ct_vec_t;
typedef struct {
    int fd,flags;
    uint32_t when,release;
    ct_addr address;
    unsigned bytes;
    uint8_t data[CT_PAYLOAD];
} ct_datagram;
static struct {
    ct_datagram ring[CT_DELAY_SLOTS];
    uint32_t start,head,count,high,queued,sent,failed,max_ms,above;
    unsigned armed;
} latency;
static ct_msg release_msg;
static void ct_latency_start(unsigned n){
    memset(&latency,0,sizeof(latency));
    latency.start=tick();
    latency.armed=n==2;
}
/* A transport address may be embedded in a packed peer record. An M3
 * LDM or LDRD from such an object faults even with unaligned LDR enabled.
 * Never let the compiler use a struct assignment on an external pointer. */
static void ct_copy_header(void *to,const void *from,unsigned bytes){
    const volatile uint8_t *s=from;
    uint8_t *p=to;
    while(bytes--)*p++=*s++;
}
static int ct_enqueue(int fd,const ct_msg *m,int flags){
    int result=0;
    uint32_t at=tick();
    liot_rtos_enter_critical();
    unsigned age=at-latency.start;
    unsigned wait=latency.armed && age>=2000u && age<(AIR_CT_VIDEO_SECONDS*1000u-3000u)?CT_ONE_WAY:0u;
    if(wait||latency.count){
        ct_vec_t slices[16];
        const ct_vec_t *v=m->vec?slices:NULL;
        if(v&&m->count>0&&m->count<=16)ct_copy_header(slices,m->vec,m->count*sizeof(*v));
        unsigned n=0;
        bool ok=m->len==sizeof(ct_addr)&&m->count>0&&m->count<=16&&v&&!m->n&&!m->ctrl&&latency.count<CT_DELAY_SLOTS;
        for(int i=0;ok&&i<m->count;i++){
            if((!v[i].base&&v[i].len)||v[i].len>CT_PAYLOAD-n)ok=false;
            else n+=v[i].len;
        }
        if(!ok||!n){
            latency.failed++;result=-1;
        }else{
            ct_datagram *d=&latency.ring[(latency.head+latency.count)%CT_DELAY_SLOTS];
            d->fd=fd;d->flags=flags;d->when=at;d->release=at+wait;ct_copy_header(&d->address,m->name,sizeof(d->address));d->bytes=0;
            for(int i=0;i<m->count;i++){
                if(v[i].len)memcpy(d->data+d->bytes,v[i].base,v[i].len);
                d->bytes+=v[i].len;
            }
            latency.queued++;latency.count++;
            if(latency.high<latency.count)latency.high=latency.count;
            result=(int)n;
        }
    }
    liot_rtos_exit_critical();
    return result;
}

int __wrap_lwip_sendmsg(int fd,const ct_msg *msg,int flags){
    if(!msg)return ct_block();
    ct_msg local;
    ct_copy_header(&local,msg,sizeof(local));
    if(!local.name||local.len<8)return ct_block();
    ct_addr peer={0};
    ct_copy_header(&peer,local.name,local.len<sizeof(peer)?local.len:sizeof(peer));
    if(!local_addr(&peer,local.len))return ct_block();
    local.name=&peer;
    if(msg!=&release_msg){
        int queued=ct_enqueue(fd,&local,flags);
        if(queued)return queued;
    }
    int ret=__real_lwip_sendmsg(fd,msg,flags);
    if(ret<0)ct_socket_errors++;else ct_packets++;
    return ret;
}
static void ct_deliver(void){
    for(unsigned iter=0;iter<CT_DELAY_SLOTS;iter++){
        liot_rtos_enter_critical();
        ct_datagram *p=&latency.ring[latency.head];
        int ready=latency.count&&(int32_t)(tick()-p->release)>=0;
        liot_rtos_exit_critical();
        if(!ready)break;
        /* The head slot remains owned until the synchronous send completes.
         * Recheck that the destination is still one of our own sockets. */
        ct_vec_t v={p->data,p->bytes};
        release_msg=(ct_msg){&p->address,sizeof(ct_addr),&v,1,NULL,0,0};
        unsigned waited=tick()-p->when;
        int rc=__wrap_lwip_sendmsg(p->fd,&release_msg,p->flags);
        memset(&release_msg,0,sizeof(release_msg));
        liot_rtos_enter_critical();
        if(rc!=(int)p->bytes)latency.failed++;else latency.sent++;
        if(waited>=CT_ONE_WAY)latency.above++;
        if(waited>latency.max_ms)latency.max_ms=waited;
        memset(p,0,sizeof(*p));
        latency.head=(latency.head+1)%CT_DELAY_SLOTS;
        latency.count--;
        liot_rtos_exit_critical();
    }
}
static bool ct_latency_pass(void){
    CT("delay_ms",latency.armed?CT_ONE_WAY:0);CT("delay_put",latency.queued);
    CT("delay_sent",latency.sent);CT("delay_high",latency.high);CT("delay_wait",latency.max_ms);
    CT("delay_full",latency.above);CT("delay_bad",latency.failed);CT("delay_left",latency.count);
    return !latency.failed&&!latency.count&&latency.queued==latency.sent&&
           (!latency.armed||latency.above>=1000u);
}

static void ct_report_net(void){
    CT("packets",ct_packets);CT("ports",ct_ports_used);CT("blocked",ct_denied);
    CT("socket_err",ct_socket_errors);CT("connects",ct_connects);
}
static int ct_loop_check(void){
    int rc=-201;
    ct_addr d={16,2,0,CT_LOOP_IP,{0}};
    int f=__wrap_lwip_socket(2,2,17),g=__wrap_lwip_socket(2,2,17);
    if(f>=0&&g>=0){
        rc=-202;
        if(!__wrap_lwip_bind(f,&d,16)&&!__wrap_lwip_bind(g,&d,16)){
            uint32_t n=sizeof(d);
            rc=-203;
            if(!lwip_getsockname(g,&d,&n)){
                uint32_t received=0,word=0x4b315443;
                int len=__wrap_lwip_sendto(f,&word,4,0,&d,n);
                rc=-204;
                if(len==4){
                    rc=-205;
                    for(unsigned i=0;i<60;i++){
                        CT_SLEEP(5);n=sizeof(d);
                        if(lwip_recvfrom(g,&received,4,8,&d,&n)==4&&received==word&&local_addr(&d,n)){rc=0;break;}
                    }
                }
            }
        }
    }
    if(f>=0)__wrap_lwip_close(f);
    if(g>=0)__wrap_lwip_close(g);
    return rc;
}
