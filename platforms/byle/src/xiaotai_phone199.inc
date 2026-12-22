/* Only the SSP owner uses these counters. No extra audio buffers.
 * Pinned lib_ansA.a EalAecGet: option 536936451 reads AecGetOption(6).
 * The public set_ansA_aec_mode() writes option 6. */
static struct {
    int before,active,after;
    unsigned mode_checks,mode_bad;
    unsigned have_ref,quiet,hot,quiet_hot,quiet_low,low_run,longest;
    unsigned tail[2][3],far[3];
} ph199;
static int phone199_read(void)
{
    int mode=-1;
    return !UalSspGet(536936451,&mode) && (mode==0 || mode==1)?mode:-1;
}
static void phone199_open(void)
{
    memset(&ph199,0,sizeof(ph199));
    ph199.before=ph199.active=ph199.after=-1;
    if(wx196.round!=4)return;
    ph199.before=phone199_read();
    if(ph199.before<0)return; /* do not change an unknown shared state */
    if(ph199.before!=MODE_PHONE_CALL)set_ansA_aec_mode(MODE_PHONE_CALL);
    ph199.active=phone199_read();
    if(ph199.active!=MODE_PHONE_CALL)set_ansA_aec_mode(ph199.before);
}
static void phone199_close(void)
{
    if(wx196.round!=4 || ph199.before<0)return;
    if(ph199.before!=MODE_PHONE_CALL)set_ansA_aec_mode(ph199.before);
    ph199.after=phone199_read();
}
/* The reference can go quiet even while decoded silence is written to
 * the DAC. Use the measured reference energy and count complete blocks.
 * A low output can be desirable echo suppression; never mute on this proxy. */
static void phone199_signal(unsigned stage,q195_energy energy)
{
    if(wx196.round!=4)return;
    if(!stage){
        if(!(a194.runs&63U)){
            ph199.mode_checks++;
            if(phone199_read()!=MODE_PHONE_CALL)ph199.mode_bad++;
        }
        if(wx196.ref){ph199.have_ref=1;ph199.quiet=0;}
        else if(ph199.quiet<64)ph199.quiet++;
        if(wx196.hot && ph199.quiet>=20){
            if(ph199.hot<64)ph199.hot++;
        }else ph199.hot=0;
        return;
    }
    unsigned low=energy<256ULL*64*64;
    if(ph199.hot>=5){
        ph199.quiet_hot++;
        if(low)ph199.quiet_low++;
    }
    if(ph199.hot>=5 && low){
        if(++ph199.low_run>ph199.longest)ph199.longest=ph199.low_run;
    }else ph199.low_run=0;
    if(!ph199.have_ref || ph199.quiet>16)return;
    unsigned *g=!ph199.quiet?ph199.far:ph199.tail[ph199.quiet>5];
    g[0]++;
    if(wx196.hot)g[1]++;
    if(energy>=256ULL*256*256)g[2]++;
}
int phone199_format(char *line,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=a194.seq || seq!=x194_finished() || a194.status!=2 || wx196.round!=4)return 0;
    if(!part)return snprintf(line,cap,"[X199A] %u %u %d:%d:%d %u:%u %u:%u:%u\n",
        now,seq,ph199.before,ph199.active,ph199.after,ph199.mode_checks,
        ph199.mode_bad,ph199.quiet_hot,ph199.quiet_low,ph199.longest);
    return snprintf(line,cap,"[X199E] %u %u %u:%u:%u %u:%u:%u %u:%u:%u\n",
        now,seq,ph199.far[0],ph199.far[1],ph199.far[2],
        ph199.tail[0][0],ph199.tail[0][1],ph199.tail[0][2],
        ph199.tail[1][0],ph199.tail[1][1],ph199.tail[1][2]);
}
