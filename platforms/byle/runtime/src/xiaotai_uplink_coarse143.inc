/* Mic-owned lifetime counters. No reset from another task; counters wrap u32.
 * Admission BEFORE the real SDK call is deliberately outside this denominator.
 * The existing TX_NONE/.../TX_PHYSICAL counts remain separate and unchanged.
 * Capacity: three mode lanes, one replaceable snapshot. No allocator or queue.
 * Missing/overwritten output is explicit, never interpreted as a zero counter. */
#ifndef UC143_HOST
#define UC143_RAM __attribute__((section(".os_ram_code"),noinline))
#else
#define UC143_RAM
#endif
typedef struct {
    unsigned submit, enter, returned, ok, lib3, other, bytes, good;
} uc143_lane_t;
static struct {
    uc143_lane_t lanes[3], view[3];
    unsigned epoch, started, seq, over, lost, mode;
} s_uc143;
/* mode is the value already loaded by send_encoded_audio, never queried. */
static UC143_RAM unsigned uc143_lane(unsigned mode)
{
    return mode == CONNECTION_AI ? 2U : mode == CONNECTION_STREAM ? 1U : 0U;
}
static UC143_RAM void uc143_product(unsigned mode)
{
    s_uc143.mode=mode;
    s_uc143.lanes[uc143_lane(mode)].submit++;
}
static UC143_RAM void uc143_enter(unsigned mode, unsigned bytes)
{
    uc143_lane_t *p=&s_uc143.lanes[uc143_lane(mode)];
    p->enter++; p->bytes+=bytes;
}
static UC143_RAM void uc143_return(unsigned mode, int rc, unsigned bytes)
{
    uc143_lane_t *p=&s_uc143.lanes[uc143_lane(mode)];
    p->returned++;
    if(rc>=0){p->ok++;p->good+=bytes;}
    else if(rc==-3)p->lib3++;
    else p->other++;
}
void uc143_capture_start(unsigned now)
{
    s_uc143.epoch++; s_uc143.started=now;
}
void uc143_emit(unsigned now, unsigned group, unsigned produced,
                unsigned read, unsigned hz, unsigned valid_samples,
                unsigned encoded_samples, unsigned stop)
{
    if(s_uc143.seq)s_uc143.over++;
    s_uc143.seq++;
    for(unsigned i=0;i<3;i++)s_uc143.view[i]=s_uc143.lanes[i];
    /* All values are sampled by the sole writer at this instant. A final
     * snapshot is emitted before the existing capture-stop semaphore signal. */
    if(!xiaotai_log_try_write(2,"UP","XUC143 g=%u e=%u t=%u capg=%u stop=%u prod=%u read=%u hz=%u valid=%u enc=%u wall=%u over=%u lost=%u\n",
        s_uc143.seq,s_uc143.epoch,now,group,stop,produced,read,hz,
        valid_samples,encoded_samples,now-s_uc143.started,s_uc143.over,s_uc143.lost))s_uc143.lost++;
    for(unsigned i=0;i<3;i++){
        const uc143_lane_t *p=&s_uc143.view[i];
        if(!xiaotai_log_try_write(2,"UP","XUT143 g=%u lane=%u sub=%u enter=%u ret=%u ok=%u lib3=%u other=%u bytes=%u good=%u\n",
            s_uc143.seq,i,p->submit,p->enter,p->returned,p->ok,p->lib3,p->other,p->bytes,p->good))s_uc143.lost++;
    }
}
