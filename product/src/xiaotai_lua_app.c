#include "xiaotai_script_host.h"
#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "esp_heap_caps.h"
#endif
#endif
#ifdef XIAOTAI_SCRIPT_TEST_DIAGNOSTIC
#include <stdio.h>
#endif
#include <string.h>

enum { HOOK_INTERVAL = 64, STEP_CHECKS = 64 };
_Static_assert(sizeof(lua_app_checkpoint_t)==260,"fixed RAM checkpoint size");

bool lua_app_package(lua_app_package_t *package, const uint8_t *data, size_t size)
{
    if (!package || !data || size <= 12 || size > LUA_APP_PACKAGE_MAX ||
        memcmp(data, "LUA1", 4) || data[10] != LUA_APP_API || data[11] > 3) return false;
    for (unsigned i = 4; i < 10; ++i)
        if (!((data[i] >= 'a' && data[i] <= 'z') || (data[i] >= '0' && data[i] <= '9')))
            return false;
    *package = (lua_app_package_t){.source = (const char *)data + 12, .length = size - 12};
    package->rtc = (data[11] & 2U) != 0;
    if (data[11] & 1U) {
        if (size <= 14) return false;
        package->expanded_length = (size_t)data[12] | (size_t)data[13] << 8;
        if (!package->expanded_length || package->expanded_length > LUA_APP_SOURCE_MAX)
            return false;
        package->source += 2;
        package->length -= 2;
    } else if (memchr(package->source, '\0', package->length)) return false;
    memcpy(package->id, data + 4, LUA_APP_ID);
    return true;
}

static void *allocate(void *context, void *pointer, size_t old, size_t size)
{
    lua_app_t *app = context;
    SCRIPT_CPU_SECTION(app->load,SCRIPT_CPU_ALLOC);
    if (!pointer) old = 0;
    if (!size) {
        free(pointer);
        app->bytes -= old;
        return NULL;
    }
    const size_t limit=app->checkpoint_role==LUA_APP_CHECKPOINT_LEGACY
        ? LUA_APP_MEMORY_MAX : LUA_APP_MEMORY_MAX/2;
    if (size > limit - app->bytes + old) return NULL;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    void *next = heap_caps_realloc(pointer, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void *next = realloc(pointer, size);
#endif
    if (!next) return NULL;
    app->bytes = app->bytes - old + size;
    if (app->peak < app->bytes) app->peak = app->bytes;
    if (app->load && !app->output && app->load->phase==SCRIPT_LOAD_COMPILE) {
        ++app->load->compile_allocations;
        if (app->bytes>app->load->compile_peak) app->load->compile_peak=app->bytes;
    }
    return next;
}

static lua_app_t *current(lua_State *vm)
{
    return *(lua_app_t **)lua_getextraspace(vm);
}

#ifdef XIAOTAI_LUA_GC_PROFILE
uint64_t xiaotai_lua_gc_start(lua_State *vm)
{
    void *owner;
    if (lua_getallocf(vm,&owner)!=allocate) return SCRIPT_CPU_UNAVAILABLE;
    lua_app_t *app=owner;
    return script_cpu_section(app->load,SCRIPT_CPU_GC).started;
}

void xiaotai_lua_gc_end(lua_State *vm,uint64_t started)
{
    if (started==SCRIPT_CPU_UNAVAILABLE) return;
    script_cpu_section_t profile={current(vm)->load,started,SCRIPT_CPU_GC};
    script_cpu_section_end(&profile);
}
#endif

static int fail(lua_State *vm, lua_app_result_t fault)
{
    current(vm)->fault = fault;
    return luaL_error(vm, "%s", lua_app_result_name(fault));
}

static lua_app_result_t execution_budget(const lua_app_t *app,unsigned quota,uint64_t now)
{
    if (app->load) {
        unsigned limit=app->output && app->load->step_cpu_us?app->load->step_cpu_us:quota;
        return script_load_check(app->load,now,limit);
    }
    return now-app->started>quota?LUA_APP_TIME:LUA_APP_OK;
}

static uint16_t budget_sample(uint64_t us)
{
    return us>=SCRIPT_BUDGET_NO_SAMPLE?SCRIPT_BUDGET_NO_SAMPLE-1:(uint16_t)us;
}

static void check_budget(lua_State *vm, lua_Debug *debug)
{
    (void)debug;
    lua_app_t *app = current(vm);
    if (++app->checks > STEP_CHECKS) fail(vm, LUA_APP_INSTRUCTIONS);
    script_load_stats_t *load=app->load;
    lua_app_result_t budget;
    const uint64_t now=app->clock(app->clock_context);
    if (app->output && load && load->sections && load->step_cpu_us && load->probe_cpu && !load->cpu_missing &&
        load->cpu_elapsed<load->step_cpu_us/3 && !(app->checks&1U)) {
        /* Keep the instruction, cancellation and wall checks at every hook.
         * With measured headroom, defer only the CPU probe by 64 instructions.
         * The VM return still samples and enforces the full CPU limit. */
        ++load->wait_only_hooks;
        budget=script_load_wait_check(load,now,load->step_cpu_us);
    } else {
        budget=execution_budget(app,app->output?SCRIPT_STEP_US:SCRIPT_LOAD_TOP_US,now);
        if (load && load->observation && load->probe_cpu && !load->cpu_missing &&
            app->checks<=SCRIPT_HOOK_SAMPLES) {
            const unsigned index=app->checks-1;
            load->observation->hook_us[index]=budget_sample(load->cpu_elapsed);
            load->observation->hook_mask|=1U<<index;
        }
    }
    if (budget!=LUA_APP_OK) {
        if (budget==LUA_APP_EXPIRED && load) {
            load->hook_expired=true;
            load->hook_expired_us=now;
        }
        if (budget==LUA_APP_CPU_TIME && load) {
            load->reject_at=SCRIPT_REJECT_HOOK;
            load->reject_us=budget_sample(load->cpu_elapsed);
        }
        fail(vm,budget);
    }
}

static int integer(lua_State *vm, int arg, int min, int max)
{
    int numeric;
    const lua_Integer value=lua_tointegerx(vm,arg,&numeric);
    if (!numeric) return luaL_checkinteger(vm,arg); /* Use Lua's standard argument error. */
    luaL_argcheck(vm, value >= min && value <= max, arg, "outside host API bounds");
    return (int)value;
}

static int draw_result(lua_State *vm,int status)
{
    if (status==SCRIPT_HOST_DRAW_LIMIT) return fail(vm,LUA_APP_DRAW_LIMIT);
    lua_pushinteger(vm,status);
    return 1;
}

static int shape(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_DRAW);
    lua_app_t *app=current(vm);
    return draw_result(vm,script_host_rect(app->input,app->output,
        integer(vm,1,0,INT16_MAX),integer(vm,2,0,INT16_MAX),integer(vm,3,1,INT16_MAX),
        integer(vm,4,1,INT16_MAX),integer(vm,5,0,0xffffff),lua_toboolean(vm,6)));
}

