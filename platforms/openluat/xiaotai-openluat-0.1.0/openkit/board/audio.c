/* ES8311 on I2C0 + I2S0. Single-owner, bounded PCM buffers; no capture file. */
#include "common_api.h"
#include "luat_i2c.h"
#include "luat_i2s.h"
#include "luat_rtos.h"
#include "luat_audio.h"
#include "luat_gpio.h"
#include "luat_mem.h"
#include "luat_mcu.h"
#include "xt_internal.h"
#include <string.h>

enum { PA=22, POWER=20, N=320, FS=16000, SLOTS=128, I2S=I2S_ID0 };
static luat_audio_codec_conf_t chip={.i2c_id=0,.i2s_id=I2S,.codec_opts=&codec_opts_es8311};
static int16_t *dma;
static int16_t rx[SLOTS][N] __attribute__((aligned(32),section(".cust_sect_ap_psram_p2_bss.xt_pcm")));
static int16_t reference[SLOTS][N] __attribute__((aligned(32),section(".cust_sect_ap_psram_p2_bss.xt_pcm")));
static uint32_t captured_at[SLOTS];
static volatile uint32_t sealed;
static volatile uint32_t produced,consumed,overruns,active,closing;
static volatile uint8_t pa_enabled;
/* A single producer reserves a complete Opus/G.711 packet atomically.
 * The DMA controller raises TX-complete once at the END of its entire
 * descriptor chain. RX delivers every 320 samples from the SAME I2S clock.
 * Refill one future slot on RX, leaving a full slot before either DMA edge. */
#include "xt_pcm.h"
enum { PLAY_SAMPLES=N*26, DMA_SLOTS=4, DMA_BYTES=N*2*DMA_SLOTS };
static int16_t queue_pcm[PLAY_SAMPLES];
static volatile uint32_t written,played,txphase,submitted,empty,blocked,output_live,drain;
static uint32_t audio_start_in,audio_start_out;
static void pcm_reset(void){
    written=played=txphase=submitted=empty=blocked=output_live=drain=0;
    audio_start_in=xt_counts.rx_blocks;
    audio_start_out=xt_counts.tx_blocks;
    memset(queue_pcm,0,sizeof(queue_pcm));
}
static void pcm_pump(void){
    if(!dma||!active)return;
    /* At the first RX completion TX is starting slot 1. Refill slot 2.
     * Leave the currently active and just-completed slots untouched. */
    int16_t *dst=dma+((txphase++ + 2u)%DMA_SLOTS)*N;
    uint32_t cursor=played;
    unsigned n=__atomic_load_n(&written,__ATOMIC_ACQUIRE)-cursor;
    if(closing)n=0;
    if(n>N)n=N;
    if(n){
        unsigned idx=cursor%PLAY_SAMPLES,chunk=PLAY_SAMPLES-idx;
        if(chunk>n)chunk=n;
        memcpy(dst,queue_pcm+idx,chunk*2u);
        if(n>chunk)memcpy(dst+chunk,queue_pcm,(n-chunk)*2u);
        __atomic_store_n(&played,cursor+n,__ATOMIC_RELEASE);
        output_live=1;drain=2;submitted+=n;
    }else{
        if(output_live&&pa_enabled)empty++;
        output_live=0;
        if(drain)drain--;
    }
    if(n<N)memset(dst+n,0,(N-n)*2u);
}
int xt_pcm_push(const int16_t *p,unsigned n){
    if(!active||closing||!p||!n||n>PLAY_SAMPLES)return -1;
    uint32_t pos=written;
    uint32_t cnt=pos-__atomic_load_n(&played,__ATOMIC_ACQUIRE);
    if(cnt>PLAY_SAMPLES-n){blocked++;return 1;}
    unsigned idx=pos%PLAY_SAMPLES,chunk=PLAY_SAMPLES-idx;
    if(chunk>n)chunk=n;
    memcpy(queue_pcm+idx,p,chunk*2u);
    if(n>chunk)memcpy(queue_pcm,p+chunk,(n-chunk)*2u);
    __atomic_store_n(&written,pos+n,__ATOMIC_RELEASE);
    return 0;
}
void xt_pcm_flush(void){
    uint32_t token=luat_rtos_entry_critical();
    played=written;
    if(dma&&active&&!pa_enabled)memset(dma,0,DMA_BYTES);
    output_live=0;drain=0;
    luat_rtos_exit_critical(token);
}
void xt_pcm_state(xt_pcm_stats_t *s){
    if(!s)return;
    uint32_t token=luat_rtos_entry_critical();
    s->input=xt_counts.rx_blocks-audio_start_in;
    s->output=xt_counts.tx_blocks-audio_start_out;
    s->queued=written-played+N*drain;s->submitted=submitted;
    s->overflows=overruns;s->busy=blocked;s->underruns=empty;
    luat_rtos_exit_critical(token);
}
int xt_pcm_drain_input(void){
    uint32_t token=luat_rtos_entry_critical();
    uint32_t n=produced-consumed;
    consumed=produced;
    luat_rtos_exit_critical(token);
    return (int)n;
}
int xt_pcm_level(unsigned spk,unsigned mic){
    if(!active||closing||spk>100||mic>100)return -1;
    int rc=codec_opts_es8311.control(&chip,LUAT_CODEC_SET_VOICE_VOL,spk);
    return rc?rc:codec_opts_es8311.control(&chip,LUAT_CODEC_SET_MIC_VOL,mic);
}

