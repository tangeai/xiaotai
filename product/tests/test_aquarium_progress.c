#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai_aquarium.h"
#include "starter_speech_envelope.h"

typedef struct {
    uint8_t bytes[AQUARIUM_PACKET_MAX];
    size_t length;
} packet_t;
typedef struct {
    packet_t packets[16],state;
    unsigned count;
} wire_t;

static int call_ok(aquarium_call_action_t action,const char *peer,const char *id,void *context)
{
    (void)action;(void)peer;(void)id;(void)context;
    return 0;
}

static int record(uint32_t command,const void *data,size_t length,void *context)
{
    wire_t *wire=context;
    assert(command==AQUARIUM_COMMAND&&length<=AQUARIUM_PACKET_MAX&&wire->count<16);
    packet_t *p=&wire->packets[wire->count++];
    memcpy(p->bytes,data,length);p->length=length;
    if(p->bytes[4]==AQUARIUM_STATE_TYPE)wire->state=*p;
    return (int)length;
}

static void deliver(wire_t *wire,aquarium_t *device,const char *peer,uint32_t generation)
{
    for(unsigned i=0;i<wire->count;i++){
        const packet_t *p=&wire->packets[i];
        assert(aquarium_receive(device,generation,peer,p->bytes,p->length));
    }
    wire->count=0;
}

static void init(aquarium_t *a,wire_t *wire,const aquarium_scene_t *scene,
                 const aquarium_progress_t *progress)
{
    const aquarium_port_t port={call_ok,record,NULL,wire};
    aquarium_init(a,scene,&port);
    aquarium_progress_restore(a,progress);
}

static void visit(aquarium_t *host,wire_t *hw,aquarium_t *guest,wire_t *gw,
                  const char *host_id,const char *guest_id,uint32_t start)
{
    aquarium_tick(host,start);aquarium_tick(guest,start);
    assert(aquarium_request(guest,host_id,"room",true));
    assert(aquarium_incoming(host,guest_id,"room",true));
    assert(!aquarium_feed_at(host,12345,45678));
    aquarium_connected(host,1);assert(!host->linked);
    assert(aquarium_decide(host,true));
    aquarium_connected(host,1);aquarium_connected(guest,2);
    deliver(gw,host,guest_id,1);deliver(hw,guest,host_id,2);
    aquarium_tick(host,start+200);aquarium_tick(guest,start+200);
    deliver(hw,guest,host_id,2);deliver(gw,host,guest_id,1);deliver(hw,guest,host_id,2);
    assert(host->growth_peer&&guest->growth_synced);
}

