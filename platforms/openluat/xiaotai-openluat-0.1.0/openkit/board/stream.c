/* TCP with optional authenticated TLS 1.2. Never downgrade a TLS request.
 * The caller owns one stream. A nonblocking socket bounds all read/write waits. */
#include "common_api.h"
#include "luat_mcu.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "xt_system.h"
#include <errno.h>
#include <string.h>
#include <stdlib.h>

typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt trust;
    mbedtls_ctr_drbg_context rng;
} secure_t;
struct xt_stream {int fd;secure_t *tls;};
static uint32_t ticks(void){return (uint32_t)luat_mcu_tick64_ms();}
static int ready(int fd,int writing,uint32_t end){
    int32_t dt=(int32_t)(end-ticks());
    if(dt<=0)return 0;
    struct timeval wait={dt/1000,(dt%1000)*1000};
    fd_set set;FD_ZERO(&set);FD_SET(fd,&set);
    return lwip_select(fd+1,writing?NULL:&set,writing?&set:NULL,NULL,&wait);
}
static int again(void){return errno==EINPROGRESS||errno==EWOULDBLOCK||errno==EAGAIN;}
static int raw_read(void *s,unsigned char *out,size_t n){
    int z=lwip_recv(((xt_stream_t *)s)->fd,out,n,0);
    return z<0&&again()?MBEDTLS_ERR_SSL_WANT_READ:z;
}
static int raw_send(void *s,const unsigned char *in,size_t n){
    int z=lwip_send(((xt_stream_t *)s)->fd,in,n,0);
    return z<0&&again()?MBEDTLS_ERR_SSL_WANT_WRITE:z;
}
static int random_cb(void *ctx,unsigned char *out,size_t n){(void)ctx;return xt_entropy(out,n);}
static int more(int n){return n==MBEDTLS_ERR_SSL_WANT_READ||n==MBEDTLS_ERR_SSL_WANT_WRITE;}
static int handshake(xt_stream_t *s,const char *host,const char *pem,uint32_t deadline){
    secure_t *t=calloc(1,sizeof(*t));if(!t)return -40;
    s->tls=t;
    mbedtls_ssl_init(&t->ssl);mbedtls_ssl_config_init(&t->conf);
    mbedtls_ctr_drbg_init(&t->rng);mbedtls_x509_crt_init(&t->trust);
    int rc=mbedtls_x509_crt_parse(&t->trust,(const unsigned char *)pem,strlen(pem)+1);
    if(rc)return -41;
    rc=mbedtls_ctr_drbg_seed(&t->rng,random_cb,NULL,NULL,0);if(rc)return -42;
    rc=mbedtls_ssl_config_defaults(&t->conf,MBEDTLS_SSL_IS_CLIENT,MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
    if(rc)return -43;
    mbedtls_ssl_conf_authmode(&t->conf,MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_min_version(&t->conf,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_ca_chain(&t->conf,&t->trust,NULL);
    mbedtls_ssl_conf_rng(&t->conf,mbedtls_ctr_drbg_random,&t->rng);
    if(mbedtls_ssl_setup(&t->ssl,&t->conf)||mbedtls_ssl_set_hostname(&t->ssl,host))return -44;
    mbedtls_ssl_set_bio(&t->ssl,s,raw_send,raw_read,NULL);
    for(;;){
        rc=mbedtls_ssl_handshake(&t->ssl);
        if(!rc)return mbedtls_ssl_get_verify_result(&t->ssl)?-45:0;
        if(!more(rc))return rc;
        if(ready(s->fd,rc==MBEDTLS_ERR_SSL_WANT_WRITE,deadline)<=0)return -46;
    }
}
void xt_stream_close(xt_stream_t *s){
    if(!s)return;
    if(s->tls){
        secure_t *t=s->tls;
        mbedtls_ssl_free(&t->ssl);
        mbedtls_ssl_config_free(&t->conf);
        mbedtls_x509_crt_free(&t->trust);
        mbedtls_ctr_drbg_free(&t->rng);
        free(t);
    }
    if(s->fd>=0)lwip_close(s->fd);
    free(s);
}
xt_stream_t *xt_stream_open(const char *host,uint16_t port,int ms,const char *trust,int *error){
    if(error)*error=-1;
    if(!host||!*host||!port||ms<=0||ms>120000)return NULL;
    struct addrinfo hints={0},*addresses=NULL;
    hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;
    uint32_t end=ticks()+(unsigned)ms;
    int z=lwip_getaddrinfo(host,NULL,&hints,&addresses);
    if(z||!addresses){if(error)*error=-2;return NULL;}
    xt_stream_t *s=calloc(1,sizeof(*s));
    if(!s){lwip_freeaddrinfo(addresses);return NULL;}
    s->fd=-1;
    for(struct addrinfo *a=addresses;a && (int32_t)(end-ticks())>0;a=a->ai_next){
        if(a->ai_family!=AF_INET||a->ai_addrlen<sizeof(struct sockaddr_in))continue;
        struct sockaddr_in target;memcpy(&target,a->ai_addr,sizeof(target));
        target.sin_port=lwip_htons(port);
        int sock=lwip_socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(sock<0)break;
        if(sock>=FD_SETSIZE||lwip_fcntl(sock,F_SETFL,O_NONBLOCK)<0){lwip_close(sock);continue;}
        z=lwip_connect(sock,(struct sockaddr *)&target,sizeof(target));
        if(z<0&&again()&&ready(sock,1,end)>0){
            int status=-1;socklen_t len=sizeof(status);
            if(!lwip_getsockopt(sock,SOL_SOCKET,SO_ERROR,&status,&len)&&status==0)z=0;
        }
        if(z==0){s->fd=sock;break;}
        lwip_close(sock);
    }
    lwip_freeaddrinfo(addresses);
    z=s->fd<0?-3:(trust?handshake(s,host,trust,end):0);
    if(error)*error=z;
    if(z){xt_stream_close(s);return NULL;}
    return s;
}
int xt_stream_read(xt_stream_t *s,void *data,unsigned n,int timeout){
    if(!s||!data||!n||timeout<=0)return -1;
    uint32_t end=ticks()+(unsigned)timeout;
    for(;;){
        int rc=s->tls?mbedtls_ssl_read(&s->tls->ssl,data,n):raw_read(s,data,n);
        if(rc>0)return rc;
        if(!more(rc))return -1;
        int z=ready(s->fd,rc==MBEDTLS_ERR_SSL_WANT_WRITE,end);
        if(z<=0)return z;
    }
}
int xt_stream_write(xt_stream_t *s,const void *data,unsigned n,int timeout){
    if(!s||!data||!n||timeout<=0)return -1;
    uint32_t end=ticks()+(unsigned)timeout;
    const unsigned char *p=data;
    while(n){
        unsigned k=n>2048?2048:n;
        int rc=s->tls?mbedtls_ssl_write(&s->tls->ssl,p,k):raw_send(s,p,k);
        if(rc>0){p+=rc;n-=rc;continue;}
        if(!more(rc)||ready(s->fd,rc==MBEDTLS_ERR_SSL_WANT_WRITE,end)<=0)return -1;
    }
    return 0;
}
