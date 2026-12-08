/* Offline renderer for an immutable graph and a committed input vector.
 * Positions come from absolute time and input words in the scene asset. */
enum { SC_CONST,SC_WORD,SC_ADD,SC_SUB,SC_MUL,SC_DIV,SC_MOD,SC_MASK,SC_LT,SC_CHOOSE };
enum { SC_EXPR_LIMIT=384 };
typedef struct { uint8_t op; int32_t a,b,c; } scene_expr_t;
typedef struct { uint16_t visible,x,y,w,h,color; bool rounded; } scene_node_t;

static bool evaluate_scene(const script_frame_scope_t *scope,const script_frame_scope_t *current,
    const lua_app_checkpoint_t *committed,const scene_expr_t *expr,size_t expr_count,
    const scene_node_t *nodes,size_t node_count,int32_t *value,const lua_app_input_t *input,lua_app_frame_t *frame)
{
    if (expr_count>SC_EXPR_LIMIT || node_count>LUA_APP_SHAPES ||
        committed->version!=LUA_APP_CHECKPOINT_VERSION || scope->sequence!=current->sequence ||
        scope->entry!=current->entry || scope->package!=current->package || scope->session!=current->session)
        return false;
    for (size_t i=0;i<expr_count;++i) {
        const scene_expr_t *instruction=&expr[i];
        if (instruction->op==SC_CONST) {
            value[i]=instruction->a;
            continue;
        }
        if (instruction->op==SC_WORD) {
            if ((unsigned)instruction->a>=LUA_APP_CHECKPOINT_WORDS) return false;
            value[i]=committed->words[instruction->a];
            continue;
        }
        if ((size_t)instruction->a>=i || (size_t)instruction->b>=i) return false;
        const int64_t a=value[instruction->a],b=value[instruction->b];
        int64_t out;
        switch (instruction->op) {
        case SC_ADD: out=a+b; break;
        case SC_SUB: out=a-b; break;
        case SC_MUL: out=a*b; break;
        case SC_DIV: case SC_MOD:
            if (b<=0) return false;
            out=instruction->op==SC_DIV?a/b-(a%b<0):a%b+(a%b<0?b:0);
            break;
        case SC_MASK: out=a&b; break;
        case SC_LT: out=a<b; break;
        case SC_CHOOSE:
            if ((size_t)instruction->c>=i) return false;
            out=a?b:value[instruction->c];
            break;
        default: return false;
        }
        if (out<INT32_MIN || out>INT32_MAX) return false;
        value[i]=out;
    }
    const unsigned count=frame->count,pixels=frame->pixels;
    for (size_t i=0;i<node_count;++i) {
        const scene_node_t *node=&nodes[i];
        if (node->visible>=expr_count || node->x>=expr_count || node->y>=expr_count ||
            node->w>=expr_count || node->h>=expr_count || node->color>=expr_count) goto invalid;
        if (value[node->visible] && script_host_rect(input,frame,value[node->x],value[node->y],
            value[node->w],value[node->h],value[node->color],node->rounded)!=SCRIPT_HOST_OK) goto invalid;
    }
    return true;
invalid:
    frame->count=count;
    frame->pixels=pixels;
    return false;
}