static int read_reg(uint8_t reg,uint8_t *out){
    return luat_i2c_send(0,0x18,&reg,1,0)||luat_i2c_recv(0,0x18,out,1);
}
static int update_reg(uint8_t reg,uint8_t code){
    uint8_t pair[]={reg,code},v=0;
    if(luat_i2c_send(0,0x18,pair,2,1)||read_reg(reg,&v)||v!=code)return -1;
    return 0;
}
/* Preserve MIC selection. Write ES8311 codes directly, without the percentage
 * conversion applied by LUAT_CODEC_SET_MIC_VOL. Require readback. */
int xt_pcm_gain(unsigned spk,unsigned pga,unsigned adc){
    if(!active||closing||spk>100||pga>10||adc>199)return -1;
    int rc=codec_opts_es8311.control(&chip,LUAT_CODEC_SET_VOICE_VOL,spk);
    if(rc)return rc;
    uint8_t mode=0,scale=0,alc=0;
    if(read_reg(0x14,&mode)||read_reg(0x16,&scale)||read_reg(0x18,&alc))return -412;
    if(update_reg(0x14,(mode&0xf0u)|pga)||update_reg(0x17,adc))return -413;
    xt_report("live.mic.pga",pga);xt_report("live.mic.adc",adc);
    xt_report("live.mic.scale",scale&7);xt_report("live.mic.alc",alc>>7);
    return 0;
}
uint32_t xt_pcm_seal(int enable){
    uint32_t token=luat_rtos_entry_critical();
    sealed=!!enable;
    uint32_t pending=produced-consumed;
    luat_rtos_exit_critical(token);
    return pending;
}
static int samples_cb(uint8_t id,luat_i2s_event_t event,uint8_t *data,uint32_t len,void *arg){
    (void)id;(void)arg;
    if (!active) return 0;
    if (event==LUAT_I2S_EVENT_RX_DONE && data && len>=2){
        unsigned peak=0;
        const int16_t *p=(const int16_t *)data;
        /* Local diagnostic counters only. No recording is written here. */
        static const int8_t phase[16]={0,49,90,117,127,117,90,49,0,-49,-90,-117,-127,-117,-90,-49};
        unsigned n=len/2;
        int32_t re=0,im=0;
        for(unsigned i=0;i<n && i<N;i++){
            int s=p[i],a=s<0?-s:s;
            if ((unsigned)a>peak) peak=(unsigned)a;
            re+=s*phase[i&15]; im+=s*phase[(i+4)&15];
        }
        xt_counts.peak=peak;
        xt_counts.tone_level=((uint32_t)(re<0?-re:re)+(uint32_t)(im<0?-im:im))/(N*64u);
        const unsigned completed=txphase%DMA_SLOTS;
        if(n==N)pcm_pump();
        xt_counts.rx_blocks++;
        xt_counts.rx_samples+=n;
        uint32_t i=produced;
        if(sealed)return 0;
        if(n>=N && i-__atomic_load_n(&consumed,__ATOMIC_ACQUIRE)<SLOTS){
            unsigned slot=i%SLOTS;
            memcpy(rx[slot],p,N*2);
            if(pa_enabled&&dma)memcpy(reference[slot],dma+completed*N,N*2);
            else memset(reference[slot],0,N*2);
            captured_at[slot]=(uint32_t)luat_mcu_tick64_ms();
            __atomic_store_n(&produced,i+1,__ATOMIC_RELEASE);
        } else overruns++;
    } else if(event==LUAT_I2S_EVENT_TRANSFER_DONE || event==LUAT_I2S_EVENT_TX_DONE) {
        xt_counts.tx_blocks++;
    }
    return 0;
}
static int mute(void *ctx,bool silent){
    (void)ctx;
    if (!active) return -410;
    if (silent) {
        luat_gpio_set(PA,0);
        pa_enabled=0;
    }
    int rc=codec_opts_es8311.control(&chip,LUAT_CODEC_SET_MUTE,silent);
    if (!silent && !rc && !closing) {
        luat_gpio_set(PA,1);
        pa_enabled=1;
    }
    return rc;
}
static int request_stop(void *ctx){
    (void)ctx;
    closing=1;
    if (active) mute(NULL,true);
    return 0;
}
static int stop(void *ctx){
    request_stop(ctx);
    if (active) {
        active=0;
        luat_i2s_close(I2S);
        luat_rtos_task_sleep(25);
        codec_opts_es8311.stop(&chip);
        codec_opts_es8311.control(&chip,LUAT_CODEC_MODE_PWRDOWN,0);
    }
    if (dma) {memset(dma,0,DMA_BYTES);luat_heap_opt_free(LUAT_HEAP_SRAM,dma);dma=NULL;}
    memset(reference,0,sizeof(reference));memset(captured_at,0,sizeof(captured_at));
    memset(rx,0,sizeof(rx));memset(queue_pcm,0,sizeof(queue_pcm));
    luat_gpio_set(POWER,0);
    return 0;
}
static int start(void *ctx){
    (void)ctx;
    if (active) return 0;
    if (xt_pin(PA,0) || xt_pin(POWER,0)) return -401;
    luat_rtos_task_sleep(40);
    luat_gpio_set(POWER,1);
    luat_rtos_task_sleep(100);
    xt_report("audio.power",luat_gpio_get(POWER));
    int rc=luat_i2c_setup(0,0);
    if (rc) goto failed;
    uint8_t a=0xfd,b=0xfe,hi=0,lo=0;
    /* Follow the codec driver's separate register-select and receive calls. */
    for(unsigned attempt=0;attempt<2;attempt++){
        if(attempt)luat_rtos_task_sleep(40);
        rc=luat_i2c_send(0,0x18,&a,1,0);
        if (!rc) rc=luat_i2c_recv(0,0x18,&hi,1);
        if (!rc) rc=luat_i2c_send(0,0x18,&b,1,0);
        if (!rc) rc=luat_i2c_recv(0,0x18,&lo,1);
        if(!rc && hi==0x83 && lo==0x11)break;
    }
    xt_report("audio.probe",rc);
    xt_report("audio.codec.id",(hi<<8)|lo);
    if (rc || hi!=0x83 || lo!=0x11) {rc=-402;goto failed;}
    dma=luat_heap_opt_zalloc(LUAT_HEAP_SRAM,DMA_BYTES);
    if (!dma){rc=-403;goto failed;}
    luat_i2s_conf_t cfg={.id=I2S,.mode=LUAT_I2S_MODE_MASTER,
        .channel_format=LUAT_I2S_CHANNEL_RIGHT,.standard=LUAT_I2S_MODE_LSB,
        .channel_bits=LUAT_I2S_BITS_16,.data_bits=LUAT_I2S_BITS_16,.is_full_duplex=1,
        .cb_rx_len=N*2,.luat_i2s_event_callback=samples_cb};
    if ((rc=luat_i2s_setup(&cfg))) goto failed;
    luat_audio_config_dac(0,POWER,1,0);
    if ((rc=codec_opts_es8311.init(&chip,LUAT_CODEC_MODE_SLAVE))) goto failed;
    codec_opts_es8311.control(&chip,LUAT_CODEC_SET_RATE,FS);
    codec_opts_es8311.control(&chip,LUAT_CODEC_SET_BITS,LUAT_I2S_BITS_16);
    codec_opts_es8311.control(&chip,LUAT_CODEC_SET_FORMAT,LUAT_CODEC_FORMAT_I2S);
    codec_opts_es8311.control(&chip,LUAT_CODEC_SET_VOICE_VOL,71);
    codec_opts_es8311.control(&chip,LUAT_CODEC_SET_MIC_VOL,65);
    if ((rc=codec_opts_es8311.start(&chip))) goto failed;
    pcm_reset();consumed=produced=overruns=0;closing=0;active=1;
    if ((rc=luat_i2s_modify(I2S,LUAT_I2S_CHANNEL_RIGHT,LUAT_I2S_BITS_16,FS))) goto failed;
    if ((rc=luat_i2s_transfer_loop(I2S,(uint8_t*)dma,N*2,DMA_SLOTS,1))) goto failed;
    return 0;
failed:
    stop(NULL);
    return rc;
}
/* Return an aligned render/capture pair. The caller owns the only RX lease.
 * AEC and codec policy remain application code. */