static unsigned read_rects(lua_State *vm,lua_app_shape_t *shapes,bool relative)
{
    const int count=lua_gettop(vm);
    if (count<SCRIPT_RECT_BATCH_FIELDS || count%SCRIPT_RECT_BATCH_FIELDS ||
        count>SCRIPT_RECT_BATCH_FIELDS*SCRIPT_RECT_BATCH_MAX) return 0;
    const int min=relative?INT16_MIN:0;
    for (int i=1;i<=count;i+=SCRIPT_RECT_BATCH_FIELDS) {
        shapes[(i-1)/SCRIPT_RECT_BATCH_FIELDS]=(lua_app_shape_t){
            integer(vm,i,min,INT16_MAX),integer(vm,i+1,min,INT16_MAX),
            integer(vm,i+2,1,INT16_MAX),integer(vm,i+3,1,INT16_MAX),
            integer(vm,i+4,0,0xffffff),lua_toboolean(vm,i+5),
        };
    }
    return count/SCRIPT_RECT_BATCH_FIELDS;
}

static int rect_batch(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_DRAW);
    lua_app_shape_t shapes[SCRIPT_RECT_BATCH_MAX];
    unsigned count=read_rects(vm,shapes,false);
    lua_app_t *app=current(vm);
    return draw_result(vm,script_host_rect_batch(app->input,app->output,shapes,count));
}

static int rect_template(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_TEMPLATES);
    lua_app_shape_t shapes[SCRIPT_RECT_BATCH_MAX];
    unsigned count=read_rects(vm,shapes,true);
    if (!count) {lua_pushnil(vm);return 1;}
    uint8_t data[SCRIPT_RECT_BATCH_MAX*SCRIPT_RECT_WIRE_SIZE];
    script_host_pack_rects(data,shapes,count);
    lua_pushlstring(vm,(const char *)data,count*SCRIPT_RECT_WIRE_SIZE);
    if (current(vm)->load) ++current(vm)->load->templates;
    return 1;
}

static int emit_layer(lua_State *vm,lua_app_t *app,const uint8_t *data,size_t length,int first)
{
    return script_host_rect_layer(app->input,app->output,data,length,
        integer(vm,first,INT16_MIN,INT16_MAX),integer(vm,first+1,INT16_MIN,INT16_MAX),
        integer(vm,first+2,INT16_MIN,INT16_MAX),integer(vm,first+3,INT16_MIN,INT16_MAX),
        integer(vm,first+4,0,(1U<<SCRIPT_RECT_BATCH_MAX)-1U));
}

