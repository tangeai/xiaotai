/* Rows use referenced-word order. Expressions retain topological order and
 * node bits retain package order, including when visibility changes. */
enum { SCENE_EXPR_BLOCKS=(SC_EXPR_LIMIT+63)/64 };
_Static_assert(LUA_APP_CHECKPOINT_WORDS<=64 && LUA_APP_SHAPES<=64,"scene bitset capacity");
typedef struct {
    uint64_t *rows;
    lua_app_shape_t *shapes;
    uint64_t visible,pixels;
    unsigned blocks,width,height;
    size_t bytes;
    bool placed;
#ifdef SCENE_COST_DETAIL
    uint64_t scanned,rebuilt;
#endif
} scene_reverse_t;

static void prepare_reverse(scene_reverse_t *reverse,const scene_plan_t *plan,bool reuse)
{
    reverse->blocks=(plan->expr_count+63)/64;
    const size_t stride=1+reverse->blocks;
    const size_t rows=__builtin_popcountll(plan->inputs);
    if (rows) {
        reverse->rows=calloc(rows*stride,sizeof(*reverse->rows));
        assert(reverse->rows);
    }
    reverse->bytes=rows*stride*sizeof(*reverse->rows);
    uint64_t *row=reverse->rows;
    for (uint64_t words=plan->inputs;words;words&=words-1,row+=stride) {
        const uint64_t word=words&-words;
        for (size_t j=0;j<plan->dynamic_count;++j) {
            const unsigned i=plan->schedule[j];
            if (plan->depends[i]&word) row[1+i/64]|=UINT64_C(1)<<(i%64);
        }
        for (size_t i=0;i<plan->node_count;++i)
            if (node_inputs(plan,&plan->nodes[i])&word) row[0]|=UINT64_C(1)<<i;
    }
    if (reuse) {
        reverse->shapes=calloc(plan->node_count,sizeof(*reverse->shapes));
        assert(reverse->shapes);
        reverse->bytes+=plan->node_count*sizeof(*reverse->shapes);
    }
}

static bool expr_changed(const uint64_t *changes,unsigned i)
{
    return (changes[i/64]>>(i%64))&1;
}

static bool reuse_shapes(const scene_plan_t *plan,scene_reverse_t *reverse,uint64_t nodes,
    const uint64_t *changes,const lua_app_input_t *input,lua_app_frame_t *back,uint64_t *pending)
{
    const unsigned width=input->width?input->width:LUA_APP_WIDTH;
    const unsigned height=input->height?input->height:LUA_APP_HEIGHT;
    if (width>INT16_MAX || height>INT16_MAX) {
        reverse->placed=false;
        return !pending && place_scene(plan,input,back);
    }
    const bool fresh=!reverse->placed || width!=reverse->width || height!=reverse->height;
    if (fresh) {
        nodes=UINT64_MAX>>(64-plan->node_count);
        reverse->visible=0;
        reverse->pixels=0;
    }
    for (;nodes;nodes&=nodes-1) {
        const unsigned i=__builtin_ctzll(nodes);
        const uint64_t bit=UINT64_C(1)<<i;
        const scene_node_t *n=&plan->nodes[i];
#ifdef SCENE_COST_DETAIL
        ++reverse->scanned;
#endif
        if (!fresh && !expr_changed(changes,n->visible) &&
            (!plan->values[n->visible] || !(expr_changed(changes,n->x) || expr_changed(changes,n->y) ||
              expr_changed(changes,n->w) || expr_changed(changes,n->h) || expr_changed(changes,n->color))))
            continue;
#ifdef SCENE_COST_DETAIL
        ++reverse->rebuilt;
#endif
        if (pending) *pending|=bit;
        lua_app_shape_t *shape=&reverse->shapes[i];
        if (reverse->visible&bit) reverse->pixels-=shape->w*shape->h;
        back->count=back->pixels=0;
        if (place_node(plan,i,input,back)!=SCRIPT_HOST_OK) goto failed;
        if (back->count) {
            *shape=back->scene[0];
            reverse->pixels+=back->pixels;
            reverse->visible|=bit;
        } else {
            reverse->visible&=~bit;
        }
    }
    if (reverse->pixels>2U*width*height) goto failed;
    reverse->width=width;
    reverse->height=height;
    reverse->placed=true;
    if (pending) return true;
    back->count=back->text_count=0;
    back->pixels=reverse->pixels;
    for (uint64_t shown=reverse->visible;shown;shown&=shown-1)
        back->scene[back->count++]=reverse->shapes[__builtin_ctzll(shown)];
    return true;

failed:
    reverse->placed=false;
    return false;
}

static bool reverse_render_nodes(scene_plan_t *plan,scene_reverse_t *reverse,
    const lua_app_checkpoint_t *committed,const lua_app_input_t *input,lua_app_frame_t *back,uint64_t *pending)
{
#ifdef SCENE_COST_DETAIL
    const uint64_t start=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    size_t evaluated_count=0;
#endif
    uint64_t work[SCENE_EXPR_BLOCKS]={0},changes[SCENE_EXPR_BLOCKS]={0},nodes=0;
    const size_t stride=1+reverse->blocks;
    const uint64_t *row=reverse->rows;
    for (uint64_t mask=plan->inputs;mask;mask&=mask-1,row+=stride) {
        const unsigned i=__builtin_ctzll(mask);
        const int32_t word=committed->words[i];
        if (plan->valid && plan->words[i]==word) continue;
        plan->words[i]=word;
        nodes|=row[0];
        for (unsigned j=0;j<reverse->blocks;++j) work[j]|=row[j+1];
    }
    for (unsigned j=0;j<reverse->blocks;++j) {
        for (uint64_t bits=work[j];bits;bits&=bits-1) {
            const unsigned i=64*j+__builtin_ctzll(bits);
            const int32_t old=plan->values[i];
            if (plan->expr[i].op==SC_WORD) {
                plan->values[i]=plan->words[plan->expr[i].a];
            } else if (!plan_value(plan,i)) {
                plan->valid=reverse->placed=false;
                return false;
            }
            if (reverse->shapes && old!=plan->values[i]) changes[j]|=bits&-bits;
#ifdef SCENE_COST_DETAIL
            ++evaluated_count;
#endif
        }
    }
    plan->valid=true;
#ifdef SCENE_COST_DETAIL
    const uint64_t evaluated=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    plan->expression_ns+=evaluated-start;
    plan->evaluated+=evaluated_count;
    plan->used_cache+=plan->dynamic_count-evaluated_count;
#endif
    const bool ok=reverse->shapes?reuse_shapes(plan,reverse,nodes,changes,input,back,pending):place_scene(plan,input,back);
#ifdef SCENE_COST_DETAIL
    plan->placement_ns+=clock_ns(CLOCK_THREAD_CPUTIME_ID)-evaluated;
#endif
    return ok;
}

static bool reverse_render(scene_plan_t *plan,scene_reverse_t *reverse,
    const lua_app_checkpoint_t *committed,const lua_app_input_t *input,lua_app_frame_t *back)
{
    return reverse_render_nodes(plan,reverse,committed,input,back,NULL);
}
