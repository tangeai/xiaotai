"""Exercise S3 media workers at the codec, TiRTC and board PCM boundaries."""
import unittest
from test_s3_product_regressions import MEDIA, ROOT, function, run_c
from test_esp_ai_playout import run_media_c as run_c
from test_s3_playback_drain import playback_fixture

COMMON = f'#include "{ROOT / "platforms/esp-idf/components/starter_media_common/include/starter_playback_scope.h"}"\n' + f'#include "{ROOT / "platforms/esp-idf/components/starter_media_common/include/starter_audio_capture.h"}"\n' + r'''
starter_audio_capture_t s_audio_capture;
starter_playback_scope_t s_playback_scope = {.lock=ATOMIC_FLAG_INIT};
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdatomic.h>
#include <setjmp.h>
#define ESP_OK 0
#define ESP_AUDIO_ERR_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define TAG "test"
#define pdTRUE 1
#define portMAX_DELAY 0
#define pdMS_TO_TICKS(x) (x)
#define STARTER_TIRTC_AI 2
#define STARTER_TIRTC_H5 1
#define STARTER_TIRTC_CALL 4
#define STARTER_TIRTC_ROOM 5
#define CALL_WIDE_AUDIO_STREAM 12U
#define CALL_WIDE_FRAME_BYTES 320U
#define AUDIO_PACKET_SAMPLES 160U
#define ALAW_PACKET_SAMPLES 160U
#define OPUS_PACKET_SAMPLES 320U
#define AUDIO_PACKET_SAMPLES_MAX 320U
#define OPUS_MAX_PACKET_BYTES 512U
#define AUDIO_RX_BYTES 1500U
#define AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT 4U
typedef int starter_tirtc_mode_t;
typedef int esp_err_t;
typedef int esp_audio_err_t;
typedef struct {uint8_t *buffer;size_t len;} esp_audio_enc_in_frame_t;
typedef struct {uint8_t *buffer;size_t len,encoded_bytes;} esp_audio_enc_out_frame_t;
typedef struct {uint8_t *buffer;size_t len,consumed;} esp_audio_dec_in_raw_t;
typedef struct {uint8_t *buffer;size_t len,decoded_size;} esp_audio_dec_out_frame_t;
typedef struct {int sample_rate,channel,bits_per_sample;} esp_audio_dec_info_t;
void *s_g711_encoder,*s_opus_encoder,*s_g711_decoder,*s_opus_decoder;
typedef struct {uint32_t generation,count;uint64_t total_us;} audio_timing_average_t;
audio_timing_average_t s_encode_average,s_decode_average,s_lock_average,s_write_average;
atomic_uint_fast32_t s_audio_encode_avg_us,s_audio_decode_avg_us,
    s_audio_lock_avg_us,s_audio_write_avg_us,s_audio_encode_max_us;
static int mode=STARTER_TIRTC_AI;
int codec_error;
static uint32_t active_generation=7;
static unsigned resets;
static int esp_opus_enc_reset(void *handle){resets++;return 0;}
static int esp_opus_dec_reset(void *handle){resets++;return 0;}
static bool same_session(int m,uint32_t g){return m==mode && g==active_generation;}
'''

COMMON += f'#include "{ROOT / "platforms/common/include/xiaotai_media_policy.h"}"\n'
COMMON += f'#include "{ROOT / "platforms/esp-idf/components/starter_media_common/include/starter_send_log.h"}"\n'

