#include "xiaotai_script_engine.h"
#include "lauxlib.h"
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <string.h>

static _Alignas(16) uint8_t heap[LUA_APP_MEMORY_MAX];
static void *stack_top;
static uint64_t clock_now(void *state) {return ++*(uint64_t *)state;}

static void open_source(script_engine_t *engine,unsigned language,const char *source,
                        unsigned permissions,uint64_t *clock)
{
    lua_app_package_t package={
        .source=source,.length=strlen(source),.engine=language,.permissions=permissions,
        .rtc=(permissions&SCRIPT_HOST_RTC)!=0,
    };
    assert(script_engine_open(engine,&package,clock_now,clock,heap,stack_top)==LUA_APP_OK);
}

static lua_app_package_t package_from_file(const char *path,uint8_t data[LUA_APP_PACKAGE_MAX+1])
{
    FILE *source=fopen(path,"rb");
    assert(source);
    size_t size=fread(data,1,LUA_APP_PACKAGE_MAX+1,source);
    assert(fclose(source)==0);
    lua_app_package_t package;
    assert(script_host_parse(&package,data,size));
    return package;
}

static void load_file(const char *path,script_engine_t *engine,uint8_t data[LUA_APP_PACKAGE_MAX+1],
                      uint64_t *clock,void *top)
{
    lua_app_package_t package=package_from_file(path,data);
    lua_app_result_t result=script_engine_open(engine,&package,clock_now,clock,heap,top);
    if (result!=LUA_APP_OK) fprintf(stderr,"%s: %s\n",path,lua_app_result_name(result));
    assert(result==LUA_APP_OK);
}

typedef struct {
    const script_load_stats_t *stats;
    script_load_phase_t slow;
    uint64_t elapsed;
    uint64_t inject_once;
    bool single;
} startup_clock_t;

typedef struct {
    const script_load_stats_t *stats;
    uint64_t wall, cpu;
    uint64_t extra_wall, extra_cpu;
    unsigned calls_until_pause;
    bool injected,missing_after_pause;
} preemption_clock_t;

static uint64_t preempted_wall(void *context)
{
    preemption_clock_t *clock=context;
    bool pause=clock->calls_until_pause?--clock->calls_until_pause==0
                                     : clock->stats->phase==SCRIPT_LOAD_TOP;
    if (pause && !clock->injected) {
        clock->injected=true;
        clock->wall+=clock->extra_wall;
        clock->cpu+=clock->extra_cpu;
    }
    return ++clock->wall;
}

static preemption_clock_t *sampled_clock;

static uint64_t scheduled_cpu(void *unused)
{
    (void)unused;
    if (sampled_clock->missing_after_pause && sampled_clock->injected) return SCRIPT_CPU_UNAVAILABLE;
    return ++sampled_clock->cpu;
}

static bool canceled_during_top(void)
{
    return sampled_clock->injected;
}

typedef struct {
    const script_load_stats_t *stats;
    uint64_t wall, cpu, parser_wall, parser_cpu;
    unsigned parser_probes, parser_reads, cancel_after;
    bool injected, missing;
} parser_clock_t;

static parser_clock_t *parser_clock;

static uint64_t parser_wall(void *context)
{
    parser_clock_t *clock=context;
    if (clock->stats->phase==SCRIPT_LOAD_COMPILE) {
        ++clock->parser_reads;
        if (!clock->injected) {
            clock->injected=true;
            clock->wall+=clock->parser_wall;
            clock->cpu+=clock->parser_cpu;
        }
    }
    return ++clock->wall;
}

static uint64_t parser_cpu(void *unused)
{
    (void)unused;
    if (parser_clock->stats->phase==SCRIPT_LOAD_COMPILE) ++parser_clock->parser_probes;
    if (parser_clock->missing && parser_clock->injected) return SCRIPT_CPU_UNAVAILABLE;
    return ++parser_clock->cpu;
}

static bool parser_canceled(void)
{
    return parser_clock->cancel_after && parser_clock->parser_reads>=parser_clock->cancel_after;
}

static void recorded_parser_budget(const char *path)
{
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    lua_app_package_t package=package_from_file(path,bytes);
    const struct {uint64_t wall,cpu; unsigned cancel_after; bool missing; lua_app_result_t result;} cases[]={
        {282106,69113,0,false,LUA_APP_OK},
        {400000,88000,0,false,LUA_APP_OK},
        {282106,106000,0,false,LUA_APP_CPU_TIME},
        {550001,40000,0,false,LUA_APP_EXPIRED},
        {282106,69113,3,false,LUA_APP_EXPIRED},
        {282106,69113,0,true,LUA_APP_TIME},
    };
    for (unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        script_engine_t engine={.probe_cpu=parser_cpu,.is_canceled=parser_canceled,.deadline_us=550000,
                                .compile_cpu_us=SCRIPT_PACKAGE_COMPILE_US};
        parser_clock_t clock={.stats=&engine.load,.parser_wall=cases[i].wall,.parser_cpu=cases[i].cpu,
                             .cancel_after=cases[i].cancel_after,.missing=cases[i].missing};
        parser_clock=&clock;
        assert(script_engine_open(&engine,&package,parser_wall,&clock,heap,stack_top)==cases[i].result);
        assert(clock.injected && engine.load.us[SCRIPT_LOAD_COMPILE]>=cases[i].wall);
        if (cases[i].missing) assert(engine.load.cpu_us[SCRIPT_LOAD_COMPILE]==SCRIPT_CPU_UNAVAILABLE);
        else assert(engine.load.cpu_us[SCRIPT_LOAD_COMPILE]>=cases[i].cpu);
        assert(clock.parser_probes<=22);
        if (cases[i].result==LUA_APP_OK) assert(engine.language==SCRIPT_HOST_LUA);
        else assert(!engine.language);
        script_engine_close(&engine);
    }
    package.expanded_length=LUA_APP_SOURCE_MAX+1;
    script_engine_t oversized={.compile_cpu_us=SCRIPT_PACKAGE_COMPILE_US};
    uint64_t fake=0;
    assert(script_engine_open(&oversized,&package,clock_now,&fake,heap,stack_top)==LUA_APP_INVALID);

    /* A legal-sized source can still exceed the parser's heap allowance. */
    static char dense[LUA_APP_SOURCE_MAX];
    const char prefix[]="return function() return {";
    const char entry[]="function()end,";
    memcpy(dense,prefix,sizeof(prefix)-1);
    size_t length=sizeof(prefix)-1;
    while (length+sizeof(entry)+5<sizeof(dense)) {
        memcpy(dense+length,entry,sizeof(entry)-1);
        length+=sizeof(entry)-1;
    }
    memcpy(dense+length,"} end",5);
    const lua_app_package_t over_heap={.source=dense,.length=length+5,.engine=SCRIPT_HOST_LUA};
    assert(script_engine_open(&oversized,&over_heap,clock_now,&fake,heap,stack_top)==LUA_APP_MEMORY);
    assert(oversized.load.phase==SCRIPT_LOAD_COMPILE && oversized.load.peak<=LUA_APP_MEMORY_MAX);
    puts("recorded source parser CPU/wall, cancellation, size and probe count verified");
}

static void replay_budget(script_engine_t *engine,const lua_app_package_t *package,
                          uint64_t wall,uint64_t cpu,lua_app_result_t expected,bool cancel)
{
    preemption_clock_t clock={.stats=&engine->load,.extra_wall=wall,.extra_cpu=cpu};
    sampled_clock=&clock;
    engine->probe_cpu=scheduled_cpu;
    engine->deadline_us=SCRIPT_LOAD_WAIT_US;
    engine->is_canceled=cancel?canceled_during_top:NULL;
    assert(script_engine_open(engine,package,preempted_wall,&clock,heap,stack_top)==expected);
    assert(engine->load.us[SCRIPT_LOAD_TOP]>=wall && engine->load.cpu_us[SCRIPT_LOAD_TOP]>=cpu);
    if (expected!=LUA_APP_OK) assert(!engine->language);
    script_engine_close(engine);
    engine->probe_cpu=NULL;
    engine->is_canceled=NULL;
    engine->deadline_us=0;
}