static int rect_layer(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_DRAW);
    size_t length;
    const uint8_t *data=(const void *)luaL_checklstring(vm,1,&length);
    return draw_result(vm,emit_layer(vm,current(vm),data,length,2));
}

static int rect_strip(lua_State *vm)
{
    lua_app_t *app=current(vm);
    SCRIPT_CPU_SECTION(app->load,SCRIPT_CPU_DRAW);
    enum {FIRST_SHIFT=6,MAX_PLACEMENTS=8};
    const int last=lua_gettop(vm);
    luaL_argcheck(vm,last>=FIRST_SHIFT && last<FIRST_SHIFT+MAX_PLACEMENTS,1,
                  "expected one to eight offsets");
    size_t length;
    const uint8_t *data=(const void *)luaL_checklstring(vm,1,&length);
    int x=integer(vm,2,INT16_MIN,INT16_MAX);
    const int y=integer(vm,3,INT16_MIN,INT16_MAX);
    const int stride=integer(vm,4,INT16_MIN,INT16_MAX);
    const unsigned mask=integer(vm,5,0,(1U<<SCRIPT_RECT_BATCH_MAX)-1U);
    int dx=integer(vm,FIRST_SHIFT,INT16_MIN,INT16_MAX);
    script_rect_template_t layout;
    if (!script_host_decode_rects(&layout,data,length,mask))
        return draw_result(vm,SCRIPT_HOST_INVALID);
    for (int arg=FIRST_SHIFT;;x+=stride) {
        const int status=script_host_place_rects(app->input,app->output,&layout,x,y,dx,0);
        if (status!=SCRIPT_HOST_OK) return draw_result(vm,status);
        if (arg==last) break;
        dx=integer(vm,++arg,INT16_MIN,INT16_MAX);
    }
    return draw_result(vm,SCRIPT_HOST_OK);
}

static int defer_draw(lua_State *vm)
{
    lua_app_t *app=current(vm);
    /* Reuse the existing hook sample. Final admission still checks the full quota. */
    const bool defer=app->input && app->input->allow_visual_defer && app->input->lifecycle==SCRIPT_RESUME &&
        app->load && app->load->sections && app->load->probe_cpu && !app->load->cpu_missing &&
        app->load->step_cpu_us && app->load->cpu_elapsed>=3500 &&
        app->output && !app->output->count && !app->output->text_count;
    script_load_stats_t *load=app->load;
    if (load && load->observation && !load->observation->defer_seen) {
        script_budget_observation_t *seen=load->observation;
        seen->defer_seen=true;
        seen->defer_cached_us=seen->defer_measured_us=SCRIPT_BUDGET_NO_SAMPLE;
        if (load->probe_cpu && !load->cpu_missing) {
            seen->defer_cached_us=budget_sample(load->cpu_elapsed);
            const uint64_t cpu=load->probe_cpu(NULL);
            if (cpu!=SCRIPT_CPU_UNAVAILABLE && cpu>=load->cpu_started)
                seen->defer_measured_us=budget_sample(cpu-load->cpu_started);
        }
    }
    if (defer) app->output->visual_deferred=true;
    lua_pushboolean(vm,defer);
    return 1;
}

static int text(lua_State *vm)
{
    lua_app_t *app=current(vm);
    SCRIPT_CPU_SECTION(app->load,SCRIPT_CPU_DRAW);
    size_t length;
    const char *value=luaL_checklstring(vm,4,&length);
    return draw_result(vm,script_host_text(app->input,app->output,
        integer(vm,1,0,INT16_MAX),integer(vm,2,0,INT16_MAX),
        integer(vm,3,0,0xffffff),value,length));
}

static int sprite(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_DRAW);
    lua_app_t *app=current(vm);
    size_t length;
    const char *mask=luaL_checklstring(vm,7,&length);
    return draw_result(vm,script_host_sprite(app->input,app->output,
        integer(vm,1,0,INT16_MAX),integer(vm,2,0,INT16_MAX),integer(vm,3,1,16),
        integer(vm,4,1,16),integer(vm,5,1,4),integer(vm,6,0,0xffffff),mask,length));
}

static int environment(lua_State *vm)
{
    const lua_app_input_t *in=current(vm)->input;
    if (!in) return 0;
    lua_pushinteger(vm,SCRIPT_HOST_API);
    lua_pushinteger(vm,in->width?in->width:LUA_APP_WIDTH);
    lua_pushinteger(vm,in->height?in->height:LUA_APP_HEIGHT);
    lua_pushinteger(vm,in->physical_width);
    lua_pushinteger(vm,in->physical_height);
    lua_pushinteger(vm,in->rotation);
    lua_pushinteger(vm,in->layout_epoch);
    lua_pushinteger(vm,in->capabilities);
    return 8;
}

