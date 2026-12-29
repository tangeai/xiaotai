/* Adapter for the pinned EC71x SDK socket API. No address, payload or
 * connection identifier is logged. No timers, waits, callbacks or allocation
 * inside the adapter. The call-test firewall still owns every destination. */
#include "air_port.h"
#include "liot_os.h"
#include <stdint.h>
#include <string.h>
typedef struct {const uint8_t *ptr;unsigned size;} air_iov_t;
typedef struct {
    const void *address;
    uint32_t length;
    const air_iov_t *iov;
    int count;
    const void *control;
    uint32_t control_bytes;
    int flags;
} air_msg_t;
_Static_assert(sizeof(air_msg_t)==28&&sizeof(air_iov_t)==8,"EC71x message ABI");
extern int base_lwip_sendmsg(int,const air_msg_t *,int);
extern int base_lwip_recvfrom(int,void *,unsigned,int,void *,uint32_t *);
extern int base_lwip_recv(int,void *,unsigned,int);
extern int base_lwip_select(int,void *,void *,void *,void *);
extern volatile int air_sock_error __asm__("errno");
typedef struct {
    uint32_t tx,rx,bytes_out,bytes_in,addr,plain,gathered,partial,large;
    uint32_t tx_fail,rx_fail,again,peak,tx_wait,rx_wait,tx_at,rx_at;
    uint32_t polls,timeouts,sel_error,sel_wait,send_gap,recv_gap;
    int last_errno,last_rx_errno;
    uint32_t updates,low,latest;
} link_counts;
static link_counts io;
static volatile unsigned epoch;
static unsigned seq;
/* Caller owns the FreeRTOS critical section. No I/O from SDK callbacks. */
void air_bwe_note(uint32_t bps){
    if(epoch&&bps){
        if(!io.low||io.low>bps)io.low=bps;
        io.latest=bps;io.updates++;
    }
}
void air_link_start(void){
    liot_rtos_enter_critical();
    memset(&io,0,sizeof(io));
    if(!++seq)++seq;
    epoch=seq;
    liot_rtos_exit_critical();
}
#define STAT(name,v) xt->report("live.wire." name,(int32_t)(v))
void air_link_stats(int final){
    link_counts v;
    uint32_t t=xt->now_ms();
    liot_rtos_enter_critical();
    v=io;
    if(final)epoch=0;
    liot_rtos_exit_critical();
    STAT("at",t);STAT("tx",v.tx);STAT("out",v.bytes_out);STAT("in",v.bytes_in);
    STAT("fail",v.tx_fail);STAT("again",v.again);
    STAT("tx_idle",v.tx_at?(int32_t)(t-v.tx_at):-1);
    STAT("rx_idle",v.rx_at?(int32_t)(t-v.rx_at):-1);
    if(!final)return;
    STAT("bwe_count",v.updates);STAT("bwe_low",v.low);STAT("bwe_last",v.latest);
    STAT("rx",v.rx);STAT("with_addr",v.addr);STAT("no_addr",v.plain);
    STAT("gathered",v.gathered);STAT("large",v.large);
    STAT("partial",v.partial);STAT("peak",v.peak);STAT("err",v.last_errno);
    STAT("rx_fail",v.rx_fail);STAT("rx_err",v.last_rx_errno);
    STAT("tx_ms",v.tx_wait);STAT("rx_ms",v.rx_wait);
    STAT("tx_gap",v.send_gap);STAT("rx_gap",v.recv_gap);
    STAT("poll",v.polls);STAT("timeouts",v.timeouts);STAT("poll_fail",v.sel_error);
    STAT("poll_ms",v.sel_wait);
}
static void high(uint32_t *v,uint32_t x){if(x>*v)*v=x;}
static void timed(uint32_t *at,uint32_t *gap,uint32_t t){
    if(*at&&(int32_t)(t-*at)<0)return;
    if(*at)high(gap,t-*at);
    *at=t;
}
/* lwIP invokes netconn_write_partly once per vector on a TCP socket.
 * Keep all bytes and boundaries of one SDK sendmsg together when it fits.
 * Avoid borrowing the application JPEG buffer past sendmsg. Oversized,
 * unusual and concurrent writes retain the SDK's original representation. */