static void trial_budget(script_engine_t *engine,const lua_app_package_t *package)
{
    preemption_clock_t clock={.stats=&engine->load};
    sampled_clock=&clock;
    engine->probe_cpu=scheduled_cpu;
    engine->deadline_us=SCRIPT_LOAD_WAIT_US;
    assert(script_engine_open(engine,package,preempted_wall,&clock,heap,stack_top)==LUA_APP_OK);
    int32_t words[4]={0};
    lua_app_frame_t frame;
    const lua_app_input_t input={.x=-1,.y=-1};
    clock.extra_wall=24369;
    clock.extra_cpu=2064;
    clock.injected=false;
    clock.calls_until_pause=2;
    script_frame_timing_t prepare;
    assert(script_engine_prepare_frame(engine,&input,words,&frame,true,&prepare)==LUA_APP_OK);

    /* The live UI frame still has a separate hard wall budget. */
    clock.injected=false;
    clock.calls_until_pause=2;
    assert(script_engine_step(engine,&input,words,&frame)==LUA_APP_TIME);
    assert(!frame.count && !frame.request.ticket && !frame.send);
    script_engine_close(engine);
    engine->probe_cpu=NULL;
    engine->deadline_us=0;
}

static void live_budget(script_engine_t *engine,const lua_app_package_t *package)
{
    static const struct {
        unsigned wall,cpu;
        bool missing;
        lua_app_result_t result;
    } cases[]={
        {5054,2064,false,LUA_APP_OK},
        {5054,4000,false,LUA_APP_CPU_TIME},
        {5054,2064,true,LUA_APP_TIME},
        {8100,2064,false,LUA_APP_EXPIRED},
    };
    const lua_app_input_t idle={.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
    const int32_t words[4]={0};
    for (unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        preemption_clock_t clock={.stats=&engine->load};
        sampled_clock=&clock;
        engine->probe_cpu=scheduled_cpu;
        assert(script_engine_open(engine,package,preempted_wall,&clock,heap,stack_top)==LUA_APP_OK);
        clock.extra_wall=cases[i].wall;
        clock.extra_cpu=cases[i].cpu;
        clock.missing_after_pause=cases[i].missing;
        clock.injected=false;
        clock.calls_until_pause=3;
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        assert(script_engine_live_step(engine,&idle,words,&frame,clock.wall,&timing)==cases[i].result);
        assert(timing.wall_us>=cases[i].wall && timing.has_cpu!=cases[i].missing);
        if (timing.has_cpu) assert(timing.cpu_us>=cases[i].cpu);
        if (cases[i].result==LUA_APP_OK) {
            for (unsigned miss=0;miss<SCRIPT_FRAME_HOLD_LIMIT;++miss)
                assert(script_frame_can_hold(&idle,words,&frame,&timing,5054,miss));
            assert(!script_frame_can_hold(&idle,words,&frame,&timing,5054,SCRIPT_FRAME_HOLD_LIMIT));
            assert(!script_frame_can_hold(&idle,words,&frame,&timing,SCRIPT_FRAME_STOP_US,0));
            lua_app_input_t event=idle;
            event.x=37;
            assert(!script_frame_can_hold(&event,words,&frame,&timing,5054,0));
            event=idle;
            event.intent=LUA_APP_ACCEPT;
            event.consent=7;
            assert(!script_frame_can_hold(&event,words,&frame,&timing,5054,0));
            event=idle;
            event.generation=42;
            assert(!script_frame_can_hold(&event,words,&frame,&timing,5054,0));
            event=idle;
            event.lifecycle=SCRIPT_PAUSE;
            assert(!script_frame_can_hold(&event,words,&frame,&timing,5054,0));
            frame.request=(lua_app_request_t){.action=LUA_APP_UNMUTE,.ticket=1,.handle=42};
            assert(!script_frame_can_hold(&idle,words,&frame,&timing,5054,0));
            frame.request=(lua_app_request_t){0};
            frame.send=true;
            assert(!script_frame_can_hold(&idle,words,&frame,&timing,5054,0));
            frame.send=false;
            ++frame.state[0];
            assert(!script_frame_can_hold(&idle,words,&frame,&timing,5054,0));
            assert(script_engine_live_step(engine,&idle,words,&frame,clock.wall,&timing)==LUA_APP_OK);
            assert(timing.wall_us<SCRIPT_STEP_US && frame.state[0]==0);
        } else {
            assert(!frame.count && !frame.send && !frame.request.ticket);
        }
        script_engine_close(engine);
    }
    engine->probe_cpu=NULL;
}

static uint64_t startup_clock(void *context)
{
    startup_clock_t *clock=context;
    if (clock->stats->phase==clock->slow && clock->stats->started) {
        clock->elapsed+=clock->single?clock->inject_once:50000;
        clock->inject_once=0;
    }
    return ++clock->elapsed;
}

static void startup_stages(unsigned language)
{
    const char *text=language==SCRIPT_HOST_LUA?"return function() end":"def step():\n pass\n";
    const lua_app_package_t package={.source=text,.length=strlen(text),.engine=language};
    script_engine_t engine={0};
    replay_budget(&engine,&package,24369,2064,LUA_APP_OK,false);
    replay_budget(&engine,&package,24369,13000,LUA_APP_CPU_TIME,false);
    replay_budget(&engine,&package,301001,2064,LUA_APP_EXPIRED,false);
    replay_budget(&engine,&package,24369,2064,LUA_APP_EXPIRED,true);
    trial_budget(&engine,&package);
    live_budget(&engine,&package);
    uint64_t clock=0;
    assert(script_engine_open(&engine,&package,clock_now,&clock,heap,stack_top)==LUA_APP_OK);
    assert(engine.load.us[SCRIPT_LOAD_VM]>0 && engine.load.us[SCRIPT_LOAD_COMPILE]>0);
    assert(engine.load.us[SCRIPT_LOAD_TOP]>0);
    script_engine_close(&engine);
    for (script_load_phase_t phase=SCRIPT_LOAD_VM;phase<=SCRIPT_LOAD_TOP;++phase) {
        startup_clock_t slowed={.stats=&engine.load,.slow=phase};
        assert(script_engine_open(&engine,&package,startup_clock,&slowed,heap,stack_top)==LUA_APP_TIME);
        assert(engine.load.phase==phase && engine.load.us[phase]>=50000);
        script_engine_close(&engine);
    }
    if (language==SCRIPT_HOST_LUA) {
        const uint64_t samples[]={40859,44016,SCRIPT_PACKAGE_COMPILE_US+1};
        engine.compile_cpu_us=SCRIPT_PACKAGE_COMPILE_US;
        for (unsigned i=0;i<3;++i) {
            startup_clock_t compile={.stats=&engine.load,.slow=SCRIPT_LOAD_COMPILE,
                                     .single=true,.inject_once=samples[i]};
            const lua_app_result_t expected=i<2?LUA_APP_OK:LUA_APP_TIME;
            assert(script_engine_open(&engine,&package,startup_clock,&compile,heap,stack_top)==expected);
            assert(engine.load.us[SCRIPT_LOAD_COMPILE]>=samples[i]);
            script_engine_close(&engine);
        }
        engine.compile_cpu_us=0;
    }
    const char *large=language==SCRIPT_HOST_LUA
        ? "local x='abcdef' for i=1,30 do x=x..x end return function() end"
        : "a='ab'*420000\ndef step():\n pass\n";
    lua_app_package_t excessive=package;
    excessive.source=large;
    excessive.length=strlen(large);
    assert(script_engine_open(&engine,&excessive,clock_now,&clock,heap,stack_top)==LUA_APP_MEMORY);
    assert(engine.load.phase==SCRIPT_LOAD_TOP);
    script_engine_close(&engine);
    const char *loop=language==SCRIPT_HOST_LUA?"while true do end"
                                             :"while True: pass\ndef step(): pass\n";
    excessive.source=loop;
    excessive.length=strlen(loop);
    assert(script_engine_open(&engine,&excessive,clock_now,&clock,heap,stack_top)==LUA_APP_INSTRUCTIONS);
    assert(!engine.language);
    assert(script_engine_open(&engine,&package,clock_now,&clock,heap,stack_top)==LUA_APP_OK);
    script_engine_close(&engine);
}

typedef struct {char bytes[1024]; size_t used;} dumped_chunk_t;

static int record_chunk(lua_State *state,const void *bytes,size_t size,void *context)
{
    (void)state;
    dumped_chunk_t *chunk=context;
    if (size>sizeof(chunk->bytes)-chunk->used) return 1;
    memcpy(chunk->bytes+chunk->used,bytes,size);
    chunk->used+=size;
    return 0;
}

static void trusted_mode_is_explicit(void)
{
    const char source[]="return function() host.store(1,host.request(6,42)) end";
    lua_app_package_t package={.source=source,.length=sizeof(source)-1,
        .engine=SCRIPT_HOST_LUA,.builtin_bytecode=true};
    script_engine_t engine={0};
    uint64_t clock=0;
    assert(script_engine_open(&engine,&package,clock_now,&clock,heap,stack_top)==LUA_APP_INVALID);
    dumped_chunk_t data={0};
    lua_State *state=luaL_newstate();
    assert(state && luaL_loadbufferx(state,source,sizeof(source)-1,"fixture","t")==LUA_OK);
    assert(lua_dump(state,record_chunk,&data,1)==LUA_OK);
    lua_close(state);

    package.source=data.bytes;
    package.length=data.used;
    package.builtin_bytecode=false;
    assert(script_engine_open(&engine,&package,clock_now,&clock,heap,stack_top)==LUA_APP_INVALID);
    package.builtin_bytecode=true;
    assert(script_engine_open(&engine,&package,clock_now,&clock,heap,stack_top)==LUA_APP_OK);
    lua_app_input_t scope={.authorized=true,.intent=LUA_APP_INVITE,.consent=42,
        .capabilities=SCRIPT_HOST_RTC};
    lua_app_frame_t frame;
    assert(script_engine_step(&engine,&scope,(int32_t[4]){0},&frame)==LUA_APP_OK);
    assert(frame.state[0]==SCRIPT_HOST_DENIED && !frame.request.ticket);
    script_engine_close(&engine);
}

static void fixture(unsigned language)
{
    static const char lua[]=
        "return function() "
        "local ver,w,h,pw,ph,rot,layout,c=host.env();"
        "local ge,p,x,y,key,l,t,e=host.event();"
        "host.store(1,w+h+pw+ph+layout+rot+ver);"
        "host.store(2,ge+p+x+y+key+l+t+e);"
        "if host.hit(x,y,4,4,15,15) then host.rect(4,4,8,9,12,true) end;"
        "host.text(2,2,255,'hello'); host.sprite(20,20,2,2,1,5,'##..');"
        "host.store(3,host.request(9,18)); "
        "local r=host.rtc.contacts(1); if r=='neighbor' then host.store(4,-6) end;"
        "host.audio.set_mic(18,true); host.send(999)"
        "end";
    static const char python[]=
        "def step():\n"
        " ver,w,h,pw,ph,rot,layout,c=host.env()\n"
        " ge,p,x,y,key,l,t,e=host.event()\n"
        " host.store(1,w+h+pw+ph+layout+rot+ver)\n"
        " host.store(2,ge+p+x+y+key+l+t+e)\n"
        " if host.hit(x,y,4,4,15,15): host.rect(4,4,8,9,12,True)\n"
        " host.text(2,2,255,'hello'); host.sprite(20,20,2,2,1,5,'##..')\n"
        " host.store(3,host.request(9,18))\n"
        " if host.rtc.contacts(1)=='neighbor': host.store(4,-6)\n"
        " host.audio.set_mic(18,True); host.send(999)\n";
    script_engine_t engine={0};
    uint64_t clock=0;
    unsigned allowed=SCRIPT_HOST_RTC|SCRIPT_HOST_VIDEO|SCRIPT_HOST_EVENTS|SCRIPT_HOST_KEYS;
    open_source(&engine,language,language==SCRIPT_HOST_LUA?lua:python,allowed,&clock);
    static const char names[1][32]={"neighbor"};
    lua_app_input_t in={.x=-1,.y=-1,.width=192,.height=304,.physical_width=240,.physical_height=320,
        .rotation=1,.layout_epoch=2,.gesture=SCRIPT_TOUCH_DOWN,.pointer=1,.pointer_x=9,.pointer_y=12,
        .key=4,.lifecycle=SCRIPT_RESUME,.platform_event=3,.event_value=7,
        .online=true,.authorized=true,.capabilities=SCRIPT_HOST_RTC|SCRIPT_HOST_EVENTS|SCRIPT_HOST_KEYS,
        .session=18,.intent=LUA_APP_UNMUTE,.consent=18,.contacts=1,.names=names};
    lua_app_frame_t frame;
    const int32_t saved[4]={0};
    lua_app_result_t result=script_engine_step(&engine,&in,saved,&frame);
    if (result!=LUA_APP_OK) fprintf(stderr,"fixture %u failed: %s\n",language,lua_app_result_name(result));
    assert(result==LUA_APP_OK);
    assert(frame.count==2 && frame.text_count==1 && !strcmp(frame.texts[0].text,"hello"));
    assert(frame.state[0]==1060); // 192+304+240+320+2+1+1
    assert(frame.state[1]==38 && frame.state[2]==SCRIPT_HOST_UNSUPPORTED && frame.state[3]==-6);
    assert(frame.request.action==LUA_APP_UNMUTE && frame.request.ticket==1 && frame.send && frame.message==999);
    in.capabilities|=SCRIPT_HOST_VIDEO;
    in.intent=LUA_APP_VIDEO_ON;
    assert(script_engine_step(&engine,&in,saved,&frame)==LUA_APP_OK);
    assert(frame.state[2]==2 && frame.request.action==LUA_APP_VIDEO_ON);
    in.consent=17;
    in.online=false;
    assert(script_engine_step(&engine,&in,saved,&frame)==LUA_APP_OK);
    assert(frame.state[2]==SCRIPT_HOST_STALE && !frame.request.ticket && !frame.send);
    script_engine_close(&engine);
}

static void controls(unsigned language)
{
    static const char lua[]=
        "return function() local phase,invite,call,mic,intent,token,receipt,status=host.rtc.state();"
        "host.store(1,host.request(intent,token)); host.store(2,receipt+status); "
        "local own,peer=host.audio.activity(); host.store(3,own+peer); "
        "host.store(4,host.ai.state()); end";
    static const char python[]=
        "def step():\n"
        " phase,invite,call,mic,intent,token,receipt,status=host.rtc.state()\n"
        " host.store(1,host.request(intent,token)); host.store(2,receipt+status)\n"
        " own,peer=host.audio.activity(); host.store(3,own+peer)\n"
        " host.store(4,host.ai.state())\n";
    script_engine_t app={0};
    uint64_t clock=0;
    const unsigned rights=SCRIPT_HOST_RTC|SCRIPT_HOST_AUDIO|SCRIPT_HOST_AI;
    open_source(&app,language,language==SCRIPT_HOST_LUA?lua:python,rights,&clock);
    lua_app_input_t in={.authorized=true,.capabilities=rights,.consent=42,
        .local_audio=9,.peer_audio=12,.ai_state=2};
    const int32_t saved[4]={0};
    lua_app_frame_t frame;
    const lua_app_action_t intents[]={LUA_APP_INVITE,LUA_APP_CANCEL,LUA_APP_ACCEPT,LUA_APP_REJECT,
        LUA_APP_TONE,LUA_APP_AI_START,LUA_APP_AI_STOP};
    for (unsigned i=0;i<sizeof(intents)/sizeof(intents[0]);++i) {
        in.intent=intents[i];
        in.invite=42;
        in.receipt=i+6;
        in.receipt_status=SCRIPT_HOST_BUSY;
        assert(script_engine_step(&app,&in,saved,&frame)==LUA_APP_OK);
        assert(frame.request.ticket==i+1 && frame.request.handle==42 && frame.request.action==intents[i]);
        assert(frame.state[0]==(int32_t)i+1 && frame.state[1]==(int32_t)i+3);
        assert(frame.state[2]==21 && frame.state[3]==2);
    }
    in.intent=LUA_APP_ACCEPT;
    in.invite=41;
    assert(script_engine_step(&app,&in,saved,&frame)==LUA_APP_OK);
    assert(!frame.request.ticket && frame.state[0]==SCRIPT_HOST_STALE);
    script_engine_close(&app);
}

static void draw_batches(unsigned language)
{
    const char *lua=
        "return function() "
        "host.rect_batch(0,1,4,5,0x12,false, 302,191,5,2,0x34,true); "
        "local code=host.rect_batch(1,1,4,5,0x56,false, 0,0,305,1,0x78,false); "
        "host.store(1,code) end";
    const char *python=
        "def step():\n"
        " host.rect_batch(0,1,4,5,0x12,False, 302,191,5,2,0x34,True)\n"
        " code=host.rect_batch(1,1,4,5,0x56,False, 0,0,305,1,0x78,False)\n"
        " host.store(1,code)\n";
    uint64_t clock=0;
    script_engine_t engine={0};
    open_source(&engine,language,language==SCRIPT_HOST_LUA?lua:python,0,&clock);
    lua_app_frame_t frame;
    const lua_app_input_t input={0};
    assert(script_engine_step(&engine,&input,(int32_t[4]){0},&frame)==LUA_APP_OK);
    assert(frame.count==2 && frame.state[0]==SCRIPT_HOST_INVALID && frame.pixels==22);
    assert(frame.scene[0].x==0 && frame.scene[0].color==0x12 && !frame.scene[0].rounded);
    assert(frame.scene[1].x==302 && frame.scene[1].w==2 && frame.scene[1].h==1 && frame.scene[1].rounded);
    script_engine_close(&engine);
}

static void same_frame(const lua_app_frame_t *a,const lua_app_frame_t *b)
{
    assert(a->pixels==b->pixels && a->count==b->count && a->text_count==b->text_count);
    for (unsigned i=0;i<a->count;++i) {
        const lua_app_shape_t *x=&a->scene[i],*y=&b->scene[i];
        assert(x->x==y->x && x->y==y->y && x->w==y->w && x->h==y->h &&
               x->color==y->color && x->rounded==y->rounded);
    }
    assert(!memcmp(a->state,b->state,sizeof(a->state)));
}

static void aquarium(const char *lua,const char *python)
{
    static uint8_t sources[2][LUA_APP_PACKAGE_MAX+1];
    script_engine_t engines[2]={{0}};
    uint64_t clocks[2]={0};
    load_file(lua,&engines[0],sources[0],&clocks[0],stack_top);
    load_file(python,&engines[1],sources[1],&clocks[1],stack_top);
    int32_t saves[2][4]={{0,0,1,0},{0,0,1,0}};
    unsigned fed=0;
    for (unsigned i=0;i<1500;++i) {
        lua_app_input_t in={.ms=i*33,.x=-1,.y=-1,.authorized=true,.capabilities=SCRIPT_HOST_RTC};
        if (i%26==2) {in.x=112;in.y=90;}
        lua_app_frame_t frames[2];
        for (unsigned side=0;side<2;++side) {
            lua_app_result_t result=script_engine_step(&engines[side],&in,saves[side],&frames[side]);
            if (result!=LUA_APP_OK) fprintf(stderr,"frame %u engine %u: %s\n",
                                          i,side,lua_app_result_name(result));
            assert(result==LUA_APP_OK);
            memcpy(saves[side],frames[side].state,sizeof(saves[side]));
        }
        same_frame(&frames[0],&frames[1]);
        fed=frames[0].state[0];
    }
    assert(fed>0);
    printf("aquarium: 1500 matching full-scene frames with growth %u; Lua peak=%zu Python peak=%zu\n",
           fed,script_engine_peak(&engines[0]),script_engine_peak(&engines[1]));
    script_engine_close(&engines[1]);
    script_engine_close(&engines[0]);
    assert(script_engine_open(&engines[0],&(lua_app_package_t){0},clock_now,&clocks[0],heap,stack_top)==LUA_APP_INVALID);
    // The same package and save can be reopened after an invalid switch.
    load_file(python,&engines[0],sources[1],&clocks[1],stack_top);
    lua_app_frame_t frame;
    assert(script_engine_step(&engines[0],&(lua_app_input_t){.x=-1,.y=-1},saves[0],&frame)==LUA_APP_OK);
    assert(frame.state[0]==(int32_t)fed);
    script_engine_close(&engines[0]);
}

static void visit(const char *lua,const char *python,bool reverse)
{
    const char *paths[2]={reverse?python:lua,reverse?lua:python};
    static uint8_t sources[2][LUA_APP_PACKAGE_MAX+1];
    script_engine_t app[2]={{0}};
    uint64_t clock[2]={0};
    int32_t saved[2][4]={{0,0,1},{0,0,2}},latest[2]={0},older[2]={0};
    uint32_t local[2]={0};
    bool queued[2]={false};
    unsigned fed=0;
    for (unsigned side=0;side<2;++side) load_file(paths[side],&app[side],sources[side],&clock[side],stack_top);
    for (unsigned tick=0;tick<450;++tick) {
        if (tick==235 || tick==420) queued[0]=queued[1]=false;
        for (unsigned side=0;side<2;++side) {
            bool guest=tick>=235?side==0:side==1;
            unsigned peer=side^1U;
            lua_app_input_t in={.ms=tick*33,.x=-1,.y=-1,.guest=guest,
                .generation=tick<235?7:8,.online=tick>0 && tick<420,
                .authorized=true,.can_send=tick%6==0,.capabilities=SCRIPT_HOST_RTC};
            in.has_remote=in.online && queued[peer];
            in.remote=tick%13==0?older[peer]:latest[peer];
            if (guest && tick==80) {in.x=148;in.y=89;}
            lua_app_frame_t frame;
            lua_app_result_t result=script_engine_step(&app[side],&in,saved[side],&frame);
            if (result!=LUA_APP_OK) fprintf(stderr,"visit %u/%u/%u: %s\n",reverse,tick,side,lua_app_result_name(result));
            assert(result==LUA_APP_OK);
            memcpy(saved[side],frame.state,sizeof(saved[side]));
            if (frame.send && tick%12!=0) {
                older[side]=latest[side];
                latest[side]=frame.message;
                queued[side]=true;
            }
            uint32_t color=frame.scene[0].color;
            if (!tick) local[side]=color;
            if (tick==65 || tick==200) assert(color==local[0]);
            if (tick==390) assert(color==local[1]);
            if (tick==449) assert(color==local[side]);
            if (!guest) {
                for (unsigned i=0;i<frame.count;++i)
                    if (frame.scene[i].color==0x91edcc) ++fed;
            }
        }
    }
    assert(local[0]!=local[1] && fed>0 && fed<40);
    script_engine_close(&app[1]);
    script_engine_close(&app[0]);
    printf("mixed languages, host=%s: 450 ticks with loss, duplicates, feed, generations and exit\n",
           reverse?"python":"lua");
}

typedef struct {
    atomic_bool stop;
    atomic_uint blocks;
} audio_load_t;

typedef struct {
    const char *path;
    script_engine_t engine;
    uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    audio_load_t *audio;
    uint64_t clock;
    unsigned inject_after,injected_wall_us;
    bool paused,live;
    lua_app_frame_t first_frame;
} threaded_start_t;

static uint64_t clock_us(clockid_t type)
{
    struct timespec time;
    assert(!clock_gettime(type,&time));
    return (uint64_t)time.tv_sec*1000000U+(uint64_t)time.tv_nsec/1000U;
}

static uint64_t thread_cpu(void *unused)
{
    (void)unused;
    return clock_us(CLOCK_THREAD_CPUTIME_ID);
}

static uint64_t thread_wall(void *context)
{
    threaded_start_t *job=context;
    if (job->live) {
        if (job->inject_after && --job->inject_after==0)
            job->clock+=job->injected_wall_us?job->injected_wall_us:5054;
        return ++job->clock;
    }
    if (!job->paused && job->engine.load.phase==SCRIPT_LOAD_TOP) {
        job->paused=true;
        unsigned blocks=atomic_load(&job->audio->blocks);
        assert(!nanosleep(&(struct timespec){.tv_nsec=24000000L},NULL));
        assert(atomic_load(&job->audio->blocks)>blocks);
    }
    job->clock=clock_us(CLOCK_MONOTONIC);
    return job->clock;
}

static void prepare_on_thread(threaded_start_t *job,void *top)
{
    lua_app_package_t package=package_from_file(job->path,job->bytes);
    job->engine.probe_cpu=thread_cpu;
    job->engine.deadline_us=clock_us(CLOCK_MONOTONIC)+SCRIPT_LOAD_WAIT_US;
    assert(script_engine_open(&job->engine,&package,thread_wall,job,heap,top)==LUA_APP_OK);
    assert(job->engine.load.us[SCRIPT_LOAD_TOP]>=20000);
    assert(job->engine.load.cpu_us[SCRIPT_LOAD_TOP]<SCRIPT_LOAD_TOP_US);
    lua_app_input_t first={.x=-1,.y=-1,.lifecycle=SCRIPT_START};
    script_frame_timing_t timing;
    lua_app_result_t status=script_engine_prepare_frame(&job->engine,&first,(int32_t[4]){0},
                                                       &job->first_frame,true,&timing);
    assert(status==LUA_APP_OK);
    assert(timing.has_cpu && job->first_frame.count);
    job->live=true;
}

static void *load_on_thread(void *context)
{
    prepare_on_thread(context,__builtin_frame_address(0));
    return NULL;
}

static void *synthetic_audio(void *context)
{
    audio_load_t *load=context;
    uint32_t pcm=1;
    do {
        for (unsigned i=0;i<160;++i) pcm=pcm*1664525U+1013904223U;
        atomic_fetch_add(&load->blocks,1);
        nanosleep(&(struct timespec){.tv_nsec=1000000L},NULL);
    } while (!atomic_load(&load->stop));
    return (void *)(uintptr_t)(pcm|1U);
}

/* As soon as the step takes its baseline CPU sample, inject elapsed wall
 * time and executed CPU time independently. The real engines still run. */
static uint64_t first_wall,first_cpu;
static unsigned first_cpu_tail;
static unsigned first_probes;
static uint64_t first_wall_us(void *unused) {(void)unused;return first_probes?first_wall:0;}
static uint64_t first_cpu_us(void *unused)
{
    (void)unused;
    if (!first_probes++) return 0;
    return first_cpu_tail && first_probes>first_cpu_tail?6046:first_cpu;
}
static bool cancel_first(void) {return first_probes!=0;}

static void startup_on_clock(const char *path)
{
    static const struct {
        uint64_t wall,cpu;
        lua_app_result_t expected;
        bool cancel,consent;
    } cases[]={
        {3048,2791,LUA_APP_OK,false,false},
        {24369,2064,LUA_APP_OK,false,false},
        {6155,3249,LUA_APP_OK,false,false},
        {30083,5205,LUA_APP_OK,false,false},
        {7615,SCRIPT_FIRST_CPU_US+1,LUA_APP_CPU_TIME,false,false},
        {3048,SCRIPT_CPU_UNAVAILABLE,LUA_APP_TIME,false,false},
        {SCRIPT_LOAD_WAIT_US,2064,LUA_APP_EXPIRED,false,false},
        {3048,2791,LUA_APP_EXPIRED,true,false},
        {3048,2791,LUA_APP_STARTUP_EFFECT,false,true},
    };
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    const lua_app_package_t package=package_from_file(path,bytes);
    for (unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        script_engine_t engine={.deadline_us=SCRIPT_LOAD_WAIT_US};
        first_probes=0;
        assert(script_engine_open(&engine,&package,first_wall_us,NULL,heap,__builtin_frame_address(0))==LUA_APP_OK);
        engine.probe_cpu=first_cpu_us;
        engine.is_canceled=cases[i].cancel?cancel_first:NULL;
        lua_app_input_t initial={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START};
        if (cases[i].consent) {initial.intent=LUA_APP_UNMUTE;initial.consent=4;}
        const int32_t saved[LUA_APP_SAVE_WORDS]={0};
        lua_app_frame_t frame;
        memset(&frame,0xff,sizeof(frame));
        script_frame_timing_t timing;
        first_wall=cases[i].wall;
        first_cpu=cases[i].cpu;
        assert(script_engine_prepare_frame(&engine,&initial,saved,&frame,true,&timing)==cases[i].expected);
        assert(!frame.send && !frame.request.ticket && !frame.request.action);
        if (cases[i].expected==LUA_APP_OK) {
            assert(frame.count && timing.wall_us==first_wall && timing.has_cpu && timing.cpu_us==first_cpu);
            assert(timing.quota_us==SCRIPT_FIRST_CPU_US && timing.templates==0 && engine.load.templates==4);
            assert(script_engine_prepare_frame(&engine,&initial,saved,&frame,true,&timing)==LUA_APP_STARTUP_EFFECT);
            if (cases[i].cpu==3249) {
                first_probes=0;
                initial.lifecycle=SCRIPT_RESUME;
                initial.generation=2;
                initial.platform_event=SCRIPT_EVENT_LAYOUT;
                assert(script_engine_live_step(&engine,&initial,saved,&frame,0,&timing)==LUA_APP_CPU_TIME);
                assert(timing.quota_us==3000 && timing.cpu_us==3249 && !frame.count);
            }
        } else {
            assert(!frame.count && frame.state[0]==0);
        }
        script_engine_close(&engine);
    }
    first_probes=0;
    script_engine_t retry={.deadline_us=SCRIPT_LOAD_WAIT_US};
    assert(script_engine_open(&retry,&package,first_wall_us,NULL,heap,__builtin_frame_address(0))==LUA_APP_OK);
    retry.probe_cpu=first_cpu_us;
    const lua_app_input_t start={.x=-1,.y=-1,.lifecycle=SCRIPT_START};
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    first_wall=6155;
    first_cpu=3249;
    assert(script_engine_prepare_frame(&retry,&start,(int32_t[4]){0},&frame,false,&timing)==LUA_APP_CPU_TIME);
    assert(timing.quota_us==3000);
    script_engine_close(&retry);
    puts("cold accepts 6155/3249 us once; genuine excess, repeat, layout change, retry and cancellation remain bounded");
}

static void cold_swap_concurrent(const char *lua,const char *python)
{
    pthread_t audio,loader;
    audio_load_t pressure={0};
    assert(!pthread_create(&audio,NULL,synthetic_audio,&pressure));
    while (!atomic_load(&pressure.blocks))
        nanosleep(&(struct timespec){.tv_nsec=1000000L},NULL);
    uint64_t max_cpu[3]={0};
    unsigned held=0,committed=0;
    for (unsigned i=0;i<8;++i) {
        threaded_start_t job={.path=i%2?python:lua,.audio=&pressure};
        assert(!pthread_create(&loader,NULL,load_on_thread,&job));
        assert(!pthread_join(loader,NULL));
        script_engine_set_stack_top(&job.engine,stack_top);
        int32_t saved[4];
        memcpy(saved,job.first_frame.state,sizeof(saved));
        ++committed;
        lua_app_frame_t frame;
        unsigned streak=0;
        for (unsigned tick=1;tick<120;++tick) {
            lua_app_input_t input={.ms=tick*33,.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
            if (tick==4 || tick==5) job.inject_after=3;
            script_frame_timing_t timing;
            assert(script_engine_live_step(&job.engine,&input,saved,&frame,job.clock,&timing)==LUA_APP_OK);
            assert(timing.has_cpu);
            if (timing.cpu_us>max_cpu[job.engine.language]) max_cpu[job.engine.language]=timing.cpu_us;
            if (timing.wall_us>SCRIPT_STEP_US) {
                assert(committed && script_frame_can_hold(&input,saved,&frame,&timing,timing.wall_us,streak));
                ++streak;
                ++held;
                continue;
            }
            assert(frame.count);
            memcpy(saved,frame.state,sizeof(saved));
            streak=0;
            ++committed;
        }
        assert(job.engine.load.us[SCRIPT_LOAD_UNPACK] && job.engine.load.us[SCRIPT_LOAD_COMPILE]);
        script_engine_close(&job.engine);
    }
    atomic_store(&pressure.stop,true);
    void *checksum;
    assert(!pthread_join(audio,&checksum) && checksum);
    printf("cold Lua/Python swaps and cross-thread startup handoff with %u synthetic audio blocks\n",
           atomic_load(&pressure.blocks));
    assert(held==16 && committed==944);
    printf("real source frames with 5.054 ms injected holds: %u committed, %u held, "
           "host CPU max Lua=%llu us Python=%llu us\n",committed,held,
           (unsigned long long)max_cpu[SCRIPT_HOST_LUA],(unsigned long long)max_cpu[SCRIPT_HOST_PYTHON]);
}

static void visual_deferral_with_transaction(const char *path)
{
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    const lua_app_package_t package=package_from_file(path,bytes);
    unsigned saves=0,short_probes=0;
    for (unsigned variant=0;variant<3;++variant) {
        script_engine_t engine={0};
        first_probes=first_cpu_tail=0;
        first_wall=62919;
        first_cpu=4000;
        assert(script_engine_open(&engine,&package,first_wall_us,NULL,heap,stack_top)==LUA_APP_OK);
        engine.probe_cpu=first_cpu_us;
        lua_app_input_t input={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
        int32_t committed[4]={0,41,0,0};
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        for (unsigned i=0;i<8;++i) {
            first_probes=0;
            input.ms=33*i;
            assert(script_engine_worker_step(&engine,&input,committed,&frame,SCRIPT_PUBLISH_US,false,
                                             &timing)==LUA_APP_OK && frame.count);
        }
        for (unsigned i=0;i<frame.count;++i) {
            if (frame.scene[i].color!=0xfbc178) continue;
            input.x=frame.scene[i].x+16;
            input.y=frame.scene[i].y+8;
            break;
        }
        assert(input.x>=0 && input.y>=0);
        input.ms=1000;
        input.intent=LUA_APP_ACCEPT;
        input.invite=input.consent=44;
        input.authorized=true;
        input.capabilities=SCRIPT_HOST_RTC;
        input.allow_visual_defer=variant!=1;
        first_probes=0;
        first_cpu_tail=variant==0?0:short_probes;
        const lua_app_result_t result=script_engine_worker_step(&engine,&input,committed,&frame,
                                                              SCRIPT_PUBLISH_US,false,&timing);
        if (!variant) {
            short_probes=first_probes;
            assert(result==LUA_APP_OK && frame.visual_deferred && !frame.count && engine.lua.vm);
            assert(!timing.sections.calls[SCRIPT_CPU_DRAW]);
            assert(frame.state[0]==1 && frame.state[1]==42);
            assert(frame.request.action==LUA_APP_ACCEPT && frame.request.handle==44 && frame.request.ticket);
            assert(!script_frame_is_quiet(&input,committed,&frame));
            ++saves;
        } else if (variant==1) {
            assert(result==LUA_APP_CPU_TIME && !engine.lua.vm);
            assert(!frame.count && !frame.request.ticket && !frame.state[0] && !frame.visual_deferred);
            assert(saves==1 && committed[0]==0 && committed[1]==41);
        } else {
            assert(result==LUA_APP_OK && frame.visual_deferred && !frame.count && frame.state[0]==1);
            memcpy(committed,frame.state,sizeof(committed));
            input=(lua_app_input_t){.x=-1,.y=-1,.ms=1033,.lifecycle=SCRIPT_RESUME};
            first_probes=first_cpu_tail=0;
            assert(script_engine_worker_step(&engine,&input,committed,&frame,SCRIPT_PUBLISH_US,false,
                                             &timing)==LUA_APP_OK && frame.count);
            assert(!frame.visual_deferred && frame.state[0]==1 && frame.state[1]==42 && !frame.request.ticket);
            input=(lua_app_input_t){.x=-1,.y=-1,.ms=1066,.lifecycle=SCRIPT_RESUME,.allow_visual_defer=true};
            first_probes=0;
            first_cpu=6088;
            assert(script_engine_worker_step(&engine,&input,committed,&frame,SCRIPT_PUBLISH_US,false,
                                             &timing)==LUA_APP_CPU_TIME && !engine.lua.vm);
            assert(!frame.visual_deferred && committed[0]==1 && committed[1]==42);
        }
        script_engine_close(&engine);
    }
    first_probes=first_cpu_tail=0;
    puts("formal Lua: a pre-draw hold preserves feed/save/RTC; real CPU failures erase partial VM outputs");
}

/* The board logged six hooks, one wait-only and six completed probes.
 * This fixture models a late ramp consistent with those counts, not a
 * reconstruction of the unknown actual per-hook times. */
static unsigned late_reads, late_reject_at;
static uint64_t late_wall(void *unused) {(void)unused;return late_reads?40882:0;}
static uint64_t late_cpu(void *unused)
{
    (void)unused;
    static const uint64_t ramp[]={0,700,2050,2450,3350,4550,5650,5950,5980};
    const unsigned index=late_reads++;
    if (late_reject_at && late_reads>=late_reject_at) return 6331;
    return ramp[index<9?index:8];
}

static void late_board_overrun(const char *path)
{
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    const lua_app_package_t package=package_from_file(path,bytes);
    unsigned return_read=0;
    for (unsigned variant=0;variant<3;++variant) {
        script_engine_t engine={0};
        late_reads=late_reject_at=0;
        assert(script_engine_open(&engine,&package,late_wall,NULL,heap,stack_top)==LUA_APP_OK);
        lua_app_input_t in={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
        int32_t saved[4]={0,41,0,0};
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        const int stamps[]={3153,3266,3394,3529,3652,3775,3898,4016};
        for (unsigned i=0;i<sizeof(stamps)/sizeof(*stamps);++i) {
            in.ms=stamps[i];
            assert(script_engine_worker_step(&engine,&in,saved,&frame,SCRIPT_PUBLISH_US,false,&timing)==LUA_APP_OK);
            memcpy(saved,frame.state,sizeof(saved));
        }
        assert(saved[1]>41 && frame.count);
        engine.probe_cpu=late_cpu;
        late_reject_at=variant==1?return_read:variant==2?2:0;
        in.ms=4129; in.allow_visual_defer=in.observe_budget=true;
        const lua_app_result_t result=script_engine_worker_step(&engine,&in,saved,&frame,SCRIPT_PUBLISH_US,false,&timing);
        printf("late frame: result=%u hooks=%u wait=%u reads=%u cached=%u boundary=%u reject=%u at=%u\n",
               result,timing.hook_checks,timing.wait_only_hooks,late_reads,timing.observation.defer_cached_us,
               timing.observation.defer_measured_us,timing.observation.reject_us,timing.observation.reject_at);
        if (variant<2) {
            assert(timing.observation.defer_seen && timing.observation.defer_cached_us<3500);
            assert(timing.observation.defer_measured_us>=timing.observation.defer_cached_us &&
                   timing.hook_checks==6 && timing.wait_only_hooks==1);
            assert(late_reads==2+timing.hook_checks-timing.wait_only_hooks+1);
        }
        if (!variant) {
            assert(result==LUA_APP_OK && frame.count && !frame.visual_deferred);
            return_read=late_reads;
        } else {
            assert(result==LUA_APP_CPU_TIME && !engine.lua.vm);
            assert(timing.observation.reject_at==(variant==1?SCRIPT_REJECT_RETURN:SCRIPT_REJECT_HOOK) &&
                   timing.observation.reject_us==6331);
            assert(!frame.count && !frame.request.ticket && !frame.send);
        }
        script_engine_close(&engine);
    }
}

static void worker_faults(const char *path)
{
    static const struct {
        uint64_t wall,cpu;
        lua_app_result_t expected;
        bool cancel;
    } cases[]={
        {6218,1200,LUA_APP_OK,false},
        {6218,3011,LUA_APP_OK,false},
        {37000,4100,LUA_APP_OK,false},
        {56718,3776,LUA_APP_OK,false},
        /* build.265 steady input 27, excluding 0.283 ms queue time. */
        {117481,4525,LUA_APP_OK,false},
        {6218,6001,LUA_APP_CPU_TIME,false},
        {6218,SCRIPT_CPU_UNAVAILABLE,LUA_APP_TIME,false},
        {50001,2000,LUA_APP_OK,false},
        {SCRIPT_PUBLISH_US-1,2000,LUA_APP_OK,false},
        {SCRIPT_PUBLISH_US,2000,LUA_APP_EXPIRED,false},
        {6218,3011,LUA_APP_EXPIRED,true},
    };
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    const lua_app_package_t package=package_from_file(path,bytes);
    for (unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        script_engine_t engine={0};
        first_probes=0;
        assert(script_engine_open(&engine,&package,first_wall_us,NULL,heap,stack_top)==LUA_APP_OK);
        engine.probe_cpu=first_cpu_us;
        if (cases[i].cancel) engine.is_canceled=cancel_first;
        first_wall=cases[i].wall;
        first_cpu=cases[i].cpu;
        lua_app_input_t click={.x=110,.y=87,.lifecycle=SCRIPT_RESUME};
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        assert(script_engine_worker_step(&engine,&click,(int32_t[4]){0},&frame,SCRIPT_PUBLISH_US,false,
                                         &timing)==cases[i].expected);
        assert(timing.wall_us==cases[i].wall && timing.quota_us==SCRIPT_WORK_CPU_US);
        assert(timing.has_cpu==(cases[i].cpu!=SCRIPT_CPU_UNAVAILABLE));
        if (cases[i].expected==LUA_APP_OK) {
            assert(frame.count);
            if (package.engine==SCRIPT_HOST_LUA) {
                if (cases[i].cpu<2000) assert(timing.wait_only_hooks);
                else assert(!timing.wait_only_hooks);
                assert(timing.wait_only_hooks<=timing.hook_checks/2);
                assert(timing.sections.calls[SCRIPT_CPU_DRAW] && !timing.sections.samples[SCRIPT_CPU_DRAW]);
            }
        }
        else assert(!frame.count && !frame.request.ticket && !frame.send && !frame.state[0]);
        if (cases[i].wall==SCRIPT_PUBLISH_US)
            assert(timing.expiry==SCRIPT_EXPIRY_HOOK &&
                   (package.engine!=SCRIPT_HOST_LUA || timing.hook_checks));

        script_engine_close(&engine);
    }
    printf("worker rejects true CPU, missing samples with slow wall, deadline and cancel; 56718/3776 us accepted\n");
}

typedef struct {
    unsigned reads, expire_at;
} deadline_clock_t;

static uint64_t step_deadline_clock(void *context)
{
    deadline_clock_t *clock=context;
    if (clock->expire_at && ++clock->reads>=clock->expire_at) return SCRIPT_PUBLISH_US;
    return 0;
}

static void expiry_stages(void)
{
    static const char text[]="return function() end";
    const lua_app_package_t package={.source=text,.length=sizeof(text)-1,.engine=SCRIPT_HOST_LUA};
    const script_frame_expiry_t stages[]={SCRIPT_EXPIRY_BEFORE_CALL,SCRIPT_EXPIRY_VM_RETURN,SCRIPT_EXPIRY_AFTER_CALL};
    const unsigned reads[]={1,3,4};
    for (unsigned i=0;i<sizeof(stages)/sizeof(*stages);++i) {
        deadline_clock_t clock={0};
        script_engine_t engine={0};
        assert(script_engine_open(&engine,&package,step_deadline_clock,&clock,NULL,NULL)==LUA_APP_OK);
        clock.expire_at=reads[i];
        const lua_app_input_t input={.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
        const int32_t saved[4]={0};
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        assert(script_engine_worker_step(&engine,&input,saved,&frame,SCRIPT_PUBLISH_US,false,&timing)==LUA_APP_EXPIRED);
        assert(timing.expiry==stages[i] && !timing.hook_checks && !frame.count && !frame.send);
        assert((engine.lua.vm!=NULL)==(i!=1));
        script_engine_close(&engine);
    }
}

static void retry_age_checkpoint(const char *path)
{
    static uint8_t bytes[LUA_APP_PACKAGE_MAX+1];
    script_engine_t engine={0};
    uint64_t clock=0;
    load_file(path,&engine,bytes,&clock,stack_top);
    const int32_t committed[4]={0,1,0,0};
    lua_app_input_t in={.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    for (unsigned i=1;i<=15;++i) {
        in.ms=i*67;
        assert(script_engine_worker_step(&engine,&in,committed,&frame,clock+SCRIPT_PUBLISH_US,
                                         false,&timing)==LUA_APP_OK);
    }
    assert(frame.state[1]==2 && frame.recomputable_save==(1U<<1));
    assert(script_frame_is_quiet(&in,committed,&frame));
    const script_frame_scope_t scope={9,4,3,2};
    assert(script_frame_decision(&scope,&scope,SCRIPT_PUBLISH_US,SCRIPT_PUBLISH_US,
                                 true,script_frame_is_quiet(&in,committed,&frame),false)==SCRIPT_KEEP);
    in.ms+=67;
    assert(script_engine_worker_step(&engine,&in,committed,&frame,clock+SCRIPT_PUBLISH_US,
                                     false,&timing)==LUA_APP_OK);
    assert(frame.state[1]==2 && frame.recomputable_save==(1U<<1) && committed[1]==1);
    assert(script_frame_decision(&scope,&scope,113321,SCRIPT_PUBLISH_US,
                                 true,script_frame_is_quiet(&in,committed,&frame),false)==SCRIPT_COMMIT);
    in.x=90;
    assert(!script_frame_is_quiet(&in,committed,&frame));
    in.x=-1;
    frame.state[0]=1;
    assert(!script_frame_is_quiet(&in,committed,&frame));
    frame.state[0]=0;
    frame.send=true;
    assert(!script_frame_is_quiet(&in,committed,&frame));
    script_engine_close(&engine);
    puts("late age checkpoint reappears on the next frame; touch, send and ordinary storage stay transactional");
}

typedef struct {
    threaded_start_t start;
    uint64_t max_cpu,max_wall,groups[SCRIPT_CPU_GROUPS];
    unsigned over_target,commits,holds;
    int32_t saved[4];
} steady_run_t;

static void *run_worker_pressure(void *context)
{
    steady_run_t *run=context;
    /* The MicroPython collector's upper bound must belong to the live
     * worker frame, including after the startup helper has returned. */
    prepare_on_thread(&run->start,__builtin_frame_address(0));
    run->start.injected_wall_us=56718;
    const uint32_t generation=6;
    memcpy(run->saved,run->start.first_frame.state,sizeof(run->saved));
    for (unsigned tick=1;tick<=4000;++tick) {
        const bool lost=tick%257==0;
        lua_app_input_t input={.ms=tick*33,.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
        if (tick%127==1) {input.x=112;input.y=90;}
        if (tick%256==0) run->start.inject_after=4;
        if (tick%100==0) nanosleep(&(struct timespec){.tv_nsec=1000000L},NULL);
        script_frame_scope_t scope={tick,1,3,generation};
        lua_app_frame_t frame;
        script_frame_timing_t timing;
        uint64_t expires=run->start.clock+SCRIPT_PUBLISH_US;
        const lua_app_result_t result=script_engine_worker_step(
            &run->start.engine,&input,run->saved,&frame,expires,tick%16==1,&timing);
        if (result!=LUA_APP_OK)
            fprintf(stderr,"worker engine=%u tick=%u result=%s wall=%llu CPU=%llu valid=%u\n",
                    run->start.engine.language,tick,lua_app_result_name(result),
                    (unsigned long long)timing.wall_us,(unsigned long long)timing.cpu_us,timing.has_cpu);
        assert(result==LUA_APP_OK);
        assert(timing.has_cpu && frame.count && !frame.request.ticket && !frame.send);
        if (timing.cpu_us>run->max_cpu) run->max_cpu=timing.cpu_us;
        if (timing.wall_us>run->max_wall) run->max_wall=timing.wall_us;
        if (timing.cpu_us>SCRIPT_STEP_US) ++run->over_target;
        for (unsigned i=0;i<SCRIPT_CPU_GROUPS;++i) run->groups[i]+=timing.sections.us[i];
        const bool quiet=script_frame_is_quiet(&input,run->saved,&frame);
        if (lost && quiet) {
            assert(script_frame_decision(&scope,&scope,expires,expires,true,quiet,false)==SCRIPT_KEEP);
            ++run->holds;
        } else {
            assert(script_frame_decision(&scope,&scope,run->start.clock,expires,true,quiet,false)==SCRIPT_COMMIT);
            memcpy(run->saved,frame.state,sizeof(run->saved));
            ++run->commits;
        }
    }
    script_engine_close(&run->start.engine);
    return NULL;
}

static void long_worker_pressure(const char *lua,const char *python)
{
    audio_load_t pressure={0};
    pthread_t audio,worker;
    assert(!pthread_create(&audio,NULL,synthetic_audio,&pressure));
    static steady_run_t runs[2];
    runs[0].start.path=lua;
    runs[1].start.path=python;
    runs[0].start.audio=runs[1].start.audio=&pressure;
    for (unsigned i=0;i<2;++i) {
        assert(!pthread_create(&worker,NULL,run_worker_pressure,&runs[i]));
        assert(!pthread_join(worker,NULL));
        const steady_run_t *run=&runs[i];
        assert(run->groups[SCRIPT_CPU_BINDINGS]>0 && run->commits==4000-run->holds && run->holds>0);
        printf("background %s: commits=%u held=%u cpu-max=%llu us wall-max=%llu us above-target=%u "
               "sampled binding/gc/template=%llu/%llu/%llu us\n",
               i?"Python":"Lua",run->commits,run->holds,(unsigned long long)run->max_cpu,
               (unsigned long long)run->max_wall,run->over_target,
               (unsigned long long)run->groups[SCRIPT_CPU_BINDINGS],(unsigned long long)run->groups[SCRIPT_CPU_GC],
               (unsigned long long)run->groups[SCRIPT_CPU_TEMPLATES]);
    }
    assert(!memcmp(runs[0].saved,runs[1].saved,sizeof(runs[0].saved)));
    atomic_store(&pressure.stop,true);
    void *checksum;
    assert(!pthread_join(audio,&checksum) && checksum);
    printf("steady audio pressure: %u synthetic PCM blocks and matching committed saves\n",atomic_load(&pressure.blocks));
}

static void compare_rom(const char *source,const char *bytecode)
{
    script_engine_t apps[2]={{0}};
    uint64_t clocks[2]={0};
    static uint8_t package_bytes[LUA_APP_PACKAGE_MAX+1],dump[LUA_APP_SOURCE_MAX+1];
    load_file(source,&apps[0],package_bytes,&clocks[0],stack_top);
    FILE *file=fopen(bytecode,"rb");
    assert(file);
    size_t bytes=fread(dump,1,sizeof(dump),file);
    assert(!fclose(file) && bytes>31 && bytes<=LUA_APP_SOURCE_MAX);
    assert(!memcmp(dump,"\x1b" "Lua",4) && dump[12]==4 && dump[13]==8 && dump[14]==8);
    lua_app_package_t package={.source=(const char *)dump,.length=bytes,
        .engine=SCRIPT_HOST_LUA,.builtin_bytecode=true,.rtc=true,.permissions=SCRIPT_HOST_RTC};
    replay_budget(&apps[1],&package,24369,2064,LUA_APP_OK,false);
    replay_budget(&apps[1],&package,24369,13000,LUA_APP_CPU_TIME,false);
    assert(script_engine_open(&apps[1],&package,clock_now,&clocks[1],heap,stack_top)==LUA_APP_OK);
    int32_t words[2][4]={{0,0,1},{0,0,1}};
    for (unsigned i=0;i<300;++i) {
        lua_app_input_t input={.ms=i*33,.x=-1,.y=-1};
        if (i%30==0) {input.x=120;input.y=88;}
        lua_app_frame_t frames[2];
        for (unsigned side=0;side<2;++side) {
            assert(script_engine_step(&apps[side],&input,words[side],&frames[side])==LUA_APP_OK);
            memcpy(words[side],frames[side].state,sizeof(words[side]));
        }
        same_frame(&frames[0],&frames[1]);
        assert(!memcmp(words[0],words[1],sizeof(words[0])));
    }
    script_engine_close(&apps[0]);
    script_engine_close(&apps[1]);
    dump[13]=4;
    assert(script_engine_open(&apps[1],&package,clock_now,&clocks[1],heap,stack_top)==LUA_APP_INVALID);
    printf("ROM and Lua source match for 300 frames; wrong target ABI rejected\n");
}

static void failures(unsigned language)
{
    const char *lua[]={"return function() while true do end end",
                       "return function() local a='abcdef' for i=1,30 do a=a..a end end"};
    const char *python[]={"def step():\n try:\n  while True: pass\n except: pass\n",
                          "def step():\n a='abcdef'*140000\n"};
    for (unsigned i=0;i<2;++i) {
        script_engine_t engine={0};
        uint64_t clock=0;
        open_source(&engine,language,language==SCRIPT_HOST_LUA?lua[i]:python[i],0,&clock);
        lua_app_frame_t frame;
        lua_app_result_t result=script_engine_step(&engine,&(lua_app_input_t){0},(int32_t[4]){0},&frame);
        if (result!=(i?LUA_APP_MEMORY:LUA_APP_INSTRUCTIONS))
            fprintf(stderr,"engine=%u failure=%u result=%s\n",language,i,lua_app_result_name(result));
        assert(result==(i?LUA_APP_MEMORY:LUA_APP_INSTRUCTIONS));
        assert(!frame.count && !frame.request.ticket);
        script_engine_close(&engine);
        clock=0;
        open_source(&engine,language,language==SCRIPT_HOST_LUA?lua[i]:python[i],0,&clock);
        script_frame_timing_t worker_timing;
        assert(script_engine_worker_step(&engine,&(lua_app_input_t){.x=-1,.y=-1},
            (int32_t[4]){0},&frame,clock+SCRIPT_PUBLISH_US,false,&worker_timing)==result);
        assert(!frame.count && !frame.state[0] && !frame.request.ticket);
        script_engine_close(&engine);
        clock=0;
        open_source(&engine,language,language==SCRIPT_HOST_LUA?lua[i]:python[i],0,&clock);
        engine.deadline_us=SCRIPT_LOAD_WAIT_US;
        script_frame_timing_t timing;
        const lua_app_input_t first={.x=-1,.y=-1,.lifecycle=SCRIPT_START};
        assert(script_engine_prepare_frame(&engine,&first,(int32_t[4]){0},&frame,true,&timing)==result);
        assert(!frame.count && !frame.request.ticket);
        script_engine_close(&engine);
    }
}

int main(int argc,char **argv)
{
    assert(argc==4);
    setvbuf(stdout,NULL,_IONBF,0);
    stack_top=__builtin_frame_address(0);
    recorded_parser_budget(argv[1]);
    trusted_mode_is_explicit();
    for (unsigned i=SCRIPT_HOST_LUA;i<=SCRIPT_HOST_PYTHON;++i) {
        startup_stages(i);
        fixture(i);
        controls(i);
        draw_batches(i);
        failures(i);
    }
    const script_frame_scope_t scope={.sequence=29,.entry=3,.package=4,.session=8};
    assert(script_frame_decision(&scope,&scope,113321,SCRIPT_PUBLISH_US,true,false,false)==SCRIPT_COMMIT);
    assert(script_frame_decision(&scope,&scope,SCRIPT_PUBLISH_US,SCRIPT_PUBLISH_US,true,true,false)==SCRIPT_KEEP);
    assert(script_frame_decision(&scope,&scope,SCRIPT_PUBLISH_US,SCRIPT_PUBLISH_US,true,false,false)==SCRIPT_STOP);
    const uint64_t reserve=SCRIPT_PUBLISH_US-SCRIPT_UI_COMMIT_RESERVE_US;
    assert(script_frame_decision(&scope,&scope,reserve-1,SCRIPT_PUBLISH_US,true,false,false)==SCRIPT_COMMIT);
    assert(script_frame_decision(&scope,&scope,reserve,SCRIPT_PUBLISH_US,true,false,false)==SCRIPT_STOP);
    script_frame_scope_t changed=scope;
    ++changed.session;
    assert(script_frame_decision(&scope,&changed,130,150,true,true,false)==SCRIPT_STOP);

    aquarium(argv[1],argv[2]);
    visit(argv[1],argv[2],false);
    visit(argv[1],argv[2],true);
    startup_on_clock(argv[1]);
    startup_on_clock(argv[2]);
    cold_swap_concurrent(argv[1],argv[2]);
    expiry_stages();
    visual_deferral_with_transaction(argv[1]);
    late_board_overrun(argv[1]);
    worker_faults(argv[1]);
    worker_faults(argv[2]);
    retry_age_checkpoint(argv[1]);
    retry_age_checkpoint(argv[2]);
    long_worker_pressure(argv[1],argv[2]);
    compare_rom(argv[1],argv[3]);
    puts("shared env, input, hit, text, sprite, contacts, permissions, consent, video fixture and rollback passed");
}
