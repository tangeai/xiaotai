"""Replay public ingress under congestion; a held slot must never be reclaimed."""
import unittest
import re
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware.board_registry import MCU_PLATFORMS, find_board, load_boards
from test_s3_product_regressions import ROOT, MEDIA, function
from test_esp_ai_playout import run_media_c
P4=ROOT/'firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/starter_media/src/starter_media.c'

def mcu_audio_boards():
 return [board for board in load_boards(ROOT)
         if board.data['platform'] in MCU_PLATFORMS and 'audio' in board.data['capabilities']]

class MediaQueuePolicy(unittest.TestCase):
 def test_rv1106_live_eviction_deadlines_and_ai_session_gate(self):
  from test_s3_product_regressions import run_c
  project = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
  media = (project / "src/rv1106_media.c").read_text(encoding="utf-8")
  # Replay the production sink using PCM. Hold the consumer's packet while
  # replacing pending packets and advance the local clock independently of PTS.
  helpers = ("playback_queue_reset", "playback_ai_round", "playback_queue_ready",
             "playback_pop", "playback_admit")
  production = "\n".join(function(media, name) for name in helpers if name + "(" in media)
  item = re.search(r"typedef struct \{\s*unsigned char data\[PAYLOAD_MAX\];.*?\} AudioItem;", media, re.S)[0]
  run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include "device_adapter.h"
#include "xiaotai_audio_buffer.h"
#include "xiaotai_media_policy.h"
enum { RATE=16000, PAYLOAD_MAX=4096, QUEUE_SAMPLES_MAX=10240, QUEUE_COUNT=XIAOTAI_AI_PACKET_CAPACITY };
enum { TIRTC_AUDIO_ALAW=1, TIRTC_AUDIO_PCM, TIRTC_AUDIO_OPUS,
       TIRTC_AUDIOSAMPLE_8K16B1C=1, TIRTC_AUDIOSAMPLE_16K16B1C };
''' + item + r'''
static struct {
 pthread_mutex_t queue_lock; pthread_cond_t queue_ready;
 atomic_uint business, ai_output_ready, playback_error, prompt_token;
 unsigned head, count, queued_samples; uint64_t epoch, generation;
 AudioItem queue[QUEUE_COUNT]; xiaotai_audio_buffer_t ai_buffer;
 uint32_t ai_tail_ms; int ai_round_ended;
} g={.queue_lock=PTHREAD_MUTEX_INITIALIZER,.queue_ready=PTHREAD_COND_INITIALIZER};
static struct {atomic_uint playback_block,playback_started;} hub;
static uint32_t clock_ms;
static int64_t now_ms(void) { return clock_ms; }
static void prompt_preempt(void) { assert(0); }
static int opus_packet_get_nb_samples(const void *p,size_t len,int rate) { return 320; }
''' + production + function(media, "sink_submit") + r'''
static int offer(DeviceBusiness business, uint64_t generation, unsigned sequence, unsigned samples, uint32_t rx) {
 unsigned char data[3840] = {sequence};
 DeviceDownlinkFrame f={.business=business,.generation=generation,.media=TIRTC_AUDIO_PCM,
  .flags=TIRTC_AUDIOSAMPLE_16K16B1C,.timestamp_ms=0xffff0000u-sequence,
  .received_ms=rx,.data=data,.length=samples*2};
 return sink_submit(NULL, &f);
}
int main(void) {
 DeviceBusiness live[] = {DEVICE_BUSINESS_STREAM,DEVICE_BUSINESS_ROOM,DEVICE_BUSINESS_VOIP,DEVICE_BUSINESS_CALL};
 for(unsigned b=0;b<sizeof(live)/sizeof(live[0]);++b) {
  clock_ms=UINT32_MAX-40; g.business=live[b]; g.generation=1; playback_queue_reset();
  assert(!offer(live[b],1,0,320,clock_ms));
  AudioItem held=g.queue[g.head]; playback_pop();
  for(unsigned i=1;i<=12;++i) assert(!offer(live[b],1,i,320,clock_ms));
  assert(g.count==8 && g.queued_samples==2560 && g.queue[g.head].data[0]==5);
  assert(held.data[0]==0 && g.queue[(g.head+7)%QUEUE_COUNT].data[0]==12);
  uint32_t rx=clock_ms; clock_ms+=159;
  assert(!offer(live[b],1,13,320,rx));
  ++clock_ms;
  assert(offer(live[b],1,14,320,rx)==-ETIME);
  assert(!offer(live[b],1,15,320,clock_ms) && g.count==1);
  assert(!offer(live[b],1,16,1920,clock_ms) && g.count==2);
  assert(!offer(live[b],1,17,1920,clock_ms) && g.count==1);
  uint64_t previous=g.epoch; playback_queue_reset(); g.generation=2;
  assert(g.epoch!=previous && !g.count && !g.queued_samples);
  assert(offer(live[b],1,18,320,clock_ms)==-ESTALE && !g.count);
  assert(!offer(live[b],2,19,320,clock_ms) && playback_queue_ready());
 }
 playback_queue_reset(); g.business=DEVICE_BUSINESS_AI; g.generation=3; g.ai_output_ready=1;
 for(unsigned i=0;i<QUEUE_COUNT;++i) assert(!offer(DEVICE_BUSINESS_AI,3,i,40,clock_ms));
 assert(offer(DEVICE_BUSINESS_AI,3,99,40,clock_ms)==-ENOBUFS && !g.queue[g.head].data[0]);
 assert(playback_queue_ready());
 playback_queue_reset();
 assert(!offer(DEVICE_BUSINESS_AI,3,1,320,clock_ms) && !playback_queue_ready());
 clock_ms+=399; assert(!playback_queue_ready()); ++clock_ms; assert(playback_queue_ready());
 playback_queue_reset(); g.generation=4;
 for(unsigned i=0;i<9;++i) assert(!offer(DEVICE_BUSINESS_AI,4,i,320,clock_ms));
 playback_ai_round(3,1); assert(!playback_queue_ready());
 assert(!offer(DEVICE_BUSINESS_AI,4,9,320,clock_ms) && playback_queue_ready());
 playback_queue_reset(); assert(!offer(DEVICE_BUSINESS_AI,4,1,320,clock_ms));
 playback_ai_round(4,1); assert(playback_queue_ready()); playback_pop();
 playback_ai_round(4,0); assert(!offer(DEVICE_BUSINESS_AI,4,1,320,clock_ms) && !playback_queue_ready());
}
''', include_dirs=[project / "vendor/device-core/src", ROOT / "platforms/common/include"], libraries=["pthread"])

 def test_rv1106_room_ingress_holds_latest_eight_before_sink(self):
  from test_s3_product_regressions import run_c
  project = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
  room = (project / "vendor/device-core/src/tirtc_room.c").read_text(encoding="utf-8")
  run_c(r'''
