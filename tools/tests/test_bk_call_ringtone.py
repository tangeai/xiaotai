"""Replay ordered WeChat shortcuts and call-ring lifecycle at BK public seams."""
import unittest
from test_bk_audio_timing import diagnostic_block
from test_s3_product_regressions import ROOT, function, run_c

APP = ROOT/'platforms/beken/runtime/src/xiaotai_app.c'
AUDIO = ROOT/'platforms/beken/runtime/src/xiaotai_audio.c'


class BkCallRingtone(unittest.TestCase):
    def test_shortcut_skips_devices_and_preserves_wechat_order(self):
        app = APP.read_text()
        contacts = (ROOT/'product/src/xiaotai_contacts.c').read_text()
        run_c(r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_contacts.h"
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(...) ((void)0)
#define BK_LOGW(...) ((void)0)
static xiaotai_contacts_t s_contacts;
static int dialed,guide;
static void dial_contact(const xiaotai_contact_t *c, bool video){
 assert(video);
 assert(c->type==XIAOTAI_CONTACT_VOIP && strcmp(c->name,"wx-first")==0);dialed++;
}
static void show_wechat_qr_waiting(bool wechat){assert(wechat);guide++;}
static void quick_call_first_wechat_contact(void);
''' + function(contacts,'xiaotai_contacts_first') +
            function(contacts,'xiaotai_contacts_first_of_type') +
            function(app,'quick_call_first_contact') +
            function(app,'quick_call_first_wechat_contact') + r'''
int main(void){
 s_contacts.count=4;
 s_contacts.entries[0].type=XIAOTAI_CONTACT_DEVICE;
 s_contacts.entries[1].type=XIAOTAI_CONTACT_VOIP;strcpy(s_contacts.entries[1].name,"wx-first");
 s_contacts.entries[2].type=XIAOTAI_CONTACT_DEVICE;
 s_contacts.entries[3].type=XIAOTAI_CONTACT_VOIP;strcpy(s_contacts.entries[3].name,"wx-second");
 quick_call_first_contact();quick_call_first_wechat_contact();assert(dialed==2 && guide==0);
 s_contacts.count=1;quick_call_first_contact();assert(dialed==2 && guide==1);
 s_contacts.count=0;quick_call_first_contact();assert(dialed==2 && guide==2);
}
''', [ROOT/'product/include'])

    def test_runtime_rings_only_for_waiting_calls_and_stops_on_every_exit(self):
        app = APP.read_text()
        service = function(app,'service_call_ringtone')
        call_state=(ROOT/'product/src/xiaotai_call_state.c').read_text()
        lifecycle='\n'.join(function(call_state,n) for n in
            ('copy_value','xiaotai_call_state_begin_voip_outbound','xiaotai_call_state_accept_voip'))
        run_c(r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_runtime.h"
#include "xiaotai_call_state.h"
#include "xiaotai_audio.h"
static xiaotai_runtime_t s_runtime;
static xiaotai_call_state_t s_calls;
static int s_runtime_mutex;
static xiaotai_call_ring_t kind;
static void rtos_lock_mutex(int *m){}
static void rtos_unlock_mutex(int *m){}
bool xiaotai_runtime_has_incoming(const xiaotai_runtime_t *r){return r->pending_incoming!=0;}
void xiaotai_audio_service_call_ringtone(xiaotai_call_ring_t k){kind=k;}
''' + lifecycle + service + r'''
int main(void){
 service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_NONE);
 s_runtime.owner=XIAOTAI_OWNER_WECHAT_VOIP;s_runtime.state=XIAOTAI_STATE_CALL_CONNECTING;
 assert(xiaotai_call_state_begin_voip_outbound(&s_calls,"wx-user"));
 service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_OUTGOING);
 /* Replay the real descriptor callback: outbound means request-pending, NOT caller role. */
 assert(xiaotai_call_state_accept_voip(&s_calls,"peer","token","room","call",true));
 assert(!s_calls.voip.outbound);
 for(unsigned i=0;i<100;i++){service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_OUTGOING);}
 s_runtime.state=XIAOTAI_STATE_CALL_ACTIVE;service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_NONE);
 memset(&s_calls,0,sizeof(s_calls));s_runtime.state=XIAOTAI_STATE_CALL_CONNECTING;
 service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_NONE);
 s_runtime.state=XIAOTAI_STATE_CALL_INCOMING;service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_INCOMING);
 const int exits[]={XIAOTAI_STATE_CALL_ACTIVE,XIAOTAI_STATE_CALL_ENDING,XIAOTAI_STATE_WAITING};
 for(unsigned i=0;i<3;i++){s_runtime.state=exits[i];service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_NONE);}
 s_runtime.owner=XIAOTAI_OWNER_AI;s_runtime.state=XIAOTAI_STATE_AI_ACTIVE;
 s_runtime.pending_incoming=XIAOTAI_OWNER_WECHAT_VOIP;
 service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_INCOMING);
 s_runtime.pending_incoming=0;service_call_ringtone();assert(kind==XIAOTAI_CALL_RING_NONE);
}
''',[ROOT/'product/include',ROOT/'platforms/beken/runtime/include'])

    def test_descriptor_callback_keeps_ringback_while_transport_connects(self):
        source = function(APP.read_text(),'handle_decoded_platform_signal')
        connection=source.index('int rc = xiaotai_tirtc_voip_connect(')
        start=source.rfind('if (outbound) {', 0, source.rfind('rtos_unlock_mutex', 0, connection))
        end=source.index('} else if (accepted)',connection)+1
        branch=source[start:end]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai_call_state.h"
