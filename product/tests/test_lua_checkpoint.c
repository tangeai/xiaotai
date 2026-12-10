#include "xiaotai_script_engine.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t now, stall_at, cpu_value;
static script_engine_t *running;
static unsigned stall_hook;
static bool vm_entered;
static uint64_t clock_us(void *unused)
{
    (void)unused;
    if (vm_entered && running->lua.checks==stall_hook && now<stall_at)
        now=stall_at;
    return ++now;
}

static uint64_t cpu_us(void *unused)
{
    (void)unused;
    return vm_entered && running->lua.checks?cpu_value:0;
}

static bool entered(void)
{
    vm_entered=true;
    return true;
}

static const char program[] =
    "if not host.checkpoint_role then return function() host.rect(0,0,1,1,0) end end "
    "if host.checkpoint_role == 1 then "
    "  return function(words) "
    "    local _,x=host.input() "
    "    if x>=0 then words[1]=words[1]+1 host.store(1,words[1]) end "
    "    local _,_,_,_,action,consent=host.rtc.state() "
    "    if action and action>0 then host.request(action,consent) host.send(31) end "
    "    local i=0 while i<100 do i=i+1 end "
    "    return words "
    "  end,1 "
    "end "
    "return function(words) "
    "  words[1]=words[1]+1 "
    "  host.rect(words[1],0,1,1,0xffffff) "
    "  local i=0 while i<100 do i=i+1 end "
    "end,1";

static lua_app_result_t open_role(script_engine_t *engine,const char *source,lua_app_checkpoint_role_t role)
{
    const lua_app_package_t package={.source=source,.length=strlen(source),.engine=SCRIPT_HOST_LUA,.rtc=true};
    engine->checkpoint_role=role;
    return script_engine_open(engine,&package,clock_us,NULL,NULL,NULL);
}

static void verify_stall(script_engine_t *engine,const lua_app_input_t *input,int32_t saved[4],
    const lua_app_checkpoint_t *committed,lua_app_checkpoint_t *proposal,
    unsigned hook,uint64_t work_started,uint64_t hook_age,uint64_t on_cpu)
{
    now=work_started;
    stall_hook=hook;
    stall_at=hook_age-1;
    cpu_value=on_cpu;
    engine->probe_cpu=cpu_us;
    engine->enter_vm=entered;
    running=engine;
    script_frame_timing_t timing;
    lua_app_frame_t frame;
    assert(script_engine_checkpoint_step(engine,input,saved,committed,proposal,&frame,
                                        SCRIPT_PUBLISH_US,&timing)==LUA_APP_EXPIRED);
    running=NULL;
    vm_entered=false;
    assert(timing.expiry==SCRIPT_EXPIRY_HOOK && timing.hook_checks==hook &&
        timing.hook_expired_us==hook_age && timing.quota_us==6000 &&
        timing.has_cpu && timing.cpu_us==on_cpu);
    assert(!engine->lua.vm && !frame.count && !frame.request.ticket && !frame.send && !frame.state[0]);
    if (proposal) assert(!proposal->version);
    printf("checkpoint isolated hook=%u age=%llu cpu=%llu discarded=yes\n",hook,
           (unsigned long long)timing.hook_expired_us,(unsigned long long)timing.cpu_us);
    script_engine_close(engine);
    engine->probe_cpu=NULL;
    engine->enter_vm=NULL;
}

