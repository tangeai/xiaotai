/* One cell per unique product task role, plus each registered RTC owner.
 * Hot path publishes a request, not a page-pool query. The control task samples
 * unknown-byte requests later and reports BOTH request and sample timestamps. */
enum {PHYS143=11};
typedef struct {unsigned seq,requested,kind,bytes,min,last_play;} physical143_cell;
static volatile physical143_cell u143_phys[PHYS143];
static unsigned u143_phys_read[PHYS143],u143_phys_over,u143_phys_torn,u143_phys_loglost,u143_phys_due;
static unsigned u143_phys_min=0xffffffffu,u143_phys_min_ms;
static RAM int physical_index143(void){
 if(!in_task143())return -1;
 const char*n=name143();
 /* Product name reuse is serialized by the existing byle_thread_reserve DONE
  * contract. These are not arbitrary name hashes or per-core shared writers. */
 if(same143(n,"xiaotai_spk"))return 0;
 if(same143(n,"xiaotai_control"))return 1;
 if(same143(n,"xiaotai_supervisor"))return 2;
 if(same143(n,"xiaotai_rtc_media"))return 3;
 if(same143(n,"xiaotai_mic"))return 4;
 if(same143(n,"xiaotai_prompt"))return 5;
 if(same143(n,"xiaotai_network"))return 6;
 if(same143(n,"app_core"))return 7;
 int i=index143();return i>=0?8+i:-1;
}
RAM void u143_physical(unsigned kind,unsigned bytes){
 int i=physical_index143();if(i<0)return;volatile physical143_cell*p=&u143_phys[i];unsigned n=clock143();
 if(kind==5 && p->last_play && n-p->last_play<1000u)return;
 if(kind==5)p->last_play=n;
 if(bytes!=0xffffffffu && (!p->min||bytes<p->min))p->min=bytes;
 p->requested=n;p->kind=kind;p->bytes=bytes;p->seq++;
}
RAM void u143_phys_sample(unsigned kind){u143_physical(kind,0xffffffffu);}
static void physical143_poll(void){
 unsigned n=clock143();
 if((int32_t)(n-u143_phys_due)>=0){u143_phys_due=n+5000;u143_physical(0,byle_get_free_physical_bytes());}
 for(unsigned i=0;i<PHYS143;i++){
  unsigned seq=u143_phys[i].seq;if(seq==u143_phys_read[i])continue;
  physical143_cell e=u143_phys[i];
  if(seq!=e.seq||u143_phys[i].seq!=seq){u143_phys_torn++;continue;}
  if(seq-u143_phys_read[i]>1)u143_phys_over+=seq-u143_phys_read[i]-1;u143_phys_read[i]=seq;
  unsigned bytes=e.bytes,late=bytes==0xffffffffu;
  if(late)bytes=byle_get_free_physical_bytes();
  if(bytes<u143_phys_min){u143_phys_min=bytes;u143_phys_min_ms=late?n:e.requested;}
  if(e.min && e.min<u143_phys_min){u143_phys_min=e.min;u143_phys_min_ms=0;} /* exact min time unknown */
  if(!xiaotai_log_try_write(2,"UP","XP143 o=%u s=%u t=%u req=%u late=%u k=%u bytes=%u pages=%u min=%u min_t=%u over=%u torn=%u loglost=%u approx=1\n",i,seq,late?n:e.requested,e.requested,late,e.kind,bytes,bytes/128u,u143_phys_min,u143_phys_min_ms,u143_phys_over,u143_phys_torn,u143_phys_loglost))u143_phys_loglost++;
 }
}
#ifndef U143_HOST
_Static_assert(sizeof(u143_banks)+sizeof(u143_claim)+sizeof(u143_reg_calls)+sizeof(u143_view)+sizeof(u143_corr)+sizeof(u143_residence)+sizeof(u143_read)+sizeof(u143_epoch)+sizeof(u143_phys)+sizeof(u143_phys_read)+160<=5120,"143 owner storage budget");
#endif