class S3OpusMedia(unittest.TestCase):
    def test_codec_configuration_and_server_negotiation_agree(self):
        runtime=(ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c').read_text()
        run_c(COMMON + r'''
#define ESP_FAIL -1
#define ESP_AUDIO_SAMPLE_RATE_16K 16000
#define ESP_AUDIO_MONO 1
#define ESP_AUDIO_BIT16 16
#define ESP_OPUS_ENC_FRAME_DURATION_20_MS 20
#define ESP_OPUS_DEC_FRAME_DURATION_20_MS 20
#define ESP_OPUS_DEC_FRAME_DURATION_120_MS 120
#define ESP_OPUS_ENC_APPLICATION_VOIP 1
typedef struct {int sample_rate,channel,bits_per_sample,bitrate,frame_duration,
    application_mode,complexity;bool enable_vbr;} esp_opus_enc_config_t;
typedef struct {int sample_rate,channel,frame_duration;} esp_opus_dec_cfg_t;
#define ESP_OPUS_ENC_CONFIG_DEFAULT() {0}
#define ESP_OPUS_DEC_CONFIG_DEFAULT() {0}
static bool decoder_fails;
static unsigned closes;
static int esp_opus_enc_open(void *cfg,unsigned size,void **handle){
    esp_opus_enc_config_t *c=cfg;assert(size==sizeof(*c));
    assert(c->sample_rate==16000 && c->channel==1 && c->bits_per_sample==16);
    assert(c->bitrate==16000 && c->frame_duration==20 && c->enable_vbr && c->complexity==0);
    *handle=(void *)1;return 0;
}
static int esp_opus_dec_open(void *cfg,unsigned size,void **handle){
    esp_opus_dec_cfg_t *c=cfg;assert(size==sizeof(*c));
    assert(c->sample_rate==16000 && c->channel==1 && c->frame_duration==120);
    *handle=decoder_fails ? NULL : (void *)2;return decoder_fails ? -1 : 0;
}
static void esp_opus_enc_close(void *handle){assert(handle==(void *)1);closes++;}
typedef struct {int type;double valuedouble;const char *valuestring;} cJSON;
static cJSON codec={2,0,"opus"},rate={3,16000,NULL},channels={3,1,NULL};
static bool cJSON_IsObject(const cJSON *p){return p && p->type==1;}
static bool cJSON_IsString(const cJSON *p){return p && p->type==2;}
static bool cJSON_IsNumber(const cJSON *p){return p && p->type==3;}
static const cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *p,const char *key){
    if(strcmp(key,"codec")==0)return &codec;
    if(strcmp(key,"sample_rate")==0)return &rate;
    return &channels;
}
''' + function(MEDIA.read_text(),'opus_init') + function(runtime,'ai_audio_profile_valid') + r'''
int main(void){starter_ai_playout_reset(7);
    assert(opus_init()==0 && s_opus_encoder && s_opus_decoder);
    decoder_fails=true;assert(opus_init()==-1 && !s_opus_encoder && closes==1);
    cJSON profile={1,0,NULL};assert(ai_audio_profile_valid(&profile, false));
    codec.valuestring="alaw";assert(!ai_audio_profile_valid(&profile, false));
    codec.valuestring="opus";rate.valuedouble=8000;assert(!ai_audio_profile_valid(&profile, false));
    rate.valuedouble=16000;channels.valuedouble=2;assert(!ai_audio_profile_valid(&profile, false));
    channels.valuedouble=1;assert(!ai_audio_profile_valid(NULL, false));
}
''')

    def test_wake_tail_and_live_audio_join_without_rate_or_timestamp_mixing(self):
        self.check_preroll(g711=False)

    def check_preroll(self, g711, source_path=MEDIA):
        source = source_path.read_text()
        capture = function(source, 'audio_capture_task')
        start = capture.index('        bool ai_opus =' if '        bool ai_opus =' in capture else '        bool replay =')
        body = capture[start:capture.rfind('\n    }')]
        preroll = ROOT / 'platforms/esp-idf/components/starter_media_common'
        preroll_declaration = ('static int16_t packet_pcm[320],preroll_pcm[320],sent[2][320];\n'
                               'static const size_t preroll_packet_samples=160;\n'
                               if 'generation, preroll_pcm,' in body else
                               'static int16_t packet_pcm[320],preroll_8k[160],sent[2][320];\n')
        run_c(f'#define CONFIG_STARTER_AI_UPLINK_G711A {int(g711)}\n' + COMMON + '#include "' + str(preroll / 'include/starter_preroll.h') + '"\n' +
              (preroll / 'src/starter_preroll.c').read_text().replace('#include "starter_preroll.h"', '') + r'''
#define AUDIO_PACKET_MS 20U
static starter_preroll_t s_preroll;
static uint32_t s_expected_wake_token;
static int s_preroll_mutex;
static size_t packet_samples;
static uint32_t next_timestamp_ms;
''' + preroll_declaration + r'''
static uint32_t timestamps[2];
static unsigned packets;
static struct {const int16_t *pcm_16k,*pcm_8k;size_t samples_16k,samples;} clean;
static int xSemaphoreTake(int h,int timeout){return pdTRUE;}
static void xSemaphoreGive(int h){}
static bool starter_tirtc_audio_ready(void){return true;}
static int64_t esp_timer_get_time(void){return 1000000;}
static bool enqueue_uplink_pcm(int m,uint32_t g,uint32_t ts,const int16_t *pcm,size_t samples,unsigned epoch){
    assert(m==STARTER_TIRTC_AI && g==7 && samples==(CONFIG_STARTER_AI_UPLINK_G711A ? 160 : 320) && packets<2);
    timestamps[packets]=ts;memcpy(sent[packets++],pcm,samples*2);return true;
}
''' + function(source, 'prepare_ai_preroll_pcm') + r'''
static void capture_step(void){uint32_t generation=7;unsigned mute_epoch=0;do{
''' + body + r'''
}while(0);}
int main(void){starter_ai_playout_reset(7);
    int16_t memory[1000],history[173],live[294];
    for(int i=0;i<173;i++)history[i]=i;
    for(int i=0;i<294;i++)live[i]=1000+i;
    starter_preroll_init(&s_preroll,memory,1000);
    starter_preroll_append(&s_preroll,history,173,1000);
    s_expected_wake_token=starter_preroll_prepare(&s_preroll,978,1000);
    assert(starter_preroll_bind(&s_preroll,s_expected_wake_token,7,1000));
    capture_step();
    assert(packets==1 && packet_samples==(CONFIG_STARTER_AI_UPLINK_G711A ? 13 : 26) && s_expected_wake_token==0);
    clean.pcm_8k=live;clean.samples=147;
    clean.pcm_16k=live;clean.samples_16k=294;capture_step();
    assert(packets==2 && packet_samples==0);
    assert(timestamps[1]-timestamps[0]==20);
    if(CONFIG_STARTER_AI_UPLINK_G711A){
        assert(sent[0][0]==0 && sent[0][159]==159);
        assert(sent[1][0]==160 && sent[1][12]==172);
        assert(sent[1][13]==1000 && sent[1][159]==1146);
    }else{
        assert(sent[0][0]==0 && sent[0][318]==159 && sent[0][319]==159);
        assert(sent[1][0]==160 && sent[1][24]==172 && sent[1][25]==172);
        assert(sent[1][26]==1000 && sent[1][319]==1293);
    }
}
''')

    def test_uplink_selects_codec_and_preserves_20ms_frames(self):
        self.check_uplink(g711=False)

    def test_uplink_discards_frames_invalidated_during_encoding(self):
        for g711 in (False, True):
            for interruption in range(1, 9):
                with self.subTest(g711=g711, interruption=interruption):
                    self.check_uplink(g711, interruption)

    def test_wideband_uses_aligned_16k_pcm_and_keeps_legacy_fallback(self):
        self.check_uplink(g711=True, alaw16=True, call_wide=True)

    def test_aquarium_call_gate_during_mute_reopen_and_teardown(self):
        for peer_wide in (False, True):
            for interruption in (9, 10, 11):
                with self.subTest(peer_wide=peer_wide, interruption=interruption):
                    self.check_uplink(g711=True, alaw16=True, call_wide=True,
                                      interruption=interruption, peer_wide=peer_wide)

    def check_uplink(self, g711, interruption=0, alaw16=False, call_wide=False, peer_wide=False):
        media = MEDIA.read_text()
        aquarium = (ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_aquarium.inc').read_text()
        run_c(f'#define CONFIG_STARTER_AI_UPLINK_G711A {int(g711)}\n'
              f'#define CONFIG_STARTER_AI_UPLINK_G711A_16K {int(alaw16)}\n'
              f'#define CONFIG_STARTER_CALL_WIDEBAND_TRIAL {int(call_wide)}\n'
              f'#define PEER_WIDE {int(peer_wide)}\n'
              f'#define INTERRUPT_CASE {interruption}\n' + COMMON + r'''
typedef struct {int mode;uint32_t generation,timestamp_ms,queued_at_ms;unsigned mute_epoch;
    size_t sample_count;int16_t pcm[320];
    bool has_wide_pcm;int16_t wide_pcm[320];} audio_tx_item_t;
static audio_tx_item_t pool[1],*s_audio_tx_pool=pool;
static int s_audio_tx_ready_queue=1,s_audio_tx_free_queue=2;
static atomic_uint s_mute_epoch,s_audio_sent,s_audio_dropped;
static atomic_bool s_microphone_muted,s_uplink_enabled=true,s_room_pressed;
static jmp_buf done;
static unsigned reads,opus_enc,alaw_enc,opus_send,alaw_send;
static bool peer_subscribed_wide;
static unsigned wide_send;
static bool starter_tirtc_call_wideband_ready(uint32_t generation) {
    return peer_subscribed_wide && generation == active_generation;
}
static size_t encoded_size=37;
static unsigned interrupt_encode, encode_warnings;
static void *s_ai_g711_encoder=(void *)2;
static bool transport_ready=true,expired_input;
#define AQUARIUM_ACTIVE 4
static struct {int phase;bool linked;} s_aqua={AQUARIUM_ACTIVE,true};
static bool s_aqua_mic_owned,s_aqua_saved_mute;
static void *s_preroll_mutex;
static struct {uint32_t generation;} s_preroll;
static uint32_t s_expected_wake_token;
static int xSemaphoreTake(void *m,int timeout){assert(0);return 0;}
static void xSemaphoreGive(void *m){assert(0);}
static void starter_preroll_clear(void *p){assert(0);}
static void starter_voice_set_listening(bool enabled){assert(!enabled);}
''' + function(media, 'starter_media_set_microphone_muted') +
              function(media, 'starter_media_set_uplink_enabled') +
              function(aquarium, 'aqua_mic') + r'''
#undef ESP_LOGW
#define ESP_LOGW(...) ((void)++encode_warnings)
static int64_t clock_us;
static int64_t esp_timer_get_time(void){return clock_us;}
static bool starter_tirtc_audio_ready(void){return transport_ready;}
static int xQueueReceive(int q,uint8_t *slot,int wait){
    if(reads++) {longjmp(done,1);} *slot=0;return pdTRUE;
}
static int xQueueSend(int q,uint8_t *slot,int wait){return pdTRUE;}
static int encode(esp_audio_enc_in_frame_t *in,esp_audio_enc_out_frame_t *out,bool opus){
    clock_us+=opus ? 3000 : 800;
    bool wide = CONFIG_STARTER_CALL_WIDEBAND_TRIAL && mode==STARTER_TIRTC_CALL &&
                peer_subscribed_wide && pool[0].has_wide_pcm;
    assert(in->len==(wide || opus || (CONFIG_STARTER_AI_UPLINK_G711A_16K && mode==STARTER_TIRTC_AI) ? 640U : 320U));
    assert(((int16_t *)in->buffer)[0]==(wide ? -300 : 42));
    switch(interrupt_encode) {
    case 1: s_microphone_muted=true;break;
    case 2: atomic_fetch_add(&s_mute_epoch,1);break;
    case 3: ++active_generation;break;
    case 4: mode=STARTER_TIRTC_H5;break;
    case 5: s_uplink_enabled=false;break;
    case 6: s_room_pressed=false;break;
    case 7: transport_ready=false;break;
    case 8: clock_us+=XIAOTAI_UPLINK_MAX_AGE_MS*1000;break;
    case 9: aqua_mic(false,NULL);break;
    case 10: aqua_mic(false,NULL);aqua_mic(true,NULL);break;
    case 11: s_aqua.linked=false;aqua_mic(false,NULL);break;
    }
    out->encoded_bytes=opus ? encoded_size : in->len / sizeof(int16_t);
    return codec_error;
}
static int esp_g711_enc_process(void *h,esp_audio_enc_in_frame_t *i,esp_audio_enc_out_frame_t *o){
    bool wide = CONFIG_STARTER_CALL_WIDEBAND_TRIAL && mode==STARTER_TIRTC_CALL &&
                peer_subscribed_wide && pool[0].has_wide_pcm;
    assert(h==((mode==STARTER_TIRTC_AI && CONFIG_STARTER_AI_UPLINK_G711A_16K) || wide ?
               s_ai_g711_encoder : s_g711_encoder));
    alaw_enc++;return encode(i,o,false);
}
static int esp_opus_enc_process(void *h,esp_audio_enc_in_frame_t *i,esp_audio_enc_out_frame_t *o){
    opus_enc++;return encode(i,o,true);
}
static int starter_tirtc_send_alaw(uint32_t ts,const void *data,uint32_t size){
    clock_us+=25000;
    assert((CONFIG_STARTER_AI_UPLINK_G711A || mode!=STARTER_TIRTC_AI) && ts==100 &&
           size==(mode==STARTER_TIRTC_AI && CONFIG_STARTER_AI_UPLINK_G711A_16K ? 320 : 160));
    alaw_send++;return 0;
}
static int starter_tirtc_send_opus(uint32_t ts,const void *data,uint32_t size){
    clock_us+=25000;
    assert(mode==STARTER_TIRTC_AI && ts==100 && size==encoded_size);opus_send++;return 0;
}
static int starter_tirtc_send_call_wideband(uint32_t g,uint32_t ts,const void *p,uint32_t size) {
    assert(g == active_generation && mode==STARTER_TIRTC_CALL && ts==100 && size==320);
    ++wide_send;
    return 0;
}
''' + playback_fixture(media) + function(media, 'update_max_counter') + function(media, 'update_timing_average') + function(media, 'uplink_allowed') + function(media, 'audio_uplink_task') + r'''
static void replay(void){
    reads=0;pool[0]=(audio_tx_item_t){.mode=mode,.generation=active_generation,.timestamp_ms=100,.queued_at_ms=(uint32_t)(clock_us/1000)-(expired_input?XIAOTAI_UPLINK_MAX_AGE_MS:0),
        .mute_epoch=atomic_load(&s_mute_epoch),
        .sample_count=mode==STARTER_TIRTC_AI && (!CONFIG_STARTER_AI_UPLINK_G711A ||
                       CONFIG_STARTER_AI_UPLINK_G711A_16K) ? 320 : 160};pool[0].pcm[0]=42;
    pool[0].has_wide_pcm = mode==STARTER_TIRTC_CALL;
    pool[0].wide_pcm[0] = -300;
    if(setjmp(done)==0) audio_uplink_task(NULL);
}
int main(void){starter_ai_playout_reset(7);
    for(int i=0;i<100;i++){
        active_generation=7+i;
        mode=STARTER_TIRTC_AI;encoded_size=37+i;replay();
        mode=STARTER_TIRTC_H5;replay();
    }
    unsigned expected_opus=CONFIG_STARTER_AI_UPLINK_G711A ? 0 : 100;
    unsigned expected_alaw=CONFIG_STARTER_AI_UPLINK_G711A ? 200 : 100;
    assert(opus_enc==expected_opus && alaw_enc==expected_alaw && opus_send==expected_opus && alaw_send==expected_alaw && resets==expected_opus);
    assert(atomic_load(&s_audio_encode_avg_us)==(CONFIG_STARTER_AI_UPLINK_G711A ? 800 : 1900));
    assert(atomic_load(&s_audio_encode_max_us)==(CONFIG_STARTER_AI_UPLINK_G711A ? 800 : 3000));
    mode=STARTER_TIRTC_AI;codec_error=-1;replay();assert(opus_send==expected_opus && alaw_send==expected_alaw);
    codec_error=0;s_microphone_muted=true;replay();assert(opus_enc+alaw_enc==201);
    s_microphone_muted=false;expired_input=true;replay();expired_input=false;
    assert(opus_enc+alaw_enc==201 && s_audio_dropped==1);
    if (CONFIG_STARTER_CALL_WIDEBAND_TRIAL) {
        mode = STARTER_TIRTC_CALL;
        replay();
        peer_subscribed_wide = true;
        replay();
        peer_subscribed_wide = false;
        replay();
        assert(alaw_send == expected_alaw + 2 && wide_send == 1);
    }
    if (INTERRUPT_CASE) {
        s_microphone_muted=false;s_room_pressed=true;
        mode=INTERRUPT_CASE>=9 ? STARTER_TIRTC_CALL :
            (INTERRUPT_CASE==6 ? STARTER_TIRTC_ROOM : STARTER_TIRTC_AI);
        if (mode==STARTER_TIRTC_CALL) {
            aqua_mic(true,NULL);
            peer_subscribed_wide=PEER_WIDE;
        }
        unsigned before_narrow=alaw_send, before_wide=wide_send;
        unsigned warnings=encode_warnings;
        interrupt_encode=INTERRUPT_CASE;replay();
        assert(opus_send==expected_opus && alaw_send==before_narrow && wide_send==before_wide);
        assert(encode_warnings==warnings); /* Cancellation is not a codec error. */
        assert(pool[0].sample_count==0); /* Return the slot even on cancellation. */
        if (INTERRUPT_CASE>=9) {
            assert(s_microphone_muted==(INTERRUPT_CASE==9));
            assert(s_uplink_enabled==(INTERRUPT_CASE!=11));
            interrupt_encode=0;
            replay();
            assert(alaw_send==before_narrow+(INTERRUPT_CASE==10 && !PEER_WIDE));
            assert(wide_send==before_wide+(INTERRUPT_CASE==10 && PEER_WIDE));
        }
    }
}
''')

    def test_downlink_opus_is_played_at_16k_without_double_upsampling(self):
        self.check_downlink(g711=False)

    def test_wideband_call_plays_20ms_at_native_rate(self):
        self.check_downlink(g711=True, call_wide=True)

    def check_downlink(self, g711, call_wide=False):
        run_c(f'#define CONFIG_STARTER_AI_UPLINK_G711A {int(g711)}\n'
              f'#define CONFIG_STARTER_CALL_WIDEBAND_TRIAL {int(call_wide)}\n' + COMMON + r'''
#define CONFIG_STARTER_AUDIO_PACKET_TRACE 1
#define AUDIO_TRACE_DEQUEUE 3
#define AUDIO_TRACE_WRITTEN 4
static void starter_audio_trace_record(unsigned s,uint32_t g,uint32_t t,uint32_t l,unsigned m,unsigned f,unsigned id,const void*d,uint32_t at,uint32_t detail){}
typedef struct {int mode;uint32_t generation;struct {size_t length;uint32_t timestamp_ms,media,flags,stream_id;} frame;
    uint32_t received_at_ms;uint8_t payload[1500];} audio_rx_item_t;
static int16_t s_decode_pcm[1500],s_play_stereo[6000];
static uint32_t s_playback_resampler_generation;
static int16_t s_playback_previous;
static atomic_uint s_audio_decode_failed,s_audio_decoded,s_audio_played,
    s_audio_write_failed,s_audio_playback_blocked;
static atomic_bool s_speaker_muted;
static int s_audio_output_mutex;
static bool s_amp_enabled=true;
static struct {unsigned playback_channels;} s_board_audio_format={2};
static unsigned opus_dec,alaw_dec,writes;
static size_t alaw_samples=160;
static int64_t clock_us;
static atomic_uint_fast32_t s_audio_decode_max_us,s_audio_lock_max_us,
    s_audio_write_max_us,s_audio_pcm_last_samples;
static int64_t esp_timer_get_time(void){return clock_us;}
static int decode(esp_audio_dec_out_frame_t *o,esp_audio_dec_info_t *info,bool opus){
    clock_us+=opus ? 3000 : 5000;
    size_t samples=opus ? 320 : alaw_samples;assert(o->len>=samples*2);
    for(size_t i=0;i<samples;i++)((int16_t *)o->buffer)[i]=(int16_t)(100+i);
    o->decoded_size=samples*2;info->sample_rate=opus ? 16000 : 8000;
    info->channel=1;info->bits_per_sample=16;return codec_error;
}
static int esp_g711a_dec_decode(void *h,esp_audio_dec_in_raw_t *i,esp_audio_dec_out_frame_t *o,esp_audio_dec_info_t *n){alaw_dec++;i->consumed=i->len;return decode(o,n,false);}
static int esp_opus_dec_decode(void *h,esp_audio_dec_in_raw_t *i,esp_audio_dec_out_frame_t *o,esp_audio_dec_info_t *n){opus_dec++;i->consumed=i->len;return decode(o,n,true);}
static int xSemaphoreTake(int h,int t){assert(s_play_stereo[0]==0x5555);clock_us+=1000;return pdTRUE;}
static void xSemaphoreGive(int h){}
static int write_pcm(void *context,const int16_t *pcm,size_t frames,size_t *written){
    clock_us+=20000;
    bool wide = CONFIG_STARTER_CALL_WIDEBAND_TRIAL && mode==STARTER_TIRTC_CALL && alaw_samples==320;
    assert(frames==(wide ? 320 : (mode==STARTER_TIRTC_AI ? 320 : alaw_samples*2)));
    assert(pcm[0]==100 && pcm[1]==100);
    if(wide)assert(pcm[2]==101 && pcm[3]==101);
    else if(mode==STARTER_TIRTC_AI)assert(pcm[2]==101 && pcm[3]==101);
    else assert(pcm[4]==100 && pcm[5]==100 && pcm[6]==101 && pcm[7]==101);
    *written=frames*4;writes++;return 0;
}
static struct {void *context;int (*write_pcm)(void *,const int16_t *,size_t,size_t *);} adapter={NULL,write_pcm},*s_audio_adapter=&adapter;
''' + playback_fixture(MEDIA.read_text()) + function(MEDIA.read_text(), 'update_max_counter') + function(MEDIA.read_text(), 'update_timing_average') + '\n#define AUDIO_PACKET_MS 20U\n#define OPUS_SAMPLE_RATE_HZ 16000U\n' + function(MEDIA.read_text(), 'play_ai_pause') + function(MEDIA.read_text(), 'play_audio_item') + r'''
static bool play(audio_rx_item_t *item){item->received_at_ms=(uint32_t)(esp_timer_get_time()/1000);memset(s_play_stereo,0x55,sizeof(s_play_stereo));return play_audio_item(item);}
int main(void){starter_ai_playout_reset(7);
    audio_rx_item_t item={.generation=7,.frame.length=37};
    for(int i=0;i<100;i++){
        item.generation=active_generation=7+i;
        mode=item.mode=STARTER_TIRTC_AI;assert(play(&item));
        assert(s_playback_scope.valid && s_playback_scope.generation==item.generation);
        uint32_t pcm_ms,dma_ms;audio_playback_timing(&pcm_ms,&dma_ms);
        assert(pcm_ms==(unsigned)i*40+20 && "written PCM duration must be reported");
        assert(dma_ms==90 && "a successful write is not an empty DMA ring");
        uint32_t published_ms=s_playback_scope.at_ms;
        mode=item.mode=STARTER_TIRTC_H5;assert(play(&item));
        assert(s_playback_scope.at_ms==published_ms); /* non-AI audio leaves scope alone */
    }
    assert(opus_dec==100 && alaw_dec==100 && writes==200 && resets==100);

    assert(atomic_load(&s_audio_decode_max_us)==5000);
    assert(atomic_load(&s_audio_lock_max_us)==1000);
    assert(atomic_load(&s_audio_write_max_us)==20000);
    assert(atomic_load(&s_audio_pcm_last_samples)==160);
    assert(atomic_load(&s_audio_decode_avg_us)==4000);
    assert(atomic_load(&s_audio_lock_avg_us)==1000);
    assert(atomic_load(&s_audio_write_avg_us)==20000);
    clock_us+=5000000;
    uint32_t pcm_ms,dma_ms;audio_playback_timing(&pcm_ms,&dma_ms);
    assert(pcm_ms==4000 && dma_ms==0); /* tail expires, never grows with session age */
    mode=item.mode=STARTER_TIRTC_AI;codec_error=-1;
    assert(!play(&item) && writes==200);
    codec_error=0;s_speaker_muted=true;assert(!play(&item) && writes==200);
    item.generation=6;assert(!play(&item));
    s_speaker_muted=false;mode=item.mode=3; /* VoIP: 40ms packets as on BK. */
    item.generation=active_generation=200;alaw_samples=320;
    assert(play(&item) && writes==201);
    assert(s_audio_capture.used==0); /* No automatic recording. */
    uint8_t evidence[1024];starter_audio_capture_arm(&s_audio_capture,evidence,sizeof(evidence));
    mode=item.mode=STARTER_TIRTC_AI;item.frame.timestamp_ms=456;
    memset(item.payload,0x48,item.frame.length);
    assert(play(&item) && writes==202);
    assert(s_audio_capture.count==1 && s_audio_capture.used==48+37+640);
    assert(evidence[24]==37 && evidence[44]==1); /* consumed input, successful write */
    assert(!memcmp(evidence+48,item.payload,37));
    assert(!memcmp(evidence+48+37,s_decode_pcm,640));
    starter_audio_capture_stop(&s_audio_capture);
    assert(play(&item) && s_audio_capture.count==1);
    unsigned before=writes;mode=item.mode=STARTER_TIRTC_H5;
    item.received_at_ms=(uint32_t)(esp_timer_get_time()/1000)-159;
    memset(s_play_stereo,0x55,sizeof(s_play_stereo));
    assert(!play_audio_item(&item) && writes==before); /* expired during decode/lock */
    if (CONFIG_STARTER_CALL_WIDEBAND_TRIAL) {
        mode=item.mode=STARTER_TIRTC_CALL;
        item.frame.stream_id=CALL_WIDE_AUDIO_STREAM;
        item.frame.length=320;
        alaw_samples=319; assert(!play(&item));
        alaw_samples=320; assert(play(&item));
        item.frame.stream_id=10;
        item.frame.length=160;
        alaw_samples=160; assert(play(&item));
        assert(writes==before+2);
    }
}
''')


if __name__ == '__main__':
    unittest.main()