static void malformed(void)
{
    static const char *const programs[]={
        "return function(words) words.extra=1 return words end,1",
        "return function(words) words[1]=2147483648 return words end,1",
        "return function(words) words[63]=nil return words end,1",
        "return function() return {1} end,1",
        "return function(words) words[1]=1.25 return words end,1",
    };
    const int32_t saved[4]={0,2,0,0};
    lua_app_checkpoint_t committed={.version=LUA_APP_CHECKPOINT_VERSION},proposal;
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    lua_app_input_t input={.x=-1,.y=-1};
    for (unsigned i=0;i<sizeof(programs)/sizeof(programs[0]);++i) {
        script_engine_t engine={0};
        assert(open_role(&engine,programs[i],LUA_APP_CHECKPOINT_BUSINESS)==LUA_APP_OK);
        assert(script_engine_checkpoint_step(&engine,&input,saved,&committed,&proposal,&frame,
                                            now+SCRIPT_PUBLISH_US,&timing)==LUA_APP_INVALID);
        assert(!proposal.version && !frame.count && !engine.lua.vm);
        script_engine_close(&engine);
    }
    script_engine_t render={0};
    assert(open_role(&render,
        "return function(words) host.store(1,99) end,1",LUA_APP_CHECKPOINT_RENDER)==LUA_APP_OK);
    assert(script_engine_checkpoint_step(&render,&input,saved,&committed,NULL,&frame,
                                        now+SCRIPT_PUBLISH_US,&timing)==LUA_APP_ERROR);
    assert(!frame.state[0] && !render.lua.vm);
    script_engine_close(&render);
}

