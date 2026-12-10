#include "xiaotai_python_app.h"
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#ifdef XIAOTAI_SCRIPT_TEST_DIAGNOSTIC
#include <stdio.h>
#endif
#include "py/compile.h"
#include "py/gc.h"
#include "py/objexcept.h"
#include "py/objmodule.h"
#include "py/runtime.h"
#include "py/stackctrl.h"
#ifdef __XTENSA__
#include "esp_cpu.h"
#include "xtensa/hal.h"
// Xtensa register-window scan from MicroPython ports/esp32/gccollect.c (MIT).
static __attribute__((noinline)) void collect_roots(volatile unsigned level)
{
    if (level < XCHAL_NUM_AREGS / 8) {
        collect_roots(level + 1);
        __asm__ volatile("" : : "r"(level) : "memory");
    } else {
        volatile uintptr_t sp = (uintptr_t)esp_cpu_get_sp();
        uintptr_t top = (uintptr_t)MP_STATE_THREAD(stack_top);
        if (top > sp) gc_collect_root((void **)sp, (top-sp)/sizeof(uintptr_t));
    }
}
#else
#include "shared/runtime/gchelper.h"
#endif

static jmp_buf abort_vm;
static bool armed,live;
static unsigned ticks,permissions;
static uint64_t deadline;
static script_load_stats_t *armed_budget;
static lua_app_result_t timeout_result;
static lua_app_clock_t clock_us;
static void *clock_context;
static size_t peak,expanded;
static uint32_t ticket;
static const lua_app_input_t *input;
static lua_app_frame_t *output;

static lua_app_result_t execution_budget(void)
{
    uint64_t now=clock_us(clock_context);
    if (armed_budget) {
        unsigned limit=output?SCRIPT_STEP_US:SCRIPT_LOAD_TOP_US;
        if (output && armed_budget->step_cpu_us) limit=armed_budget->step_cpu_us;
        return script_load_check(armed_budget,now,limit);
    }
    return now>deadline?LUA_APP_TIME:LUA_APP_OK;
}

void xiaotai_mp_hook(void)
{
    if (!armed) return;
    if (++ticks>4096) longjmp(abort_vm,1);
    if ((ticks % 32)==0) {
        timeout_result=execution_budget();
        if (timeout_result!=LUA_APP_OK) {
            if (timeout_result==LUA_APP_EXPIRED && armed_budget) armed_budget->hook_expired=true;
            longjmp(abort_vm,3);
        }
    }
}

void nlr_jump_fail(void *value)
{
    (void)value;
    abort();
}

size_t python_app_used(void)
{
    gc_info_t info;
    if (!live) return 0;
    gc_info_fast(&info);
    return info.used+expanded;
}

static void sample(void)
{
    size_t used=python_app_used();
    if (used>peak) peak=used;
}

size_t python_app_peak(void) { return peak; }

void gc_collect(void)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_GC);
    sample();
    gc_collect_start();
#ifdef __XTENSA__
    collect_roots(0);
#else
    gc_helper_collect_regs_and_stack();
#endif
    gc_collect_end();
}

static mp_obj_t status(int result)
{
    if (result==SCRIPT_HOST_DRAW_LIMIT) longjmp(abort_vm,2);
    return mp_obj_new_int(result);
}

static mp_obj_t input_args(void)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    if (!input) mp_raise_ValueError(MP_ERROR_TEXT("input outside frame"));
    bool rtc=(permissions&SCRIPT_HOST_RTC)!=0;
    const mp_obj_t result[]={
        mp_obj_new_int(input->ms),mp_obj_new_int(input->x),mp_obj_new_int(input->y),
        mp_obj_new_bool(rtc && input->online),
        rtc && input->has_remote?mp_obj_new_int(input->remote):mp_const_none,
        mp_obj_new_int_from_uint(rtc?input->generation:0),
        mp_obj_new_bool(rtc&&input->guest),mp_obj_new_bool(rtc&&input->can_send)
    };
    return mp_obj_new_tuple(8,result);
}
static MP_DEFINE_CONST_FUN_OBJ_0(input_obj,input_args);

