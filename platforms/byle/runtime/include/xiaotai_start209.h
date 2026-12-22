#ifndef XIAOTAI_START209_H
#define XIAOTAI_START209_H
#ifdef XIAOTAI_START209
enum {
    X9_REQ,X9_LOCK,X9_DNS,X9_RES,X9_CONN,X9_SENT,X9_FIRST,X9_BODY,X9_CLOSE,X9_TOKEN,
    X9_WHIP,X9_ENTER,X9_OFFER,X9_POST,X9_SDP,X9_SET,X9_CONNECT,
    X9_HBEGIN,X9_HCONN,X9_HREADY,X9_HSEND,X9_HRESP,
    X9_RETURN,X9_TRANSPORT,X9_MEDIA,X9_START,X9_ACTIVE,X9_RX,X9_DAC,X9_N
};
enum {X9_TX,X9_TXERR,X9_READY,X9_WAIT,X9_RXA,X9_PART,X9_TO,X9_CRC,
      X9_SHORT,X9_PAD,X9_DENY,X9_GAP,X9_FRAME,X9_U};
void x209_mark(unsigned k);
void x209_http(unsigned k);
void x209_uart(unsigned k,unsigned n);
void x209_ip(const unsigned char *h,unsigned n,unsigned rx);
void x209_wire(const unsigned char *buf,unsigned n,int result,unsigned delta);
int x209_pending(void);
int x209_pop(char *s,unsigned cap);
#else
#define x209_begin(g) ((void)0)
#define x209_done(g) ((void)0)
#define x209_mark(k) ((void)0)
#define x209_http(k) ((void)0)
#define x209_uart(k,n) ((void)0)
#define x209_pending() 0
#define x209_pop(s,c) 0
#endif
#endif
