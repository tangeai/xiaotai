/* TML1 is an offline asset envelope. A channel uses integer steps, a shared
 * wrapped phase, an optional fold key, and an integer affine output. */
enum { TIMELINE_GROUPS=8, TIMELINE_CHANNELS=32 };
typedef struct {
    uint16_t step,period;
    uint8_t first,count;
    int32_t cycle,previous;
} timeline_group_t;

typedef struct {
    uint16_t offset,fold;
    uint8_t slot;
    int8_t slope;
    int32_t bias,value;
} timeline_channel_t;

typedef struct {
    uint8_t source,count;
    timeline_group_t groups[TIMELINE_GROUPS];
    timeline_channel_t channels[TIMELINE_CHANNELS];
#ifdef SCENE_COST_DETAIL
    uint64_t evaluated,unchanged,cpu_ns;
#endif
} scene_timeline_t;

static bool load_timeline(scene_timeline_t *timeline,scene_plan_t *plan,const uint8_t *p,size_t size)
{
    enum { HEADER=6,GROUP=5,CHANNEL=10 };
    if (size<HEADER || memcmp(p,"TML1",4) || p[4]>=LUA_APP_CHECKPOINT_WORDS ||
        !p[5] || p[5]>TIMELINE_GROUPS) return false;
    timeline->source=p[4];
    timeline->count=p[5];
    uint64_t sources=UINT64_C(1)<<timeline->source,outputs=0;
    unsigned used=0;
    p+=HEADER;
    size-=HEADER;
    for (unsigned i=0;i<timeline->count;++i) {
        if (size<GROUP) return false;
        const uint16_t step=plan_u16(p),period=plan_u16(p+2);
        const unsigned count=p[4];
        const uint32_t cycle=(uint32_t)step*period;
        if (!cycle || cycle>INT32_MAX || !count || count>TIMELINE_CHANNELS-used ||
            size<GROUP+count*CHANNEL) return false;
        timeline->groups[i]=(timeline_group_t){step,period,used,count,cycle,-1};
        p+=GROUP;
        size-=GROUP+count*CHANNEL;
        for (unsigned j=0;j<count;++j,p+=CHANNEL) {
            const unsigned slot=p[0],offset=plan_u16(p+1),fold=plan_u16(p+3);
            const int slope=p[5]==255?-1:p[5];
            const int32_t bias=plan_i32(p+6);
            const int64_t maximum=fold?fold:period-1;
            if (slot>=LUA_APP_CHECKPOINT_WORDS || offset>=period || (fold && 2*fold!=period) ||
                (slope!=1 && slope!=-1) || (int64_t)bias+slope*maximum>INT32_MAX ||
                (int64_t)bias+slope*maximum<INT32_MIN) return false;
            const uint64_t bit=UINT64_C(1)<<slot;
            if ((sources|outputs)&bit) return false;
            outputs|=bit;
            timeline->channels[used++]=(timeline_channel_t){offset,fold,slot,slope,bias,0};
        }
    }
    return prepare_scene_plan(plan,p,size) && (plan->inputs&outputs)==outputs;
}

static void resolve_timeline(scene_timeline_t *timeline,const lua_app_checkpoint_t *committed,
    lua_app_checkpoint_t *effective)
{
    *effective=*committed;
    const int32_t ms=committed->words[timeline->source];
    for (unsigned i=0;i<timeline->count;++i) {
        timeline_group_t *group=&timeline->groups[i];
        const int32_t wrapped=ms%group->cycle;
        const unsigned phase=(wrapped<0?wrapped+group->cycle:wrapped)/group->step;
        const bool changed=group->previous!=(int32_t)phase;
        for (unsigned j=group->first;j<group->first+group->count;++j) {
            timeline_channel_t *channel=&timeline->channels[j];
            if (changed) {
                int p=phase+channel->offset;
                if (p>=group->period) p-=group->period;
                if (channel->fold && p>channel->fold) p=group->period-p;
                channel->value=channel->bias+channel->slope*p;
#ifdef SCENE_COST_DETAIL
                ++timeline->evaluated;
#endif
            }
            effective->words[channel->slot]=channel->value;
        }
        group->previous=phase;
#ifdef SCENE_COST_DETAIL
        if (!changed) timeline->unchanged+=group->count;
#endif
    }
}