static void test_growth_and_food(const aquarium_scene_t *one,const aquarium_scene_t *two,
                                 aquarium_progress_t progress,aquarium_progress_t other)
{
    aquarium_t host,guest;
    wire_t hw={0},gw={0};
    other.eaten=58;
    init(&host,&hw,one,&progress);init(&guest,&gw,two,&other);
    aquarium_clock(&host,100,1760000000,1270);aquarium_clock(&guest,100,1760000000,700);
    visit(&host,&hw,&guest,&gw,"host","guest",100);
    aquarium_view_t hv,gv;
    aquarium_view(&host,&hv);aquarium_view(&guest,&gv);
    assert(hv.scene.background==gv.scene.background&&gv.scene.background!=guest.local.background);
    assert(hv.fish[0].color==gv.fish[0].color&&hv.fish[1].color==gv.fish[1].color);

    host.swimmers[0].x=18000;host.swimmers[0].y=22000;
    host.swimmers[1].x=44000;host.swimmers[1].y=37000;
    assert(aquarium_feed_at(&guest,44000,37000));
    packet_t feed=gw.packets[0];
    deliver(&gw,&host,"guest",1);deliver(&hw,&guest,"host",2);
    aquarium_tick(&host,500);aquarium_tick(&guest,500);deliver(&hw,&guest,"host",2);
    assert(guest.progress.eaten==60&&host.progress.eaten==0);
    packet_t old_state=hw.state;
    assert(aquarium_receive(&host,1,"guest",feed.bytes,feed.length));
    assert(host.feed_count==1);
    hw.count=0;
    assert(!aquarium_receive(&guest,1234,"host",old_state.bytes,old_state.length));
    assert(aquarium_feed_at(&host,65535,65535));
    hw.count=0;
    aquarium_tick(&host,700);aquarium_tick(&guest,700);deliver(&hw,&guest,"host",2);
    aquarium_view(&host,&hv);aquarium_view(&guest,&gv);
    assert(!memcmp(hv.pellets,gv.pellets,sizeof(hv.pellets)));
    assert(aquarium_receive(&guest,2,"host",old_state.bytes,old_state.length));
    aquarium_view(&guest,&gv);
    assert(!memcmp(hv.pellets,gv.pellets,sizeof(hv.pellets)));
    assert(!aquarium_receive(&guest,2,"host",old_state.bytes,old_state.length-1));
    assert(aquarium_local_mic(&guest,true));
    aquarium_return(&guest);
    assert(guest.quitting&&!guest.mic_enabled&&!aquarium_local_mic(&guest,true));
    /* The first exit message may be delayed or lost; the next active tick retries it. */
    gw.count=0;aquarium_tick(&guest,900);
    deliver(&gw,&host,"guest",1);deliver(&hw,&guest,"host",2);deliver(&gw,&host,"guest",1);
    assert(host.phase==AQUARIUM_HOME&&guest.phase==AQUARIUM_HOME&&guest.progress.eaten==60);
    assert(guest.display.fish.color==two->fish.color&&host.display.fish.color==one->fish.color);

    hw=(wire_t){0};gw=(wire_t){0};
    init(&host,&hw,two,&other);init(&guest,&gw,one,&progress);
    visit(&host,&hw,&guest,&gw,"second","first",100);
    aquarium_view(&guest,&gv);
    assert(gv.fish[0].color==two->fish.color&&gv.fish[1].color==one->fish.color);
    assert(aquarium_feed_at(&host,0,0));hw.count=0;
    for(uint32_t now=500;now<=12500;now+=200){
        aquarium_tick(&host,now);aquarium_tick(&guest,now);
        deliver(&gw,&host,"first",1);deliver(&hw,&guest,"second",2);
        if(now==9900){
            aquarium_view(&guest,&gv);
            assert(gv.pellets[0].opacity>0&&gv.pellets[0].opacity<255);
            for(unsigned i=0;i<AQUARIUM_FOOD_PARTICLES;i++)
                assert(gv.pellets[i].point.x<5000U);
        }
    }
    aquarium_view(&guest,&gv);
    assert(!gv.pellets[0].opacity&&host.progress.eaten==58&&!guest.progress.eaten);
    aquarium_return(&host);
    deliver(&hw,&guest,"second",2);deliver(&gw,&host,"first",1);
    assert(host.phase==AQUARIUM_HOME&&guest.phase==AQUARIUM_HOME);
}

static void test_storage_and_clock(const aquarium_scene_t *scene,aquarium_progress_t progress)
{
    aquarium_t a;
    aquarium_init(&a,scene,NULL);aquarium_progress_restore(&a,&progress);
    aquarium_clock(&a,1000,0,0);aquarium_clock(&a,2000,0,0);
    assert(a.progress.grass_seconds==2&&a.display.background==scene->background);
    aquarium_clock(&a,3000,1760000000,375);
    assert(a.progress.grass_seconds==3&&a.progress.light_minute==370);
    aquarium_clock(&a,4000,1740000000,720);
    assert(a.progress.grass_seconds==4&&a.progress.checkpoint_epoch==1760000000);
    a.progress.eaten=24;
    uint8_t data[AQUARIUM_SAVE_MAX];
    int n=aquarium_save_encode(scene,&a.progress,data,sizeof(data));
    assert(n>0);
    aquarium_scene_t copy;
    aquarium_progress_t loaded;
    assert(aquarium_save_decode(&copy,&loaded,data,(size_t)n));
    assert(!aquarium_save_decode(&copy,&loaded,data,(size_t)n-1));
    assert(loaded.eaten==24&&loaded.grass_seconds==4&&loaded.layout_seed==progress.layout_seed);
    aquarium_init(&a,&copy,NULL);aquarium_progress_restore(&a,&loaded);
    aquarium_clock(&a,1000,0,0);
    assert(a.progress.light_minute==370&&a.progress.grass_seconds==5);
    aquarium_clock(&a,2000,1760600000,1260);
    assert(a.progress.grass_seconds==6);
    aquarium_clock(&a,1500,1760600000,1260);
    assert(a.progress.grass_seconds==6);
    aquarium_clock(&a,86401000U,0,0);
    assert(a.progress.grass_seconds==86405U&&a.display.count==scene->count);
    for(unsigned i=0;i<scene->count;i++) {
        assert(a.display.elements[i].h>=scene->elements[i].h);
    }
    aquarium_clock(&a,259201000U,1790000000,570);
    assert(a.display.count==scene->count+1U);
    aquarium_clock(&a,1300000000U,1760600001,1260);
    assert(a.progress.grass_seconds==14U*86400U);
    assert(a.display.count<=7U&&a.display.count>scene->count);
    for(unsigned i=0;i<scene->count;i++){
        const aquarium_element_t *start=&scene->elements[i],*grown=&a.display.elements[i];
        assert(start->x==grown->x&&start->y+start->h==grown->y+grown->h&&grown->h<=26000U);
    }
    assert(aquarium_scene_valid(&a.display));
    for(unsigned i=scene->count;i<a.display.count;i++){
        const aquarium_element_t *shoot=&a.display.elements[i];
        bool close=false;
        for(unsigned j=0;j<scene->count;j++){
            const aquarium_element_t *root=&scene->elements[j];
            int dx=(int)root->x-shoot->x;
            int dy=(int)(root->y+root->h)-(shoot->y+shoot->h);
            if(dx>=-4000&&dx<=4000&&dy==0) close=true;
        }
        assert(close);
    }
    unsigned old=0;
    for(unsigned eaten=0;eaten<=100;eaten++){
        unsigned scaled=aquarium_growth_bonus(eaten,12);
        assert(scaled>=old&&scaled<=(unsigned)12);
        if(eaten<=60)assert(scaled>=eaten/5);
        else assert(scaled==12);
        old=scaled;
    }
    assert(aquarium_growth_bonus(15,12)>15/5);
    loaded.automatic_layout=false;
    aquarium_init(&a,&copy,NULL);
    aquarium_progress_restore(&a,&loaded);
    aquarium_clock(&a,1300000000U,1790000000,570);
    assert(a.display.count==copy.count);
    assert(!memcmp(a.display.elements,copy.elements,copy.count*sizeof(copy.elements[0])));
}

