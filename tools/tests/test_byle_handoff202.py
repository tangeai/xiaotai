"""Run BR28 prompt and WHIP handoff logic with the SDK boundaries stubbed."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

SRC = ROOT / 'platforms/byle/runtime/src'


class Handoff(unittest.TestCase):
    def test_native_output_volume(self):
        board = (SRC.parents[1] / 'src/xiaotai_onboard_audio.c').read_text()
        media = (SRC / 'xiaotai_audio.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
enum { APP_AUDIO_CURRENT_STATE=5, APP_AUDIO_STATE_MUSIC=1, SYS_MAX_VOL=30 };
typedef struct { atomic_uint volume; atomic_bool muted, dac_open; } byle_audio_t;
typedef struct { void *context; int (*set_volume)(void *,unsigned); } xiaotai_board_audio_adapter_t;
static byle_audio_t audio;
static atomic_uint s_volume;
static unsigned maximum=30, last, state;
static unsigned get_max_sys_vol(void){return maximum;}
static void app_audio_set_volume(unsigned s,int8_t n,unsigned fade){
    assert(fade==1 && n>=0 && n<=30); last=n; state=s;
}
''' + '\n'.join(function(board,f) for f in ('apply_prompt_volume','apply_output_volume','adapter_set_volume','adapter_set_muted')) + r'''
static const xiaotai_board_audio_adapter_t *xiaotai_board_audio_adapter(void){
    static const xiaotai_board_audio_adapter_t a={&audio,adapter_set_volume};
    return &a;
}
''' + function(media,'xiaotai_audio_set_volume') + r'''
int main(void){
    xiaotai_audio_set_volume(7);
    assert(state==APP_AUDIO_STATE_MUSIC && last==21);
    audio.dac_open=true;
    assert(apply_output_volume(&audio)==21 && state==APP_AUDIO_CURRENT_STATE);
    for(unsigned i=0;i<=10;i++){xiaotai_audio_set_volume(i);assert(last==3*i);}
    adapter_set_muted(&audio,true);
    xiaotai_audio_set_volume(8);assert(last==0);
    adapter_set_muted(&audio,false);assert(last==24);
    xiaotai_audio_set_volume(0);
    assert(!last && apply_prompt_volume(&audio,true)==12 && audio.volume==0);
    assert(apply_output_volume(&audio)==0);
    xiaotai_audio_set_volume(8);
    assert(apply_prompt_volume(&audio,true)==24);
    adapter_set_muted(&audio,true);
    assert(!last && apply_prompt_volume(&audio,true)==12 && audio.muted && audio.volume==80);
    assert(apply_output_volume(&audio)==0);
    adapter_set_muted(&audio,false);
    maximum=15;xiaotai_audio_set_volume(7);assert(last==11);
    maximum=100;xiaotai_audio_set_volume(11);assert(last==30 && s_volume==10);
    assert(adapter_set_volume(&audio,101)<0 && last==30);
    return 0;
}
''')

    def test_binding_key_and_contact_feedback(self):
        client = (SRC / 'xiaotai_platform_client.c').read_text()
        app = (SRC / 'xiaotai_app.c').read_text()
        media = (SRC / 'xiaotai_audio.c').read_text()
        self.assertIn('xiaotai_platform_replay_verification()', function(app,'button_pressed'))
        wait = function(client,'wait_for_auth_grant')
        for init in ('false','true'):
            self.assertIn(f'service_binding_tts(services, report, &tts, subscribed, grant_saved, {init})', wait)
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
enum { BK_OK=0, BK_ERR_BUSY=-1 };
static atomic_bool s_binding,s_binding_replay,s_speaker_muted;
static atomic_uint s_volume;
static unsigned hints, manual_count, auto_count, seconds_left;
static atomic_bool s_binding_tts_busy;
static unsigned s_verification_expiry=1;
#define VERIFICATION_TTS_MIN_SECONDS_LEFT 12
#define NET204_RC(...) ((void)0)
#define xiaotai_ui_show_verification_audio_error(...) assert(0)
typedef int binding_tts_job_t, platform_services_t, provision_report_t;
static unsigned xiaotai_platform_verification_seconds_left(void){return seconds_left;}
static void play_binding_tts(binding_tts_job_t **p){if(!s_binding_tts_busy)*p=NULL;}
static binding_tts_job_t *start_binding_tts(const int *a,const int *b,bool manual){
    static int job;
    if (manual) manual_count++; else auto_count++;
    s_binding_tts_busy=true;
    return &job;
}
static int start_prompt(const int16_t *p,void *clip,size_t n,unsigned repeats){
    assert(p && !clip && n>=2000 && repeats==1);
    ++hints;return BK_OK;
}
''' + function(client,'xiaotai_platform_replay_verification') + function(media,'xiaotai_audio_prompts_audible') + function(media,'xiaotai_audio_contact_hint') + function(client,'service_binding_tts') + r'''
int main(void){
    assert(!xiaotai_platform_replay_verification() && !s_binding_replay);
    s_binding=true;
    binding_tts_job_t *job=NULL;
    seconds_left=30;
    service_binding_tts(NULL,NULL,&job,true,false,true); /* muted at SUBACK */
    assert(!job && !auto_count && !manual_count);
    assert(xiaotai_platform_replay_verification() && xiaotai_platform_replay_verification());
    service_binding_tts(NULL,NULL,&job,false,false,false); /* no subscription */
    assert(!manual_count && !auto_count && s_binding_replay);
    s_binding_tts_busy=true;
    service_binding_tts(NULL,NULL,&job,true,false,false);
    assert(!job && s_binding_replay);
    s_binding_tts_busy=false;
    service_binding_tts(NULL,NULL,&job,true,false,false);
    assert(job && !s_binding_replay && manual_count==1 && !auto_count);
    s_binding_tts_busy=false;
    service_binding_tts(NULL,NULL,&job,true,false,true);
    assert(!job && manual_count==1 && !auto_count);
    s_volume=7;
    service_binding_tts(NULL,NULL,&job,true,false,true);
    assert(job && auto_count==1);
    s_binding_tts_busy=false;
    assert(xiaotai_platform_replay_verification());
    seconds_left=11;
    service_binding_tts(NULL,NULL,&job,true,false,false);
    seconds_left=30;
    service_binding_tts(NULL,NULL,&job,true,true,false);
    assert(!job && manual_count==1 && auto_count==1);
    s_volume=0;
    s_binding_replay=false;
    s_binding=false;
    assert(!xiaotai_platform_replay_verification() && !s_binding_replay);
    assert(!xiaotai_audio_contact_hint() && !hints);
    s_volume=7;s_speaker_muted=true;
    assert(!xiaotai_audio_contact_hint() && !hints);
    s_speaker_muted=false;
    assert(!xiaotai_audio_contact_hint() && hints==1);
}
''')

    def test_contact_hint_needs_a_snapshot_and_yields_to_calls(self):
        app = (SRC/'xiaotai_app.c').read_text()
        contacts = (ROOT/'product/src/xiaotai_contacts.c').read_text()
        functions = ('show_wechat_qr_waiting', 'quick_call_first_wechat_contact',
                     'handle_contacts', 'service_call_ringtone')
        run_c(r'''
#include <assert.h>
#include "xiaotai_contacts.h"
#define XIAOTAI_HEADLESS 1
#define BK_LOGW(...) ((void)0)
#define BK_LOGI(...) ((void)0)
#define RPC208_STAGE(...) ((void)0)
#define xiaotai_ui_show_wechat_qr() ((void)0)
#define render_contacts() ((void)0)
#define rtos_lock_mutex(m) ((void)0)
#define rtos_unlock_mutex(m) ((void)0)
#define xiaotai_audio_service_call_ringtone(k) ((void)0)
#define xiaotai_runtime_has_incoming(r) false
#define xiaotai_platform_binding_active() false
#define xiaotai_network_provisioning() false
#define quick_call_first_contact() assert(0)
enum { XIAOTAI_OWNER_NONE, XIAOTAI_OWNER_AI, XIAOTAI_OWNER_WECHAT_VOIP, XIAOTAI_OWNER_DEVICE_CALL };
enum { UI_PAGE_HOME,UI_PAGE_CONTACTS,UI_PAGE_WECHAT_QR };
enum { XIAOTAI_STATE_CALL_INCOMING=1,XIAOTAI_STATE_CALL_CONNECTING };
typedef enum { XIAOTAI_CALL_RING_NONE,XIAOTAI_CALL_RING_INCOMING,XIAOTAI_CALL_RING_OUTGOING } xiaotai_call_ring_t;
typedef struct {const char *text;} control_event_t;
static struct {int state,owner;} s_runtime;
static struct {struct {bool outbound;} device; struct {char outbound_openid[2];} voip;} s_calls;
static xiaotai_contacts_t s_contacts;
static bool s_qr_waiting_for_wechat,s_contact_hint_pending,s_contacts_loaded;
static int s_ui_page,dials,hints,busy;
#define BK_ERR_BUSY (-1)
static int xiaotai_audio_contact_hint(void){if(busy)return BK_ERR_BUSY; ++hints;return 0;}
static void dial_contact(const xiaotai_contact_t *c){assert(c->type==XIAOTAI_CONTACT_VOIP);dials++;}
int xiaotai_contacts_replace_all_json(xiaotai_contacts_t *c,const char *json){
    if (*json=='!') return -1;
    c->count=*json-'0';
    c->entries[0].type=XIAOTAI_CONTACT_DEVICE;
    c->entries[1].type=XIAOTAI_CONTACT_VOIP;
    return (int)c->count;
}
''' + function(contacts,'xiaotai_contacts_first_of_type') + '\n' + '\n'.join(
            function(app, name) for name in functions) + r'''
static void press(void){quick_call_first_wechat_contact();service_call_ringtone();}
int main(void){
    press();assert(!hints && !dials);
    handle_contacts(&(control_event_t){"!"});press();assert(!hints && !dials);
    handle_contacts(&(control_event_t){"0"});press();assert(hints==1 && !dials);
    handle_contacts(&(control_event_t){"1"});s_runtime.owner=XIAOTAI_OWNER_AI;
    press();assert(hints==1 && !dials && s_contact_hint_pending);
    s_runtime.owner=XIAOTAI_OWNER_NONE;busy=1;service_call_ringtone();assert(hints==1);
    busy=0;service_call_ringtone();service_call_ringtone();assert(hints==2);
    handle_contacts(&(control_event_t){"2"});press();assert(hints==2 && dials==1);
}
''',include_dirs=[ROOT/'product/include'])

    def test_ringtone_uses_flash_even_without_heap(self):
        src = (SRC / 'xiaotai_audio.c').read_text()
        funcs = ('call_ringtone_pcm', 'start_prompt_locked', 'service_call_ringtone_locked',
                 'xiaotai_audio_service_call_ringtone', 'play_prompt_pcm')
        run_c(r'''
#include <stdint.h>
#include <stdatomic.h>
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define BK_LOGI(...) ((void)0)
#define BK_LOGE(...) ((void)0)
#define X202(...) ((void)0)
#define BK_OK 0
#define BK_ERR_BUSY -1
#define BK_ERR_PARAM -2
#define AUDIO_MAX_FRAME_SAMPLES 320
#define AUDIO_TASK_STACK 4096
#define XIAOTAI_PCM_CLIP_MAX_BYTES 320000
#define rtos_create_psram_thread(...) (0)
#define rtos_init_semaphore(...) (0)
#define rtos_get_semaphore(...) (0)
#define rtos_delay_milliseconds(n) ((void)0)
typedef enum {XIAOTAI_CALL_RING_NONE,XIAOTAI_CALL_RING_INCOMING,XIAOTAI_CALL_RING_OUTGOING} xiaotai_call_ring_t;
typedef void xiaotai_pcm_clip_t;
static void *s_prompt_clip;
static const int16_t xiaotai_ring_incoming[10240]={-30003,15,[10239]=32767};
static const int16_t xiaotai_ring_outgoing[7440]={30123,-19,[7439]=-32768};
static const int16_t *s_prompt_pcm,*source;
static unsigned s_prompt_repeats,s_ring_prompt_generation;
static size_t s_prompt_samples,offset;
static atomic_uint s_call_ring_started_ms,s_call_ring_kind,s_volume=7,s_prompt_generation;
static atomic_bool s_prompt_active,s_prompt_run,s_speaker_muted;
static bool s_running,s_prompt_sync_ready;
static unsigned s_binding_producer_refs;
static atomic_bool s_stream_active,s_stream_dac_open;
static unsigned calls,allocations,free_bytes=65536;
static unsigned byle_get_free_physical_bytes(void){return free_bytes;}
static void *psram_malloc(size_t n){allocations++;return NULL;}
static void psram_free(void *p){assert(0);}
static unsigned rtos_get_time(void){return 3000;}
static bool audio_control_enter(bool b){return true;}
static void audio_control_leave(void){}
static void cancel_prompt_locked(void){s_prompt_run=false;s_prompt_active=false;}
static const int16_t *xiaotai_pcm_clip_frame(void *p,size_t a,size_t *b){assert(0);}
static int xiaotai_board_prompt_audio_write(const int16_t *p,size_t n){
    assert(n && n<=320 && offset+n<=s_prompt_samples);
    for(size_t i=0;i<n;i++) assert(p[i]==source[offset+i]);
    if(++calls%5==1)return 0;
    size_t used=n>57?57:n;
    offset+=used;return used*2;
}
''' + '\n'.join(function(src, f) for f in funcs) + r'''
int main(void){
    /* The grant may end before the worker relinquishes the DAC. */
    for (unsigned held=0;held<3;held++) {
        s_binding_producer_refs=held==0;s_stream_active=held==1;s_stream_dac_open=held==2;
        assert(start_prompt_locked(xiaotai_ring_incoming,NULL,2400,1)==BK_ERR_BUSY);
        assert(!s_prompt_active);
    }
    s_stream_dac_open=false;
    for(int k=1;k<=2;k++){
        size_t written=0; offset=calls=0;
        source=k==1?xiaotai_ring_incoming:xiaotai_ring_outgoing;
        xiaotai_audio_service_call_ringtone(k);
        assert(allocations==0 && s_prompt_active && s_prompt_pcm==source);
        assert(play_prompt_pcm(&written) && written==(k==1?10240:7440));
        s_speaker_muted=true;xiaotai_audio_service_call_ringtone(k);
        assert(!s_prompt_active);s_speaker_muted=false;
    }
    free_bytes=8192;xiaotai_audio_service_call_ringtone(2);
    assert(!s_prompt_active);
    free_bytes=65536;xiaotai_audio_service_call_ringtone(2);
    assert(s_prompt_active);
    s_running=true;xiaotai_audio_service_call_ringtone(2);
    assert(!s_prompt_active && s_call_ring_kind==0);
}
''')

    def test_accept_before_publication(self):
        gate = (SRC / 'xiaotai_voip_gate.inc').read_text()
        run_c(r'''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stddef.h>
typedef void *tirtc_conn_t;
static unsigned rtos_enter_critical(void){return 0;}
static void rtos_exit_critical(unsigned u){}
''' + gate + r'''
int main(void){
    int a,b;
    assert(!voip_hold(&a,0x2000));
    voip_arm(12);
    assert(!voip_hold(&a,42));
    assert(voip_hold(&a,0x2000) && voip_hold(&a,0x2000));
    assert(!voip_take(11,&a));
    assert(voip_take(12,&a)==0x2000 && !voip_take(12,&a));
    voip_arm(13);voip_hold(&a,0x2000);
    assert(!voip_take(13,&b));
    voip_arm(14);voip_hold(&a,0x2000);voip_forget(&a);
    assert(!voip_take(14,&a));
    voip_arm(15);voip_hold(&a,0x2000);voip_hold(&a,0x2001);voip_hold(&a,0x2000);
    assert(voip_take(15,&a)==0x2001);
    voip_arm(16);voip_hold(&a,0x2000);voip_arm(0);
    assert(!voip_take(16,&a));
}
''')


    def test_callback_order_and_session_isolation(self):
        src = (SRC / 'xiaotai_tirtc.c').read_text()
        cmd = function(src, 'on_command')
        voip = cmd[cmd.index('    if (mode == CONNECTION_VOIP)'):
                   cmd.index('    if ((mode != CONNECTION_AI')]
        run_c(r'''
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#define BK_LOGI(...) ((void)0)
#define BK_LOGD(...) ((void)0)
#define X202(...) ((void)0)
#define TIRTC_E_BUSY -1
#define TIRTC_E_LACK_OF_RESOURCE -2
#define TIRTC_E_CONN_OTHER_ERROR -3
typedef void *tirtc_conn_t;
typedef struct {int type,generation,error,mode;} media_event_t;
enum {CONNECTION_VOIP=5,MEDIA_EVENT_VOIP_CONNECTED,MEDIA_EVENT_VOIP_ACCEPT,MEDIA_EVENT_CLOSED};
static atomic_uintptr_t s_connection;
static atomic_uint s_pending_voip_generation,s_active_generation;
static atomic_int s_connection_error,s_connection_mode;
static atomic_bool s_audio_subscribed,s_video_subscribed,s_active_disconnect_queued,s_voip_accept_seen;
static int events[10],n,cleaned,closed,fail;
static unsigned rtos_enter_critical(void){return 0;}
static void rtos_exit_critical(unsigned k){}
#define rtos_push_to_queue(q,e,t) ((void)(e))
static void queue_outgoing_cleanup(void *p,unsigned g,const char *s){cleaned++;}
static void release_outgoing_without_handle(const char *s){}
static void release_outgoing_connect(void){}
static bool conn_calls_adopt(void *p){return true;}
static bool connection_matches(void *p){return (uintptr_t)p==s_connection;}
static unsigned xiaotai_tirtc_generation(void){return s_active_generation;}
static bool queue_media_event(int type,void *p,unsigned g,int code){
    assert(connection_matches(p) && g==s_active_generation);
    if(type==fail)return false;
    events[n++]=type;return true;
}
static void queue_active_disconnect_once(void *p,unsigned g,int code){
    closed++;s_active_disconnect_queued=true;
}
''' + (SRC/'xiaotai_voip_gate.inc').read_text() + r'''
static void on_command(void *connection,unsigned command,const void *data,unsigned len){
    int mode=s_connection_mode;
''' + voip + r'''
}
static void h5_fanout_on_command(void *p,unsigned c,const void *data,unsigned len){
    if(connection_matches(p))on_command(p,c,data,len);
}
''' + function(src, 'guarded_on_command') + '\n' + function(src, 'on_voip_connect') + r'''
static void begin(unsigned g){
    n=closed=fail=0;s_connection=0;s_pending_voip_generation=g;voip_arm(g);
}
int main(void){
    int a,b;
    begin(7);
    guarded_on_command(&a,0x2000,NULL,0);
    on_voip_connect(0,&b,(void*)6);
    assert(!n && cleaned==1 && s_pending_voip_generation==7);
    on_voip_connect(0,&a,(void*)7);
    guarded_on_command(&a,0x2000,NULL,0);
    assert(n==2 && events[0]==MEDIA_EVENT_VOIP_CONNECTED && events[1]==MEDIA_EVENT_VOIP_ACCEPT);
    begin(8);
    guarded_on_command(&a,0x2000,NULL,0);
    on_voip_connect(0,&b,(void*)8);
    assert(n==1);
    guarded_on_command(&b,0x2000,NULL,0);
    assert(n==2);
    begin(9);
    guarded_on_command(&a,0x2000,NULL,0);
    guarded_on_command(&a,0x2001,NULL,0);
    on_voip_connect(0,&a,(void*)9);
    assert(n==1 && closed==1);
    begin(10);
    fail=MEDIA_EVENT_VOIP_CONNECTED;
    guarded_on_command(&a,0x2000,NULL,0);
    on_voip_connect(0,&a,(void*)10);
    assert(!n && closed==1 && !voip_take(10,&a));
    begin(11);
    on_voip_connect(0,&a,(void*)11);
    fail=MEDIA_EVENT_VOIP_ACCEPT;
    guarded_on_command(&a,0x2000,NULL,0);
    assert(n==1 && closed==1);
}
''')

if __name__ == '__main__':
    unittest.main()