static void air_copy_iov_header(void *out,const void *data,unsigned size){
    const volatile uint8_t *src=data;
    uint8_t *dst=out;
    while(size--)*dst++=*src++;
}
static uint8_t joined[1664] __attribute__((aligned(8)));
static unsigned busy;
int lwip_sendmsg(int fd,const air_msg_t *m,int flags){
    unsigned tag=epoch;
    if(!tag)return base_lwip_sendmsg(fd,m,flags);
    uint32_t start=xt->now_ms();
    const air_msg_t *req=m;
    air_msg_t one,header;
    air_iov_t slices[16];
    if(m){
        air_copy_iov_header(&header,m,sizeof(header));
        m=&header;
        if(m->iov&&m->count>0&&m->count<=16){
            air_copy_iov_header(slices,m->iov,m->count*sizeof(*slices));
            header.iov=slices;
        }
    }
    air_iov_t vec;
    unsigned size=0,own=0;
    if(m&&m->iov&&m->count>=1&&m->count<=16){
        for(int i=0;i<m->count;i++){
            if((!m->iov[i].ptr&&m->iov[i].size)||m->iov[i].size>65535u-size){size=0;break;}
            size+=m->iov[i].size;
        }
        if(size&&size<=sizeof(joined)&&m->count>1&&!m->control&&!m->control_bytes){
            liot_rtos_enter_critical();
            if(!busy){busy=1;own=1;}
            liot_rtos_exit_critical();
            if(own){
                unsigned offset=0;
                for(int i=0;i<m->count;i++){
                    unsigned n=m->iov[i].size;
                    if(n)memcpy(joined+offset,m->iov[i].ptr,n);
                    offset+=n;
                }
                vec=(air_iov_t){joined,size};one=*m;one.iov=&vec;one.count=1;req=&one;
            }
        }
    }
    int rc=base_lwip_sendmsg(fd,req,flags);
    int err=rc<0?air_sock_error:0;
    uint32_t done=xt->now_ms();
    if(own)memset(joined,0,size);
    liot_rtos_enter_critical();
    if(own)busy=0;
    if(tag==epoch){
        if(m&&m->address)io.addr++;else io.plain++;
        io.gathered+=own;
        high(&io.tx_wait,done-start);
        if(rc>0){
            io.tx++;io.bytes_out+=(unsigned)rc;
            if(size&&(unsigned)rc!=size)io.partial++;
            if(rc>=800)io.large++;
            high(&io.peak,(unsigned)rc);
            timed(&io.tx_at,&io.send_gap,done);
        }else{
            io.tx_fail++;io.last_errno=err;
            if(err==11)io.again++;
        }
    }
    liot_rtos_exit_critical();
    return rc;
}
static int received(unsigned tag,uint32_t start,int rc){
    int err=rc<0?air_sock_error:0;
    uint32_t done=xt->now_ms();
    liot_rtos_enter_critical();
    if(tag==epoch){
        high(&io.rx_wait,done-start);
        if(rc>0){
            io.rx++;io.bytes_in+=(unsigned)rc;
            timed(&io.rx_at,&io.recv_gap,done);
        }else if(rc<0&&err!=11){io.rx_fail++;io.last_rx_errno=err;}
    }
    liot_rtos_exit_critical();
    return rc;
}
int lwip_recvfrom(int fd,void *b,unsigned n,int flags,void *name,uint32_t *len){
    unsigned tag=epoch;
    if(!tag)return base_lwip_recvfrom(fd,b,n,flags,name,len);
    uint32_t start=xt->now_ms();
    return received(tag,start,base_lwip_recvfrom(fd,b,n,flags,name,len));
}
int lwip_recv(int fd,void *b,unsigned n,int flags){
    unsigned tag=epoch;
    if(!tag)return base_lwip_recv(fd,b,n,flags);
    uint32_t start=xt->now_ms();
    return received(tag,start,base_lwip_recv(fd,b,n,flags));
}
int lwip_select(int nf,void *r,void *w,void *ex,void *tv){
    unsigned tag=epoch;
    if(!tag)return base_lwip_select(nf,r,w,ex,tv);
    uint32_t start=xt->now_ms();
    int rc=base_lwip_select(nf,r,w,ex,tv);
    uint32_t dt=xt->now_ms()-start;
    liot_rtos_enter_critical();
    if(tag==epoch){
        io.polls++;high(&io.sel_wait,dt);
        if(rc==0)io.timeouts++;
        if(rc<0)io.sel_error++;
    }
    liot_rtos_exit_critical();
    return rc;
}
void air_close_event(int remote,int requested,int lost,int error,int cause){
    STAT("remote",remote);STAT("stop",requested);STAT("lost",lost);
    STAT("close_error",error);STAT("cause",cause);
}
