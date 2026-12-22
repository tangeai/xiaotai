/* K: use J's verified IP and completed enqueue record.  The consumer has
 * copied the bounded header from an unread, complete A1 and checked its CRC.
 * If the producer has not yet published its observation, simply pass it.
 * No waiting, logging or packet changes under hx_lock. */
__attribute__((noinline)) unsigned xk_uart_match(const xi_wire *v,unsigned seq,
        unsigned len,unsigned crc,unsigned queued,unsigned last){
 if(!v || v->result!=XI_HEADER || v->bundle || v->end-v->at!=222 ||
    !fw_valid(v->h,42) || EW_LOAD(ew_running)!=seq || !xh_take(4))return 0;
 unsigned kind=0,*p=hx.kq;
 if(EW_LOAD(hx_seq)==seq && EW_LOAD(ew_running)==seq){
  ++p[0];
  hx_frame *r=xh_match(v->h);
  unsigned now=(unsigned)jiffies_msec();
  if(!r || !r->qok || r->done || r->klen!=len || r->kcrc!=crc || r->kheld)
   ++p[1];
  else if(queued>1024U)++p[2];
  /* A second queued command (even part of it) may be time-critical. */
  else if(queued!=len)++p[3];
  else if(now-r->sent>=15U || now-r->queued>=15U)++p[4];
  else if(now-last>=5U)++p[5];
  else{
   r->kheld=1;kind=r->repair?2U:1U;++p[5+kind];
  }
 }
 EW_STORE(hx_lock,0);
 return kind;
}
#ifndef XIAOTAI_K_PACE
static int xk_format(char *s,unsigned cap,unsigned seq,unsigned row){
 if(row==0){
  unsigned *v=hx.kq;
  return snprintf(s,cap,"[XKQ] %u near=%u skip=%u:%u:%u:%u:%u hold=%u:%u lock=%u\n",
      seq,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],EW_LOAD(hx_drop[4]));
 }
 if(row!=1)return 0;
 unsigned *v=hx.kd;
 return snprintf(s,cap,"[XKD] %u dma=%u:%u slow=%u:%u max=%u:%u first=%u:%u\n",
     seq,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]);
}
#endif