static mp_obj_t rect(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    return status(script_host_rect(input,output,mp_obj_get_int(v[0]),mp_obj_get_int(v[1]),
        mp_obj_get_int(v[2]),mp_obj_get_int(v[3]),mp_obj_get_int(v[4]),count==6&&mp_obj_is_true(v[5])));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(rect_obj,5,6,rect);

static bool read_rects(lua_app_shape_t *shapes,size_t count,const mp_obj_t *v,bool relative)
{
    if (count%SCRIPT_RECT_BATCH_FIELDS) return false;
    const int min=relative?INT16_MIN:0;
    for (size_t i=0;i<count;i+=SCRIPT_RECT_BATCH_FIELDS) {
        mp_int_t x=mp_obj_get_int(v[i]),y=mp_obj_get_int(v[i+1]);
        mp_int_t w=mp_obj_get_int(v[i+2]),h=mp_obj_get_int(v[i+3]);
        mp_int_t color=mp_obj_get_int(v[i+4]);
        if (x<min || x>INT16_MAX || y<min || y>INT16_MAX || w<=0 || w>INT16_MAX ||
            h<=0 || h>INT16_MAX || color<0 || color>0xffffff) return false;
        shapes[i/SCRIPT_RECT_BATCH_FIELDS]=(lua_app_shape_t){x,y,w,h,color,mp_obj_is_true(v[i+5])};
    }
    return true;
}

static mp_obj_t rect_batch(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    lua_app_shape_t shapes[SCRIPT_RECT_BATCH_MAX];
    if (!read_rects(shapes,count,v,false)) return status(SCRIPT_HOST_INVALID);
    return status(script_host_rect_batch(input,output,shapes,count/SCRIPT_RECT_BATCH_FIELDS));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(rect_batch_obj,SCRIPT_RECT_BATCH_FIELDS,
                                         SCRIPT_RECT_BATCH_FIELDS*SCRIPT_RECT_BATCH_MAX,rect_batch);

static mp_obj_t rect_template(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_TEMPLATES);
    lua_app_shape_t shapes[SCRIPT_RECT_BATCH_MAX];
    if (!read_rects(shapes,count,v,true)) return mp_const_none;
    uint8_t data[SCRIPT_RECT_BATCH_MAX*SCRIPT_RECT_WIRE_SIZE];
    count/=SCRIPT_RECT_BATCH_FIELDS;
    script_host_pack_rects(data,shapes,count);
    if (armed_budget) ++armed_budget->templates;
    return mp_obj_new_bytes(data,count*SCRIPT_RECT_WIRE_SIZE);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(rect_template_obj,SCRIPT_RECT_BATCH_FIELDS,
                                         SCRIPT_RECT_BATCH_FIELDS*SCRIPT_RECT_BATCH_MAX,rect_template);

static mp_obj_t rect_layer(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    (void)count;
    size_t length;
    const char *data=mp_obj_str_get_data(v[0],&length);
    mp_int_t x=mp_obj_get_int(v[1]),y=mp_obj_get_int(v[2]);
    mp_int_t dx=mp_obj_get_int(v[3]),dy=mp_obj_get_int(v[4]);
    mp_int_t mask=mp_obj_get_int(v[5]);
    if (x<INT16_MIN || x>INT16_MAX || y<INT16_MIN || y>INT16_MAX ||
        dx<INT16_MIN || dx>INT16_MAX || dy<INT16_MIN || dy>INT16_MAX ||
        mask<0 || mask>=(1U<<SCRIPT_RECT_BATCH_MAX)) return status(SCRIPT_HOST_INVALID);
    return status(script_host_rect_layer(input,output,(const uint8_t *)data,length,x,y,dx,dy,mask));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(rect_layer_obj,6,6,rect_layer);

static mp_obj_t text(size_t count,const mp_obj_t *v)
{
    (void)count;
    size_t length;
    const char *value=mp_obj_str_get_data(v[3],&length);
    return status(script_host_text(input,output,mp_obj_get_int(v[0]),mp_obj_get_int(v[1]),
                                   mp_obj_get_int(v[2]),value,length));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(text_obj,4,4,text);

static mp_obj_t sprite(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    (void)count;
    size_t length;
    const char *value=mp_obj_str_get_data(v[6],&length);
    return status(script_host_sprite(input,output,mp_obj_get_int(v[0]),mp_obj_get_int(v[1]),
        mp_obj_get_int(v[2]),mp_obj_get_int(v[3]),mp_obj_get_int(v[4]),mp_obj_get_int(v[5]),value,length));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sprite_obj,7,7,sprite);

static mp_obj_t store(size_t count,const mp_obj_t *v)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    const bool write=count>=2;
    int32_t word=write?mp_obj_get_int(v[1]):0;
    int result=script_host_store(output,mp_obj_get_int(v[0]),write,count==3 && v[2]==mp_const_true,&word);
    return mp_obj_new_int(result?result:word);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(store_obj,1,3,store);

static mp_obj_t message(mp_obj_t value)
{
    return status(script_host_send(permissions,input,output,mp_obj_get_int(value)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(message_obj,message);

static mp_obj_t env(void)
{
    if (!input) return mp_const_none;
    const mp_obj_t result[]={
        mp_obj_new_int(SCRIPT_HOST_API),mp_obj_new_int(input->width?input->width:LUA_APP_WIDTH),
        mp_obj_new_int(input->height?input->height:LUA_APP_HEIGHT),
        mp_obj_new_int(input->physical_width),mp_obj_new_int(input->physical_height),
        mp_obj_new_int(input->rotation),mp_obj_new_int_from_uint(input->layout_epoch),
        mp_obj_new_int(input->capabilities)
    };
    return mp_obj_new_tuple(8,result);
}
static MP_DEFINE_CONST_FUN_OBJ_0(env_obj,env);

static mp_obj_t event(void)
{
    if (!input) return mp_const_none;
    const mp_obj_t result[]={
        mp_obj_new_int(input->gesture),mp_obj_new_int(input->pointer),
        mp_obj_new_int(input->pointer_x),mp_obj_new_int(input->pointer_y),
        mp_obj_new_int(permissions&SCRIPT_HOST_KEYS?input->key:0),
        mp_obj_new_int(input->lifecycle),
        mp_obj_new_int(permissions&SCRIPT_HOST_EVENTS?input->platform_event:0),
        mp_obj_new_int(permissions&SCRIPT_HOST_EVENTS?input->event_value:0)
    };
    return mp_obj_new_tuple(8,result);
}
static MP_DEFINE_CONST_FUN_OBJ_0(event_obj,event);

static mp_obj_t hit(size_t count,const mp_obj_t *v)
{
    (void)count;
    return mp_obj_new_bool(script_host_hit(mp_obj_get_int(v[0]),mp_obj_get_int(v[1]),
        mp_obj_get_int(v[2]),mp_obj_get_int(v[3]),mp_obj_get_int(v[4]),mp_obj_get_int(v[5])));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(hit_obj,6,6,hit);

static mp_obj_t session(void)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    if (!input || !input->authorized || !(permissions&SCRIPT_HOST_RTC)) return mp_const_none;
    const mp_obj_t result[]={
        mp_obj_new_int(input->phase),mp_obj_new_int_from_uint(input->invite),
        mp_obj_new_int_from_uint(input->session),mp_obj_new_bool(input->mic),
        mp_obj_new_int(input->intent),mp_obj_new_int_from_uint(input->consent),
        mp_obj_new_int_from_uint(input->receipt),mp_obj_new_int(input->receipt_status)
    };
    return mp_obj_new_tuple(8,result);
}
static MP_DEFINE_CONST_FUN_OBJ_0(session_obj,session);

static mp_obj_t contacts(size_t count,const mp_obj_t *v)
{
    if (!input || !input->authorized || !(permissions&SCRIPT_HOST_RTC) || !input->names)
        return mp_const_none;
    if (!count) return mp_obj_new_int(input->contacts);
    int index=mp_obj_get_int(v[0]);
    if (index<1 || (unsigned)index>input->contacts || index>8) return mp_const_none;
    const char *name=input->names[index-1];
    return mp_obj_new_str(name,strlen(name));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(contacts_obj,0,1,contacts);

static mp_obj_t request(lua_app_action_t action,mp_obj_t value)
{
#if MICROPY_LONGINT_IMPL != MICROPY_LONGINT_IMPL_NONE
    int64_t handle=mp_obj_get_ll(value);
#else
    int64_t handle=mp_obj_get_int(value);
#endif
    int64_t result=script_host_request(permissions,input,output,&ticket,action,
                                       handle>0 && handle<=UINT32_MAX?(uint32_t)handle:0);
    return result>0 ? mp_obj_new_int_from_uint((uint32_t)result) : mp_obj_new_int((mp_int_t)result);
}

static mp_obj_t operation(mp_obj_t action,mp_obj_t handle)
{
    SCRIPT_CPU_SECTION(armed_budget,SCRIPT_CPU_BINDINGS);
    return request(mp_obj_get_int(action),handle);
}
static MP_DEFINE_CONST_FUN_OBJ_2(operation_obj,operation);
static mp_obj_t respond(mp_obj_t handle,mp_obj_t accept)
{
    return request(mp_obj_is_true(accept)?LUA_APP_ACCEPT:LUA_APP_REJECT,handle);
}
static MP_DEFINE_CONST_FUN_OBJ_2(respond_obj,respond);
static mp_obj_t mic(mp_obj_t handle,mp_obj_t on)
{
    return request(mp_obj_is_true(on)?LUA_APP_UNMUTE:LUA_APP_MUTE,handle);
}
static MP_DEFINE_CONST_FUN_OBJ_2(mic_obj,mic);
static mp_obj_t leave(mp_obj_t handle) {return request(LUA_APP_LEAVE,handle);}
static MP_DEFINE_CONST_FUN_OBJ_1(leave_obj,leave);

static mp_obj_t audio_activity(void)
{
    if (!input || !(permissions&SCRIPT_HOST_AUDIO) || !(permissions&SCRIPT_HOST_RTC) ||
        !(input->capabilities&SCRIPT_HOST_AUDIO) || !input->authorized) return mp_const_none;
    const mp_obj_t values[]={mp_obj_new_int(input->local_audio),mp_obj_new_int(input->peer_audio)};
    return mp_obj_new_tuple(2,values);
}
static MP_DEFINE_CONST_FUN_OBJ_0(activity_obj,audio_activity);

static mp_obj_t ai_state(void)
{
    if (!input || !(permissions&SCRIPT_HOST_AI) || !(input->capabilities&SCRIPT_HOST_AI) ||
        !input->authorized) return mp_const_none;
    return mp_obj_new_int(input->ai_state);
}
static MP_DEFINE_CONST_FUN_OBJ_0(ai_obj,ai_state);

static void member(mp_obj_t module,const char *key,mp_obj_t value)
{
    mp_obj_dict_store(MP_OBJ_FROM_PTR(mp_obj_module_get_globals(module)),
                      MP_OBJ_NEW_QSTR(qstr_from_str(key)),value);
}

static void bind_host(void)
{
    mp_obj_t host=mp_obj_new_module(qstr_from_str("host"));
    mp_obj_t rtc=mp_obj_new_module(qstr_from_str("host_rtc"));
    mp_obj_t audio=mp_obj_new_module(qstr_from_str("host_audio"));
    mp_obj_t ai=mp_obj_new_module(qstr_from_str("host_ai"));
    member(host,"version",mp_obj_new_int(SCRIPT_HOST_API));
    member(host,"input",MP_OBJ_FROM_PTR(&input_obj));
    member(host,"rect",MP_OBJ_FROM_PTR(&rect_obj));
    member(host,"rect_batch",MP_OBJ_FROM_PTR(&rect_batch_obj));
    member(host,"rect_template",MP_OBJ_FROM_PTR(&rect_template_obj));
    member(host,"rect_layer",MP_OBJ_FROM_PTR(&rect_layer_obj));
    member(host,"text",MP_OBJ_FROM_PTR(&text_obj));
    member(host,"sprite",MP_OBJ_FROM_PTR(&sprite_obj));
    member(host,"store",MP_OBJ_FROM_PTR(&store_obj));
    member(host,"send",MP_OBJ_FROM_PTR(&message_obj));
    member(host,"env",MP_OBJ_FROM_PTR(&env_obj));
    member(host,"event",MP_OBJ_FROM_PTR(&event_obj));
    member(host,"hit",MP_OBJ_FROM_PTR(&hit_obj));
    member(host,"request",MP_OBJ_FROM_PTR(&operation_obj));
    member(rtc,"state",MP_OBJ_FROM_PTR(&session_obj));
    member(rtc,"contacts",MP_OBJ_FROM_PTR(&contacts_obj));
    member(rtc,"respond",MP_OBJ_FROM_PTR(&respond_obj));
    member(rtc,"leave",MP_OBJ_FROM_PTR(&leave_obj));
    const char *names[]={"ACCEPT","REJECT","MUTE","UNMUTE","LEAVE",
        "INVITE","CANCEL","VIDEO_OFF","VIDEO_ON","TONE","AI_START","AI_STOP"};
    for (unsigned i=0;i<sizeof(names)/sizeof(names[0]);++i)
        member(rtc,names[i],mp_obj_new_int(LUA_APP_ACCEPT+i));
    member(audio,"set_mic",MP_OBJ_FROM_PTR(&mic_obj));
    member(audio,"activity",MP_OBJ_FROM_PTR(&activity_obj));
    member(ai,"state",MP_OBJ_FROM_PTR(&ai_obj));
    member(host,"ai",ai);
    member(host,"rtc",rtc);
    member(host,"audio",audio);
    mp_store_global(qstr_from_str("host"),host);
}

static lua_app_result_t exception(void *value)
{
#ifdef XIAOTAI_SCRIPT_TEST_DIAGNOSTIC
    mp_obj_print_exception(&mp_plat_print,MP_OBJ_FROM_PTR(value));
    fflush(stdout);
#endif
    return mp_obj_is_type(MP_OBJ_FROM_PTR(value),&mp_type_MemoryError)?LUA_APP_MEMORY:LUA_APP_ERROR;
}

static lua_app_result_t abandoned(int reason)
{
    armed=false;
    armed_budget=NULL;
    live=false;
    MP_STATE_THREAD(nlr_top)=NULL;
    input=NULL;
    output=NULL;
    return reason==2?LUA_APP_DRAW_LIMIT:reason==3?timeout_result:LUA_APP_INSTRUCTIONS;
}

void python_app_close(void)
{
    armed=false;
    armed_budget=NULL;
    if (live) mp_deinit();
    live=false;
    input=NULL;
    output=NULL;
}

void python_app_set_stack_top(void *top)
{
    mp_stack_set_top(top);
}

lua_app_result_t python_app_open(void *arena,void *stack_top,const lua_app_package_t *package,
                                 lua_app_clock_t clock,void *context,script_load_stats_t *stats)
{
    if (live || !arena || !stack_top || !package || !package->source || !package->length ||
        package->length>LUA_APP_SOURCE_MAX || package->expanded_length>LUA_APP_SOURCE_MAX ||
        !clock || !stats) return LUA_APP_INVALID;
    clock_us=clock;
    clock_context=context;
    peak=0;
    ticket=0;
    permissions=package->permissions;
    expanded=package->expanded_length;
    char *end=(char *)arena+LUA_APP_MEMORY_MAX-expanded;
    const char *volatile source=package->source;
    volatile size_t length=package->length;
    script_load_begin(stats,SCRIPT_LOAD_UNPACK,clock_us(clock_context));
    lua_app_result_t admission=script_load_check(stats,stats->started,8000);
    if (admission!=LUA_APP_OK) return admission;
    bool unpacked=!expanded || script_host_unpack(package,end,expanded);
    uint64_t now=clock_us(clock_context);
    lua_app_result_t budget=script_load_end(stats,now);
    if (!unpacked) return LUA_APP_INVALID;
    if (budget!=LUA_APP_OK) return budget;
    if (expanded) {
        source=end;
        length=expanded;
    }
    script_load_begin(stats,SCRIPT_LOAD_VM,now);
    mp_stack_set_top(stack_top);
    mp_stack_set_limit(12288);
    gc_init(arena,end);
    int stop=setjmp(abort_vm);
    if (stop) {
        (void)script_load_end(stats,clock_us(clock_context));
        sample();
        stats->peak=peak;
        return abandoned(stop);
    }
    nlr_buf_t nlr;
    volatile lua_app_result_t result=LUA_APP_OK;
    if (nlr_push(&nlr)==0) {
        mp_init();
        live=true;
        bind_host();
        now=clock_us(clock_context);
        result=script_load_end(stats,now);
        if (result==LUA_APP_OK) {
            script_load_begin(stats,SCRIPT_LOAD_COMPILE,now);
            mp_lexer_t *lex=mp_lexer_new_from_str_len(MP_QSTR__lt_stdin_gt_,source,length,0);
            qstr name=lex->source_name;
            mp_parse_tree_t tree=mp_parse(lex,MP_PARSE_FILE_INPUT);
            mp_obj_t compiled=mp_compile(&tree,name,true);
            now=clock_us(clock_context);
            result=script_load_end(stats,now);
            if (result==LUA_APP_OK) {
                script_load_begin(stats,SCRIPT_LOAD_TOP,now);
                ticks=0;
                armed_budget=stats;
                armed=true;
                mp_call_function_0(compiled);
                if (!mp_obj_is_callable(mp_load_global(qstr_from_str("step"))))
                    mp_raise_ValueError(MP_ERROR_TEXT("expected callable step"));
            }
        }
        nlr_pop();
    } else {
        result=exception(nlr.ret_val);
    }
    armed=false;
    armed_budget=NULL;
    budget=script_load_end(stats,clock_us(clock_context));
    if (result==LUA_APP_OK) result=budget;
    sample();
    stats->peak=peak;
    if (result!=LUA_APP_OK) python_app_close();
    return result;
}

lua_app_result_t python_app_step(const lua_app_input_t *in,const int32_t saved[LUA_APP_SAVE_WORDS],
                                lua_app_frame_t *out,script_load_stats_t *budget)
{
    if (!live || !in || !out || !saved) return LUA_APP_INVALID;
    *out=(lua_app_frame_t){0};
    memcpy(out->state,saved,sizeof(out->state));
    input=in;
    output=out;
    int stop=setjmp(abort_vm);
    if (stop) {
        if (budget && budget->leave_vm) budget->leave_vm();
        memset(out,0,sizeof(*out));
        return abandoned(stop);
    }
    ticks=0;
    uint64_t now=clock_us(clock_context);
    deadline=now+SCRIPT_STEP_US;
    armed_budget=budget;
    if (budget) script_load_begin(budget,SCRIPT_LOAD_TOP,now);
    if (budget && budget->enter_vm && !budget->enter_vm()) {
        budget->vm_not_entered=true;
        armed_budget=NULL;
        input=NULL;
        output=NULL;
        return LUA_APP_EXPIRED;
    }
    armed=true;
    nlr_buf_t nlr;
    if (nlr_push(&nlr)==0) {
        mp_call_function_0(mp_load_global(qstr_from_str("step")));
        nlr_pop();
        if (budget && budget->leave_vm) budget->leave_vm();
    } else {
        if (budget && budget->leave_vm) budget->leave_vm();
        lua_app_result_t result=exception(nlr.ret_val);
        memset(out,0,sizeof(*out));
        python_app_close();
        return result;
    }
    armed=false;
    sample();
    lua_app_result_t timing=execution_budget();
    armed_budget=NULL;
    input=NULL;
    output=NULL;
    if (timing!=LUA_APP_OK) {
        memset(out,0,sizeof(*out));
        python_app_close();
        return timing;
    }
    return LUA_APP_OK;
}