static int event(lua_State *vm)
{
    const lua_app_t *app=current(vm);
    const lua_app_input_t *in=app->input;
    if (!in) return 0;
    lua_pushinteger(vm,in->gesture);
    lua_pushinteger(vm,in->pointer);
    lua_pushinteger(vm,in->pointer_x);
    lua_pushinteger(vm,in->pointer_y);
    lua_pushinteger(vm,app->permissions&SCRIPT_HOST_KEYS?in->key:0);
    lua_pushinteger(vm,in->lifecycle);
    lua_pushinteger(vm,app->permissions&SCRIPT_HOST_EVENTS?in->platform_event:0);
    lua_pushinteger(vm,app->permissions&SCRIPT_HOST_EVENTS?in->event_value:0);
    return 8;
}

static int hit(lua_State *vm)
{
    lua_pushboolean(vm,script_host_hit(integer(vm,1,INT16_MIN,INT16_MAX),
        integer(vm,2,INT16_MIN,INT16_MAX),integer(vm,3,INT16_MIN,INT16_MAX),
        integer(vm,4,INT16_MIN,INT16_MAX),integer(vm,5,0,INT16_MAX),integer(vm,6,0,INT16_MAX)));
    return 1;
}

static int input(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_BINDINGS);
    const lua_app_input_t *in = current(vm)->input;
    if (!in) return luaL_error(vm, "input outside frame");
    lua_pushinteger(vm, in->ms);
    lua_pushinteger(vm, in->x);
    lua_pushinteger(vm, in->y);
    lua_pushboolean(vm, in->online && current(vm)->rtc);
    if (in->has_remote && current(vm)->rtc) lua_pushinteger(vm, in->remote);
    else lua_pushnil(vm);
    lua_pushinteger(vm, current(vm)->rtc ? in->generation : 0);
    lua_pushboolean(vm, current(vm)->rtc && in->guest);
    lua_pushboolean(vm, current(vm)->rtc && in->can_send);
    lua_pushinteger(vm, in->scene_seed);
    lua_pushinteger(vm, current(vm)->rtc ? in->standard_call_role : 0);
    return 10;
}

static int storage(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_BINDINGS);
    lua_app_t *app=current(vm);
    unsigned slot=integer(vm,1,1,LUA_APP_SAVE_WORDS);
    bool write=lua_gettop(vm)>=2;
    int32_t value=write?integer(vm,2,INT32_MIN,INT32_MAX):0;
    const bool recomputable=lua_isboolean(vm,3) && lua_toboolean(vm,3);
    int status=script_host_store(app->output,slot,write,recomputable,&value);
    lua_pushinteger(vm,status?status:value);
    return 1;
}

static int saved_words(lua_State *vm)
{
    lua_app_t *app=current(vm);
    SCRIPT_CPU_SECTION(app->load,SCRIPT_CPU_BINDINGS);
    if (!app->output) return 0;
    for (unsigned i=0;i<LUA_APP_SAVE_WORDS;++i) lua_pushinteger(vm,app->output->state[i]);
    return LUA_APP_SAVE_WORDS;
}

static int send(lua_State *vm)
{
    lua_app_t *app=current(vm);
    lua_pushinteger(vm,script_host_send(app->permissions,app->input,app->output,
                                       integer(vm,1,INT32_MIN,INT32_MAX)));
    return 1;
}

static int session(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_BINDINGS);
    const lua_app_t *app = current(vm);
    const lua_app_input_t *in = app->input;
    if (!in || !app->rtc || !in->authorized) return 0;
    lua_pushinteger(vm, in->phase);
    lua_pushinteger(vm, in->invite);
    lua_pushinteger(vm, in->session);
    lua_pushboolean(vm, in->mic);
    lua_pushinteger(vm, in->intent);
    lua_pushinteger(vm, in->consent);
    lua_pushinteger(vm, in->receipt);
    lua_pushinteger(vm, in->receipt_status);
    return 8;
}

static int request(lua_State *vm,lua_app_action_t action)
{
    lua_app_t *app=current(vm);
    lua_Integer handle=luaL_checkinteger(vm,1);
    uint32_t value=handle>0 && (uint64_t)handle<=UINT32_MAX?(uint32_t)handle:0;
    lua_pushinteger(vm,script_host_request(app->permissions,app->input,app->output,
                                           &app->ticket,action,value));
    return 1;
}

static int operation(lua_State *vm)
{
    SCRIPT_CPU_SECTION(current(vm)->load,SCRIPT_CPU_BINDINGS);
    lua_app_t *app=current(vm);
    lua_app_action_t action=integer(vm,1,LUA_APP_ACCEPT,LUA_APP_AI_STOP);
    lua_Integer handle=luaL_checkinteger(vm,2);
    uint32_t value=handle>0 && (uint64_t)handle<=UINT32_MAX?(uint32_t)handle:0;
    lua_pushinteger(vm,script_host_request(app->permissions,app->input,app->output,
                                           &app->ticket,action,value));
    return 1;
}

