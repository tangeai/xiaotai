/* All counters/state have one writer: the product speaker. No stack painting,
 * task lookup on decode path, locks, IRQ masking or atomic operations. Codec
 * probes outside this stack range are ignored (other codec users). */
extern void *uxTaskStack(void *);
extern unsigned uxTaskStackDepth(void *);
#define ST145_CANARY_A 0x145a39c7U
#define ST145_CANARY_B 0xb68e5145U
#define ST145_GUARD 76U
#define ST145_MIN_MARGIN 1024U
typedef struct {
    uintptr_t base, high;
    unsigned min_margin,max_used,physical_min,seq,next_ms;
} st145_t;
typedef struct {
    uintptr_t base,high,min_sp;
    unsigned active,calls,vlas,entries,returns,projected_max,site,forced;
} st146_t;
static st146_t s_st146;
static int st145_bounds(uintptr_t base,unsigned words,uintptr_t sp,
        unsigned *used,unsigned *margin)
{
    if (!base || words>(UINTPTR_MAX-base)/4U) return 0;
    uintptr_t high=base+(uintptr_t)words*4U;
    if (high-base<ST145_GUARD || sp<base+ST145_GUARD || sp>high) return 0;
    *used=(unsigned)(high-sp);*margin=(unsigned)(sp-base-ST145_GUARD);return 1;
}
static __attribute__((noinline,noreturn)) void st145_fail(unsigned reason)
{
    ASSERT(0,"XST146 FAULT reason=%u min_sp=%x used=%u projected=%u site=%u calls=%u vla=%u\n",
        reason,(unsigned)s_st146.min_sp,(unsigned)(s_st146.high-s_st146.min_sp),
        s_st146.projected_max,s_st146.site,s_st146.calls,s_st146.vlas);
    bk_reboot();for (;;) {}
}
/* IR passes the caller's actual SP. count*width is checked BEFORE multiplication.
 * 4-byte rounding matches this ABI; 128B additional call allowance is conservative,
 * independently checked against the final probe frame. Never print on success. */
__attribute__((noinline)) void st146_probe(uintptr_t sp,unsigned count,
        unsigned width,unsigned site)
{
    if (!s_st146.active || sp>s_st146.high || sp<s_st146.base) return;
    ++s_st146.calls;s_st146.site=site;
    if (sp<s_st146.min_sp) s_st146.min_sp=sp;
    unsigned room=(unsigned)(sp-s_st146.base);
    if (room<ST145_GUARD+ST145_MIN_MARGIN+128U) st145_fail(3U);
    if (width) {
        ++s_st146.vlas;
        if (count>(UINT32_MAX-3U)/width) st145_fail(4U);
        unsigned bytes=(count*width+3U)&~3U;
        if (bytes>room-ST145_GUARD-ST145_MIN_MARGIN-128U) st145_fail(4U);
        unsigned projected=(unsigned)(s_st146.high-sp)+bytes;
        if(projected>s_st146.projected_max)s_st146.projected_max=projected;
    } else if ((site&3U)==1U) ++s_st146.entries;
    else if ((site&3U)==2U) ++s_st146.returns;
}
static __attribute__((noinline)) void st145_begin(st145_t *s)
{
    void *self=os_task_get_handle(OS_TASK_SELF);
    if(!self)st145_fail(1U);
    s->base=(uintptr_t)uxTaskStack(self);s->high=s->base+(uintptr_t)uxTaskStackDepth(self)*4U;
    s->min_margin=UINT32_MAX;s->max_used=0;s->physical_min=UINT32_MAX;s->seq=0;s->next_ms=0;
    memset(&s_st146,0,sizeof(s_st146));s_st146.base=s->base;s_st146.high=s->high;
    s_st146.min_sp=s->high;s_st146.active=1U;
}
static __attribute__((noinline)) void st145_check(st145_t *s,
        const volatile uint32_t *canary,unsigned stage,int force)
{
    uintptr_t sp;
#ifdef ST145_HOST_TEST
    sp=st145_host_sp;
#else
    __asm__ volatile("%0 = sp":"=r"(sp)::"memory");
#endif
    unsigned used,margin;
    if(!st145_bounds(s->base,(unsigned)((s->high-s->base)/4U),sp,&used,&margin))st145_fail(1U);
    if(canary[0]!=ST145_CANARY_A||canary[1]!=ST145_CANARY_B)st145_fail(2U);
    if(margin<ST145_MIN_MARGIN)st145_fail(3U);
    if(sp<s_st146.min_sp)s_st146.min_sp=sp;
    used=(unsigned)(s->high-s_st146.min_sp);margin=(unsigned)(s_st146.min_sp-s->base-ST145_GUARD);
    if(used>s->max_used)s->max_used=used;
    if(margin<s->min_margin)s->min_margin=margin;
    if(force) {unsigned bit=1U<<stage;force=!(s_st146.forced&bit);s_st146.forced|=bit;}
    unsigned now=rtos_get_time();if(!force&&(int32_t)(now-s->next_ms)<0)return;
    s->next_ms=now+1000U;unsigned physical=byle_get_free_physical_bytes();
    if(physical<s->physical_min)s->physical_min=physical;
    BK_LOGI(TAG,"XST146 n=%u stage=%u reserve=%u min_sp=%x used_sample_max=%u margin_sample_min=%u projected=%u probes=%u vla=%u entry=%u ret=%u phy_sample_min=%u logdrop=%u\n",
        ++s->seq,stage,(unsigned)(s->high-s->base),(unsigned)s_st146.min_sp,s->max_used,s->min_margin,
        s_st146.projected_max,s_st146.calls,s_st146.vlas,s_st146.entries,s_st146.returns,s->physical_min,xiaotai_log_dropped());
}
static void st146_stage(st145_t *s,const volatile uint32_t *c,unsigned stage,int force)
{st145_check(s,c,stage,force);}