#include <assert.h>
#include <pthread.h>
#include <string.h>
#include "xiaotai_media_policy.h"
enum {ROOM_QUEUE=32};
typedef void *tirtc_conn_t;
typedef struct {unsigned length, stream_id, media, flags, ts;} TIRTCFRAMEINFO;
typedef struct {uint64_t generation; uint32_t received_ms; tirtc_conn_t conn;
 TIRTCFRAMEINFO frame; unsigned char data[8192];} RoomAudio;
typedef struct {unsigned media, flags;} Format;
static Format fmt={1,1};
typedef struct {pthread_mutex_t queue_lock; int foreground,closing,terminal_mode;
 unsigned generation, terminal_generation, audio_head,audio_count; tirtc_conn_t terminal_conn;
 RoomAudio audio_queue[ROOM_QUEUE]; Format *down;} RoomState;
static RoomState state={.foreground=1,.generation=1,.terminal_generation=1,.terminal_conn=(void*)1,
 .queue_lock=PTHREAD_MUTEX_INITIALIZER,.down=&fmt}, *s_room=&state;
static uint32_t tick;
static int64_t now_ms(void) {return tick;}
''' + function(room,"audio_cb") + r'''
int main(void) {
 unsigned char byte=42;
 TIRTCFRAMEINFO f={.length=1,.stream_id=1,.media=1,.flags=1};
 for(unsigned i=0;i<12;++i) {f.ts=i;tick=500+i; audio_cb((void*)1,&f,&byte);}
 assert(state.audio_count==8 && state.audio_queue[state.audio_head].frame.ts==4);
 audio_cb((void*)2,&f,&byte);
 RoomAudio oldest=state.audio_queue[state.audio_head];
 assert(oldest.frame.ts==4 && oldest.received_ms==504);
}
''', include_dirs=[ROOT/"platforms/common/include"], libraries=["pthread"])
  worker = function(room,"media_worker")
  self.assertIn(".received_ms = audio.received_ms", worker)
  self.assertIn(".generation = business_generation", worker)

 def test_rv1106_expiry_at_the_hardware_submission_boundary(self):
  from test_s3_product_regressions import run_c
  project = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
  media = (project / "src/rv1106_media.c").read_text(encoding="utf-8")
  run_c(r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdatomic.h>
#include "xiaotai_media_policy.h"
typedef void *MB_BLK;
typedef uint64_t RK_U64;
typedef struct {MB_BLK pMbBlk; unsigned u32Len,enBitWidth,enSoundMode; RK_U64 u64TimeStamp;} AUDIO_FRAME_S;
enum {AUDIO_BIT_WIDTH_16=16,AUDIO_SOUND_MODE_STEREO=2,RK_ERR_AO_BUF_FULL=-100,RK_ERR_AO_BUSY=-101};
#define CHECK_RK(expr) assert(!(expr))
static struct {atomic_uint business;} g;
static int16_t stereo[640];
static uint32_t clock_ms, alloc_delay;
static unsigned releases,writes;
static int last_wait, ao_status;
static int64_t now_ms(void) {return clock_ms;}
static int RK_MPI_SYS_MmzAlloc(MB_BLK *b,void *x,void *y,unsigned size) {
 *b=stereo; clock_ms+=alloc_delay; return 0;
}
static void *RK_MPI_MB_Handle2VirAddr(MB_BLK b) {return b;}
static void RK_MPI_MB_ReleaseMB(MB_BLK b) {assert(b==stereo); ++releases;}
static void pack_ao_stereo(int16_t *dst,const int16_t *src,unsigned n,unsigned business) {}
static int RK_MPI_AO_SendFrame(int x,int y,const AUDIO_FRAME_S *f,int timeout) {last_wait=timeout;++writes;return ao_status;}
''' + function(media,"ao_send") + r'''
int main(void) {
 int16_t pcm[320]={0}; clock_ms=UINT32_MAX-40; uint32_t rx=clock_ms; alloc_delay=159;
 assert(!ao_send(pcm,320,1,rx) && writes==1 && last_wait==0);
 alloc_delay=1; assert(ao_send(pcm,320,1,rx)==-ETIME && writes==1);
 assert(!ao_send(pcm,320,0,rx) && writes==2 && releases==3 && last_wait==100);
 assert(!ao_send(pcm,320,1,clock_ms) && writes==3 && releases==4 && last_wait==100);
 ao_status=RK_ERR_AO_BUSY; rx=clock_ms; alloc_delay=120;
 assert(ao_send(pcm,320,1,rx)==-EAGAIN && last_wait==39);
 ao_status=RK_ERR_AO_BUF_FULL; assert(ao_send(pcm,320,1,clock_ms)==-EAGAIN);
 ao_status=-ETIMEDOUT; assert(ao_send(pcm,320,1,clock_ms)==-EAGAIN);
 assert(ao_send(pcm,320,0,clock_ms)==-EIO && last_wait==100);
 ao_status=-200; assert(ao_send(pcm,320,1,clock_ms)==-EIO);
 ao_status=0; assert(!ao_send(pcm,320,1,clock_ms));
}
''', include_dirs=[ROOT/"platforms/common/include"])

 def test_gc0308_wechat_qvga_scales_the_full_sensor_window(self):
  patch_name = 'bk-avdk-gc0308-qvga-full-frame.patch'
  tools = ROOT / 'platforms/beken/tools'
  self.assertIn(patch_name, (tools / 'build.sh').read_text())
  patch = (tools / 'patches' / patch_name).read_text()
  table = patch.split('sensor_gc0308_QVGA_320_240_talbe[][2]', 1)[1].split('};', 1)[0]
  registers = {}
  page = 0
  for register, value in re.findall(r'^[ +]\s*\{(0x\w+), (0x\w+)\}', table, re.M):
   register, value = int(register, 16), int(value, 16)
   if register == 0xfe:
    page = value
   else:
    registers[page, register] = value
  self.assertEqual(page, 0)
  self.assertEqual([registers[0, reg] for reg in range(0x05, 0x0d)],
                   [0, 0, 0, 0, 1, 232, 2, 136])
  self.assertEqual(registers[0, 0x46] & 0x80, 0)
  self.assertEqual(registers[1, 0x53] & 0x80, 0x80)
  self.assertEqual(registers[1, 0x55] & 1, 1)
  self.assertEqual(registers[1, 0x54], 0x22)

 def test_registered_mcu_audio_boards_reuse_replayed_adapters(self):
  bk=ROOT/'platforms/beken/runtime/src/xiaotai_audio.c'
  replayed={MEDIA.resolve(),P4.resolve(),bk.resolve()}
  for board in mcu_audio_boards():
   with self.subTest(board=board.id):
    project=ROOT/board.project_dir
    if board.data['platform']=='beken':
     self.assertIn('platforms/beken/runtime/CMakeLists.txt', (project/'ap/CMakeLists.txt').read_text())
     source=bk
    else:
     component=project/'components/starter_media'
     cmake=(component/'CMakeLists.txt').read_text()
     self.assertIn('starter_media_common/CMakeLists.txt',cmake)
     source=(ROOT/'platforms/esp-idf/components/starter_media_s3/starter_media.c'
       if 'starter_media_s3/starter_media.c' in cmake else component/'src/starter_media.c')
    self.assertIn(source.resolve(),replayed,
      'New adapter requires the same AI/live ingress, expiry and ownership replays')
    text=source.read_text()
    self.assertIn('xiaotai_media_policy.h',text)
    self.assertIn('xiaotai_media_overflow(',text)
    self.assertIn('xiaotai_media_expired(',text)

 def test_bk_h264_switches_capture_profiles_at_session_boundaries(self):
  from test_s3_product_regressions import run_c
  source=(ROOT/'platforms/beken/runtime/src/xiaotai_video.c').read_text()
  run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include "xiaotai_video.h"