static int respond(lua_State *vm)
{
    luaL_checktype(vm, 2, LUA_TBOOLEAN);
    return request(vm, lua_toboolean(vm, 2) ? LUA_APP_ACCEPT : LUA_APP_REJECT);
}

static int microphone(lua_State *vm)
{
    luaL_checktype(vm, 2, LUA_TBOOLEAN);
    return request(vm, lua_toboolean(vm, 2) ? LUA_APP_UNMUTE : LUA_APP_MUTE);
}

static int leave(lua_State *vm)
{
    return request(vm, LUA_APP_LEAVE);
}

static int contacts(lua_State *vm)
{
    const lua_app_t *app = current(vm);
    const lua_app_input_t *in = app->input;
    if (!in || !app->rtc || !in->authorized || !in->names) return 0;
    if (!lua_gettop(vm)) {
        lua_pushinteger(vm, in->contacts);
        return 1;
    }
    unsigned index = integer(vm, 1, 1, 8) - 1U;
    if (index >= in->contacts) return 0;
    lua_pushstring(vm, in->names[index]);
    return 1;
}

static int audio_activity(lua_State *vm)
{
    const lua_app_t *app=current(vm);
    if (!app->input || !(app->permissions&SCRIPT_HOST_AUDIO) || !(app->permissions&SCRIPT_HOST_RTC) ||
        !(app->input->capabilities&SCRIPT_HOST_AUDIO) || !app->input->authorized) return 0;
    lua_pushinteger(vm,app->input->local_audio);
    lua_pushinteger(vm,app->input->peer_audio);
    return 2;
}

static int ai_state(lua_State *vm)
{
    const lua_app_t *app=current(vm);
    if (!app->input || !(app->permissions&SCRIPT_HOST_AI) || !(app->input->capabilities&SCRIPT_HOST_AI) ||
        !app->input->authorized) return 0;
    lua_pushinteger(vm,app->input->ai_state);
    return 1;
}

typedef struct {
    const char *next;
    size_t remaining;
    unsigned slices;
} script_reader_t;

static const char *read_source(lua_State *vm,void *context,size_t *size)
{
    lua_app_t *app=current(vm);
    script_reader_t *reader=context;
    /* Keep cancellation and the wall deadline at every 128-byte slice. The
     * scheduler clock is more costly; sample every 512 bytes and at phase end. */
    const uint64_t now=app->clock(app->clock_context);
    const unsigned quota=script_compile_quota(app->load);
    const lua_app_result_t budget=reader->slices++%4==0
        ? script_load_check(app->load,now,quota):script_load_wait_check(app->load,now,quota);
    if (budget!=LUA_APP_OK) {
        app->fault=budget;
        *size=0;
        return NULL;
    }
    if (!reader->remaining) {
        *size=0;
        return NULL;
    }
    const char *start=reader->next;
    *size=reader->remaining<128U?reader->remaining:128U;
    reader->remaining-=*size;
    reader->next+=*size;
    return start;
}

/* The writer is available only to the owning host. No binary input flag or
 * compiled artifact can be supplied by a USB package. */
static int dump_chunk(lua_State *vm,const void *bytes,size_t size,void *context)
{
    lua_app_t *app=current(vm);
    lua_compiled_output_t *out=context;
    if (size>out->capacity-out->size) return 1;
    if ((!out->size || (out->size+size)/512!=out->size/512) &&
        script_load_wait_check(app->load,app->clock(app->clock_context),8000)!=LUA_APP_OK) return 1;
    memcpy(out->bytes+out->size,bytes,size);
    out->size+=size;
    return 0;
}

static void register_services(lua_State *vm)
{
    static const luaL_Reg rtc[] = {
        {"state", session}, {"respond", respond}, {"leave", leave}, {"contacts", contacts}, {NULL,NULL}
    };
    static const luaL_Reg audio[] = {{"set_mic",microphone}, {"activity",audio_activity}, {NULL,NULL}};
    luaL_newlib(vm, rtc);
    static const char *const intents[] = {"ACCEPT","REJECT","MUTE","UNMUTE","LEAVE",
        "INVITE","CANCEL","VIDEO_OFF","VIDEO_ON","TONE","AI_START","AI_STOP"};
    for (unsigned i=0; i<sizeof(intents)/sizeof(intents[0]); ++i) {
        lua_pushinteger(vm, i + LUA_APP_ACCEPT);
        lua_setfield(vm, -2, intents[i]);
    }
    lua_setfield(vm, -2, "rtc");
    luaL_newlib(vm, audio);
    lua_setfield(vm, -2, "audio");
    static const luaL_Reg ai[]={{"state",ai_state},{NULL,NULL}};
    luaL_newlib(vm,ai);
    lua_setfield(vm,-2,"ai");
}

