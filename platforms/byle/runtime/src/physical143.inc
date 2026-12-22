/* Physical pages only. Each entry is (seq,monotonic-ms,kind,bytes,pages).
 * Sampling minimum is NOT a guarantee about unsampled allocation transients. */
extern unsigned byle_get_free_physical_bytes(void);
typedef struct {unsigned seq,ms,kind,bytes,pages;} physical143_event;
static physical143_event u143_phys_ring[16]
 __attribute__((section(".sram_spinlock_section")));
static atomic_uint u143_phys_guard __attribute__((section(".sram_spinlock_section")));
static atomic_uint u143_phys_lost __attribute__((section(".sram_spinlock_section")));
static unsigned u143_phys_seq,u143_phys_read,u143_phys_overwrite,u143_phys_loglost;
static unsigned u143_phys_min=0xffffffffu,u143_phys_min_ms,u143_phys_due,u143_phys_play_ms;
void u143_physical(unsigned kind,unsigned bytes){
 unsigned z=0,n=clock143();
 if(!atomic_compare_exchange_strong(&u143_phys_guard,&z,1)){atomic_fetch_add(&u143_phys_lost,1);return;}
 if(kind==5 && u143_phys_play_ms && n-u143_phys_play_ms<1000u){atomic_store(&u143_phys_guard,0);return;}
 if(kind==5)u143_phys_play_ms=n;
 if(bytes<u143_phys_min){u143_phys_min=bytes;u143_phys_min_ms=n;}
 if(u143_phys_seq-u143_phys_read>=16u){u143_phys_read++;u143_phys_overwrite++;}
 unsigned seq=++u143_phys_seq;
 u143_phys_ring[(seq-1)%16]=(physical143_event){seq,n,kind,bytes,bytes/128u};
 atomic_store(&u143_phys_guard,0);
}
void u143_phys_sample(unsigned kind){u143_physical(kind,byle_get_free_physical_bytes());}
static int physical143_poll(void){
 unsigned n=clock143();
 if((int32_t)(n-u143_phys_due)>=0){u143_phys_sample(0);u143_phys_due=n+5000u;}
 unsigned z=0;
 if(!atomic_compare_exchange_strong(&u143_phys_guard,&z,1)){atomic_fetch_add(&u143_phys_lost,1);return 0;}
 if(u143_phys_read==u143_phys_seq){atomic_store(&u143_phys_guard,0);return 0;}
 physical143_event e=u143_phys_ring[u143_phys_read%16];u143_phys_read++;
 unsigned min=u143_phys_min,min_ms=u143_phys_min_ms,over=u143_phys_overwrite;
 atomic_store(&u143_phys_guard,0);
 if(!xiaotai_log_try_write(2,"UP","XP143 s=%u t=%u k=%u bytes=%u pages=%u min=%u min_t=%u over=%u lost=%u loglost=%u\n",
  e.seq,e.ms,e.kind,e.bytes,e.pages,min,min_ms,over,atomic_load(&u143_phys_lost),u143_phys_loglost))u143_phys_loglost++;
 return 1;
}
