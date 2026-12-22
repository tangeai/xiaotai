/* RTC owner only. Reclassify the two preceding 20 ms packets once per
 * confirmed onset. No payloads or library pointers survive a poll. */
extern unsigned phone202_edge(unsigned);
static unsigned char pre202[64];
static unsigned last_edge202,base202;
static xbb_word extra202[8] XBB_STORAGE;
static void reset202(void)
{
    last_edge202=base202=0;
    for(unsigned i=0;i<64;i++)pre202[i]=0;
    for(unsigned i=0;i<8;i++)xbb_store(extra202+i,0);
}
static void mark202(unsigned id)
{
    pre202[id&63]=0;
    unsigned edge=phone202_edge(XBB_CLOCK());
    if(!edge || edge==last_edge202)return;
    last_edge202=edge;base202=id;
    x7_inc(extra202);
    for(unsigned back=1;back<=2;back++){
        unsigned key=id-back,slot=key&63;
        frame198 *f=track198+slot;
        if(f->id!=key || f->state!=1 || f->seen || f->copy || f->seq ||
           protection200[slot] || mid201[slot]>=2 || pre202[slot] ||
           XBB_CLOCK()-f->at>56U)continue;
        /* No prior feedback on these ordinary frames. Keep the old
         * counters partitioned by moving the denominator with the tag. */
        unsigned count=xbb_load(tx200[1]);
        if(!count)continue;
        xbb_store(tx200[1],count-1);
        x7_inc(tx200[1]+1);
        protection200[slot]=1;
        pre202[slot]=(unsigned char)back;
        x7_inc(extra202+1);
    }
}
unsigned br28_back202(unsigned id,unsigned idle)
{
    if(!owner197() || !last_edge202 || id!=base202)return 0;
    unsigned back=idle?1U:2U,slot=(id-back)&63;
    if(pre202[slot]!=back || track198[slot].id!=id-back ||
       mid201[slot]>=2 || track198[slot].seq)return 0;
    return back;
}
int br28_format202(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part)return 0;
    xbb_word *p=extra202;
    return snprintf(s,cap,"[X202T] %u %u 0 %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
