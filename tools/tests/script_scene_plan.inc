/* Offline scene package plan. One-owner cache; its output is a back buffer. */
typedef struct {
    scene_expr_t expr[SC_EXPR_LIMIT];
    scene_node_t nodes[LUA_APP_SHAPES];
    uint64_t depends[SC_EXPR_LIMIT],inputs;
    int32_t values[SC_EXPR_LIMIT],words[LUA_APP_CHECKPOINT_WORDS];
    uint16_t schedule[SC_EXPR_LIMIT];
    size_t expr_count,node_count,dynamic_count;
    uint64_t evaluated,used_cache,expression_ns,placement_ns;
#ifdef SCENE_COST_DETAIL
    lua_app_shape_t previous[LUA_APP_SHAPES];
    uint64_t shown,observed,possible,effective,stable,appeared,vanished,time_visits;
#endif
    bool valid;
} scene_plan_t;

static uint16_t plan_u16(const uint8_t *p) { return (uint16_t)(p[0]|p[1]<<8); }
static uint32_t plan_u32(const uint8_t *p)
{
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static int32_t plan_i32(const uint8_t *p)
{
    const uint32_t u=plan_u32(p);
    return (int32_t)(u<=INT32_MAX?(int64_t)u:(int64_t)u-INT64_C(4294967296));
}

static bool plan_value(scene_plan_t *plan,size_t index)
{
    const scene_expr_t *e=&plan->expr[index];
    const int64_t a=plan->values[e->a],b=plan->values[e->b];
    int64_t out;
    switch (e->op) {
    case SC_ADD: out=a+b; break;
    case SC_SUB: out=a-b; break;
    case SC_MUL: out=a*b; break;
    case SC_DIV: case SC_MOD:
        if (b<=0) return false;
        {
            const int64_t rem=a%b;
            out=e->op==SC_DIV?a/b-(rem<0):rem+(rem<0?b:0);
        }
        break;
    case SC_MASK: out=a&b; break;
    case SC_LT: out=a<b; break;
    case SC_CHOOSE: out=a?b:plan->values[e->c]; break;
    default: return false;
    }
    if (out<INT32_MIN || out>INT32_MAX) return false;
    plan->values[index]=(int32_t)out;
    return true;
}

static bool prepare_scene_plan(scene_plan_t *plan,const uint8_t *bytes,size_t size)
{
    enum { HEADER=8, OP_SIZE=13, NODE_SIZE=13 };
    *plan=(scene_plan_t){0};
    if (size<HEADER || memcmp(bytes,"SCN1",4)) return false;
    const size_t expressions=plan_u16(bytes+4),nodes=plan_u16(bytes+6);
    if (!expressions || expressions>SC_EXPR_LIMIT || !nodes || nodes>LUA_APP_SHAPES ||
        size!=HEADER+expressions*OP_SIZE+nodes*NODE_SIZE) return false;
    const uint8_t *p=bytes+HEADER;
    for (size_t i=0;i<expressions;++i,p+=OP_SIZE) {
        scene_expr_t *e=&plan->expr[i];
        *e=(scene_expr_t){p[0],plan_i32(p+1),plan_i32(p+5),plan_i32(p+9)};
        if (e->op==SC_CONST) {
            plan->values[i]=e->a;
            continue;
        }
        if (e->op==SC_WORD) {
            if ((unsigned)e->a>=LUA_APP_CHECKPOINT_WORDS) return false;
            plan->depends[i]=UINT64_C(1)<<e->a;
            plan->inputs|=plan->depends[i];
        } else {
            if (e->op>SC_CHOOSE || (size_t)e->a>=i || (size_t)e->b>=i ||
                (e->op==SC_CHOOSE && (size_t)e->c>=i)) return false;
            plan->depends[i]=plan->depends[e->a]|plan->depends[e->b];
            if (e->op==SC_CHOOSE) plan->depends[i]|=plan->depends[e->c];
            if (!plan->depends[i] && !plan_value(plan,i)) return false;
        }
        if (plan->depends[i]) plan->schedule[plan->dynamic_count++]=i;
    }
    for (size_t i=0;i<nodes;++i,p+=NODE_SIZE) {
        for (unsigned j=0;j<6;++j) if (plan_u16(p+2*j)>=expressions) return false;
        if (p[12]>1) return false;
        plan->nodes[i]=(scene_node_t){plan_u16(p),plan_u16(p+2),plan_u16(p+4),
            plan_u16(p+6),plan_u16(p+8),plan_u16(p+10),p[12]};
    }
    plan->expr_count=expressions;
    plan->node_count=nodes;
    return true;
}

static uint64_t node_inputs(const scene_plan_t *plan,const scene_node_t *n)
{
    const uint64_t *d=plan->depends;
    return d[n->visible]|d[n->x]|d[n->y]|d[n->w]|d[n->h]|d[n->color];
}

static int place_node(const scene_plan_t *plan,size_t i,const lua_app_input_t *input,lua_app_frame_t *back)
{
    const scene_node_t *n=&plan->nodes[i];
    const int32_t *v=plan->values;
    if (!v[n->visible]) return SCRIPT_HOST_OK;
    return script_host_rect(input,back,v[n->x],v[n->y],v[n->w],v[n->h],v[n->color],n->rounded);
}

static bool place_scene(const scene_plan_t *plan,const lua_app_input_t *input,lua_app_frame_t *back)
{
    back->count=back->pixels=back->text_count=0;
    for (size_t i=0;i<plan->node_count;++i)
        if (place_node(plan,i,input,back)!=SCRIPT_HOST_OK) return false;
    return true;
}

#ifdef SCENE_COST_DETAIL
static void observe_nodes(scene_plan_t *plan,uint64_t changed,const lua_app_input_t *input)
{
    lua_app_frame_t scratch;
    for (size_t i=0;i<plan->node_count;++i) {
        const scene_node_t *n=&plan->nodes[i];
        const uint64_t bit=UINT64_C(1)<<i;
        const uint64_t affected=node_inputs(plan,n)&changed;
        scratch.count=scratch.pixels=0;
        assert(place_node(plan,i,input,&scratch)==SCRIPT_HOST_OK);
        const bool was_shown=(plan->shown&bit)!=0,shown=scratch.count!=0;
        const bool differs=was_shown!=shown || (shown && !same_shape(&plan->previous[i],&scratch.scene[0]));
        ++plan->observed;
        plan->possible+=affected!=0;
        plan->effective+=differs;
        plan->stable+=affected!=0 && !differs;
        plan->appeared+=!was_shown && shown;
        plan->vanished+=was_shown && !shown;
        /* The aquarium fixture's elapsed-time word is Lua checkpoint slot 5. */
        plan->time_visits+=(affected&(UINT64_C(1)<<4))!=0;
        if (shown) plan->previous[i]=scratch.scene[0];
        plan->shown=(plan->shown&~bit)|(shown?bit:0);
    }
}
#endif

static bool plan_render(scene_plan_t *plan,bool delta,const lua_app_checkpoint_t *committed,
    const lua_app_input_t *input,lua_app_frame_t *back)
{
    assert(plan->node_count);
#ifdef SCENE_COST_DETAIL
    const uint64_t start=clock_ns(CLOCK_THREAD_CPUTIME_ID);
#endif
    uint64_t changed=0;
    if (!delta || !plan->valid) {
        changed=UINT64_MAX;
    }
    for (uint64_t mask=plan->inputs;mask;mask&=mask-1) {
        const unsigned i=__builtin_ctzll(mask);
        const int32_t word=committed->words[i];
        if (plan->words[i]!=word) {
            changed|=UINT64_C(1)<<i;
            plan->words[i]=word;
        }
    }
    for (size_t j=0;j<plan->dynamic_count;++j) {
        const size_t i=plan->schedule[j];
        if (!(changed&plan->depends[i])) {
#ifdef SCENE_COST_DETAIL
            ++plan->used_cache;
#endif
            continue;
        }
#ifdef SCENE_COST_DETAIL
        ++plan->evaluated;
#endif
        if (plan->expr[i].op==SC_WORD) {
            plan->values[i]=plan->words[plan->expr[i].a];
        } else if (!plan_value(plan,i)) {
            plan->valid=false;
            return false;
        }
    }
    plan->valid=true;
#ifdef SCENE_COST_DETAIL
    const uint64_t evaluated=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    plan->expression_ns+=evaluated-start;
#endif
    if (!place_scene(plan,input,back)) return false;
#ifdef SCENE_COST_DETAIL
    plan->placement_ns+=clock_ns(CLOCK_THREAD_CPUTIME_ID)-evaluated;
    if (delta) observe_nodes(plan,changed,input);
#endif
    return true;
}
