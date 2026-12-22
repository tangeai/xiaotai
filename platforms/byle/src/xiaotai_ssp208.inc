/* Shared ansA stays allocated. Only the stopped capture owner changes
 * modes. Keep the last release readback for the next route's report. */
static struct {
    int prior,active,finish,restored,prev_mode,prev_aec;
    unsigned previous,mode_bad;
} ssp208;
static int last_mode208=-1,last_aec208=-1;
static unsigned last_route208;

static void ssp208_open(void)
{
    echo208_reset(&echo208,q195d.mode==3 && !wx196.round);
    __atomic_store_n(&last_pass208,0U,__ATOMIC_RELEASE);
    ssp208.previous=last_route208;
    ssp208.prev_mode=last_mode208;
    ssp208.prev_aec=last_aec208;
    ssp208.mode_bad=0;
    ssp208.finish=ssp208.restored=-1;
    if(echo208.enabled){
        ssp208.prior=phone199_read();
        if(ssp208.prior==MODE_PHONE_CALL)set_ansA_aec_mode(AEC_MODE_ASR);
        ssp208.active=phone199_read();
    }else{
        ssp208.prior=ph199.before;
        ssp208.active=ph199.active;
    }
}

static void ssp208_close(void)
{
    if(echo208.enabled){
        ssp208.finish=phone199_read();
        if(ssp208.prior==MODE_PHONE_CALL)set_ansA_aec_mode(ssp208.prior);
        ssp208.restored=phone199_read();
    }else{
        ssp208.mode_bad=ph199.mode_bad;
        ssp208.restored=ph199.after;
    }
    last_mode208=ssp208.restored;
    last_route208=q195d.mode;
}

/* Age in ms at ASR final. The latest pass precedes the greeting gate. */
void x208_ages(unsigned *dac,int *pass)
{
    unsigned d=__atomic_load_n(&last194,__ATOMIC_ACQUIRE);
    unsigned p=__atomic_load_n(&last_pass208,__ATOMIC_ACQUIRE);
    unsigned now=(unsigned)jiffies_msec();
    *dac=d?now-d:~0U;
    *pass=p?(int)(now-p):-1;
}

int x208_format(char *line,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=a194.seq || seq!=x194_finished())return 0;
    if(!part)return snprintf(line,cap,
        "[X208M] %u %u %u %u:%d:%d %d:%d:%d:%d %d:%d:%d:%d %u:%u:%u\n",
        now,seq,q195d.mode,ssp208.previous,ssp208.prev_mode,ssp208.prev_aec,
        ssp208.prior,ssp208.active,ssp208.finish,ssp208.restored,
        q195d.prior,q195d.start,q195d.finish,(int)a194.restored,
        q195d.checks,q195d.mismatch,ssp208.mode_bad);
    if(!echo208.enabled)return 0;
    const echo208_t *s=&echo208;
    return snprintf(line,cap,
        "[X208E] %u %u %u:%u:%u %u:%u %u:%u:%u %u:%u:%u:%u\n",
        now,seq,s->guarded,s->muted,s->bypass,s->tail,s->tail_muted,
        s->matched,s->strong,s->openings,s->missing,s->blocked_gain,s->longest,s->gain_q8);
}
