#ifndef BR28_PACKET_DIAG_H
#define BR28_PACKET_DIAG_H
#include <stdint.h>
/* All hooks are observers. No packet payload is retained or inspected. */
uint32_t xrp_offer(void *,void *,unsigned,unsigned);
void xrp_post(void *,void *,uint32_t,int);
void xrp_release(void *);
void xrp_conn_free(void *);
void xrp_wait_begin(void *,void *,unsigned,unsigned,unsigned);
void xrp_wait_end(void *,void **,uint32_t);
void xrp_os_begin(void *,unsigned);
void xrp_os_end(void *,int);
void xrp_selected(void *,unsigned);
uint32_t xrp_recv_begin(int);
void xrp_recv_end(uint32_t,int);
void xrp_ice(unsigned);
void xrp_finish(uint32_t);
#endif