#define BK_OK 0
#define BK_ERR_PARAM -1
#define BK_ERR_BUSY -2
#define BK_FAIL -3
#define FPS20 8
#define FPS15 4
#define BK_LOGI(...) ((void)0)
#define BK_LOGW(...) ((void)0)
#define BK_LOGE(...) ((void)0)
typedef int frame_buffer_t;
typedef struct {unsigned width,height,fps;} bk_dvp_frame_config_t;
static void *s_frame_queue,*s_sender_stopped,*s_sender_thread;
static atomic_bool s_running,s_sender_run;
static xiaotai_video_uplink_fn s_uplink;
static void *s_uplink_context;
static unsigned s_sent_frames,s_dropped_frames,sensor_fps;
static bk_dvp_frame_config_t camera;
static bool fail_camera,s_voip;
static int reserve_camera_controller(void){return BK_OK;}
static int rtos_init_queue(void **q,const char *name,size_t size,unsigned depth){
 assert(!*q && depth>0);*q=(void*)1;return BK_OK;
}
static void rtos_deinit_queue(void **q){assert(*q);*q=NULL;}
static int rtos_init_semaphore(void **s,int n){assert(!*s);*s=(void*)1;return BK_OK;}
static void rtos_deinit_semaphore(void **s){assert(*s);*s=NULL;}
static int rtos_get_semaphore(void **s,unsigned timeout){assert(*s && !s_sender_run);return BK_OK;}
static void sender_task(void *arg){}
static int rtos_create_psram_thread(void **p,int priority,const char *name,
    void (*fn)(void *),unsigned stack,void *arg){return BK_OK;}