static int bootstrap(lua_State *vm)
{
    const lua_app_package_t *package = lua_touserdata(vm, 1);
    lua_app_t *app=current(vm);
    static const luaL_Reg drawing[] = {
        {"rect",shape}, {"rect_batch",rect_batch}, {"rect_template",rect_template}, {"rect_layer",rect_layer}, {"rect_strip",rect_strip},
        {"sprite",sprite}, {"text",text}, {NULL,NULL}
    };
    static const luaL_Reg business[] = {
        {"input",input}, {"store",storage}, {"saved",saved_words}, {"send",send},
        {"event",event}, {"hit",hit}, {"request",operation}, {NULL,NULL}
    };
    lua_newtable(vm);
    if (app->checkpoint_role!=LUA_APP_CHECKPOINT_BUSINESS) luaL_setfuncs(vm,drawing,0);
    if (app->checkpoint_role!=LUA_APP_CHECKPOINT_RENDER) luaL_setfuncs(vm,business,0);
    lua_pushcfunction(vm,environment);
    lua_setfield(vm,-2,"env");
    lua_pushinteger(vm, LUA_APP_API);
    lua_setfield(vm, -2, "version");
    if (app->checkpoint_role==LUA_APP_CHECKPOINT_LEGACY) {
        lua_pushcfunction(vm,defer_draw);
        lua_setfield(vm,-2,"defer_draw");
    } else {
        lua_pushinteger(vm,app->checkpoint_role);
        lua_setfield(vm,-2,"checkpoint_role");
        lua_pushinteger(vm,LUA_APP_CHECKPOINT_VERSION);
        lua_setfield(vm,-2,"checkpoint_version");
    }
    if (app->checkpoint_role!=LUA_APP_CHECKPOINT_RENDER) register_services(vm);
    lua_setglobal(vm, "host");
    uint64_t now=app->clock(app->clock_context);
    lua_app_result_t budget=script_load_end(app->load,now);
    if (budget!=LUA_APP_OK) return fail(vm,budget);
    script_load_begin(app->load,SCRIPT_LOAD_COMPILE,now);
    script_reader_t reader={.next=package->source,.remaining=package->length};
    int status=lua_load(vm,read_source,&reader,"=app",package->builtin_bytecode?"b":"t");
    if (app->fault) return fail(vm,app->fault);
    if (status != LUA_OK) {
        current(vm)->fault = status == LUA_ERRMEM ? LUA_APP_MEMORY : LUA_APP_INVALID;
        return lua_error(vm);
    }
    now=app->clock(app->clock_context);
    budget=script_load_end(app->load,now);
    if (budget!=LUA_APP_OK) return fail(vm,budget);
    lua_compiled_output_t *out=app->load->compiled_output;
    if (out && !package->builtin_bytecode) {
        script_load_begin(app->load,SCRIPT_LOAD_DUMP,now);
        const int dumped=lua_dump(vm,dump_chunk,out,1);
        now=app->clock(app->clock_context);
        budget=script_load_end(app->load,now);
        if (dumped || budget!=LUA_APP_OK) out->size=0;
        if (budget==LUA_APP_EXPIRED) return fail(vm,budget);
    }
    script_load_begin(app->load,SCRIPT_LOAD_TOP,now);
    app->started=now;
    app->checks=0;
    const bool checkpoint=app->checkpoint_role!=LUA_APP_CHECKPOINT_LEGACY;
    lua_call(vm,0,checkpoint?2:1);
    if (checkpoint) {
        if (!lua_isinteger(vm,-1) || lua_tointeger(vm,-1)!=LUA_APP_CHECKPOINT_VERSION)
            return fail(vm,LUA_APP_INVALID);
        lua_pop(vm,1);
    }
    if (!lua_isfunction(vm,-1)) return fail(vm,LUA_APP_INVALID);
    return 1;
}

static lua_app_result_t result(lua_app_t *app, int rc, unsigned limit)
{
    if (app->fault) return app->fault;
    if (rc == LUA_ERRMEM) return LUA_APP_MEMORY;
    if (rc != LUA_OK) {
#ifdef XIAOTAI_SCRIPT_TEST_DIAGNOSTIC
        const char *message=lua_tostring(app->vm,-1);
        if (message) fprintf(stderr,"Lua: %s\n",message);
#endif
        return LUA_APP_ERROR;
    }
    return execution_budget(app,limit,app->clock(app->clock_context));
}