static void test_mixed_version(const aquarium_scene_t *one,const aquarium_scene_t *two,
                               const aquarium_progress_t *progress)
{
    aquarium_t host,guest;
    wire_t hw={0},gw={0};
    const aquarium_port_t old={call_ok,record,NULL,&hw};
    aquarium_init(&host,one,&old); /* No capability support in this fixture. */
    init(&guest,&gw,two,progress);
    assert(aquarium_request(&guest,"host","old-room",true));
    assert(aquarium_incoming(&host,"guest","old-room",true));
    assert(aquarium_decide(&host,true));
    aquarium_connected(&host,1);aquarium_connected(&guest,2);
    deliver(&gw,&host,"guest",1);deliver(&hw,&guest,"host",2);
    for(uint32_t now=200;now<=1800;now+=200){
        aquarium_tick(&host,now);aquarium_tick(&guest,now);
        for(unsigned i=0;i<gw.count;i++){
            packet_t *packet=&gw.packets[i];
            bool ok=aquarium_receive(&host,1,"guest",packet->bytes,packet->length);
            assert(ok==(packet->bytes[4]!=8U));
        }
        gw.count=0;deliver(&hw,&guest,"host",2);
    }
    aquarium_view_t view;
    aquarium_view(&guest,&view);
    assert(view.fish_count==2&&!guest.growth_synced&&guest.growth_offers==3U);
    assert(aquarium_feed_at(&guest,21000,32000));
    deliver(&gw,&host,"guest",1);deliver(&hw,&guest,"host",2);
    assert(host.feed_count==1&&guest.progress.eaten==progress->eaten);
    aquarium_return(&guest);
    deliver(&gw,&host,"guest",1);
    assert(host.phase==AQUARIUM_HOME&&guest.phase==AQUARIUM_HOME);
}

static void test_speech(void)
{
    starter_speech_envelope_t local={0},remote={0};
    int16_t loud[160],quiet[160]={0};
    for(unsigned i=0;i<160;i++)loud[i]=1000;
    for(unsigned i=0;i<8;i++)assert(!starter_speech_sample(&remote,quiet,160));
    assert(starter_speech_sample(&local,loud,160)&&!remote.active);
    assert(starter_speech_sample(&remote,loud,160)&&local.active);
    for(unsigned i=0;i<10;i++)(void)starter_speech_sample(&local,quiet,160);
    assert(!local.active&&remote.active);
    assert(starter_speech_fade(100,220)==255&&starter_speech_fade(100,320)>0);
    assert(starter_speech_fade(100,420)==0&&starter_speech_fade(0,200)==0);
}

static unsigned fish_span(const aquarium_fish_t *fish,bool vertical)
{
    unsigned min=65535,max=0;
    for(unsigned i=0;i<8;i++){
        unsigned value=vertical?fish->outline[i].y:fish->outline[i].x;
        if(value<min)min=value;
        if(value>max)max=value;
    }
    return max-min;
}