int xt_pcm_read_pair(int16_t *pcm,int16_t *render,uint32_t *at){
    if(!pcm||!render||!at||!active||closing)return -411;
    uint32_t i=consumed;
    if(i==__atomic_load_n(&produced,__ATOMIC_ACQUIRE))return 1;
    memcpy(pcm,rx[i%SLOTS],N*2);memcpy(render,reference[i%SLOTS],N*2);
    *at=captured_at[i%SLOTS];
    __atomic_store_n(&consumed,i+1,__ATOMIC_RELEASE);
    return 0;
}
static int read_pcm(void *ctx,int16_t *data,size_t n,size_t *bytes) {
    (void)ctx;
    if (!bytes || !data || n!=N || !active || closing) return -411;
    *bytes=0;
    uint32_t i=consumed;
    if (i==__atomic_load_n(&produced,__ATOMIC_ACQUIRE)) return 1;
    memcpy(data,rx[i%SLOTS],2*N);
    *bytes=2*N;
    __atomic_store_n(&consumed,i+1,__ATOMIC_RELEASE);
    return 0;
}
static int write_pcm(void *ctx,const int16_t *data,size_t samples,size_t *bytes){
    (void)ctx;
    if (!bytes || !data || samples!=N || !active || closing) return -412;
    int rc=xt_pcm_push(data,samples);
    *bytes=rc?0:2*samples;
    return rc;
}
static bool ready(void *ctx){(void)ctx;return active && !closing;}
static xiaotai_board_audio_format_t format(void *ctx){
    (void)ctx;return (xiaotai_board_audio_format_t){FS,1,1,XIAOTAI_CAPTURE_MONO_MIC};
}
static bool overflow(void *ctx,uint32_t *out){
    (void)ctx;if(!out)return false;*out=overruns;return true;
}
const xiaotai_board_audio_adapter_t xt_audio={
    .start=start,.request_stop=request_stop,.stop=stop,.ready=ready,.format=format,
    .read_pcm=read_pcm,.write_pcm=write_pcm,.set_muted=mute,.capture_overflows=overflow
};