static int xiaotai_board_camera_start(bk_dvp_frame_config_t *cfg){camera=*cfg;return fail_camera ? BK_FAIL : BK_OK;}
static void xiaotai_board_camera_stop(void){camera=(bk_dvp_frame_config_t){0};}
static int bk_h264_updata_encode_fps(unsigned fps){sensor_fps=fps;return BK_OK;}
static int send(const uint8_t *p,size_t n,uint32_t ts,bool key,void *ctx){return 0;}
''' + '\n'.join(line for line in source.splitlines() if line.startswith((
    '#define VIDEO_', '#define STREAM_VIDEO_FPS', '#define VOIP_VIDEO_FPS'))) + '\n' +
    function(source,'xiaotai_video_start') + function(source,'xiaotai_video_stop') + r'''
int main(void){
 for(unsigned cycle=0;cycle<2;cycle++){
  assert(xiaotai_video_start(false,send,NULL)==BK_OK);
  assert(camera.width==640 && camera.height==480 && camera.fps==FPS20 && sensor_fps==20);
  assert(xiaotai_video_start(true,send,NULL)==BK_ERR_BUSY);
  assert(xiaotai_video_stop()==BK_OK);
  assert(xiaotai_video_start(true,send,NULL)==BK_OK);
  assert(camera.width==320 && camera.height==240 && camera.fps==FPS15 && sensor_fps==15);
  assert(xiaotai_video_stop()==BK_OK);
 }
 fail_camera=true;
 assert(xiaotai_video_start(true,send,NULL)==BK_FAIL);
 assert(!s_running && !s_frame_queue && !s_sender_stopped);
}
''',[ROOT/'platforms/beken/runtime/include'])

 def test_recovery_capability_replays_for_every_mcu_audio_board(self):
  from test_s3_product_regressions import run_c
  for board in mcu_audio_boards():
   capable = board.data['platform'] == 'beken'
   with self.subTest(board=board.id):
    run_c('#define RECOVERY_CAPABLE '+str(int(capable))+r'''
#include "xiaotai_audio_recovery.h"
#include <assert.h>
int main(void){
 xiaotai_audio_recovery_t state={0};
 xiaotai_audio_recovery_stamp_t stamp={.samples=320,.epoch=1,.stream=14};
 for(unsigned i=0;i<3;i++){
  stamp.media_ms=i*20;stamp.rx_ms=i;
  xiaotai_audio_recovery_plan_t p=xiaotai_audio_recovery_plan(&state,&stamp,RECOVERY_CAPABLE,true);
  assert(!p.discard && p.missing_frames==0);
  if(p.reset)xiaotai_audio_recovery_begin(&state,&stamp);
  xiaotai_audio_recovery_commit_packet(&state,&stamp,p,true);
 }
 stamp.media_ms=100;stamp.rx_ms=3;
 xiaotai_audio_recovery_plan_t p=xiaotai_audio_recovery_plan(&state,&stamp,RECOVERY_CAPABLE,true);
 assert(p.missing_frames==(RECOVERY_CAPABLE?2:0));
 for(unsigned i=0;i<p.missing_frames;i++)xiaotai_audio_recovery_commit_missing(&state);
 xiaotai_audio_recovery_commit_packet(&state,&stamp,p,true);
 stamp.media_ms=60;stamp.rx_ms=1000;
 assert(xiaotai_audio_recovery_plan(&state,&stamp,RECOVERY_CAPABLE,true).discard);
 stamp.media_ms=140;stamp.epoch=2;
 p=xiaotai_audio_recovery_plan(&state,&stamp,RECOVERY_CAPABLE,true);
 assert(p.reset && !p.discard && !p.missing_frames);
}
''', [ROOT/'platforms/common/include'])
    # ESP keeps its existing decode path until its native capability is verified.
    if not capable:
     project=ROOT/board.project_dir
     cmake=(project/'components/starter_media/CMakeLists.txt').read_text()
     adapter=MEDIA if 'starter_media_s3/starter_media.c' in cmake else P4
     self.assertNotIn('xiaotai_opus_plc_decode(',adapter.read_text())

 def test_sender_pauses_replay_for_every_mcu_audio_board(self):
  """Replay the same captured sender timeline on the shared MCU call adapters."""
  from test_s3_product_regressions import run_c
  # (start_ms, gap_ms) from a 2026-11-23 lckfb-esp32s3 capture: the sender omits
  # silent frames, so its media clock leaves these holes between words.
  gaps=[(100,100),(260,160),(560,140),(720,100),(840,180),(1140,240),(1400,60),
        (1600,60),(1680,60),(1760,100),(1880,100),(2640,300),(3080,140),(3240,280),
        (4780,280),(5080,20),(5240,60),(5340,80),(5440,80),(5540,80),(6960,300),
        (7400,160),(7720,140)]
  stamps=[];ts=20
  holes=dict(gaps)
  while ts<=8400:
   stamps.append(ts)
   ts+=20
   if ts in holes: ts+=holes[ts]
  for board in mcu_audio_boards():
   capable = board.data['platform'] == 'beken'
   concealed = 40 if capable else 0
   floor = concealed + 20 if concealed >= 20 else 20
   expected=sum(g for _,g in gaps if g>=floor)
   with self.subTest(board=board.id):
    run_c('#define CONCEALED_MS '+str(concealed)+'\nstatic const unsigned stamps[]={'+
      ','.join(map(str,stamps))+'};\n#define COUNT '+str(len(stamps))+'\n#define EXPECTED '+str(expected)+r'''
