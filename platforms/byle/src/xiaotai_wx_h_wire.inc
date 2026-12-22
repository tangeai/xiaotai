#include "xiaotai_wx_i_frame.h"
static inline int xh_wire_byte(wire203_t *w,unsigned char b,unsigned now){
 extern void xi_dma_frame(const xi_wire *,unsigned);
 static xi_wire v;
 if(w->phase==4 && b==161)xi_start(&v,w->left-1U);
 if(w->phase==5 && w->cmd==161 && !v.result)xi_feed(&v,b);
 int rc=byte203(w,b);
 if(rc==161)xi_dma_frame(&v,now);
 return rc;
}