lua_app_result_t lua_app_open_measured(lua_app_t *app,const lua_app_package_t *package,
                                      lua_app_clock_t clock,void *context,script_load_stats_t *stats)
{
    if (!app || app->vm || !package || !package->source || !package->length ||
        package->length>(package->builtin_bytecode?LUA_APP_COMPILED_MAX:LUA_APP_SOURCE_MAX) ||
        package->expanded_length>LUA_APP_SOURCE_MAX ||
        !clock || !stats || (package->builtin_bytecode && package->expanded_length) ||
        stats->checkpoint_role>LUA_APP_CHECKPOINT_RENDER)
        return LUA_APP_INVALID;
    if (stats->compiled_output) stats->compiled_output->size=0;
    stats->rom_source_reused=false;
    *app=(lua_app_t){.clock=clock,.clock_context=context,.rtc=package->rtc,.load=stats,
        .permissions=package->permissions | (package->rtc?SCRIPT_HOST_RTC:0),
        .checkpoint_role=stats->checkpoint_role};
    lua_app_package_t source=*package;
    char *expanded=NULL;
    const uint64_t start=clock(context);
    script_load_begin(stats,SCRIPT_LOAD_UNPACK,start);
    stats->total_cpu_start=stats->cpu_started;
    stats->total_wall_start=start;
    lua_app_result_t status=script_load_check(stats,stats->started,8000);
    if (status==LUA_APP_OK && package->expanded_length) {
        expanded=allocate(app,NULL,0,package->expanded_length);
        if (!expanded) status=LUA_APP_MEMORY;
        else if (!script_host_unpack(package,expanded,package->expanded_length)) status=LUA_APP_INVALID;
        source.source=expanded;
        source.length=package->expanded_length;
        source.expanded_length=0;
    }
    if (status==LUA_APP_OK)
        status=script_load_wait_check(stats,clock(context),8000);
    if (status==LUA_APP_OK && !source.builtin_bytecode && stats->resolve_rom_source &&
        stats->resolve_rom_source(&source)) {
        stats->rom_source_reused=true;
        /* Decoding trusted chunks keeps the same budget as native ROM. */
        stats->compile_cpu_us=0;
        if (!source.builtin_bytecode || source.expanded_length || !source.length ||
            source.length>LUA_APP_COMPILED_MAX) status=LUA_APP_INVALID;
    }
    uint64_t now=clock(context);
    lua_app_result_t budget=script_load_end(stats,now);
    if (status==LUA_APP_OK) status=budget;
    if (status==LUA_APP_OK) {
        script_load_begin(stats,SCRIPT_LOAD_VM,now);
        lua_State *vm=lua_newstate(allocate,app);
        if (!vm) status=LUA_APP_MEMORY;
        else {
            app->vm=vm;
            *(lua_app_t **)lua_getextraspace(vm)=app;
            lua_sethook(vm,check_budget,LUA_MASKCOUNT,HOOK_INTERVAL);
            lua_pushcfunction(vm,bootstrap);
            lua_pushlightuserdata(vm,&source);
            status=result(app,lua_pcall(vm,1,1,0),SCRIPT_LOAD_TOP_US);
        }
        budget=script_load_end(stats,clock(context));
        if (status==LUA_APP_OK) status=budget;
    }
    if (expanded) allocate(app,expanded,package->expanded_length,0);
    stats->peak=app->peak;
    app->load=NULL;
    if (status!=LUA_APP_OK) {
        if (stats->compiled_output) stats->compiled_output->size=0;
        lua_app_close(app);
    }
    return status;
}

lua_app_result_t lua_app_open(lua_app_t *app,const lua_app_package_t *package,
                              lua_app_clock_t clock,void *context)
{
    script_load_stats_t stats={0};
    return lua_app_open_measured(app,package,clock,context,&stats);
}

static int run_checkpoint(lua_State *vm)
{
    lua_app_t *app=current(vm);
    lua_pushvalue(vm,1);
    lua_createtable(vm,LUA_APP_CHECKPOINT_WORDS,0);
    for (int i=0;i<LUA_APP_CHECKPOINT_WORDS;++i) {
        lua_pushinteger(vm,app->checkpoint_input->words[i]);
        lua_rawseti(vm,-2,i+1);
    }
    lua_app_checkpoint_t *out=app->checkpoint_output;
    lua_call(vm,1,out?1:0);
    if (!out) return 0;
    if (!lua_istable(vm,-1) || lua_getmetatable(vm,-1))
        return fail(vm,LUA_APP_INVALID);
    unsigned fields=0;
    lua_pushnil(vm);
    while (lua_next(vm,2)) {
        if (!lua_isinteger(vm,-2) || !lua_isinteger(vm,-1))
            return fail(vm,LUA_APP_INVALID);
        lua_Integer key=lua_tointeger(vm,-2), value=lua_tointeger(vm,-1);
        if (key<1 || key>LUA_APP_CHECKPOINT_WORDS || value<INT32_MIN || value>INT32_MAX)
            return fail(vm,LUA_APP_INVALID);
        out->words[key-1]=(int32_t)value;
        ++fields;
        lua_pop(vm,1);
    }
    if (fields!=LUA_APP_CHECKPOINT_WORDS) return fail(vm,LUA_APP_INVALID);
    out->version=LUA_APP_CHECKPOINT_VERSION;
    return 0;
}