#include "xiaotai_audio_pause.h"
#include <assert.h>
int main(void){
 xiaotai_audio_pause_t state={0}; xiaotai_audio_pause_stats_t stats={0};
 for(unsigned i=0;i<COUNT;i++){
  unsigned pause=xiaotai_audio_pause_plan(&state,stamps[i],14,320,CONCEALED_MS);
  xiaotai_audio_pause_stats_add(&stats,pause);
 }
 assert(stats.total_ms==EXPECTED);
 /* New turn: the first packet has no pause and the old timeline is forgotten. */
 xiaotai_audio_pause_reset(&state);
 assert(xiaotai_audio_pause_plan(&state,90000,14,320,CONCEALED_MS)==0);
 /* Late and duplicate packets never move the timeline backwards. */
 assert(xiaotai_audio_pause_plan(&state,90000,14,320,CONCEALED_MS)==0);
 assert(xiaotai_audio_pause_plan(&state,90020,14,320,CONCEALED_MS)==0);
 /* A stall is capped; a foreign stream restarts instead of inventing a pause. */
 assert(xiaotai_audio_pause_plan(&state,95000,14,320,CONCEALED_MS)==XIAOTAI_AUDIO_PAUSE_MAX_MS);
 assert(xiaotai_audio_pause_plan(&state,200000,15,320,CONCEALED_MS)==0);
}
''',[ROOT/'platforms/common/include'])
   # The adapter must use the shared planner with its decoder capability.
   if capable:
    source=(ROOT/'platforms/beken/runtime/src/xiaotai_audio.c').read_text()
    self.assertIn('XIAOTAI_AUDIO_PAUSE_DECODER_SPAN_MS',source)
   else:
    source=(ROOT/'platforms/esp-idf/components/starter_media_common/src/starter_ai_playout.c').read_text()
    self.assertIn('xiaotai_audio_pause_plan(&s_pause, media_ms, stream, samples, 0U)',source)
   self.assertIn('xiaotai_audio_pause_plan(',source)

 def test_rv1106_ai_prefix_keeps_order_under_native_sink_backpressure(self):
  from test_s3_product_regressions import run_c
  project = find_board(load_boards(ROOT), 'rv1106').project_path(ROOT)
  source = (project / 'vendor/device-core/src/tirtc_ai.c').read_text(encoding='utf-8')
  limits = '\n'.join(line for line in source.splitlines()
                    if line.startswith('#define AI_START_AUDIO_'))
  queue = '\n'.join(function(source, name) for name in (
      '_ai_start_audio_clear_locked', '_ai_start_audio_enqueue_locked',
      '_ai_start_audio_temporary', '_ai_start_audio_check_locked',
      '_ai_start_audio_drain_locked'))
  run_c(limits + r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
enum { DEVICE_BUSINESS_AI, SESS_IN_CALL };
typedef struct { unsigned length, ts; } TIRTCFRAMEINFO;
typedef struct {
 TIRTCFRAMEINFO frame;
 uint64_t generation, media_generation, received_order;
 int64_t received_ms;
} AiStartAudio;
typedef struct {
 AiStartAudio startup_audio[AI_START_AUDIO_PACKETS];
 unsigned char startup_audio_data[AI_START_AUDIO_STORAGE];
 unsigned startup_audio_head, startup_audio_count;
 unsigned startup_audio_data_head, startup_audio_data_used;
 int startup_audio_gate, startup_audio_error;
 uint64_t startup_audio_generation, connect_generation, received_order;
 int terminal_pending, active, rx_blocked, session_state;
} AiState;
static int g_stop, sink_busy;
static unsigned sink_count, sink_pts[2];
static uint64_t media_generation;
static int64_t time_ms;
static int64_t now_ms(void){return time_ms;}
static uint64_t device_adapter_session_generation(int business){return media_generation;}
static int _ai_submit_audio_locked(const TIRTCFRAMEINFO *frame,const void *data){
 if(sink_busy)return -EAGAIN;
 assert(sink_count < 2 && *(const unsigned char *)data == frame->ts);
 sink_pts[sink_count++]=frame->ts;
 return 0;
}
''' + queue + r'''
int main(void){
 static AiState state={.connect_generation=1,.active=1,.session_state=SESS_IN_CALL};
 const TIRTCFRAMEINFO first={1,20}, second={1,40};
 const unsigned char data1=20, data2=40, replacement=99;
 sink_busy=1;
 _ai_start_audio_enqueue_locked(&state,&first,&data1);
 _ai_start_audio_enqueue_locked(&state,&second,&data2);
 assert(_ai_start_audio_drain_locked(&state)==0 && state.startup_audio_count==2 && sink_count==0);
 sink_busy=0;
 assert(_ai_start_audio_drain_locked(&state)==0 && !state.startup_audio_gate);
 assert(sink_count==2 && sink_pts[0]==20 && sink_pts[1]==40);
 _ai_start_audio_clear_locked(&state);
 for(unsigned i=0;i<AI_START_AUDIO_PACKETS;i++)
  _ai_start_audio_enqueue_locked(&state,&first,&data1);
 _ai_start_audio_enqueue_locked(&state,&second,&replacement);
 assert(state.startup_audio_error==-ENOBUFS && state.startup_audio_count==AI_START_AUDIO_PACKETS);
 assert(state.startup_audio_data[0]==data1 && state.startup_audio[0].frame.ts==first.ts);
 _ai_start_audio_clear_locked(&state);
 _ai_start_audio_enqueue_locked(&state,&first,&data1);
 ++media_generation;
 assert(_ai_start_audio_drain_locked(&state)==-ESTALE && sink_count==2);
 _ai_start_audio_clear_locked(&state);
 _ai_start_audio_enqueue_locked(&state,&first,&data1);
 time_ms+=AI_START_AUDIO_MAX_AGE_MS+1;
 assert(_ai_start_audio_drain_locked(&state)==-ETIMEDOUT && sink_count==2);
}
''')

 def test_short_gap_after_successful_write_keeps_playout_running(self):
  from test_esp_ai_playout import run_playout
  run_playout(r"""
 const uint8_t packet[] = {0x08};
 for (unsigned gap = 119; gap <= 120; ++gap) {
     starter_ai_playout_reset(7);
     for (unsigned i = 0; i < 10; ++i)
         starter_ai_playout_admit(7, packet, 1);
     assert(starter_ai_playout_ready(7, 1000, 1000, 0));
     for (unsigned i = 0; i < 10; ++i)
         starter_ai_playout_retire(7, 320);
     starter_ai_playout_written(7, 320, 1000);
     starter_ai_playout_admit(7, packet, 1);
     unsigned arrival = 1000 + gap;
     assert(starter_ai_playout_ready(7, arrival + 80, arrival, 1090) == (gap < 120));
     assert(starter_ai_playout_status().underruns == (gap == 120));
 }
 """)

 def test_ai_prefill_covers_delayed_second_burst(self):
  from test_esp_ai_playout import run_playout
  run_playout(r"""
 const uint8_t packet[] = {0x08}; /* 20 ms Opus */
 starter_ai_playout_reset(7);
 for (unsigned batch = 0; batch < 2; ++batch) {
     for (unsigned i = 0; i < 5; ++i)
         assert(starter_ai_playout_admit(7, packet, 1) == 320);
     unsigned arrival = 1000 + 150 * batch;
     assert(starter_ai_playout_ready(7, arrival, 1000, 0) == (batch == 1));
 }
 for (unsigned i = 0; i < 10; ++i)
     starter_ai_playout_retire(7, 320);
 assert(starter_ai_playout_status().queued_samples == 0);
 """)

 def test_business_decision_is_independent_of_board_budgets(self):
  from test_s3_product_regressions import run_c
  for age,capacity in ((80,8),(160,64),(240,128)):
   run_c(f'#define XIAOTAI_LIVE_RX_MS {age}U\n'
         f'#define XIAOTAI_AI_PACKET_CAPACITY {capacity}U\n'+r'''#include "xiaotai_media_policy.h"
#include <assert.h>
int main(void){
 assert(xiaotai_media_overflow(true)==XIAOTAI_QUEUE_REJECT_NEW);
 assert(xiaotai_media_overflow(false)==XIAOTAI_QUEUE_REPLACE_OLDEST);
 assert(!xiaotai_media_expired(1000+XIAOTAI_LIVE_RX_MS-1,1000,XIAOTAI_LIVE_RX_MS));
 assert(xiaotai_media_expired(1000+XIAOTAI_LIVE_RX_MS,1000,XIAOTAI_LIVE_RX_MS));
 assert(xiaotai_media_expired(144,0xfffffff0U,160));
 assert(!xiaotai_media_expired(143,0xfffffff0U,160));
}
''', [ROOT/'platforms/common/include'])

 def test_live_ingress_keeps_newest_and_ai_preserves_prefix(self):
  self.replay(False)

 def test_two_producers_and_sink_preserve_slot_ownership(self):
  self.replay(True)

 def replay(self, threaded):
  for path in (MEDIA,P4):
   source=path.read_text()
   helpers=function(source,'update_max_counter')
   if 'static void audio_rx_record_arrival(' in source:
    helpers=function(source,'update_max_counter')+function(source,'audio_rx_record_arrival')
   run_media_c(f'#define RUN_THREADED {int(threaded)}\n'+r'''
#include <assert.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sched.h>
/* The test runner may use ptrace, which LSan cannot support. This replay checks
 * ASan/UBSan and fixed-pool accounting; it is not a heap-leak certification. */
const char *__asan_default_options(void){return "detect_leaks=0";}
#define pdTRUE 1
#define STARTER_TIRTC_AI 2
#define AUDIO_RX_QUEUE_DEPTH 64
#define AUDIO_RX_LIVE_QUEUE_DEPTH 8
#define AUDIO_RX_BYTES 1500
#define AUDIO_PACKET_MS 20
#define ESP_LOGW(...) ((void)0)
typedef int starter_tirtc_mode_t;
typedef struct {unsigned length,timestamp_ms;} starter_tirtc_frame_t;
typedef struct {int mode;uint32_t generation;starter_tirtc_frame_t frame;uint32_t received_at_ms,arrival_gap_ms;uint16_t pcm_samples;uint8_t payload[1500];} audio_rx_item_t;
typedef struct {uint8_t slots[64];unsigned head,count;} queue_t;
static queue_t freeq,readyq,*s_audio_rx_free_queue=&freeq,*s_audio_rx_ready_queue=&readyq;
static audio_rx_item_t pool[64],*s_audio_rx_pool=pool;
static atomic_uint s_audio_dropped,s_audio_rx_overflow,s_audio_playback_pending,s_audio_received,s_audio_rx_last_ms;
atomic_uint_fast32_t s_audio_rx_queue_peak,s_audio_rx_burst_max,s_audio_rx_burst_window;
static unsigned now=1000;static bool fail_publish;
static void (*receive_hook)(void);
static int64_t esp_timer_get_time(void){return (int64_t)now*1000;}
static bool same_session(int mode,unsigned generation){return generation==7;}
static pthread_mutex_t queue_lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned uxQueueMessagesWaiting(queue_t*q){pthread_mutex_lock(&queue_lock);unsigned n=q->count;pthread_mutex_unlock(&queue_lock);return n;}
static int xQueueReceive(queue_t*q,uint8_t*v,unsigned timeout){
 if(q==&freeq && receive_hook){void(*hook)(void)=receive_hook;receive_hook=NULL;hook();}
 pthread_mutex_lock(&queue_lock);int ok=q->count!=0;
 if(ok){*v=q->slots[q->head++%64];q->count--;}
 pthread_mutex_unlock(&queue_lock);return ok;
}
static int xQueueSend(queue_t*q,const uint8_t*v,unsigned timeout){
 pthread_mutex_lock(&queue_lock);int ok=q->count<64 && !(q==&readyq&&fail_publish);
 if(ok)q->slots[(q->head+q->count++)%64]=*v;
 pthread_mutex_unlock(&queue_lock);return ok;
}
/* Interleave another receiver just before each pending-count CAS. Both
 * interleavings represent a valid change to the pending count, with many
 * free slots left. */
static unsigned competing_callbacks;
static bool preempting;
static void (*compete)(void);
#undef atomic_compare_exchange_strong
#define atomic_compare_exchange_strong(p, expected, desired) \
 (run_competitor(),atomic_compare_exchange_strong_explicit(p,expected,desired,memory_order_seq_cst,memory_order_seq_cst))
static void run_competitor(void){
 if(competing_callbacks && !preempting){
  --competing_callbacks;preempting=true;compete();preempting=false;
 }
}
''' + helpers + function(source,'starter_media_submit_audio') + r'''
static void release_all(void){uint8_t slot;while(xQueueReceive(&readyq,&slot,0)){xQueueSend(&freeq,&slot,0);atomic_fetch_sub(&s_audio_playback_pending,1);}}
static atomic_uint producers_done;
static void *producer(void *arg){
 unsigned base=(unsigned)(uintptr_t)arg*100000;
 for(unsigned i=0;i<20000;i++){
  uint8_t data[160]={0};starter_tirtc_frame_t f={.length=160,.timestamp_ms=base+i};
  memcpy(data,&f.timestamp_ms,sizeof(f.timestamp_ms));
  starter_media_submit_audio(1,7,&f,data);
  assert(s_audio_playback_pending<=8);
 }
 atomic_fetch_add(&producers_done,1);return NULL;
}
static void *sink(void *unused){
 while(producers_done<2 || s_audio_playback_pending){
  uint8_t slot;if(!xQueueReceive(&readyq,&slot,0)){sched_yield();continue;}
  audio_rx_item_t *item=&pool[slot];unsigned stamp=item->frame.timestamp_ms;
  sched_yield(); /* allow producers to try to reclaim while sink holds it */
  assert(item->frame.length==160 && item->frame.timestamp_ms==stamp);
  assert(memcmp(item->payload,&stamp,sizeof(stamp))==0);
  atomic_fetch_sub(&s_audio_playback_pending,1);memset(item,0,sizeof(*item));
  assert(xQueueSend(&freeq,&slot,0));
 }
 return NULL;
}
static void competing_ai(void){
 uint8_t payload[]={0x08};starter_tirtc_frame_t frame={.length=1,.timestamp_ms=303};
 starter_media_submit_audio(STARTER_TIRTC_AI,7,&frame,payload);
}
static void concurrent_arrival(void){uint8_t data[160]={0};starter_tirtc_frame_t f={.length=160,.timestamp_ms=200};starter_media_submit_audio(1,7,&f,data);}
int main(void){
 for(uint8_t i=0;i<64;i++)xQueueSend(&freeq,&i,0);
 uint8_t data[160]={0x08};starter_tirtc_frame_t f={.length=160};
 for(unsigned mode=1;mode<=5;mode++){
  if(mode==2)continue;
  for(unsigned i=0;i<8;i++){f.timestamp_ms=i;starter_media_submit_audio(mode,7,&f,data);}
  uint8_t held;assert(xQueueReceive(&readyq,&held,0));
  f.timestamp_ms=8;starter_media_submit_audio(mode,7,&f,data);
  assert(pool[held].frame.timestamp_ms==0 && readyq.count==7);
  for(unsigned i=2;i<=8;i++){uint8_t slot;assert(xQueueReceive(&readyq,&slot,0));assert(pool[slot].frame.timestamp_ms==i);xQueueSend(&freeq,&slot,0);atomic_fetch_sub(&s_audio_playback_pending,1);}
  xQueueSend(&freeq,&held,0);atomic_fetch_sub(&s_audio_playback_pending,1);
  assert(s_audio_playback_pending==0 && freeq.count==64);
 }
 assert(s_audio_rx_overflow==4 && s_audio_dropped==4);
 fail_publish=true;starter_media_submit_audio(1,7,&f,data);assert(freeq.count==64 && s_audio_playback_pending==0);fail_publish=false;
 /* A second SDK callback preempts the first between capacity check and take. */
 for(unsigned i=0;i<7;i++)starter_media_submit_audio(1,7,&f,data);
 receive_hook=concurrent_arrival;starter_media_submit_audio(1,7,&f,data);
 assert(readyq.count==8 && s_audio_playback_pending==8);
 release_all();assert(freeq.count==64 && s_audio_playback_pending==0);
 /* Failed publication after reclaim must retire exactly one old pending slot. */
 for(unsigned i=0;i<8;i++)starter_media_submit_audio(1,7,&f,data);
 fail_publish=true;starter_media_submit_audio(1,7,&f,data);fail_publish=false;
 assert(readyq.count==7 && s_audio_playback_pending==7 && freeq.count==57);
 release_all();assert(freeq.count==64 && s_audio_playback_pending==0);
 starter_ai_playout_reset(7);
 compete=competing_ai;competing_callbacks=2;
 f.timestamp_ms=999;starter_media_submit_audio(STARTER_TIRTC_AI,7,&f,data);
 unsigned observed=0;uint8_t taken;
 while(xQueueReceive(&readyq,&taken,0)){
  if(pool[taken].frame.timestamp_ms==999)++observed;
  starter_ai_playout_retire(7,pool[taken].pcm_samples);
  atomic_fetch_sub(&s_audio_playback_pending,1);assert(xQueueSend(&freeq,&taken,0));
 }
 assert(observed==1 && freeq.count==64);
 competing_callbacks=0;
 for(unsigned i=0;i<65;i++){f.timestamp_ms=i;starter_media_submit_audio(2,7,&f,data);}
 assert(readyq.count==64 && s_audio_playback_pending==64);
 for(unsigned i=0;i<64;i++){uint8_t slot;assert(xQueueReceive(&readyq,&slot,0));assert(pool[slot].frame.timestamp_ms==i);atomic_fetch_sub(&s_audio_playback_pending,1);starter_ai_playout_retire(7,pool[slot].pcm_samples);memset(&pool[slot],0,sizeof(pool[slot]));xQueueSend(&freeq,&slot,0);}
 /* Ten bursts with a 14-packet backlog, mixed 10/20 ms TOCs and wraparound.
  * Drop no packet within the 64-slot budget and preserve the entire payload. */
 unsigned next_seq=0, consumed_seq=0;
 const unsigned before_overflows=s_audio_rx_overflow;
 for(unsigned batch=0;batch<10;batch++){
  for(unsigned j=0;j<50;j++,next_seq++){
   memset(data,(uint8_t)next_seq,sizeof(data));
   data[0]=(next_seq%2)?0x08:0;
   f.timestamp_ms=next_seq;
   starter_media_submit_audio(STARTER_TIRTC_AI,7,&f,data);
  }
  unsigned keep=batch==9?0:14;
  while(readyq.count>keep){
   uint8_t slot;assert(xQueueReceive(&readyq,&slot,0));
   assert(pool[slot].frame.timestamp_ms==consumed_seq);
   assert(pool[slot].pcm_samples==(consumed_seq%2?320:160));
   for(unsigned k=1;k<sizeof(data);k++)assert(pool[slot].payload[k]==(uint8_t)consumed_seq);
   starter_ai_playout_retire(7,pool[slot].pcm_samples);
   atomic_fetch_sub(&s_audio_playback_pending,1);
   assert(xQueueSend(&freeq,&slot,0));consumed_seq++;
  }
 }
 assert(consumed_seq==500 && freeq.count==64 && s_audio_rx_overflow==before_overflows);
 if(RUN_THREADED){
  pthread_t a,b,c;assert(!pthread_create(&c,NULL,sink,NULL));
  assert(!pthread_create(&a,NULL,producer,(void*)1));assert(!pthread_create(&b,NULL,producer,(void*)2));
  assert(!pthread_join(a,NULL));assert(!pthread_join(b,NULL));assert(!pthread_join(c,NULL));
  assert(freeq.count==64 && readyq.count==0 && s_audio_playback_pending==0);
 }
}
''', libraries=['pthread'], threaded=True, sanitize=threaded)

if __name__=='__main__': unittest.main()