static void test_fish_profiles(const aquarium_scene_t *one,const aquarium_progress_t *progress)
{
    aquarium_scene_t old=*one;
    aquarium_default_scene(&old,"0123456789abcdef0123456789abcdef",11);
    assert(aquarium_personalize_default_fish(&old.fish));
    old.fish.color=one->fish.color;
    aquarium_fish_t old_fish=old.fish;

    aquarium_progress_t saved=*progress;
    saved.eaten=AQUARIUM_GROWTH_CAP;
    saved.grass_seconds=12345;
    saved.checkpoint_epoch=1700000000U;
    uint8_t data[AQUARIUM_SAVE_MAX];
    int size=aquarium_save_encode(&old,&saved,data,sizeof(data));
    assert(size>0&&data[4]==1);
    aquarium_scene_t restored;
    aquarium_progress_t restored_progress;
    assert(aquarium_save_decode(&restored,&restored_progress,data,(size_t)size));
    assert(aquarium_update_default_fish(&restored,&restored_progress));
    assert(!strcmp(restored.fish.id,old_fish.id)&&restored.fish.seed==old_fish.seed);
    assert(restored.fish.color==old_fish.color);
    assert(restored_progress.eaten==saved.eaten&&restored_progress.grass_seconds==saved.grass_seconds);
    assert(restored_progress.checkpoint_epoch==saved.checkpoint_epoch);
    assert(!memcmp(restored.fish.outline,one->fish.outline,sizeof(one->fish.outline)));
    assert(!aquarium_update_default_fish(&restored,&restored_progress));
    size=aquarium_save_encode(&restored,&restored_progress,data,sizeof(data));
    assert(size>0&&aquarium_save_decode(&old,&saved,data,(size_t)size));
    assert(!memcmp(old.fish.outline,restored.fish.outline,sizeof(old.fish.outline)));

    old.fish=old_fish;
    old.fish.color=0xcc1199;
    assert(!aquarium_update_default_fish(&old,&restored_progress)&&old.fish.color==0xcc1199);
    old.fish=old_fish;
    old.fish.outline[2].y++;
    assert(!aquarium_update_default_fish(&old,&restored_progress));
    old.fish=old_fish;
    restored_progress.automatic_layout=false;
    assert(!aquarium_update_default_fish(&old,&restored_progress));
    assert(!memcmp(old.fish.outline,old_fish.outline,sizeof(old.fish.outline)));

    unsigned profiles=0;
    for(unsigned i=0;i<256;i++){
        char device[20];
        snprintf(device,sizeof(device),"profile-sample-%u",i);
        aquarium_default_scene(&old,"0123456789abcdef0123456789abcdef",19U);
        aquarium_upgrade(&old,&saved,device,device);
        uint8_t triangles[6][3];
        assert(aquarium_fish_triangles(&old.fish,triangles)==6);
        assert(fish_span(&old.fish,false)>=40000U);
        assert(fish_span(&old.fish,true)>=24500U);
        assert(old.fish.outline[3].x>45000U); /* right-facing mouth in the rest pose */
        unsigned style=aquarium_fish_style(&old.fish);
        assert(style<4);
        profiles|=1U<<style;
    }
    assert(profiles==15);
}

int main(void)
{
    aquarium_scene_t one,two;
    aquarium_default_scene(&one,"0123456789abcdef0123456789abcdef",11);
    aquarium_default_scene(&two,"fedcba9876543210fedcba9876543210",22);
    assert(one.fish.color==two.fish.color);
    assert(aquarium_seed_device_habitat(&one,"platform-a"));
    assert(aquarium_seed_device_habitat(&two,"platform-b"));
    aquarium_progress_t progress,other;
    aquarium_upgrade(&one,&progress,"7c4fadaf9170","platform-a");
    aquarium_upgrade(&two,&other,"7c4fadafdff4","platform-b");
    assert(one.fish.color==0xf5de6b&&two.fish.color==0x58d6ff);
    unsigned a_width=fish_span(&one.fish,false),b_width=fish_span(&two.fish,false);
    unsigned a_height=fish_span(&one.fish,true),b_height=fish_span(&two.fish,true);
    assert(a_width+5000<b_width||b_width+5000<a_width);
    assert(a_height+12000<b_height||b_height+12000<a_height);
    assert(memcmp(one.fish.outline,two.fish.outline,sizeof(one.fish.outline)));
    assert(progress.layout_seed&&progress.automatic_layout);
    test_fish_profiles(&one,&progress);
    test_storage_and_clock(&one,progress);
    test_growth_and_food(&one,&two,progress,other);
    test_mixed_version(&one,&two,&other);
    test_speech();
    puts("aquarium growth: stock migration, clock/restart, caps, replay, fade, exit and speech passed");
}