static void continuous(void)
{
    script_engine_t business={0},render={0};
    assert(open_role(&business,program,LUA_APP_CHECKPOINT_BUSINESS)==LUA_APP_OK);
    assert(open_role(&render,program,LUA_APP_CHECKPOINT_RENDER)==LUA_APP_OK);
    script_checkpoint_pending_t slot={0};
    int32_t saves[4]={3,2434,2,0};
    lua_app_checkpoint_t committed={.version=LUA_APP_CHECKPOINT_VERSION,.words={3}},proposal;
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    lua_app_input_t input={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
    const clock_t begin=clock();
    for (uint32_t seq=1;seq<=14000;++seq) {
        const script_frame_scope_t scope={seq,7,5,0};
        now+=48000;
        input.ms+=48;
        input.x=seq%200==0?150:-1;
        const uint64_t deadline=now+SCRIPT_PUBLISH_US;
        assert(script_checkpoint_offer(&slot,scope,&input,deadline));
        assert(script_engine_checkpoint_step(&business,&slot.input,saves,&committed,&proposal,&frame,
                                            deadline,&timing)==LUA_APP_OK);
        assert(script_checkpoint_commit(&slot,scope,scope,now,&proposal,&committed,&frame));
        memcpy(saves,frame.state,sizeof(saves));
        assert(script_checkpoint_retire(&slot,now));
        assert(saves[0]==(int32_t)(3+seq/200) && saves[1]==2434 && saves[2]==2);
        assert(script_engine_checkpoint_step(&render,&input,saves,&committed,NULL,&frame,
                                            deadline,&timing)==LUA_APP_OK);
        assert(frame.count==1 && frame.scene[0].x==saves[0]+1);
    }
    printf("checkpoint continuous 14000 frames, 672 s simulated, host process CPU %.3f s, peaks=%zu/%zu\n",
           (double)(clock()-begin)/CLOCKS_PER_SEC,script_engine_peak(&business),script_engine_peak(&render));
    script_engine_close(&business);
    script_engine_close(&render);
}

int main(void)
{
    script_engine_t business={0},render={0};
    assert(open_role(&business,program,LUA_APP_CHECKPOINT_BUSINESS)==LUA_APP_OK);
    assert(open_role(&render,program,LUA_APP_CHECKPOINT_RENDER)==LUA_APP_OK);
    lua_app_checkpoint_t committed={.version=LUA_APP_CHECKPOINT_VERSION,.words={40}};
    lua_app_checkpoint_t proposed={0};
    int32_t saves[4]={12,2434,0,0};
    lua_app_input_t in={.x=50,.y=25,.remote=-1,.lifecycle=SCRIPT_RESUME,
        .authorized=true,.online=true,.can_send=true,.session=12,.consent=12,.intent=LUA_APP_UNMUTE};
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    assert(script_engine_checkpoint_step(&business,&in,saves,&committed,&proposed,&frame,now+SCRIPT_PUBLISH_US,&timing)==LUA_APP_OK);
    assert(committed.words[0]==40 && proposed.words[0]==41 && frame.state[0]==41 && frame.count==0);
    assert(frame.request.ticket && frame.send && frame.message==31);
    business.checkpoint_retain_clean_vm=true; /* A hook abort still closes it. */
    verify_stall(&business,&in,saves,&committed,&proposed,1,128770,151552,1163);
    assert(open_role(&business,program,LUA_APP_CHECKPOINT_BUSINESS)==LUA_APP_OK);
    const lua_app_input_t idle={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
    verify_stall(&business,&idle,saves,&committed,&proposed,1,41215,159256,1270);
    business.checkpoint_retain_clean_vm=false;
    verify_stall(&render,&in,saves,&committed,NULL,4,27299,150001,3444);
    assert(open_role(&business,program,LUA_APP_CHECKPOINT_BUSINESS)==LUA_APP_OK);
    assert(open_role(&render,program,LUA_APP_CHECKPOINT_RENDER)==LUA_APP_OK);
    assert(script_engine_checkpoint_step(&render,&in,saves,&committed,NULL,&frame,now+SCRIPT_PUBLISH_US,&timing)==LUA_APP_OK);
    assert(committed.words[0]==40 && frame.state[0]==12 && frame.count==1 && frame.scene[0].x==41);
    script_checkpoint_pending_t slot={0};
    script_frame_scope_t scope={4177,7,5,12}, foreign={4177,7,5,13};
    const uint64_t deadline=now+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&slot,scope,&in,deadline));
    assert(!script_checkpoint_offer(&slot,foreign,&in,deadline));
    assert(!script_checkpoint_retire(&slot,now));
    assert(script_engine_checkpoint_step(&business,&slot.input,saves,&committed,&proposed,&frame,
                                        deadline,&timing)==LUA_APP_OK);
    assert(!script_checkpoint_commit(&slot,scope,foreign,now,&proposed,&committed,&frame));
    assert(!script_checkpoint_commit(&slot,scope,scope,deadline-4000,&proposed,&committed,&frame));
    assert(script_checkpoint_commit(&slot,scope,scope,now,&proposed,&committed,&frame));
    assert(committed.words[0]==41 && frame.state[0]==41);
    assert(slot.phase==SCRIPT_CHECKPOINT_AWAITING_RECEIPT);
    assert(!script_checkpoint_commit(&slot,scope,scope,now,&proposed,&committed,&frame));
    assert(!script_checkpoint_receipt(&slot,foreign,SCRIPT_CHECKPOINT_RTC,frame.request.ticket,true));
    assert(!script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,frame.request.ticket+1,true));
    assert(script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,frame.request.ticket,true));
    assert(!script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,frame.request.ticket,true));
    assert(!script_checkpoint_retire(&slot,deadline-1));
    assert(script_checkpoint_retire(&slot,deadline) && slot.uncertain==SCRIPT_CHECKPOINT_MESSAGE);
    assert(!script_checkpoint_offer(&slot,scope,&in,deadline));
    assert(!script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_MESSAGE,0,true));
    assert(script_engine_checkpoint_step(&render,&in,saves,&committed,NULL,&frame,now+SCRIPT_PUBLISH_US,&timing)==LUA_APP_OK);
    assert(frame.scene[0].x==42);
    assert(script_engine_peak(&business)+script_engine_peak(&render) <= LUA_APP_MEMORY_MAX);
    printf("checkpoint Lua business/render peaks=%zu/%zu bytes\n",script_engine_peak(&business),script_engine_peak(&render));
    script_engine_close(&business);
    script_engine_close(&render);
    int32_t from_disk[4]={41,2434,2,0};
    script_engine_t legacy={0};
    assert(open_role(&legacy,program,LUA_APP_CHECKPOINT_LEGACY)==LUA_APP_OK);
    assert(script_engine_step(&legacy,&in,from_disk,&frame)==LUA_APP_OK &&
           frame.count==1 && !memcmp(frame.state,from_disk,sizeof(from_disk)));
    script_engine_close(&legacy);
    malformed();
    continuous();
    return 0;
}
