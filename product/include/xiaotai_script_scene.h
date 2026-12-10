#pragma once
#include "xiaotai_lua_app.h"
#include "xiaotai_script_engine.h"

/* Bounded firmware-owned SCN1 rectangles and expressions. A single
 * worker owns the decoded plan and evaluates only committed inputs. */
enum { SC_CONST,SC_WORD,SC_ADD,SC_SUB,SC_MUL,SC_DIV,SC_MOD,SC_MASK,SC_LT,SC_CHOOSE };
enum { SC_EXPR_LIMIT=384 };
typedef struct { uint8_t op; int32_t a,b,c; } scene_expr_t;
typedef struct { uint16_t visible,x,y,w,h,color; bool rounded; } scene_node_t;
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

lua_app_result_t script_scene_load(scene_plan_t *plan,void *lua,const char *chunk,size_t bytes);
bool script_scene_render(scene_plan_t *plan,const lua_app_checkpoint_t *committed,
    const lua_app_input_t *input,lua_app_frame_t *back);
lua_app_result_t script_scene_render_bounded(scene_plan_t *plan,const lua_app_checkpoint_t *committed,
    const lua_app_input_t *input,lua_app_frame_t *back,uint64_t deadline,unsigned quota,
    lua_app_clock_t clock,lua_app_clock_t cpu,bool (*canceled)(void),script_frame_timing_t *timing);