#include "xiaotai_audio.h"
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(...) ((void)0)
#define SESSION_INCOMING_TIMEOUT_MS 30000
#include "xiaotai_call_protocol.h"
#include "xiaotai_signal.h"
#include <string.h>
#include "xiaotai_runtime.h"
static xiaotai_call_state_t s_calls;
static xiaotai_runtime_t s_runtime;
static int s_runtime_mutex;
static uint32_t rtos_get_time(void){return 0;}
static void rtos_unlock_mutex(void *mutex){}
bool xiaotai_runtime_offer_incoming(xiaotai_runtime_t *rt, xiaotai_session_owner_t owner,
                                          uint32_t now, uint32_t timeout){return true;}
bool xiaotai_runtime_cancel_incoming(xiaotai_runtime_t *rt, xiaotai_session_owner_t *owner)
{assert(0);return false;}
bool xiaotai_call_state_accept_voip(xiaotai_call_state_t *state, const char *peer,
                                           const char *token, const char *room, const char *call,
                                           bool outbound){return true;}
static xiaotai_call_ring_t ring=XIAOTAI_CALL_RING_OUTGOING;
static int connections;
static bool connected_video;
void xiaotai_audio_service_call_ringtone(xiaotai_call_ring_t kind){ring=kind;}
static int xiaotai_tirtc_voip_connect(const char *p,const char *t,uint32_t g,bool video){connections++;connected_video=video;return 0;}
static void finish_voip(uint32_t g,int e){assert(0);}
static void xiaotai_ui_show_status(const char *s){}
static void descriptor(const char *room_type, bool outbound, bool previous_video) {
 bool accepted=false, stale=false, outbound_mismatch=false;
 uint32_t generation=2;
 const char *peer_id="peer", *token="token", *room_id="room", *call_id="call";
 xiaotai_signal_view_t message={.wx_room_type=room_type};
 const xiaotai_signal_view_t *signal=&message;
 s_calls.voip.video=previous_video;
''' + branch + r'''
}
int main(void) {
 const char *types[]={NULL, "", "voice", "video", "unknown"};
 for (unsigned i=0; i<sizeof(types)/sizeof(types[0]); i++) {
  for (unsigned outgoing=0; outgoing<2; outgoing++) {
   bool video=i==3;
   int before=connections;
   descriptor(types[i], outgoing, !video);
   assert(s_calls.voip.video==video);
   assert(connections==before+(int)outgoing);
   if(outgoing) assert(connected_video==video);
   assert(ring==XIAOTAI_CALL_RING_OUTGOING);
  }
 }
}
''',[ROOT/'product/include',ROOT/'platforms/beken/runtime/include'])

    def test_audio_prompt_ownership_retry_mute_and_live_mix(self):
        source = AUDIO.read_text()
        names = ('audio_control_enter','audio_control_leave','call_ringtone_pcm','service_call_ringtone_locked','xiaotai_audio_service_call_ringtone','mix_call_ringtone')
        run_c(r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "xiaotai_audio.h"
#include "xiaotai_prompt_assets.h"
#define BK_OK 0
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(...) ((void)0)
static atomic_uint s_volume=5,s_prompt_generation,s_call_ring_started_ms;
static atomic_bool s_speaker_muted,s_prompt_active;
static atomic_int s_call_ring_kind;
static bool s_running;
static atomic_flag s_audio_control_lock=ATOMIC_FLAG_INIT;
#define AUDIO_TASK_STOP_TIMEOUT_MS 10
static void rtos_delay_milliseconds(unsigned n){}
static unsigned s_ring_prompt_generation,s_ring_prompt_volume;
static unsigned now,starts,cancels,allocations;
static bool fail_alloc,fail_start,cancel_timeout;
static int16_t *owned;
static unsigned rtos_get_time(void){return now;}
static void *psram_malloc(size_t size){if(fail_alloc)return NULL;allocations++;return malloc(size);}
static void psram_free(void *p){assert(p && allocations);allocations--;free(p);}
void xiaotai_audio_cancel_prompt(void){cancels++;if(cancel_timeout)return;
 if(owned){psram_free(owned);owned=NULL;}s_prompt_active=false;}
static void cancel_prompt_locked(void){xiaotai_audio_cancel_prompt();}
static int start_prompt_locked(int16_t *pcm,size_t n,unsigned repeats){
 assert(n>=2000 && repeats==1 && !s_running && !s_prompt_active);
 if(fail_start)return -1;
 starts++;s_prompt_generation++;owned=pcm;s_prompt_active=true;return 0;
}
''' + '\n'.join(function(source,n) for n in names) + r'''
int main(void){
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_OUTGOING);
 assert(starts==1 && allocations==1 && s_call_ring_kind==XIAOTAI_CALL_RING_OUTGOING);
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_OUTGOING);assert(starts==1);
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);
 assert(starts==2 && cancels==1 && allocations==1);
 /* Muting must stop a currently ringing idle speaker and unmute can retry. */
 s_speaker_muted=true;xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);
 assert(!s_prompt_active && allocations==0);
 s_speaker_muted=false;fail_alloc=true;
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);assert(starts==2);
 fail_alloc=false;fail_start=true;xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);
 assert(allocations==0);fail_start=false;
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);assert(starts==3);
 /* A delayed stop retains ownership; the next service retries cancellation. */
 cancel_timeout=true;xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_NONE);
 assert(s_prompt_active);cancel_timeout=false;
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_NONE);
 assert(!s_prompt_active && allocations==0);
 /* Stopping rings must never cancel a later binding/acknowledgement prompt. */
 s_prompt_generation++;s_prompt_active=true;unsigned before=cancels;
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_NONE);assert(cancels==before && s_prompt_active);
 s_prompt_active=false;s_running=true;now=100;
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_INCOMING);assert(starts==3 && !s_prompt_active);
 int16_t pcm[320]={0};now=300;mix_call_ringtone(pcm,320,16000);
 bool audible=false;for(unsigned i=0;i<320;i++){assert(pcm[i]==xiaotai_ring_incoming[1600+i/2]);audible|=pcm[i]!=0;}
 assert(audible);
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_NONE);
 memset(pcm,42,sizeof(pcm));int16_t old=pcm[0];mix_call_ringtone(pcm,320,16000);assert(pcm[0]==old);
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_OUTGOING);
 assert(s_call_ring_kind==XIAOTAI_CALL_RING_NONE && !s_prompt_active);
}
''',[ROOT/'platforms/beken/runtime/include',ROOT/'platforms/beken/runtime/assets'])

    def test_media_handoff_cannot_restart_ring_before_running_is_published(self):
        source = AUDIO.read_text()
        locked = 'static int audio_start_duplex_locked(' in source
        name = 'audio_start_duplex_locked' if locked else 'xiaotai_audio_start_duplex'
        start = function(source, name)
        start = start[:start.index('    if (!s_ring_mutex_ready)')] + r'''
 handoff_hook();s_running=true;return BK_OK;
}
'''
        helpers = ''
        if locked:
            helpers = '\n'.join(function(source,n) for n in
                ('audio_control_enter','audio_control_leave'))
        service = ''
        if locked:
            service = function(source,'service_call_ringtone_locked')
        service += function(source,'xiaotai_audio_service_call_ringtone')
        run_c(r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "xiaotai_audio.h"
#include "xiaotai_prompt_assets.h"
#define BK_OK 0
#define BK_ERR_BUSY -2
#define BK_ERR_PARAM -3
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(...) ((void)0)
#define AUDIO_TASK_STOP_TIMEOUT_MS 10
static atomic_flag s_audio_control_lock=ATOMIC_FLAG_INIT;
static atomic_bool s_running,s_speaker_muted,s_prompt_active;
static atomic_int s_call_ring_kind=XIAOTAI_CALL_RING_OUTGOING;
static atomic_uint s_volume=5,s_prompt_generation,s_call_ring_started_ms;
static unsigned s_ring_prompt_generation,s_ring_prompt_volume,starts;
static unsigned rtos_get_time(void){return 0;}
static void rtos_delay_milliseconds(unsigned n){}
static void *psram_malloc(size_t n){return malloc(n);}
static void psram_free(void *p){free(p);}
void xiaotai_audio_cancel_prompt(void){s_prompt_active=false;}
static void cancel_prompt_locked(void){xiaotai_audio_cancel_prompt();}
static int start_prompt_locked(int16_t *p,size_t n,unsigned r){starts++;free(p);return 0;}
static int start_prompt(int16_t *p,size_t n,unsigned r){return start_prompt_locked(p,n,r);}
static void handoff_hook(void);
''' + helpers + function(source,'call_ringtone_pcm') + service + start +
            (function(source,'xiaotai_audio_start_duplex') if locked else '') + r'''
static void handoff_hook(void){
 /* Replay control maintenance after prompt cancellation, before media becomes running. */
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_OUTGOING);
 assert(starts==0 && s_call_ring_kind==XIAOTAI_CALL_RING_NONE);
}
static int uplink(const uint8_t *data,size_t size,uint32_t timestamp,void *context){return 0;}
int main(void){
 (void)s_audio_control_lock;
 assert(xiaotai_audio_start_duplex(XIAOTAI_AUDIO_CODEC_ALAW_8K,
          XIAOTAI_AUDIO_CODEC_ALAW_8K,uplink,NULL)==BK_OK);
 xiaotai_audio_service_call_ringtone(XIAOTAI_CALL_RING_OUTGOING);
 assert(starts==0 && s_call_ring_kind==XIAOTAI_CALL_RING_NONE);
}
''',[ROOT/'platforms/beken/runtime/include',ROOT/'platforms/beken/runtime/assets'])

    def test_live_playback_rings_in_silence_without_counting_network_frames(self):
        source = AUDIO.read_text()
        run_c(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "xiaotai_audio.h"
#include "xiaotai_prompt_assets.h"
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(tag,...) do { char log[1024]; snprintf(log,sizeof(log),__VA_ARGS__); } while(0)
#define BK_LOGW(...) ((void)0)
#define BK_OK 0
#define AUDIO_ALAW_FRAME_BYTES 160
#define AUDIO_RING_FRAMES 8
#define OPUS_MAX_PACKET_BYTES 512
#define OPUS_MAX_DECODE_SAMPLES 960
#define OPUS_PACKET_SLOTS 64
static atomic_uint s_volume=10,s_playback_columns,s_playback_columns_at_ms,s_last_downlink_ms;
static atomic_uint s_playback_pcm_ms,s_playback_tail_ms,s_downlink_frames,s_call_ring_started_ms;
static atomic_int s_call_ring_kind=XIAOTAI_CALL_RING_INCOMING;
static atomic_bool s_speaker_muted,s_playback_in_progress;
static bool s_play_run;
static xiaotai_audio_codec_t s_codec;
static size_t s_frame_samples;
static void *s_opus_decoder,*s_play_thread;
static int s_play_stopped,writes,refs,packet,sink_result,decodes;
static bool concealment_only;
static size_t sink_bytes,reference_samples;
typedef int opus_int32;
typedef int beken_thread_arg_t;
static unsigned rtos_get_time(void){return 200;}
/* Pause scenarios feed a fixed packet list with sender media timestamps;
 * ring_packets<0 keeps the original "one packet per call" behaviour. */
static int ring_packets=-1,silent_writes,write_limit=1;
static unsigned stamp_list[8],stamp_next,pending_ms;
static size_t opus_ring_take(void *p,size_t n){
 if(packet&&ring_packets!=0){
  if(ring_packets>0){--ring_packets;pending_ms=stamp_list[stamp_next++];}
  memset(p,0,n);return 5;}
 return 0;}
#include "xiaotai_opus_plc.h"
#include "xiaotai_audio_pause.h"
int xiaotai_opus_plc_decode(xiaotai_opus_plc_t *s,struct OpusDecoder *d,
 const xiaotai_opus_stamp_t *stamp,const uint8_t *p,int n,int16_t *pcm,int max){
 /* The worker reads the stamp it passed in; the ring supplies its media time. */
 if(ring_packets>=0)((xiaotai_opus_stamp_t *)stamp)->media_ms=pending_ms;
 int samples=packet==2?(concealment_only?640:960):320;assert(max>=samples);
 decodes++;s->output_concealed_samples=packet==2?640:0;
 s->output_packet_decoded=!concealment_only;
 for(int i=0;i<samples;i++)pcm[i]=packet==2?2048:(ring_packets>=0?1000:0);
 return samples;
}
static size_t ring_take(void *p,size_t n){if(packet){memset(p,0,n);return n;}return 0;}
static int16_t alaw2linear(unsigned char c){return 0;}
static void rtos_delay_milliseconds(unsigned n){assert(n==5);s_play_run=false;}
static void rtos_set_semaphore(int *s){}
static void rtos_delete_thread(void *t){}
static unsigned playback_columns_pack(void *p,size_t n){return 0;}
static int s_ring_mutex;
static void rtos_lock_mutex(int *m){}
static void rtos_unlock_mutex(int *m){}
static void aec_reference_push(const int16_t *pcm,size_t n){refs++;reference_samples+=n;}
static int write_pcm(void *c,const int16_t *pcm,size_t n,size_t *bytes){
 bool audible=false;for(size_t i=0;i<n;i++)audible|=pcm[i]!=0;
 if(ring_packets>=0){
  /* Sender-pause scenario: every write is either a 20 ms silent chunk or a decoded packet. */
  if(!audible&&n==320)silent_writes++;
  *bytes=n*2;writes++;if(writes>=write_limit)s_play_run=false;return 0;
 }
 assert(audible==!s_speaker_muted);
 if(packet==2){assert(n==(concealment_only?640:960) && pcm[0]==1024 && pcm[n-1]==1024);}
 *bytes=sink_bytes==SIZE_MAX?0:(sink_bytes?sink_bytes:n*2);writes++;s_play_run=false;return sink_result;
}
static struct {void *context;int (*write_pcm)(void *,const int16_t *,size_t,size_t *);} board={0,write_pcm},*s_board_audio=&board;
''' + (AUDIO.parent / 'xiaotai_audio_policy.c').read_text() + '\nstatic xiaotai_audio_buffer_t s_ai_buffer;\n' + diagnostic_block(source) + function(source,'call_ringtone_pcm') + function(source,'mix_call_ringtone') +
            function(source,'write_ai_pause') + function(source,'playback_task') + r'''
int main(void){
 for(int codec=0;codec<2;codec++)for(int mute=0;mute<2;mute++)for(packet=0;packet<2;packet++){
  s_codec=codec;s_frame_samples=codec?320:160;s_speaker_muted=mute;
  s_play_run=true;s_downlink_frames=0;s_playback_pcm_ms=0;writes=refs=0;
  (void)s_ai_packet_stamps;(void)s_ai_rx_seq;(void)s_ai_rx_previous_ms;(void)s_plc_epoch;
  playback_task(0);assert(writes==1 && refs==1);
  assert(s_downlink_frames==(unsigned)packet && s_playback_pcm_ms==(packet?20U:0U));
 }
 s_call_ring_kind=XIAOTAI_CALL_RING_NONE;packet=0;s_play_run=true;writes=0;
 playback_task(0);assert(writes==0);
 s_codec=XIAOTAI_AUDIO_CODEC_OPUS_16K;s_speaker_muted=false;s_volume=5;
 s_ai_packet.opus.samples=320;packet=2;s_play_run=true;s_playback_pcm_ms=0;refs=0;
 playback_task(0);assert(writes==1 && refs==1 && s_plc_rendered_ms==40 && s_playback_pcm_ms==60);
 /* A partial sink write has consumed PCM: keep its AEC reference and tail,
  * but do not mark the full network frame written or re-decode the packet. */
 sink_bytes=800;reference_samples=0;refs=writes=0;s_play_run=true;
 s_downlink_frames=0;s_playback_pcm_ms=0;s_playback_tail_ms=0;
 playback_task(0);
 assert(writes==1 && refs==1 && reference_samples==400);
 assert(s_downlink_frames==0 && s_playback_pcm_ms==25 && s_playback_tail_ms==225);
 assert(s_plc_rendered_ms==25);
 /* Accepted prefix remains real even when the adapter also returns error. */
 sink_result=-1;sink_bytes=320;reference_samples=0;refs=writes=0;s_play_run=true;
 s_playback_pcm_ms=0;s_playback_tail_ms=0;
 playback_task(0);
 assert(writes==1 && refs==1 && reference_samples==160);
 assert(s_downlink_frames==0 && s_playback_pcm_ms==10 && s_plc_rendered_ms==10);
 /* No PCM accepted: neither tail nor AEC may advance, and no retry. */
 sink_bytes=SIZE_MAX;reference_samples=0;refs=writes=decodes=0;s_play_run=true;
 s_playback_pcm_ms=0;s_playback_tail_ms=0;
 playback_task(0);
 assert(writes==1 && decodes==1 && refs==0 && reference_samples==0);
 assert(s_downlink_frames==0 && s_playback_pcm_ms==0 && s_playback_tail_ms==0);
 /* A decoded concealment prefix is not a successfully decoded real packet. */
 concealment_only=true;sink_result=0;sink_bytes=0;refs=writes=decodes=0;s_play_run=true;
 playback_task(0);
 assert(writes==1 && decodes==1 && refs==1 && s_downlink_frames==0);

 /* Sender pauses (captured pattern: media clock leaves 460 ms between words).
  * Packets 1000,1020 are contiguous; 1500 follows a 460 ms gap; 1520 is
  * contiguous; 1540 -> 1580 leaves 20 ms and 1580 -> 1660 leaves 60 ms. The
  * decoder conceals up to 40 ms, so only the 460 ms and 60 ms gaps get silence. */
 concealment_only=false;sink_result=0;sink_bytes=0;
 s_codec=XIAOTAI_AUDIO_CODEC_OPUS_16K;s_speaker_muted=false;s_volume=5;
 s_ai_packet.opus.samples=320;s_ai_packet.opus.epoch=7;s_ai_packet.opus.stream=14;
 packet=1;ring_packets=7;write_limit=1000;writes=refs=silent_writes=0;
 stamp_next=0;
 { unsigned list[]={1000,1020,1500,1520,1540,1580,1660};
   for(int i=0;i<7;i++)stamp_list[i]=list[i]; }
 s_play_run=true;s_playback_pcm_ms=0;s_playback_tail_ms=0;
 s_pause_rendered_ms=0;s_pause_count=0;s_pause_max_ms=0;
 playback_task(0);
 assert(silent_writes==(460+60)/20);
 assert(writes==7+silent_writes);
 assert(s_pause_rendered_ms==520 && s_pause_count==2 && s_pause_max_ms==460);
 assert(s_playback_pcm_ms==7*20+520);

 /* A stall or clock jump adds at most 800 ms of silence. */
 ring_packets=2;writes=refs=silent_writes=0;stamp_next=0;
 stamp_list[0]=100;stamp_list[1]=9000;
 s_ai_packet.opus.epoch=8;s_play_run=true;
 s_pause_rendered_ms=0;s_pause_count=0;s_pause_max_ms=0;
 playback_task(0);
 assert(s_pause_rendered_ms==800 && silent_writes==40);

 /* The first packet of a session never gets a pause. */
 ring_packets=1;writes=refs=silent_writes=0;stamp_next=0;
 stamp_list[0]=50000;s_ai_packet.opus.epoch=9;s_play_run=true;
 playback_task(0);
 assert(silent_writes==0 && writes==1);
 ring_packets=-1;write_limit=1;
}
''',[ROOT/'platforms/beken/runtime/include',ROOT/'platforms/beken/runtime/assets',
     ROOT/'platforms/common/include'])


if __name__ == '__main__':
    unittest.main()
