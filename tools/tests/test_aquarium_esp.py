"""Replay the actual ESP aquarium port functions with bounded SDK fakes."""
from pathlib import Path
import re
import tempfile
import unittest
from test_s3_product_regressions import function, run_c

ROOT=Path(__file__).resolve().parents[2]

class AquariumEspTest(unittest.TestCase):
    def test_lua_only_page_distinguishes_pending_ready_and_terminal(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        run_c(r'''
#include <stdbool.h>
#include <assert.h>
typedef enum {AQUA_SCRIPT_STARTING, AQUA_SCRIPT_VISIBLE, AQUA_SCRIPT_FAILED} aqua_script_page_t;
''' + function(source,"aqua_script_page_state") + r'''
int main(void)
{
    assert(aqua_script_page_state(false,false,false)==AQUA_SCRIPT_STARTING);
    assert(aqua_script_page_state(true,true,true)==AQUA_SCRIPT_STARTING);
    assert(aqua_script_page_state(true,true,false)==AQUA_SCRIPT_VISIBLE);
    assert(aqua_script_page_state(true,false,false)==AQUA_SCRIPT_FAILED);
}
''')

    def test_formal_lua_companion_available_after_transient_startup_failure(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_script_app.c').read_text()
        # Run the actual startup failure branch and the admission check used by the next attach.
        failure = function(source, 'finish_startup').split('if (s_load_result!=LUA_APP_OK) {', 1)[1]
        failure = failure.split('    if (native_key', 1)[0]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define CONFIG_STARTER_AQUARIUM_LUA_ONLY 1
#define CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM 1
#define ESP_LOGW(...) ((void)0)
typedef enum {SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES} starter_script_route_t;
typedef enum {LUA_APP_OK,LUA_APP_MEMORY,LUA_APP_TIME,LUA_APP_CPU_TIME,LUA_APP_EXPIRED,
              LUA_APP_STARTUP_EFFECT,LUA_APP_FORMAT} lua_app_result_t;
enum {SCRIPT_PACKAGE_IDLE, SCRIPT_PACKAGE_DISPLAY};
typedef struct {unsigned generation; char digest[4], version[10];} script_record_t;
static script_record_t s_cached[SCRIPT_ROUTES]={{.generation=4},{.generation=6}},s_quarantine;
static const struct {char version[4];} app={"ok"};
static unsigned s_rejected_generation[SCRIPT_ROUTES],s_failures,detached,s_script_entry,quarantined;
static bool s_ready=true,s_companion_enabled=true,s_checkpoint_entry=true;
static atomic_uint s_package_owner;
static starter_script_route_t s_route=SCRIPT_COMPANION;
static lua_app_result_t s_load_result;
#define esp_app_get_description() (&app)
#define xQueueOverwrite(q, v) (++quarantined)
#define xTaskNotifyGive(...) ((void)0)
static bool allow_cold_reopen(lua_app_result_t reason){return false;}
static void log_checkpoint_startup(unsigned entry){}
static void starter_script_detach(void){detached++;}
''' + function(source, 'reject_package') + function(source, 'package_available') +
              function(source, 'starter_script_available') + r'''
static bool fail_startup(lua_app_result_t reason)
{
    s_load_result=reason;
    if (s_load_result!=LUA_APP_OK) {
''' + failure + r'''
    return true;
}
int main(void)
{
    const lua_app_result_t transient[] = {
        LUA_APP_MEMORY,LUA_APP_TIME,LUA_APP_CPU_TIME,LUA_APP_EXPIRED
    };
    for (unsigned i=0;i<sizeof(transient)/sizeof(transient[0]);++i) {
        assert(starter_script_available(SCRIPT_COMPANION));
        assert(!fail_startup(transient[i]));
        assert(starter_script_available(SCRIPT_COMPANION));
        assert(!quarantined && !s_rejected_generation[SCRIPT_COMPANION]);
    }
    assert(detached==4 && s_failures==4);
    assert(!fail_startup(LUA_APP_STARTUP_EFFECT));
    assert(!starter_script_available(SCRIPT_COMPANION));
    ++s_cached[SCRIPT_COMPANION].generation;
    assert(starter_script_available(SCRIPT_COMPANION));
    assert(!fail_startup(LUA_APP_FORMAT));
    assert(!starter_script_available(SCRIPT_COMPANION) && quarantined==1);
    s_route=SCRIPT_LOCAL;
    s_checkpoint_entry=false;
    assert(!fail_startup(LUA_APP_MEMORY));
    assert(!starter_script_available(SCRIPT_LOCAL) && quarantined==1);
}
''')

    def test_lua_only_rtc_exposes_session_without_native_scene_or_feed(self):
        run_c(r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_aquarium.h"
static aquarium_t host, guest;
static uint8_t packet[AQUARIUM_PACKET_MAX];
static size_t length;
static int call(aquarium_call_action_t action,const char *peer,const char *visit,void *ctx)
{
    assert(!strcmp(visit,"room"));
    return 0;
}
static int send(uint32_t generation,const void *bytes,size_t n,void *ctx)
{
    assert(n<=sizeof(packet));memcpy(packet,bytes,n);length=n;
    return 1;
}
int main(void)
{
    const aquarium_port_t port={.call=call,.send=send};
    aquarium_transport_init(&host,"host",&port);aquarium_transport_init(&guest,"guest",&port);
    assert(host.local.count==0 && host.local.fish.color==0 && !host.growth_enabled);
    assert(aquarium_request(&guest,"host","room",true));
    assert(aquarium_incoming(&host,"guest","room",true));
    assert(aquarium_decide(&host,true));
    aquarium_connected(&host,8);aquarium_connected(&guest,9);
    assert(length>8 && packet[4]==1);
    assert(!aquarium_receive(&host,7,"guest",packet,length));
    assert(aquarium_receive(&host,8,"guest",packet,length));
    assert(packet[4]==2 && aquarium_receive(&guest,9,"host",packet,length));
    aquarium_view_t view;
    aquarium_view(&guest,&view);
    assert(view.phase==AQUARIUM_ACTIVE && view.remote_motion && view.visiting);
    assert(view.visit_generation==9 && view.fish_count==0 && !view.feed_visible && !view.scene.count);
    uint8_t feed[]={'A','Q','V','1',4,4,'r','o','o','m',1,0,0,0};
    assert(!aquarium_receive(&host,8,"guest",feed,sizeof(feed)) && !host.feed_count);
    aquarium_return(&guest);
    assert(packet[4]==6 && aquarium_receive(&host,8,"guest",packet,length));
    aquarium_view(&host,&view);
    assert(view.phase==AQUARIUM_HOME && !view.visit_generation);
}
''', include_dirs=[ROOT/"product/include"],
             sources=[ROOT/"product/src/xiaotai_aquarium.c"],
             cflags=["-DXIAOTAI_AQUARIUM_TRANSPORT_ONLY"])

    def test_scene_ready_is_released_before_blocking_admission_log(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_script_app.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
#include <stddef.h>
typedef int lua_app_result_t;
static uint64_t now=93000,s_load_done;
static unsigned s_last_load,s_checkpoint_plan;
static lua_app_result_t s_load_result;
static struct {unsigned entry;} s_startup_input={1};
static struct {struct {unsigned load;} engine;} s_vm={{7}};
static bool ready;
static uint64_t now_us(void *p) { return now; }
static const char *lua_app_result_name(lua_app_result_t r) { return "ok"; }
static size_t heap_caps_get_free_size(unsigned caps) { return caps; }
static void publish_startup(void) { assert(s_last_load==7); ready=true; }
static void log_admission(const char *format, ...)
{
    assert(ready && s_load_done==93000);
    now+=21630;
}
#define ESP_LOGI(tag,...) log_admission(__VA_ARGS__)
''' + function(source,"publish_checkpoint_scene_startup") + r'''
int main(void)
{
    publish_checkpoint_scene_startup(27771,10752,27763);
    assert(ready && now==114630 && s_load_done+42867<150000);
}
''')

    def test_first_aquarium_entry_waits_for_local_bootstrap_once(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <inttypes.h>
#define CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM 1
#define ESP_LOGI(...) ((void)0)
static bool s_aqua_script_attach_tried, voice_busy;
static atomic_bool s_aqua_script_bootstrap_busy;
static int64_t s_aqua_script_deferred_us, clock_us;
static int canvas, calls, s_aqua_script_channel;
static int *s_aqua_canvas=&canvas;
enum { SCRIPT_COMPANION=1, AQUA_SCRIPT_BOOTSTRAP_MAX_WAIT_US=4000000 };
static int64_t esp_timer_get_time(void) { return clock_us; }
static bool starter_voice_bootstrap_pending(void) { return voice_busy; }
static bool starter_script_attach(int route, int *obj, const int *channel)
{
    assert(route==SCRIPT_COMPANION && obj==s_aqua_canvas && channel==&s_aqua_script_channel);
    ++calls;
    return true;
}
''' + function(source,"aqua_try_script_attach") + r'''
int main(void)
{
    clock_us=9297000;
    atomic_store(&s_aqua_script_bootstrap_busy,true);
    aqua_try_script_attach();
    clock_us=9568000;
    aqua_try_script_attach();
    assert(!calls && !s_aqua_script_attach_tried);
    atomic_store(&s_aqua_script_bootstrap_busy,false);
    voice_busy=true;
    clock_us=9910000;
    aqua_try_script_attach();
    assert(!calls && !s_aqua_script_attach_tried);
    voice_busy=false;
    clock_us=11019000;
    aqua_try_script_attach();
    aqua_try_script_attach();
    assert(calls==1 && s_aqua_script_attach_tried);

    s_aqua_script_deferred_us=0;
    s_aqua_script_attach_tried=false;
    voice_busy=true;
    aqua_try_script_attach();
    clock_us+=4000000;
    aqua_try_script_attach();
    voice_busy=false;
    aqua_try_script_attach();
    assert(calls==1 && s_aqua_script_attach_tried);

    s_aqua_script_deferred_us=0;
    s_aqua_script_attach_tried=false;
    aqua_try_script_attach();
    assert(calls==2);
}
''')

    def test_pending_formal_frame_avoids_native_draw_on_ui_owner(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        draw=function(source,"aqua_draw").split("    aqua_habitat(",1)[0]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#define CONFIG_STARTER_LUA_APP 1
#define CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM 1
typedef int lv_event_t, lv_draw_ctx_t, lv_area_t;
typedef struct { int bg_opa, border_width, bg_color; } lv_draw_rect_dsc_t;
typedef struct { int scene; } aquarium_view_t;
static aquarium_view_t s_aqua_draw_view;
static bool pending, published;
static unsigned fills, native;
enum { LV_OPA_COVER=255 };
static bool starter_script_waiting_for_scene(void) { return pending; }
static bool starter_script_draw(lv_event_t *event) { return published; }
static lv_draw_ctx_t *lv_event_get_draw_ctx(lv_event_t *event) { return event; }
static lv_event_t *lv_event_get_target(lv_event_t *event) { return event; }
static void lv_obj_get_coords(lv_event_t *obj, lv_area_t *area) { *area=*obj; }
static void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t *d) { *d=(lv_draw_rect_dsc_t){0}; }
static int lv_color_hex(int color) { return color; }
static void lv_draw_rect(lv_draw_ctx_t *draw, const lv_draw_rect_dsc_t *style, const lv_area_t *area)
{
    assert(*draw==*area && style->bg_opa==LV_OPA_COVER);
    ++fills;
}
''' + draw + r'''
    (void)draw; (void)area; (void)v; (void)style;
    ++native;
}
int main(void)
{
    lv_event_t canvas=1;
    pending=true;
    aqua_draw(&canvas);
    assert(fills==1 && native==0);
    pending=false;
    published=true;
    aqua_draw(&canvas);
    assert(fills==1 && native==0);
    published=false;
    aqua_draw(&canvas);
    assert(fills==1 && native==1);
}
''')

    def test_seaweed_curves_keep_roots_and_lengths_and_follow_the_same_flow(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
'''
        code+=''.join(function(source,name) for name in
                      ('aqua_blade_sin','aqua_blade_bend','aqua_blade_pose'))
        code+=r'''
int main(void){
 double max_length_error=0,max_frame_step=0;
 int active_shaft_frames=0,stiffness_differences=0;
 for(unsigned blade=0;blade<5;blade++){
  int32_t last[7][2]={0};
  for(uint32_t ms=0;ms<24000;ms+=33){
   uint16_t primary=(uint16_t)(ms%7200*65536U/7200U);
   uint16_t secondary=(uint16_t)(ms%10800*65536U/10800U+17000U);
   int bend=aqua_blade_bend(primary,secondary,100,blade);
   int neighbor=aqua_blade_bend(primary,secondary,102,blade);
   assert(abs(bend-neighbor)<180);
   if(bend!=aqua_blade_bend(primary,secondary,100,(blade+1)%5))stiffness_differences++;
   int32_t pose[7][2];
   aqua_blade_pose(pose,100,170,43,(int)blade*2600-5400,3400,bend);
   assert(pose[0][0]==102400&&pose[0][1]==174080);
   double length=0;
   for(unsigned k=1;k<7;k++){
    assert(pose[k][1]<pose[k-1][1]);
    length+=hypot(pose[k][0]-pose[k-1][0],pose[k][1]-pose[k-1][1])/1024;
    if(ms){
     double step=hypot(pose[k][0]-last[k][0],pose[k][1]-last[k][1])/1024;
     if(step>max_frame_step)max_frame_step=step;
    }
   }
   if(fabs(length-43)>max_length_error)max_length_error=fabs(length-43);
   if(ms&&pose[2][0]!=last[2][0])active_shaft_frames++;
   for(unsigned k=0;k<7;k++)for(unsigned j=0;j<2;j++)last[k][j]=pose[k][j];
  }
 }
 printf("seaweed: max length error %.3f px, max 33 ms step %.3f px, moving shaft samples %d\n",
        max_length_error,max_frame_step,active_shaft_frames);
 assert(max_length_error<0.20&&max_frame_step<0.60&&active_shaft_frames>2500&&stiffness_differences>3000);
 int32_t rest[7][2];
 aqua_blade_pose(rest,100,170,43,0,4400,0);
 int32_t dx[6];
 for(unsigned i=0;i<6;i++)dx[i]=rest[i+1][0]-rest[i][0];
 assert(dx[0]<0&&dx[1]<dx[0]&&dx[2]<0&&dx[2]>dx[1]);
 assert(dx[3]>0&&dx[4]>dx[3]&&dx[5]>0&&dx[5]<dx[4]);
}
'''
        run_c(code,libraries=['m'])

    def test_viewer_uses_local_device_remark_or_last_four(self):
        source=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        code=r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_aquarium.h"
enum {STARTER_CONTACT_DEVICE=1};
typedef struct {unsigned source;bool has_remark;char name[65],id[65];} starter_product_contact_t;
static struct {unsigned contact_count;starter_product_contact_t contacts[2];} s_product_snapshot;
static aquarium_t s_aqua;
static aquarium_view_t s_aqua_view;
static bool s_aqua_open=true,s_aqua_visible,s_call_outgoing;
static uint32_t s_aqua_offer_sequence=17,s_aqua_offer_page,s_aqua_view_page;
static uint32_t s_aqua_page;
#define atomic_load(p) (*(p))
static bool aqua_pending_matches(void){return false;}
static int s_product_mutex=1;
static bool product_held;
#define pdMS_TO_TICKS(n) (n)
#define pdTRUE 1
static int xSemaphoreTake(int mutex,int duration){assert(mutex==1&&duration==10);assert(!product_held);return 1;}
static void xSemaphoreGive(int mutex){assert(mutex==1);}
typedef int esp_err_t;
static int s_aqua_view_lock;
static bool critical;
#define taskENTER_CRITICAL(lock) do {assert((lock)==&s_aqua_view_lock&&!critical);critical=true;} while (0)
#define taskEXIT_CRITICAL(lock) do {assert((lock)==&s_aqua_view_lock&&critical);critical=false;} while (0)
'''
        code+=function(source,'aqua_publish')+function(source,'starter_runtime_aquarium_snapshot')
        code+='''
int main(void){
 s_aqua.phase=AQUARIUM_ACTIVE;
 strcpy(s_aqua.peer,"bench-node-00A17A01");
 s_product_snapshot.contact_count=1;
 starter_product_contact_t *contact=&s_product_snapshot.contacts[0];
 contact->source=STARTER_CONTACT_DEVICE;
 strcpy(contact->id,s_aqua.peer);strcpy(contact->name,"蓝缸");
 aqua_publish();assert(s_aqua_visible&&!strcmp(s_aqua_view.peer_caption,"7A01"));
 aquarium_view_t displayed;
 assert(starter_runtime_aquarium_snapshot(&displayed)&&!strcmp(displayed.peer_caption,"7A01"));
 /* The render-side copy can run regardless of the contact lock. */
 product_held=true;
 assert(starter_runtime_aquarium_snapshot(&displayed)&&displayed.phase==AQUARIUM_ACTIVE);
 product_held=false;
 contact->has_remark=true;aqua_publish();assert(!strcmp(s_aqua_view.peer_caption,"蓝缸"));
 s_aqua.host=true;aqua_publish();assert(!strcmp(s_aqua_view.peer_caption,"蓝缸"));
 contact->source=0;aqua_publish();assert(!strcmp(s_aqua_view.peer_caption,"7A01"));
 s_aqua.phase=AQUARIUM_HOME;aqua_publish();assert(!s_aqua_view.peer_caption[0]);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_scene_restore_preserves_saved_materials_including_stock_shape(self):
        source=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai_aquarium.h"
#define ESP_OK 0
#define NVS_READWRITE 1
#define NVS_READONLY 0
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define pdPASS 1
enum { AQUA_SAVE_IDLE, AQUA_SAVE_WRITING, AQUA_SAVE_DONE, AQUA_SAVE_FAILED };
static atomic_int s_aqua_save_state;
static struct {aquarium_progress_t progress;size_t length;uint8_t bytes[AQUARIUM_SAVE_MAX];} s_aqua_save_request;
static void (*scheduled)(void *);
static bool cache_safe;
static int xTaskCreate(void (*callback)(void *),const char *name,unsigned stack,void *arg,int prio,void *handle){
 assert(callback&&!strcmp(name,"aqua_nvs")&&stack>=3072&&!arg&&prio==1&&!handle&&!scheduled);
 scheduled=callback;return pdPASS;
}
static void vTaskDelete(void *handle){assert(!handle);}
static bool config_store_write_begin(void){assert(cache_safe);return true;}
static void config_store_write_end(void){assert(cache_safe);}
static void run_worker(void){
 assert(scheduled);cache_safe=true;scheduled(NULL);scheduled=NULL;cache_safe=false;
}
typedef int nvs_handle_t;
#define ESP_ERR_NVS_NOT_FOUND -1
#define ESP_MAC_WIFI_STA 1
typedef int esp_err_t;
static uint8_t stored[338],versioned[AQUARIUM_SAVE_MAX],pending[AQUARIUM_SAVE_MAX];
static size_t length,versioned_length,pending_length;
static bool fail_commit;
static int esp_read_mac(uint8_t *out,int kind){(void)out;(void)kind;return -1;}
static unsigned commits;
static char s_device_id[]="test-device-a";
static aquarium_t s_aqua;
static aquarium_view_t s_aqua_view;
static bool s_aqua_saved_mute,s_aqua_can_save,s_aqua_save_needed,s_aqua_was_visiting;
static void aqua_publish(void){aquarium_view(&s_aqua,&s_aqua_view);}
static aquarium_progress_t s_aqua_saved_progress;
static uint32_t s_aqua_save_due;
static uint32_t esp_random(void){return 123;}
static int nvs_open(const char*n,int mode,nvs_handle_t*h){
 assert(!strcmp(n,"aquarium")&&(mode==NVS_READONLY||cache_safe));*h=1;return ESP_OK;
}
static int nvs_get_blob(int store,const char*key,void*p,size_t*n){
 assert(store==1);
 bool new_key=!strcmp(key,"state1");
 size_t available=new_key?versioned_length:length;
 assert(*n>=available);
 if(!available)return ESP_ERR_NVS_NOT_FOUND;
 memcpy(p,new_key?versioned:stored,available);*n=available;return ESP_OK;
}
static int nvs_set_blob(int store,const char*key,const void*p,size_t n){
 assert(cache_safe&&store==1&&!strcmp(key,"state1")&&n<=sizeof(pending));
 memcpy(pending,p,n);pending_length=n;return ESP_OK;
}
static int nvs_commit(int store){
 assert(cache_safe&&store==1);if(fail_commit)return -2;
 memcpy(versioned,pending,pending_length);versioned_length=pending_length;commits++;return ESP_OK;
}
static void nvs_close(int store){assert(store==1);}
static int aqua_call(aquarium_call_action_t a,const char*p,const char*v,void*c){
 (void)a;(void)p;(void)v;(void)c;return 0;
}
static int aqua_send(uint32_t c,const void*p,size_t n,void*u){(void)c;(void)p;(void)n;(void)u;return 0;}
static void aqua_mic(bool enabled,void*c){(void)enabled;(void)c;}
static struct {bool microphone_muted;} media;
static void starter_media_set_microphone_muted(bool m){media.microphone_muted=m;}
#define starter_media_status() media
'''
        code+=function(source,'aqua_save_task')+function(source,'aqua_init')+function(source,'aqua_checkpoint')
        code+='''
static void reboot(void){
 s_aqua_save_state=AQUA_SAVE_IDLE;s_aqua_save_due=0;s_aqua_was_visiting=false;
 scheduled=NULL;
 aqua_init();
}
int main(void){
 aquarium_scene_t selected;
 aquarium_default_scene(&selected,"0123456789abcdef0123456789abcdef",11);
 selected.elements[1].color=0x123456;
 length=(size_t)aquarium_scene_encode(&selected,stored,sizeof(stored));
 reboot();assert(!commits&&!memcmp(&s_aqua.local,&selected,sizeof(selected)));
 aqua_checkpoint(100);assert(!commits);run_worker();assert(commits==1);
 aquarium_default_scene(&selected,"0123456789abcdef0123456789abcdef",11);
 length=(size_t)aquarium_scene_encode(&selected,stored,sizeof(stored));versioned_length=0;
 reboot();assert(s_aqua.local.count>=3&&s_aqua.local.fish.color!=selected.fish.color);
 aqua_checkpoint(100);run_worker();assert(commits==2);
 assert(!strcmp(s_aqua.local.fish.id,selected.fish.id));
 aquarium_scene_t regenerated=s_aqua.local;
 reboot();assert(commits==2&&!memcmp(&s_aqua.local,&regenerated,sizeof(regenerated)));
 s_aqua.progress.eaten=4;fail_commit=true;aqua_checkpoint(1000);run_worker();
 reboot();assert(s_aqua.progress.eaten==0&&commits==2);
 fail_commit=false;s_aqua.progress.eaten=5;aqua_checkpoint(6000);
 s_aqua.progress.eaten=6;aqua_checkpoint(6100);
 assert(commits==2);run_worker();
 reboot();assert(s_aqua.progress.eaten==5&&commits==3);
 versioned[4]=29;reboot();assert(!s_aqua_can_save&&versioned[4]==29);
 length=0;versioned_length=0;reboot();aqua_checkpoint(100);run_worker();
 assert(commits==4&&versioned_length>0&&!aquarium_fish_is_builtin(&s_aqua.local.fish));
 aquarium_fish_t created=s_aqua.local.fish;
 reboot();assert(commits==4&&!memcmp(&created,&s_aqua.local.fish,sizeof(created)));
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_visit_admission_rejects_delayed_and_retired_rooms(self):
        directory=ROOT/'platforms/esp-idf/components/starter_runtime/src'
        source=(directory/'starter_aquarium.inc').read_text()
        runtime=(directory/'starter_runtime.c').read_text()
        # Keep transport metadata at the production boundary. Test state through the
        # same admission and room matching functions the dispatcher calls.
        self.assertNotIn('visit_expires_at_ms',runtime)
        self.assertNotIn('CALL_HTTP_AQUARIUM_ROOM',runtime)
        self.assertIn('aqua_offer_route(',runtime)
        self.assertNotIn('aquarium_incoming(&s_aqua',runtime)
        self.assertIn('if (!wechat&&got_room) aqua_remember_room(room)',runtime)
        code=r'''
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <stdatomic.h>
#include "xiaotai_aquarium.h"
static aquarium_t s_aqua;
static char s_call_room_id[129],s_call_peer_id[65];
static bool s_aqua_open,s_call_wechat,s_call_outgoing,pending;
static uint32_t s_aqua_offer_sequence,s_aqua_offer_page;
static bool session_incoming_pending(void){return pending;}
static int aqua_contact_index(const char*peer){return !strcmp(peer,"known")?0:-1;}
static char s_aqua_seen_rooms[8][65];
static unsigned s_aqua_seen_next;
static atomic_uint s_aqua_page;
'''
        code+=''.join(function(source,name) for name in ('aqua_room_id_valid','aqua_room_seen',
            'aqua_remember_room'))
        code+=source[source.index("typedef enum { AQUA_CALL_NORMAL"):source.index("static bool aqua_pending_matches")]
        code+=function(source,'aqua_pending_matches')
        code+=r'''
int main(void){
 uint32_t remaining=0;
 const uint64_t utc=1760000000123ULL;
 assert(aqua_offer_route(true,"audio","room_1","known",0,1,100,103,NULL,utc,&remaining)==AQUA_CALL_NORMAL);
 assert(aqua_offer_route(true,"audio","room_1","known",1,3,100,103,NULL,utc,&remaining)==AQUA_CALL_DROP);
 s_aqua_open=true;
 assert(aqua_offer_route(false,"audio","room_1","known",1,1,100,103,NULL,utc,&remaining)==AQUA_CALL_NORMAL);
 assert(aqua_offer_route(true,"video","room_1","known",1,1,100,103,NULL,utc,&remaining)==AQUA_CALL_NORMAL);
 assert(aqua_offer_route(true,"","room_1","known",1,1,100,103,NULL,utc,&remaining)==AQUA_CALL_VISIT&&remaining==29997);
 assert(aqua_offer_route(true,"audio","room_1","unknown",1,1,100,103,NULL,utc,&remaining)==AQUA_CALL_NORMAL);
 assert(aqua_offer_route(true,"audio","room/1","known",1,1,100,103,NULL,utc,&remaining)==AQUA_CALL_DROP);
 assert(aqua_offer_route(true,"audio","room_1","known",1,1,100,30100,NULL,utc,&remaining)==AQUA_CALL_DROP);
 assert(aqua_offer_route(true,"audio","room_1","known",1,1,100,30099,NULL,utc,&remaining)==AQUA_CALL_VISIT&&remaining==1);
 assert(aqua_offer_route(true,"voice","room_1","known",1,1,UINT32_MAX,0,NULL,0,&remaining)==AQUA_CALL_VISIT&&remaining==29999);
 assert(aqua_offer_route(true,"audio","room_1","known",1,1,100,103,"2025-10-09T08:53:20.123Z",utc,&remaining)==AQUA_CALL_VISIT&&remaining==29997);
 assert(aqua_offer_route(true,"audio","room_1","known",1,1,100,103,"2025-10-09T08:52:50.123Z",utc,&remaining)==AQUA_CALL_DROP);
 assert(aqua_offer_route(true,"audio","room_1","known",1,1,100,103,"2025-10-09T08:52:50.124Z",utc,&remaining)==AQUA_CALL_VISIT&&remaining==1);
 aqua_remember_room("room_1");aqua_remember_room("room_1");
 aqua_remember_room("room_2");assert(s_aqua_seen_next==2);
 assert(aqua_room_seen("room_1")&&aqua_room_seen("room_2")&&!aqua_room_seen("room_3"));
 s_aqua.phase=AQUARIUM_PENDING;
 strcpy(s_aqua.visit,"room_1");strcpy(s_aqua.peer,"known");
 strcpy(s_call_room_id,s_aqua.visit);strcpy(s_call_peer_id,s_aqua.peer);
 s_aqua_offer_sequence=5;s_aqua_offer_page=1;atomic_store(&s_aqua_page,1);pending=true;assert(aqua_pending_matches());
 atomic_store(&s_aqua_page,3);assert(!aqua_pending_matches());atomic_store(&s_aqua_page,1);
 s_call_wechat=true;assert(!aqua_pending_matches());s_call_wechat=false;
 pending=false;assert(!aqua_pending_matches());pending=true;
 strcpy(s_call_room_id,"room_2");assert(!aqua_pending_matches());
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'])

    def test_visit_controls_follow_phase_and_mute_state(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        code='''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai_aquarium.h"
typedef struct {bool visible; char text[80];} object_t;
static struct {bool departing;} s_aqua_entry;
static aquarium_view_t s_aqua_latest_view;
static object_t status,mic,contacts,popup,menu,handle,live_mic,prompt;
static object_t *s_header_title=&status,*s_aqua_mic=&mic,*s_aqua_contacts=&contacts,*s_aqua_popup=&popup;
static object_t *s_aqua_menu=&menu,*s_aqua_menu_handle=&handle,*s_aqua_open_mic=&live_mic;
static object_t *s_aqua_prompt=&prompt;
static bool s_aqua_decision_sent;
static int64_t s_aqua_menu_deadline;
static aquarium_view_t s_aqua_draw_view;
static void set_object_visible(object_t *object,bool visible){object->visible=visible;}
static void lv_label_set_text(object_t *o,const char *text){snprintf(o->text,sizeof(o->text),"%s",text);}
static void aqua_visit_title(const char *peer){snprintf(status.text,sizeof(status.text),"%s的鱼缸",peer);}
static void lv_obj_invalidate(object_t *o){assert(o==&mic);}
'''
        code+=function(source,'aqua_has_approval')+function(source,'aqua_controls_view')+function(source,'aqua_menu_visibility')+function(source,'aqua_menu_expired')
        code+=function(source,'aqua_refresh_controls')
        code+='''
int main(void){
 assert(!aqua_menu_expired(0,false,7000));
 assert(!aqua_menu_expired(5000,false,4999)&&aqua_menu_expired(5000,false,5000));
 assert(!aqua_menu_expired(5000,true,7000));
 aqua_refresh_controls();
 assert(contacts.visible&&!menu.visible&&handle.visible&&!mic.visible&&!popup.visible&&!status.text[0]);
 s_aqua_menu_deadline=5000;
 aqua_refresh_controls();assert(menu.visible&&!handle.visible&&contacts.visible);
 s_aqua_draw_view.phase=AQUARIUM_PENDING;
 aqua_refresh_controls();assert(!popup.visible&&menu.visible&&!handle.visible);
 s_aqua_draw_view.approval_generation=17;
 aqua_refresh_controls();assert(popup.visible&&!mic.visible&&!contacts.visible&&!live_mic.visible);
 s_aqua_menu_deadline=0;
 s_aqua_decision_sent=true;s_aqua_draw_view.phase=AQUARIUM_CONNECTING;aqua_refresh_controls();
 assert(!popup.visible&&!mic.visible&&!s_aqua_decision_sent&&!menu.visible&&handle.visible);
 s_aqua_draw_view.phase=AQUARIUM_ACTIVE;aqua_refresh_controls();
 assert(!popup.visible&&mic.visible&&!contacts.visible&&!status.text[0]&&!live_mic.visible);
 s_aqua_draw_view.mic_enabled=true;aqua_refresh_controls();assert(live_mic.visible);
 s_aqua_menu_deadline=5000;aqua_refresh_controls();assert(!live_mic.visible&&menu.visible);
 s_aqua_draw_view.remote_motion=true;strcpy(s_aqua_draw_view.peer_caption,"小钛");
 aqua_refresh_controls();assert(!strcmp(status.text,"小钛的鱼缸"));
 s_aqua_latest_view=s_aqua_draw_view;
 s_aqua_entry.departing=true;aqua_refresh_controls();
 assert(!strcmp(status.text,"同步中")&&mic.visible);
 s_aqua_entry.departing=false;
 strcpy(s_aqua_draw_view.peer_caption,"000B");aqua_refresh_controls();
 assert(!strcmp(status.text,"000B的鱼缸"));
 s_aqua_draw_view.phase=AQUARIUM_HOME;s_aqua_draw_view.remote_motion=false;aqua_refresh_controls();
 assert(contacts.visible&&!mic.visible&&!popup.visible&&!status.text[0]&&!live_mic.visible);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_decision_uses_release_in_same_target_with_retry_and_dedup(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        code=r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_aquarium.h"
typedef int product_action_t;
typedef int starter_aquarium_action_t;
typedef int lv_event_t;
typedef int lv_indev_t;
typedef struct {int x,y;} lv_point_t;
typedef struct {int x1,y1,x2,y2;} lv_area_t;
enum {ACTION_AQUARIUM_ACCEPT=1,ACTION_AQUARIUM_REJECT,STARTER_AQUARIUM_ACCEPT=3,
      STARTER_AQUARIUM_REJECT,LV_INDEV_TYPE_POINTER=1,ESP_OK=0};
static aquarium_view_t s_aqua_draw_view;
static bool s_aqua_decision_sent,fail;
enum {PAGE_MENU, PAGE_AQUARIUM};
static int s_page=PAGE_AQUARIUM;
static uint32_t current_approval=17;
static bool starter_runtime_aquarium_snapshot(aquarium_view_t *view){
 *view=s_aqua_draw_view;view->approval_generation=current_approval;return true;
}
static int prompt,*s_aqua_prompt=&prompt,target,pointer;
static unsigned attempts,last;
static lv_point_t point;
static lv_indev_t *lv_indev_get_act(void){return &pointer;}
static int lv_indev_get_type(lv_indev_t *p){assert(p==&pointer);return LV_INDEV_TYPE_POINTER;}
static void lv_indev_get_point(lv_indev_t *p,lv_point_t *out){assert(p==&pointer);*out=point;}
static void *lv_event_get_current_target(lv_event_t *e){(void)e;return &target;}
static void lv_obj_get_coords(void *t,lv_area_t *bounds){assert(t==&target);*bounds=(lv_area_t){38,119,149,166};}
static int starter_runtime_aquarium_decision(bool accept,uint32_t generation){
 assert(generation==17);attempts++;last=accept?STARTER_AQUARIUM_ACCEPT:STARTER_AQUARIUM_REJECT;
 return fail?-1:ESP_OK;
}
static void lv_label_set_text(void *p,const char *text){assert(p==&prompt&&!strcmp(text,"正在处理"));}
'''
        code+=function(source,'aqua_has_approval')+function(source,'aqua_handle_decision')+r'''
int main(void){
 lv_event_t e=0;
 assert(!aqua_handle_decision(&e,99));
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_ACCEPT)&&!attempts);
 s_aqua_draw_view.phase=AQUARIUM_PENDING;s_aqua_draw_view.approval_generation=17;
 point=(lv_point_t){150,142};
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_ACCEPT)&&!attempts);
 point=(lv_point_t){149,166};
 s_page=PAGE_MENU;
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_REJECT)&&!attempts);
 s_page=PAGE_AQUARIUM;current_approval=18;
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_REJECT)&&!attempts);
 current_approval=17;fail=true;
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_REJECT)&&attempts==1&&!s_aqua_decision_sent);
 fail=false;
 assert(aqua_handle_decision(&e,ACTION_AQUARIUM_REJECT)&&attempts==2&&last==STARTER_AQUARIUM_REJECT);
 assert(s_aqua_decision_sent&&aqua_handle_decision(&e,ACTION_AQUARIUM_ACCEPT)&&attempts==2);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'])

    def test_right_header_hit_area_is_extended_only_within_toolbar(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {int x,y;} lv_point_t;
typedef struct {int x1,y1,x2,y2;} lv_area_t;
typedef struct {const lv_point_t *point;bool res;} lv_hit_test_info_t;
typedef struct object lv_obj_t;
typedef struct {lv_obj_t *target;lv_hit_test_info_t *info;} lv_event_t;
typedef void (*callback_t)(lv_event_t *);
struct object {
    lv_obj_t *parent;
    lv_area_t area;
    callback_t hit_test;
    int flags, pad;
};
typedef int product_action_t;
typedef int lv_indev_t;
enum {AQUA_MENU_HEIGHT=39,XT_AQUA_CONTACT_PAD=24,ACTION_CONTACTS=1,ACTION_AQUARIUM_MIC,
      LV_OBJ_FLAG_SCROLLABLE=1,LV_OBJ_FLAG_CLICKABLE=2,LV_OBJ_FLAG_PRESS_LOCK=4,
      LV_OBJ_FLAG_ADV_HITTEST=8,LV_EVENT_ALL,LV_EVENT_CLICKED,
      LV_EVENT_DRAW_MAIN_END,LV_EVENT_HIT_TEST,LV_INDEV_TYPE_POINTER};
static lv_obj_t menu={.area={0,0,319,38}}, objects[4];
static unsigned used;
static lv_indev_t pointer;
static lv_point_t release;
static lv_obj_t *lv_obj_create(lv_obj_t *parent){
    lv_obj_t *object=&objects[used++];
    object->parent=parent;
    return object;
}
static lv_obj_t *lv_obj_get_parent(lv_obj_t *object){return object->parent;}
static void lv_obj_get_coords(lv_obj_t *object,lv_area_t *area){*area=object->area;}
static void lv_obj_set_pos(lv_obj_t *object,int x,int y){object->area=(lv_area_t){x,y,x,y};}
static void lv_obj_set_size(lv_obj_t *object,int width,int height){
    object->area.x2=object->area.x1+width-1;
    object->area.y2=object->area.y1+height-1;
}
static void lv_obj_set_ext_click_area(lv_obj_t *object,int pad){object->pad=pad;}
static void lv_obj_remove_style_all(lv_obj_t *object){(void)object;}
static void lv_obj_add_flag(lv_obj_t *object,int flags){object->flags|=flags;}
static void lv_obj_clear_flag(lv_obj_t *object,int flags){object->flags&=~flags;}
static void lv_obj_add_event_cb(lv_obj_t *object,callback_t cb,int event,void *data){
    (void)data;
    if(event==LV_EVENT_HIT_TEST) object->hit_test=cb;
}
static void lv_obj_remove_event_cb(lv_obj_t *object,callback_t cb){(void)object;(void)cb;}
static void lv_obj_set_style_shadow_width(lv_obj_t *object,int width,int part){
    (void)object;(void)width;(void)part;
}
static void aqua_menu_touch(lv_event_t *event){(void)event;}
static void aqua_header_click(lv_event_t *event){(void)event;}
static void aqua_mic_icon(lv_event_t *event){(void)event;}
static void on_action(lv_event_t *event){(void)event;}
static lv_obj_t *make_button(lv_obj_t *parent,const char *text,int x,int y,int w,int h,int a){
    (void)text;(void)a;
    lv_obj_t *button=lv_obj_create(parent);
    lv_obj_set_pos(button,x,y);lv_obj_set_size(button,w,h);
    return button;
}
static lv_indev_t *lv_indev_get_act(void){return &pointer;}
static int lv_indev_get_type(lv_indev_t *input){(void)input;return LV_INDEV_TYPE_POINTER;}
static void lv_indev_get_point(lv_indev_t *input,lv_point_t *point){(void)input;*point=release;}
static lv_obj_t *lv_event_get_current_target(lv_event_t *event){return event->target;}
static lv_hit_test_info_t *lv_event_get_hit_test_info(lv_event_t *event){return event->info;}
static bool lv_obj_hit_test(lv_obj_t *object,const lv_point_t *point){
    lv_area_t a=object->area;
    int pad=object->pad;
    if(!(object->flags&LV_OBJ_FLAG_CLICKABLE) ||
       point->x<a.x1-pad || point->x>a.x2+pad || point->y<a.y1-pad || point->y>a.y2+pad)
        return false;
    lv_hit_test_info_t info={point,true};
    lv_event_t event={object,&info};
    if(object->flags&LV_OBJ_FLAG_ADV_HITTEST) object->hit_test(&event);
    return info.res;
}
'''
        overlay = (ROOT / 'platforms/common/include/xiaotai_lv_aquarium.inc').read_text()
        code += function(overlay, 'aqua_header_hit_test')
        code += function(overlay, 'xt_aqua_hit') + function(overlay, 'xt_aqua_visual')
        code += function(source, 'aqua_header_button') + function(source, 'aqua_released_inside') + r'''
static bool released(lv_obj_t *target,int x,int y){
    lv_event_t event={.target=target};
    release=(lv_point_t){x,y};
    return aqua_released_inside(&event);
}
int main(void){
    lv_obj_t *contact=aqua_header_button(&menu,ACTION_CONTACTS);
    lv_obj_t *mic=aqua_header_button(&menu,ACTION_AQUARIUM_MIC);
    assert(released(contact,198,0) && released(contact,319,38));
    assert(!released(contact,197,20) && !released(contact,250,39));
    assert(released(mic,250,38) && released(mic,319,0));
    assert(!released(mic,249,20) && !released(mic,250,39));
    assert(!released(mic,300,-1) && !released(mic,320,0));
}
'''
        run_c(code)

    def test_water_tap_blocks_pending_visits_and_uses_canvas_coordinates(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        code='''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include "xiaotai_aquarium.h"
typedef int lv_event_t;
typedef struct {int x,y;} lv_point_t;
typedef struct {int x1,y1,x2,y2;} lv_area_t;
typedef int lv_indev_t;
static aquarium_phase_t phase;
static aquarium_view_t s_aqua_draw_view;
static struct {bool departing;} s_aqua_entry;
static unsigned feeds;
static uint16_t x,y;
static lv_point_t point;
static bool visible=true,have_pointer=true;
static int object,pointer;
static bool starter_runtime_aquarium_snapshot(aquarium_view_t*v){v->phase=phase;return visible;}
static void *lv_event_get_target(lv_event_t*e){(void)e;return &object;}
static void lv_obj_get_coords(void*o,lv_area_t*a){assert(o==&object);*a=(lv_area_t){8,39,311,230};}
static lv_indev_t *lv_indev_get_act(void){return have_pointer?&pointer:0;}
static void lv_indev_get_point(lv_indev_t*i,lv_point_t*p){assert(i==&pointer);*p=point;}
static int starter_runtime_aquarium_feed_at(uint16_t a,uint16_t b){feeds++;x=a;y=b;return 0;}
'''
        code+=function(source,'aqua_water_touch')
        code+='''
int main(void){
 lv_event_t event=0;point=(lv_point_t){311,230};
 phase=AQUARIUM_PENDING;aqua_water_touch(&event);assert(!feeds);
 phase=AQUARIUM_CONNECTING;aqua_water_touch(&event);assert(!feeds);
 phase=AQUARIUM_ACTIVE;aqua_water_touch(&event);assert(feeds==1&&x==65535&&y==65535);
 phase=AQUARIUM_HOME;point=(lv_point_t){8,39};
 s_aqua_draw_view.phase=AQUARIUM_PENDING;aqua_water_touch(&event);assert(feeds==1);
 s_aqua_draw_view.phase=AQUARIUM_HOME;aqua_water_touch(&event);
 assert(feeds==2&&!x&&!y);
 point.x=7;aqua_water_touch(&event);assert(feeds==2);
 point.x=8;visible=false;aqua_water_touch(&event);assert(feeds==2);
 visible=true;have_pointer=false;aqua_water_touch(&event);assert(feeds==2);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'])

    def test_aquarium_draw_retains_fish_outline_and_sparse_plants(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        product=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_product.c').read_text()
        frame_ms=int(re.search(r"lv_timer_create\(aqua_ui_timer,\s*(\d+)",product).group(1))
        code='''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai_aquarium.h"
typedef int lv_event_t;
typedef uint32_t lv_color_t;
typedef struct{int x1,y1,x2,y2;}lv_area_t;
typedef struct{const lv_area_t *clip_area;}lv_draw_ctx_t;
typedef struct{int x,y;}lv_point_t;
typedef struct{int dir;struct{lv_color_t color;}stops[2];}lv_grad_dsc_t;
typedef struct{int bg_opa,border_width,radius,border_opa;uint32_t bg_color,border_color;lv_grad_dsc_t bg_grad;}lv_draw_rect_dsc_t;
typedef struct{uint32_t color;const void*font;int align;}lv_draw_label_dsc_t;
typedef struct{uint32_t color;int width,opa;}lv_draw_line_dsc_t;
#define LV_OPA_COVER 255
#define LV_GRAD_DIR_NONE 0
#define LV_GRAD_DIR_VER 1
#define LV_RADIUS_CIRCLE 999
#define LV_TEXT_ALIGN_CENTER 1
#define LV_MAX(a,b) ((a)>(b)?(a):(b))
#define LV_MIN(a,b) ((a)<(b)?(a):(b))
#define LV_CLAMP(lo,v,hi) LV_MAX(lo,LV_MIN(v,hi))
static aquarium_view_t s_aqua_draw_view;static unsigned triangles,lines,leaves,legacy_leaves,ribbon_lines,water_gradients;
static const lv_area_t full_clip={0,0,303,191},upper_clip={0,0,303,58};
static lv_draw_ctx_t draw_context={&full_clip};
static int fish_left;
static unsigned caustic_lines;
static unsigned fish_edges,dots;
static lv_draw_ctx_t *lv_event_get_draw_ctx(lv_event_t*e){(void)e;return &draw_context;}
static void *lv_event_get_target(lv_event_t*e){return e;}
static void lv_obj_get_coords(void*o,lv_area_t*a){(void)o;*a=(lv_area_t){0,0,303,191};}
static void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t*d){memset(d,0,sizeof(*d));}
static uint32_t lv_color_hex(uint32_t c){return c;}
static lv_color_t lv_color_white(void){return 0xffffff;}
static lv_color_t lv_color_black(void){return 0;}
static lv_color_t lv_color_mix(lv_color_t tint,lv_color_t base,int ratio){
 (void)ratio;return tint==0x35a877||tint==0x799499?tint:base;
}
static void lv_draw_rect(void*c,void*d,const lv_area_t*a){
 (void)c;assert(a->x1<=a->x2&&a->y1<=a->y2);
 lv_draw_rect_dsc_t *style=d;
 if(style->bg_grad.dir==LV_GRAD_DIR_VER)water_gradients++;
 if(a->x1==a->x2&&a->y1==a->y2&&style->bg_color!=0xf0b54c)dots++;
 if(style->bg_color==0xf0b54c&&a->x2-a->x1==32)fish_left=a->x1;
}
static void lv_draw_triangle(void*c,void*d,const lv_point_t*p){
 (void)c;assert((p[1].x-p[0].x)*(p[2].y-p[0].y)-(p[1].y-p[0].y)*(p[2].x-p[0].x));
 uint32_t color=((lv_draw_rect_dsc_t*)d)->bg_color;
 if(color==0x35a877)leaves++;
 else if(color==0x799499)legacy_leaves++;
 else triangles++;
}
static void lv_draw_polygon(void*c,void*d,const lv_point_t*p,uint16_t count){
 assert(count==4&&p[0].y==p[1].y&&p[2].y==p[3].y&&p[2].y<p[1].y);
 lv_draw_triangle(c,d,p);
}
static void lv_draw_line_dsc_init(lv_draw_line_dsc_t*d){memset(d,0,sizeof(*d));}
static void lv_draw_line(void*c,void*d,const void*a,const void*b){
 (void)c;const lv_draw_line_dsc_t *line=d;
 const lv_point_t *from=a,*to=b;
 if(line->color==0x79bbc4){assert(line->width==1&&line->opa<=42);caustic_lines++;}
 else if(line->color==0xf0b54c){
  assert(line->width==1);
  fish_edges++;
  fish_left=LV_MIN(fish_left,LV_MIN(from->x,to->x));
 }else if(line->width==1)ribbon_lines++;else lines++;
}
static void lv_draw_label_dsc_init(lv_draw_label_dsc_t*d){memset(d,0,sizeof(*d));}
static const void*product_ui_font(void){return 0;}
static void lv_draw_label(void*c,void*d,void*a,const char*t,void*h){
 (void)c;(void)d;(void)a;(void)h;assert(!strcmp(t,"我")||!strcmp(t,"客人"));
}
enum {PAGE_AQUARIUM=1};
static int s_page=PAGE_AQUARIUM,object;
static int *s_aqua_canvas=&object;
static aquarium_view_t s_aqua_latest_view,runtime_view;
static bool s_aqua_interpolation_ready;
static uint16_t s_aqua_from[4],s_aqua_to[4];
static int64_t s_aqua_motion_ms,now;
static uint64_t s_aqua_grass_ms;
static unsigned invalidations,dirty_count;
static lv_area_t dirty[32];
static bool covers(int x,int y){
 for(unsigned i=0;i<dirty_count;i++)
  if(dirty[i].x1<=x&&dirty[i].x2>=x&&dirty[i].y1<=y&&dirty[i].y2>=y)return true;
 return false;
}
static void lv_obj_invalidate_area(void*o,const lv_area_t*area){
 assert(o==&object&&dirty_count<32);dirty[dirty_count++]=*area;
}
static bool starter_runtime_aquarium_snapshot(aquarium_view_t*view){*view=runtime_view;return true;}
static int64_t monotonic_ms(void){return now;}
static void aqua_refresh_controls(void){}
static void aqua_menu_visibility(void){}
static int64_t s_aqua_menu_deadline;
static bool s_aqua_menu_held;
typedef struct {struct {int state;} proc;} lv_indev_t;
#define LV_INDEV_TYPE_POINTER 1
#define LV_INDEV_STATE_PRESSED 1
static lv_indev_t *lv_indev_get_next(lv_indev_t *old){(void)old;return NULL;}
static int lv_indev_get_type(lv_indev_t *input){(void)input;return LV_INDEV_TYPE_POINTER;}
static void lv_indev_wait_release(lv_indev_t *input){(void)input;}
static void *s_aqua_prompt,*s_aqua_reject_button,*s_aqua_accept_button;
static bool s_aqua_decision_sent;
#define LV_STATE_PRESSED 1
static void lv_obj_clear_state(void *obj,int state){(void)obj;(void)state;}
static void lv_label_set_text(void *obj,const char *text){(void)obj;(void)text;}
static void *lv_scr_act(void){return &object;}
static void lv_obj_invalidate(void*o){assert(o==&object);invalidations++;}
'''
        code+='typedef struct {lv_point_t centre;uint8_t opacity;} aqua_bubble_t;\n'
        code+=source[source.index('enum { AQUA_CAUSTIC_MS'):source.index('static lv_area_t aqua_caustic_box')]
        code+=''.join(function(source,name) for name in ('aqua_px','aqua_oval','aqua_blade_sin'))
        code+=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_pose.inc').read_text()
        code+=''.join(function(source,name) for name in
                     ('aqua_blade_bend','aqua_blade_pose','aqua_plant',
                      'aqua_element_box','aqua_plant_extent','aqua_plant_time','aqua_habitat',
                      'aqua_caustic_box','aqua_caustic_count','aqua_caustics',
                       'aqua_bubble_draw','aqua_bottom_bubble','aqua_invalidate_bubble',
                      'aqua_fish_outline','aqua_fish_caption','aqua_fish_radius','aqua_fish_extent','aqua_feed_position','aqua_invalidate_feed','aqua_pellet_opacity','aqua_draw',
                      'aqua_lerp','aqua_menu_expired','aqua_waiting',
                      'aqua_follow_position','aqua_presentation_view','aqua_has_approval',
                      'aqua_wait_pointer_release','aqua_ui_refresh'))
        code+=f'\n#define FRAME_MS {frame_ms}\n'
        code+='''
static void trace_motion(bool remote, unsigned *largest, unsigned *turns){
 static const uint16_t intervals[]={170,220,185,225,200};
 now+=500;s_aqua_interpolation_ready=false;
 runtime_view.phase=remote?AQUARIUM_ACTIVE:AQUARIUM_HOME;
 runtime_view.visit_generation=0;
 runtime_view.visiting=remote;
 runtime_view.remote_motion=remote;
 runtime_view.fish_count=remote?2:1;
 runtime_view.positions[0]=22000;runtime_view.positions[2]=42000;
 aqua_ui_refresh();
 unsigned updates=0,next_sample=0,moving=0,stopped=0,longest_stop=0;
 int previous_x[2]={aqua_px(22000,304),aqua_px(42000,304)};
 int previous_face[2]={s_aqua_pose[0].facing,s_aqua_pose[1].facing};
 for(unsigned elapsed=FRAME_MS;elapsed<2500;elapsed+=FRAME_MS){
  while(next_sample<=elapsed){
   int x=next_sample<900 ? 22000+(int)next_sample*5
     : (next_sample<1600 ? 26500+(updates%2?100:-100)
       : 26500-(int)(next_sample-1600)*5);
   runtime_view.positions[0]=(uint16_t)x;runtime_view.positions[2]=(uint16_t)(64000-x);
   next_sample+=remote?intervals[updates%5]:40;updates++;
  }
  now+=FRAME_MS;dirty_count=0;aqua_ui_refresh();
  int step0=0;
  for(unsigned fish=0;fish<runtime_view.fish_count;fish++){
   int x=aqua_px(s_aqua_draw_view.positions[2*fish],304);
   int step=abs(x-previous_x[fish]);previous_x[fish]=x;
   if((unsigned)step>*largest)*largest=(unsigned)step;
   if(elapsed>=400&&previous_face[fish]!=s_aqua_pose[fish].facing)(*turns)++;
   previous_face[fish]=s_aqua_pose[fish].facing;
   if(!fish)step0=step;
  }
  if(step0){moving++;stopped=0;}else if(++stopped>longest_stop)longest_stop=stopped;
 }
 printf("%s replay: frame=%ums moving_frames=%u max_x_step=%upx longest_still=%ums flips=%u\\n",
        remote?"visitor":"local",FRAME_MS,moving,*largest,longest_stop*FRAME_MS,*turns);
}
static void check_delayed_snapshot_handoff(void){
 aquarium_scene_t home;
 aquarium_default_scene(&home,"local-fish",81);
 aquarium_t core;
 aquarium_init(&core,&home,NULL);
 aquarium_tick(&core,(uint32_t)now);
 aquarium_view(&core,&runtime_view);
 s_aqua_interpolation_ready=false;
 dirty_count=0;aqua_ui_refresh();
 assert(aquarium_incoming(&core,"peer","visit",true));
 aquarium_view(&core,&runtime_view);
 runtime_view.phase=AQUARIUM_CONNECTING;
 unsigned before=s_aqua_draw_view.positions[0];
 unsigned travel=0;
 /* Retain a single actor publication while LVGL advances its clock. */
 for(unsigned i=0;i<28;i++){
  now+=FRAME_MS;dirty_count=0;aqua_ui_refresh();
  unsigned x=s_aqua_draw_view.positions[0];
  travel+=(unsigned)abs((int)x-(int)before);
  before=x;
 }
 assert(travel>1300&&s_aqua_draw_view.fish_count==1);
 lv_area_t water={0,0,303,191};
 int previous_x,previous_y;
 aqua_display_position(&s_aqua_draw_view,&water,0,&previous_x,&previous_y);
 aquarium_default_scene(&runtime_view.scene,"remote-fish",32);
 runtime_view.scene.background=0x562841;
 runtime_view.phase=AQUARIUM_ACTIVE;runtime_view.remote_motion=true;
 runtime_view.fish[0]=runtime_view.scene.fish;runtime_view.fish[1]=home.fish;
 runtime_view.fish_count=2;runtime_view.visit_generation=77;runtime_view.approval_generation=0;
 runtime_view.positions[0]=29000;runtime_view.positions[1]=26000;
 runtime_view.positions[2]=52000;runtime_view.positions[3]=48000;
 unsigned home_frames=0,host_frames=0;
 for(unsigned i=0;i<210;i++){
  now+=FRAME_MS;dirty_count=0;aqua_ui_refresh();
  const aquarium_view_t *view=&s_aqua_draw_view;
  unsigned own=view->remote_motion?1:0;
  int x,y;
  aqua_display_position(view,&water,own,&x,&y);
  assert(!strcmp(view->fish[own].id,home.fish.id));
  if(!view->remote_motion){
   assert(!host_frames&&view->fish_count==1&&view->scene.background==home.background);
   assert(abs(x-previous_x)+abs(y-previous_y)<8*16);
   home_frames++;
  }else{
   int resident_x,resident_y;
   aqua_display_position(view,&water,0,&resident_x,&resident_y);
   assert(home_frames>3&&view->fish_count==2&&view->scene.background==0x562841);
   assert(!strcmp(view->fish[0].id,"remote-fish")&&resident_x>0&&resident_x<304*16);
   if(!host_frames){
    assert(previous_x<=-48*16||previous_x>=(304+48)*16);
    assert(x<=-48*16||x>=(304+48)*16);
   }else assert(abs(x-previous_x)+abs(y-previous_y)<12*16);
   host_frames++;
  }
  previous_x=x;previous_y=y;
 }
 assert(home_frames>3&&host_frames>40);
 assert(s_aqua_draw_view.positions[2]==52000&&s_aqua_draw_view.positions[3]==48000);
 /* A page repaint during this visit must not replay the second fish's entry. */
 s_aqua_interpolation_ready=false;
 now+=FRAME_MS;dirty_count=0;aqua_ui_refresh();
 now+=FRAME_MS;dirty_count=0;aqua_ui_refresh();
 assert(!s_aqua_entry.playing&&s_aqua_entry.generation==77);
}
int main(void){
 aquarium_default_scene(&s_aqua_draw_view.scene,"host",1);
 s_aqua_draw_view.fish[0]=s_aqua_draw_view.scene.fish;s_aqua_draw_view.fish_count=1;
 s_aqua_draw_view.positions[0]=32000;s_aqua_draw_view.positions[1]=32000;lv_event_t e=0;
 fish_left=1000;aqua_draw(&e);
 assert(water_gradients==1&&fish_edges==8&&dots>0&&ribbon_lines>0);
 assert(triangles==0&&leaves==0&&legacy_leaves==0&&lines>0&&caustic_lines==6);
 s_aqua_draw_view.visiting=true;
 caustic_lines=0;aqua_draw(&e);assert(caustic_lines==3);
 s_aqua_draw_view.visiting=false;
 draw_context.clip_area=&upper_clip;dots=0;ribbon_lines=0;aqua_draw(&e);
 assert(dots==0&&ribbon_lines==0);
 draw_context.clip_area=&full_clip;fish_edges=0;
 for(unsigned i=0;i<8;i++)s_aqua_draw_view.fish[0].outline[i]=s_aqua_draw_view.scene.fish.outline[7-i];
 aqua_draw(&e);assert(fish_edges==8&&triangles==0);
 memset(s_aqua_draw_view.fish[0].outline,0,sizeof(s_aqua_draw_view.fish[0].outline));
 fish_edges=0;aqua_draw(&e);assert(triangles==0&&fish_edges==0);

 runtime_view=s_aqua_draw_view;runtime_view.fish[0]=runtime_view.scene.fish;
 aqua_ui_refresh();fish_left=1000;aqua_draw(&e);int initial_left=fish_left;
 /* Simulation publishes a new target on every LVGL timer tick. */
 for(unsigned frame=1;frame<=12;frame++){
  now=(int64_t)frame*50;runtime_view.positions[0]=(uint16_t)(32000+frame*1500);
  dirty_count=0;aqua_ui_refresh();fish_left=1000;aqua_draw(&e);
 }
 assert(invalidations==1&&dirty_count>0&&fish_left>initial_left+30);
 assert(covers(fish_left+18,61)&&covers(fish_left+18,96));
 dirty_count=0;runtime_view.feed_visible=true;runtime_view.feed_point=(aquarium_point_t){65535,0};
 aqua_ui_refresh();assert(covers(303,0));
 dirty_count=0;runtime_view.feed_visible=false;aqua_ui_refresh();assert(covers(303,0));
 now+=250;aqua_ui_refresh();fish_left=1000;aqua_draw(&e);
 assert(abs(fish_left-(aqua_px(runtime_view.positions[0],304)-18))<=2);
 runtime_view.phase=AQUARIUM_ACTIVE;runtime_view.fish_count=2;runtime_view.visit_generation=23;
 runtime_view.visiting=true;
 runtime_view.fish[1]=runtime_view.fish[0];runtime_view.positions[2]=16000;
 runtime_view.positions[3]=32000;
 now+=50;aqua_ui_refresh();assert(s_aqua_draw_view.positions[2]==16000&&invalidations==2);
 runtime_view.scene.background^=0x010000U;aqua_ui_refresh();assert(invalidations==3);
 assert(s_aqua_pose[0].facing==s_aqua_pose[1].facing);
 unsigned local_jump=0,remote_jump=0,local_turns=0,remote_turns=0;
 trace_motion(false,&local_jump,&local_turns);trace_motion(true,&remote_jump,&remote_turns);
 fflush(stdout);
 assert(FRAME_MS<=34&&local_jump<=2&&remote_jump<=2&&local_turns==1&&remote_turns==2);
 check_delayed_snapshot_handoff();
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_cruise_pose_glides_and_turns_without_mirroring(self):
        directory=ROOT/'platforms/esp-idf/components/starter_product/src'
        source=(directory/'starter_aquarium_ui.inc').read_text()
        code=r'''
#include <assert.h>
#include <stdint.h>
#include "xiaotai_aquarium.h"
#define LV_MIN(a,b) ((a)<(b)?(a):(b))
#define LV_MAX(a,b) ((a)>(b)?(a):(b))
#define LV_CLAMP(lo,v,hi) LV_MAX(lo,LV_MIN(v,hi))
typedef struct {int x,y;} lv_point_t;
typedef struct {int x1,y1,x2,y2;} lv_area_t;
'''
        code+=function(source,'aqua_blade_sin')
        code+=(directory/'starter_aquarium_pose.inc').read_text()
        code+=r'''
int main(void){
 assert(s_aqua_pose[0].phase==0&&!s_aqua_entry.playing);
 aqua_pose_t types[4]={{.facing=1},{.facing=1},{.facing=1},{.facing=1}};
 for(unsigned i=0;i<4;i++)aqua_pose_step(&types[i],22,-13,33,i);
 for(unsigned i=0;i<4;i++)
  for(unsigned j=0;j<i;j++)assert(types[i].phase!=types[j].phase);
 aqua_pose_t fish={.facing=1};
 for(int i=0;i<20;i++)aqua_pose_step(&fish,22,-13,33,0);
 assert(fish.effort>450&&fish.pitch<-130&&fish.yaw==0);
 for(int i=0;i<20;i++)aqua_pose_step(&fish,(i%2?-1:1)*6,0,33,0);
 assert(fish.facing==1&&fish.effort<128&&aqua_abs(fish.pitch)<16);
 uint16_t phase=fish.phase;
 for(int i=0;i<20;i++)aqua_pose_step(&fish,0,0,33,0);
 assert(fish.phase==phase);
 bool flank=false;
 int head_before=18;
 for(int i=0;i<24;i++){
  aqua_pose_step(&fish,-18,14,33,0);
  int head=aqua_fish_point(&fish,0,0,18,0,0).x;
  assert(aqua_abs(head-head_before)<=5);head_before=head;
  if(aqua_abs(head)<5)flank=true;
 }
 assert(flank&&fish.facing==-1&&fish.yaw==32768&&fish.pitch>130&&head_before<-12);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'])

    def test_render_interpolation_is_bounded_and_independent(self):
        source=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        run_c('#include <stdint.h>\n#include <assert.h>\n'+function(source,'aqua_lerp')+'''
int main(void){
 assert(aqua_lerp(0,65535,0,75)==0);assert(aqua_lerp(0,65535,75,75)==65535);
 assert(aqua_lerp(65535,0,110,220)==32768);assert(aqua_lerp(0,65535,999,220)==65535);
}
''')

    def test_unpaired_visit_keeps_matching_ordinary_audio(self):
        directory=ROOT/'platforms/esp-idf/components/starter_runtime/src'
        source=(directory/'starter_aquarium.inc').read_text()
        runtime=(directory/'starter_runtime.c').read_text()
        self.assertNotIn('starter_media_set_microphone_muted',
                         function(runtime,'subscribe_device_call_media'))
        tick=function(source,'aqua_tick')
        fallback=tick[tick.index('if (aqua_voice_only_due(now))'):tick.index('aqua_motion_event_t motion;')]
        fallback=fallback.replace('ESP_LOGI(TAG,"aquarium solo-active started; default visitor fish active");','(void)0;')
        code=r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_aquarium.h"
#define STARTER_RUNTIME_CALL_ACTIVE 8
static bool s_call_wechat,s_call_video,s_aqua_open;
static int state=STARTER_RUNTIME_CALL_ACTIVE;
static int session_state(void){return state;}
static char s_call_room_id[65]="room";
static unsigned hangups;
static aquarium_t s_aqua;
static int call(aquarium_call_action_t action,const char *peer,const char *room,void *ctx)
{
    (void)peer;(void)room;(void)ctx;hangups+=action==AQUARIUM_HANGUP;return 0;
}
'''
        code+=function(source,'aqua_voice_only_due')
        code+='static void fallback(uint32_t now){'+fallback+'}\n'
        code+=r'''
int main(void){
 const aquarium_port_t port={.call=call};
 for (unsigned host=0;host<2;host++) {
     aquarium_init(&s_aqua,NULL,&port);
     if(host){
         assert(aquarium_incoming(&s_aqua,"peer","room",true));
         assert(aquarium_decide(&s_aqua,true));
     }else assert(aquarium_request(&s_aqua,"peer","room",true));
     aquarium_connected(&s_aqua,37);
     s_aqua_open=true;
     fallback(s_aqua.last_rx+1499);
     assert(s_aqua_open&&s_aqua.phase==AQUARIUM_CONNECTING);
     strcpy(s_call_room_id,"other");
     fallback(s_aqua.last_rx+1500);
     assert(s_aqua_open&&s_aqua.phase==AQUARIUM_CONNECTING);
     strcpy(s_call_room_id,"room");
     fallback(s_aqua.last_rx+1500);
     assert(s_aqua_open&&s_aqua.phase==AQUARIUM_ACTIVE&&s_aqua.solo_call&&s_aqua.guest_known);
     /* Solo active must keep 2 fish and never hang up even with zero peer AQV1 packets. */
     aquarium_tick(&s_aqua,15000);
     aquarium_view_t view;
     aquarium_view(&s_aqua,&view);
     assert(s_aqua_open&&s_aqua.phase==AQUARIUM_ACTIVE&&view.fish_count==2&&view.visiting&&!hangups);
     assert(session_state()==STARTER_RUNTIME_CALL_ACTIVE);
     /* Cleanly detaches without hanging up when transitioning to video call. */
     aquarium_detach_keep_call(&s_aqua);
     assert(s_aqua.phase==AQUARIUM_HOME&&!s_aqua.solo_call&&!hangups);
 }
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_existing_device_call_actions_are_reused(self):
        source=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        code='''
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef enum {AQUARIUM_DIAL,AQUARIUM_ACCEPT,AQUARIUM_REJECT,AQUARIUM_HANGUP} aquarium_call_action_t;
#define STARTER_RUNTIME_CALL_CONNECTING 2
static char s_call_peer_id[65]="guest";static unsigned dialed,accepted,rejected,hung,published;
static int state=2;
static void aqua_publish(void){published++;}
static int aqua_contact_index(const char*p){return !strcmp(p,"guest")?3:-1;}
static void dial_contact(uint8_t i,bool video){assert(i==3&&!video);dialed++;}
static int session_state(void){return state;}
static void accept_call(void){accepted++;}
static void reject_or_hangup_call(bool reject){if(reject)rejected++;else hung++;}
'''
        code+=function(source,'aqua_call')
        code+='''
int main(void){
 assert(aqua_call(AQUARIUM_DIAL,"guest","request",0)==0&&dialed==1);
 assert(aqua_call(AQUARIUM_DIAL,"not-contact","request",0)<0&&dialed==1);
 assert(aqua_call(AQUARIUM_ACCEPT,"other","visit",0)<0&&accepted==0);
 assert(aqua_call(AQUARIUM_ACCEPT,"guest","visit",0)==0&&accepted==1);
 aqua_call(AQUARIUM_REJECT,"guest","visit",0);assert(rejected==1);
 aqua_call(AQUARIUM_HANGUP,"guest","visit",0);assert(hung==1);
}
'''
        run_c(code)

    def test_command_admission_and_local_microphone_gate(self):
        source=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        code='''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define AQUARIUM_COMMAND 0x18000U
#define AQUARIUM_PACKET_MAX 512U
#define STARTER_TIRTC_CALL 4
static unsigned sends,mutes;static bool muted,uplink=true;static int mode=4;static size_t queued;
static int starter_tirtc_mode(void){return mode;}
static size_t starter_tirtc_send_buffer_used(void){return queued;}
static int starter_tirtc_send_command(uint32_t c,const void*p,uint32_t n){assert(c==AQUARIUM_COMMAND&&p);sends++;return n;}
static void starter_media_set_uplink_enabled(bool enabled){uplink=enabled;}
static void starter_media_set_microphone_muted(bool m){muted=m;mutes++;}
enum {AQUARIUM_HOME,AQUARIUM_CONNECTING,AQUARIUM_ACTIVE};
static struct {int phase;bool linked;} s_aqua;
static bool s_aqua_mic_owned,s_aqua_saved_mute;
'''
        code+=function(source,'aqua_send')+function(source,'aqua_mic')
        code+='''
int main(void){
 assert(aqua_send(AQUARIUM_COMMAND,"data",4,0)==4 && sends==1);
 mode=0;assert(aqua_send(AQUARIUM_COMMAND,"data",4,0)<0 && sends==1);
 mode=4;queued=8193;assert(aqua_send(AQUARIUM_COMMAND,"data",4,0)<0);
 queued=0;assert(aqua_send(AQUARIUM_COMMAND,"data",513,0)<0);
 assert(aqua_send(0,"data",4,0)<0);
 s_aqua.phase=AQUARIUM_CONNECTING;s_aqua.linked=true;
 aqua_mic(false,0);assert(mutes==0);
 s_aqua.phase=AQUARIUM_ACTIVE;
 aqua_mic(false,0);assert(muted&&mutes==1);
 aqua_mic(true,0);assert(!muted&&mutes==2);
 s_aqua.linked=false;s_aqua_saved_mute=false;
 aqua_mic(false,0);assert(!muted&&mutes==3&&!uplink);
}
'''
        run_c(code)

    def test_connected_call_first_frame_survives_captured_dispatch_wait(self):
        app = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_script_app.c').read_text()
        run_c(r'''
#include <assert.h>
#include "xiaotai_script_engine.h"
''' + ''.join(function(app, name) for name in
              ('scene_startup_wait_us', 'scene_startup_worker_deadline', 'scene_startup_retry_allowed')) + r'''
static bool publishes(bool active_call, uint64_t dispatched, uint64_t prepared, uint64_t observed)
{
    const uint64_t wall_budget = scene_startup_wait_us(active_call);
    return prepared < scene_startup_worker_deadline(0, dispatched, wall_budget) &&
           observed < wall_budget;
}
int main(void)
{
    /* Device-clock offsets from build.296, caller and callee respectively. */
    assert(publishes(true, 103300, 158212, 241771));
    assert(publishes(true, 137650, 175749, 263412));
    assert(!publishes(false, 103300, 158212, 241771));
    assert(!publishes(true, 100000, 250000, 260000));
    assert(!publishes(true, 299900, 300000, 300000));
    assert(!publishes(true, 130000, 190000, 300000));
    /* On the reversed physical call, a cold asset load expired. One fresh
     * start is allowed without changing the first execution deadline. */
    assert(scene_startup_retry_allowed(true, false, LUA_APP_EXPIRED, false));
    assert(scene_startup_retry_allowed(true, false, LUA_APP_OK, true));
    assert(!scene_startup_retry_allowed(true, true, LUA_APP_EXPIRED, false));
    assert(!scene_startup_retry_allowed(true, false, LUA_APP_CPU_TIME, true));
    assert(!scene_startup_retry_allowed(true, false, LUA_APP_INVALID, true));
    assert(!scene_startup_retry_allowed(false, false, LUA_APP_EXPIRED, false));
}
''', include_dirs=[ROOT / 'product/include'])

    def test_aquarium_cold_start_retries_only_its_call_scope_changes(self):
        app = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_script_app.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
typedef enum {
    STARTER_RUNTIME_WAITING, STARTER_RUNTIME_AI_ACTIVE, STARTER_RUNTIME_CALL_INCOMING,
    STARTER_RUNTIME_CALL_CONNECTING, STARTER_RUNTIME_CALL_ACTIVE,
} starter_runtime_state_t;
''' + ''.join(function(app, name) for name in
              ('scene_startup_call_state', 'scene_startup_call_scope_changed')) + r'''
int main(void)
{
    /* 31201's first dial was retired by the cloud before its frame could publish. */
    assert(scene_startup_call_scope_changed(STARTER_RUNTIME_CALL_CONNECTING, 2,
                                           STARTER_RUNTIME_WAITING, 2));
    /* A cold callee may accept while its waiting-page frame is preparing. */
    assert(scene_startup_call_scope_changed(STARTER_RUNTIME_WAITING, 1,
                                           STARTER_RUNTIME_CALL_CONNECTING, 2));
    assert(scene_startup_call_scope_changed(STARTER_RUNTIME_WAITING, 1,
                                           STARTER_RUNTIME_CALL_ACTIVE, 2));
    assert(scene_startup_call_scope_changed(STARTER_RUNTIME_CALL_CONNECTING, 2,
                                           STARTER_RUNTIME_CALL_ACTIVE, 2));
    /* A hot callee with no transition needs no cold retry. */
    assert(!scene_startup_call_scope_changed(STARTER_RUNTIME_CALL_ACTIVE, 2,
                                            STARTER_RUNTIME_CALL_ACTIVE, 2));
    assert(!scene_startup_call_scope_changed(STARTER_RUNTIME_CALL_CONNECTING, 2,
                                            STARTER_RUNTIME_CALL_ACTIVE, 3));
    assert(!scene_startup_call_scope_changed(STARTER_RUNTIME_WAITING, 1,
                                            STARTER_RUNTIME_CALL_ACTIVE, 4));
    assert(!scene_startup_call_scope_changed(STARTER_RUNTIME_CALL_CONNECTING, 2,
                                            STARTER_RUNTIME_AI_ACTIVE, 3));
}
''')

    def test_speech_levels_follow_the_viewer_and_peer_fish(self):
        ui = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        run_c(r'''
#include <assert.h>
#include "xiaotai_aquarium.h"
#include "xiaotai_lua_app.h"
static aquarium_view_t s_aqua_latest_view;
''' + function(ui, 'aqua_script_present_words') + r'''
int main(void)
{
    lua_app_checkpoint_t words={0};
    s_aqua_latest_view=(aquarium_view_t){
        .phase=AQUARIUM_ACTIVE,.visit_generation=7,.mic_enabled=true,.speaking={250,42},
    };
    aqua_script_present_words(&words);
    assert(words.words[59]==250 && words.words[60]==42);
    s_aqua_latest_view.standard_role=AQUARIUM_STANDARD_GUEST;
    aqua_script_present_words(&words);
    assert(words.words[59]==250 && words.words[60]==42);
    s_aqua_latest_view.remote_motion=true; /* Original visit protocol orders the host first. */
    aqua_script_present_words(&words);
    assert(words.words[59]==42 && words.words[60]==250);
    s_aqua_latest_view.mic_enabled=false;
    aqua_script_present_words(&words);
    assert(!words.words[59] && words.words[60]==250);
    s_aqua_latest_view.visit_generation=0;
    aqua_script_present_words(&words);
    assert(!words.words[59] && !words.words[60]);
}
''', include_dirs=[ROOT / 'product/include'])

    def test_lua_only_boot_uses_bundled_checkpoint_with_previous_valid_install(self):
        app = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_script_app.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define CONFIG_STARTER_AQUARIUM_LUA_ONLY 1
#define ESP_OK 0
#define SHA2_256 0
#define APP_PACKAGE_MAX 32
#define ESP_LOGI(...)
typedef enum {SCRIPT_COMPANION} starter_script_route_t;
typedef unsigned nvs_handle_t;
typedef struct {
    unsigned engine, entry, revision, permissions, expanded_length;
    size_t length;
    bool builtin_bytecode;
    char id[7];
    const char *source;
} lua_app_package_t, app_package_t;
typedef struct {unsigned generation; size_t size; uint8_t digest[32], bytes[32];} script_record_t;
static script_record_t slots[2], s_cached[1], s_upload;
static unsigned s_max_generation[1], s_slot[1];
static const char *package_keys[1][2] = {{"slot0", "slot1"}};
static const uint8_t aquarium_default_start[] = {1};
#define aquarium_default_end (aquarium_default_start + 1)
static const uint8_t checkpoint_package_start[] = {6, 42};
#define checkpoint_package_end (checkpoint_package_start + 2)
static bool script_host_parse(app_package_t *app, const uint8_t *bytes, size_t size)
{
    *app = (app_package_t){.engine=1,.entry=1,.revision=bytes[0],.permissions=7,
                          .length=size,.id="aquarm",.source=(const char *)bytes};
    return size > 0;
}
#define parse script_host_parse
static void esp_sha(int algorithm, const uint8_t *bytes, size_t size, uint8_t digest[32])
{
    (void)algorithm;
    memset(digest, 0, 32);
    digest[0] = size == 2 ? bytes[1] : bytes[0];
}
static int nvs_get_blob(nvs_handle_t handle, const char *key, void *bytes, size_t *size)
{
    (void)handle;
    const script_record_t *slot = &slots[!strcmp(key,"slot1")];
    if (!slot->generation) return 1;
    *size = offsetof(script_record_t, bytes) + slot->size;
    memcpy(bytes, slot, *size);
    return ESP_OK;
}
static bool quarantined(const script_record_t *record) { (void)record; return false; }
''' + ''.join(function(app, name) for name in
                 ('verify', 'is_checkpoint_source', 'load_cached_package', 'load_default_package',
                  'is_rom_package')) + r'''
int main(void)
{
    slots[0] = (script_record_t){.generation=7,.size=2,.digest={24},.bytes={6,24}};
    const script_record_t previously_installed = slots[0];
    load_cached_package(1, SCRIPT_COMPANION);
    assert(!s_cached[SCRIPT_COMPANION].generation && s_max_generation[SCRIPT_COMPANION]==7);
    assert(load_default_package(&s_upload) && is_rom_package(&s_upload));
    app_package_t bundled;
    assert(parse(&bundled, s_upload.bytes, s_upload.size) && is_checkpoint_source(&bundled));
    assert(!memcmp(&slots[0], &previously_installed, sizeof(previously_installed)));

    slots[1] = (script_record_t){.generation=5,.size=2,.digest={42},.bytes={6,42}};
    load_cached_package(1, SCRIPT_COMPANION);
    assert(s_cached[SCRIPT_COMPANION].generation==5 && s_slot[SCRIPT_COMPANION]==1);
    assert(s_max_generation[SCRIPT_COMPANION]==7);
}
''', cflags=['-Wno-unused-const-variable'])

    def test_foreground_aquarium_buttons_send_one_standard_call_decision(self):
        ui = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        decision = function(ui, 'aqua_standard_decision')
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
typedef enum {PAGE_OTHER, PAGE_AQUARIUM} page_t;
typedef enum {ACTION_OTHER, ACTION_AQUARIUM_ACCEPT, ACTION_AQUARIUM_REJECT} product_action_t;
typedef int lv_obj_t;
typedef int lv_event_t;
typedef int esp_err_t;
enum {ESP_OK};
typedef struct {bool call_incoming;} product_t;
static page_t s_page = PAGE_AQUARIUM;
static bool s_aqua_standard_incoming, s_aqua_standard_decision_sent, incoming;
static int answers, rejects;
static lv_obj_t *s_aqua_prompt;
static bool aqua_released_inside(lv_event_t *event) {return *event != 0;}
static product_t starter_runtime_product_snapshot(void) {return (product_t){incoming};}
static esp_err_t starter_runtime_call_accept(void) {answers++;return ESP_OK;}
static esp_err_t starter_runtime_call_reject(void) {rejects++;return ESP_OK;}
static void lv_label_set_text(lv_obj_t *label, const char *text)
{(void)label;assert(!strcmp(text,"正在处理"));}
''' + decision + r'''
int main(void)
{
    int button_release=1, released_outside=0;
    assert(!aqua_standard_decision(&button_release, ACTION_AQUARIUM_ACCEPT));
    incoming=s_aqua_standard_incoming=true;
    assert(aqua_standard_decision(&released_outside, ACTION_AQUARIUM_ACCEPT) && !answers);
    assert(aqua_standard_decision(&button_release, ACTION_AQUARIUM_ACCEPT) && answers==1);
    assert(aqua_standard_decision(&button_release, ACTION_AQUARIUM_ACCEPT) && answers==1);
    s_aqua_standard_decision_sent=false;
    incoming=false;
    assert(aqua_standard_decision(&button_release, ACTION_AQUARIUM_REJECT) && !rejects);
    incoming=true;
    assert(aqua_standard_decision(&button_release, ACTION_AQUARIUM_REJECT) && rejects==1);
    assert(aqua_standard_decision(&button_release, ACTION_AQUARIUM_REJECT) && rejects==1);
    s_page=PAGE_OTHER;
    assert(!aqua_standard_decision(&button_release, ACTION_AQUARIUM_ACCEPT));
}
''')

    def test_standard_call_stays_on_each_local_aquarium_until_video_connects(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_product.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
typedef enum {
    STARTER_RUNTIME_WAITING, STARTER_RUNTIME_CALL_INCOMING,
    STARTER_RUNTIME_CALL_CONNECTING, STARTER_RUNTIME_CALL_ACTIVE
} starter_runtime_state_t;
''' + function(source, 'aqua_shows_standard_call') + r'''
int main(void)
{
    for (unsigned mask = 0; mask < 4; ++mask) {
        bool caller_aquarium = (mask & 1) != 0;
        bool callee_aquarium = (mask & 2) != 0;
        assert(aqua_shows_standard_call(caller_aquarium, false, false, false,
                                       STARTER_RUNTIME_CALL_CONNECTING) == caller_aquarium);
        assert(aqua_shows_standard_call(callee_aquarium, true, false, false,
                                       STARTER_RUNTIME_WAITING) == callee_aquarium);
        assert(aqua_shows_standard_call(caller_aquarium, false, false, false,
                                       STARTER_RUNTIME_CALL_ACTIVE) == caller_aquarium);
        assert(aqua_shows_standard_call(callee_aquarium, false, false, false,
                                       STARTER_RUNTIME_CALL_ACTIVE) == callee_aquarium);
        assert(!aqua_shows_standard_call(callee_aquarium, false, false, false,
                                        STARTER_RUNTIME_WAITING));
    }
    assert(aqua_shows_standard_call(true, true, false, true, STARTER_RUNTIME_WAITING));
    assert(aqua_shows_standard_call(true, false, false, true, STARTER_RUNTIME_CALL_CONNECTING));
    assert(!aqua_shows_standard_call(true, false, false, true, STARTER_RUNTIME_CALL_ACTIVE));
    for (unsigned video = 0; video < 2; video++) {
        assert(!aqua_shows_standard_call(true, true, true, video, STARTER_RUNTIME_WAITING));
        assert(!aqua_shows_standard_call(true, false, true, video, STARTER_RUNTIME_CALL_INCOMING));
        assert(!aqua_shows_standard_call(true, false, true, video, STARTER_RUNTIME_CALL_CONNECTING));
        assert(!aqua_shows_standard_call(true, false, true, video, STARTER_RUNTIME_CALL_ACTIVE));
    }
}
''')

    def test_wechat_cannot_attach_the_aquarium_runtime(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        admission = function(source, 'aqua_action').split('unsigned action=event->command;', 1)[1]
        admission = admission.split('    if (!s_aqua_open) return false;', 1)[0]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
enum {STARTER_AQUARIUM_OPEN,STARTER_AQUARIUM_VISIT};
enum {AQUARIUM_HOME};
typedef enum {STARTER_RUNTIME_WAITING,STARTER_RUNTIME_CALL_CONNECTING,
              STARTER_RUNTIME_CALL_ACTIVE} starter_runtime_state_t;
typedef struct {unsigned command,generation;} runtime_event_t;
static struct {unsigned phase;} s_aqua;
static bool s_call_video,s_call_wechat,s_aqua_open,s_aqua_saved_mute,s_aqua_mic_owned,pending;
static uint32_t s_connection_generation=8,s_aqua_contact_verified;
static const char *s_call_peer_id="peer",*s_call_room_id="room";
static starter_runtime_state_t state;
static unsigned attached;
static starter_runtime_state_t session_state(void){return state;}
static unsigned session_generation(void){return 8;}
static unsigned now_ms(void){return 100;}
static bool session_incoming_pending(void){return pending;}
typedef struct {bool microphone_muted;} media_status_t;
static media_status_t starter_media_status(void){return (media_status_t){0};}
#define aquarium_attach_audio_call(aqua, peer, room, generation, mic) \
    ((void)(aqua), (peer) && (room) && (generation) && (mic) && ++attached != 0)
static void starter_tirtc_accept_h5(bool enabled){}
static bool admit(const runtime_event_t *event)
{
    unsigned action=event->command;
''' + admission + r'''
    return s_aqua_open;
}
int main(void)
{
    const runtime_event_t open={.command=STARTER_AQUARIUM_OPEN};
    const runtime_event_t follow={.command=STARTER_AQUARIUM_OPEN,.generation=8};
    s_call_wechat=true;
    pending=true;
    s_aqua_open=true;
    assert(!admit(&open));
    pending=false;
    state=STARTER_RUNTIME_CALL_CONNECTING;
    assert(!admit(&open));
    state=STARTER_RUNTIME_CALL_ACTIVE;
    assert(!admit(&follow) && !attached && !s_aqua_mic_owned);
    s_call_wechat=false;
    assert(admit(&follow) && attached==1 && s_aqua_mic_owned);
}
''')

    def test_checkpoint_channel_public_layout_without_private_macro(self):
        component = ROOT / 'platforms/esp-idf/components/starter_product'
        with tempfile.TemporaryDirectory(prefix='script-channel-') as tmp:
            headers = Path(tmp)
            (headers / 'esp_err.h').write_text('typedef int esp_err_t;\n')
            (headers / 'lvgl.h').write_text('typedef struct lv_obj lv_obj_t; typedef struct lv_event lv_event_t;\n')
            (headers / 'starter_runtime.h').write_text('typedef unsigned starter_aquarium_script_scope_t;\n')
            code = r'''
#include <stddef.h>
#include "starter_script_app.h"
int main(void)
{
    starter_script_channel_t channel={.present_words=NULL};
    return channel.present_words!=NULL;
}
'''
            cflags = ['-DCONFIG_STARTER_LUA_APP', '-DCONFIG_STARTER_DUAL_SCRIPT_APP',
                      '-DCONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM']
            for private_flags in ([], ['-DCONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM']):
                run_c(code, include_dirs=[headers, component / 'include', ROOT / 'product/include'],
                      cflags=cflags + private_flags)

    def test_aquarium_contact_dial_only_reopens_for_device_targets(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_product.c').read_text()
        dial = source.split('const bool video = action == ACTION_VIDEO_CALL;', 1)[1]
        dial = dial.split('} else if (action >= ACTION_CONTACT_CALL_BASE', 1)[0]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#define CONFIG_STARTER_AQUARIUM 1
#define ESP_OK 0
enum {STARTER_CONTACT_DEVICE, STARTER_CONTACT_WECHAT};
enum {PAGE_CONTACT_DETAIL, PAGE_AQUARIUM, STARTER_AQUARIUM_OPEN};
typedef struct {int source;} target_t;
static target_t s_selected_target;
static int s_page;
static bool s_aqua_contact_origin, last_video;
static unsigned dials,opens;
static int starter_runtime_call_target(const target_t *target,bool video)
{
    assert(target==&s_selected_target);
    dials++;
    last_video=video;
    return ESP_OK;
}
static void starter_runtime_aquarium_action(int action,int arg)
{
    assert(action==STARTER_AQUARIUM_OPEN && arg==0);
    opens++;
}
static void dial(bool video)
{
''' + dial + r'''
}
int main(void)
{
    for (unsigned flags=0;flags<8;flags++) {
        const bool video=(flags&1)!=0;
        const bool from_aquarium=(flags&2)!=0;
        const bool wechat=(flags&4)!=0;
        const bool reopens=from_aquarium && !wechat;
        s_page=PAGE_CONTACT_DETAIL;
        s_selected_target.source=wechat ? STARTER_CONTACT_WECHAT : STARTER_CONTACT_DEVICE;
        s_aqua_contact_origin=from_aquarium;
        dials=opens=0;
        dial(video);
        assert(dials==1 && last_video==video && !s_aqua_contact_origin);
        assert(opens==reopens && s_page==(reopens ? PAGE_AQUARIUM : PAGE_CONTACT_DETAIL));
    }
}
''')

    def test_contact_list_wording_and_video_call_exits_aquarium(self):
        product=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_product.c').read_text()
        ui=(ROOT/'platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc').read_text()
        aqua=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        runtime=(ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c').read_text()

        # 1. Contact list & detail UI must NOT alter call wording into visit-request UI.
        detail=function(product,'render_contact_detail')
        self.assertNotIn('申请鱼缸到访',detail)
        self.assertNotIn('申请到访',detail)
        self.assertNotIn('ACTION_AQUARIUM_VISIT',detail)
        self.assertIn('"语音通话"',detail)
        self.assertIn('"视频通话"',detail)
        self.assertNotIn('有鱼缸到访申请',ui)
        self.assertIn('"申请到访"',ui)
        self.assertIn('"同意"',ui)

        # Both roles keep the aquarium beneath setup and release it on video active.
        self.assertNotIn('aqua_exit_for_video_call()',function(runtime,'dial_contact'))
        self.assertNotIn('aqua_exit_for_video_call()',function(runtime,'accept_call'))
        self.assertIn('aqua_exit_for_video_call()',function(aqua,'aqua_tick'))

        # 3. Replay aqua_exit_for_video_call and video call admission through production C.
        code=r'''
#include <assert.h>
#include <string.h>
#include <stdatomic.h>
#include "xiaotai_aquarium.h"
static aquarium_t s_aqua;
static bool s_aqua_open,s_aqua_mic_owned;
static atomic_uint s_aqua_page;
static unsigned published,hangups;
static void aqua_publish(void){published++;}
static int call_cb(aquarium_call_action_t a,const char*p,const char*v,void*c){
    (void)p;(void)v;(void)c;hangups+=a==AQUARIUM_HANGUP;return 0;
}
'''
        code+=function(aqua,'starter_runtime_aquarium_foreground')
        code+=function(aqua,'aqua_exit_for_video_call')
        code+=r'''
int main(void){
    const aquarium_port_t port={.call=call_cb};
    /* Caller in aquarium accepts/starts video call -> exits cleanly with 0 hangups. */
    aquarium_init(&s_aqua,NULL,&port);
    assert(aquarium_request(&s_aqua,"peer","v-video-1",true));
    s_aqua_open=true;s_aqua_mic_owned=true;starter_runtime_aquarium_foreground(true);
    aqua_exit_for_video_call();
    assert(!s_aqua_open&&!s_aqua_mic_owned&&s_aqua.phase==AQUARIUM_HOME&&!(atomic_load(&s_aqua_page)&1U)&&!hangups&&published==1);

    /* Callee in aquarium (even mid-active or pending) accepts video call -> exits cleanly with 0 hangups. */
    assert(aquarium_attach_audio_call(&s_aqua,"peer","v-video-2",99,true));
    s_aqua_open=true;s_aqua_mic_owned=true;starter_runtime_aquarium_foreground(true);
    aqua_exit_for_video_call();
    assert(!s_aqua_open&&!s_aqua_mic_owned&&s_aqua.phase==AQUARIUM_HOME&&!(atomic_load(&s_aqua_page)&1U)&&!hangups&&published==2);
}
'''
        run_c(code,include_dirs=[ROOT/'product/include'],sources=[ROOT/'product/src/xiaotai_aquarium.c'])

if __name__=='__main__': unittest.main()