static lua_app_result_t step_measured(lua_app_t *app, const lua_app_input_t *in,
                                      const int32_t saved[LUA_APP_SAVE_WORDS], lua_app_frame_t *frame,
                                      script_load_stats_t *budget)
{
    if (!app || !app->vm || !in || !saved || !frame || app->fault) return LUA_APP_INVALID;
    lua_State *vm = app->vm;
    *frame = (lua_app_frame_t){0};
    memcpy(frame->state, saved, sizeof(frame->state));
    app->input = in;
    app->output = frame;
    app->started = app->clock(app->clock_context);
    app->load = budget;
    if (budget) script_load_begin(budget,SCRIPT_LOAD_TOP,app->started);
    app->checks = 0;
    if (budget && budget->enter_vm && !budget->enter_vm()) {
        budget->vm_not_entered=true;
        app->load=NULL;
        app->input=NULL;
        app->output=NULL;
        return LUA_APP_EXPIRED;
    }
    const bool checkpoint=app->checkpoint_role!=LUA_APP_CHECKPOINT_LEGACY;
    if (checkpoint) lua_pushcfunction(vm,run_checkpoint);
    lua_pushvalue(vm, 1);
    script_cpu_section_t run=script_cpu_section(budget,SCRIPT_CPU_VM);
    const int call_status=lua_pcall(vm,checkpoint?1:0,0,0);
    if (budget && budget->leave_vm) budget->leave_vm();
    script_cpu_section_end(&run);
    lua_app_result_t status=result(app,call_status,SCRIPT_STEP_US);
    if (status==LUA_APP_CPU_TIME && budget && call_status==LUA_OK && budget->reject_at==SCRIPT_REJECT_NONE) {
        budget->reject_at=SCRIPT_REJECT_RETURN;
        budget->reject_us=budget_sample(budget->cpu_elapsed);
    }
    if (status==LUA_APP_OK && frame->visual_deferred && (frame->count || frame->text_count))
        status=LUA_APP_INVALID;
    if (budget) budget->hook_checks=app->checks;
    script_cpu_finish(budget,status!=LUA_APP_OK);
    app->load = NULL;
    app->output = NULL;
    app->input = NULL;
    if (status != LUA_APP_OK) {
        *frame = (lua_app_frame_t){0};
        lua_app_close(app);
    }
    return status;
}

lua_app_result_t lua_app_step_measured(lua_app_t *app,const lua_app_input_t *in,
    const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,script_load_stats_t *budget)
{
    if (!app || app->checkpoint_role!=LUA_APP_CHECKPOINT_LEGACY) return LUA_APP_INVALID;
    return step_measured(app,in,saved,frame,budget);
}

lua_app_result_t lua_app_checkpoint_step_measured(lua_app_t *app,const lua_app_input_t *in,
    const int32_t saved[LUA_APP_SAVE_WORDS],const lua_app_checkpoint_t *committed,
    lua_app_checkpoint_t *proposal,lua_app_frame_t *frame,script_load_stats_t *budget)
{
    if (!app || !committed || committed==proposal || !in || !saved || !frame || !budget ||
        app->checkpoint_role==LUA_APP_CHECKPOINT_LEGACY ||
        ((app->checkpoint_role==LUA_APP_CHECKPOINT_BUSINESS)!=(proposal!=NULL)))
        return LUA_APP_INVALID;
    *frame=(lua_app_frame_t){0};
    if (proposal) *proposal=(lua_app_checkpoint_t){0};
    if (committed->version!=LUA_APP_CHECKPOINT_VERSION) return LUA_APP_INVALID;
    app->checkpoint_input=committed;
    app->checkpoint_output=proposal;
    lua_app_result_t status=step_measured(app,in,saved,frame,budget);
    app->checkpoint_input=NULL;
    app->checkpoint_output=NULL;
    if (proposal && status!=LUA_APP_OK) *proposal=(lua_app_checkpoint_t){0};
    return status;
}

lua_app_result_t lua_app_step(lua_app_t *app, const lua_app_input_t *in,
                             const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame)
{
    return lua_app_step_measured(app,in,saved,frame,NULL);
}

void lua_app_close(lua_app_t *app)
{
    if (app->vm) lua_close(app->vm);
    app->vm = NULL;
}

const char *lua_app_result_name(lua_app_result_t result)
{
    static const char *const names[] = {
        "ok", "invalid-source", "lua-error", "lua-memory", "instructions", "wall-time", "draw-limit",
        "cpu-time", "load-expired", "startup-effect"
    };
    return names[result];
}
