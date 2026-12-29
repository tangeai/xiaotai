/* ES8311 on I2C0 + I2S0. Single-owner, bounded PCM buffers; no capture file. */
#include "common_api.h"
#include "luat_i2c.h"
#include "luat_i2s.h"
#include "luat_rtos.h"
#include "luat_audio.h"
#include "luat_gpio.h"
#include "luat_mem.h"
#include "xt_internal.h"
#include <string.h>

enum { PA=22, POWER=20, N=320, FS=16000, SLOTS=4, I2S=I2S_ID0 };
static luat_audio_codec_conf_t chip={.i2c_id=0,.i2s_id=I2S,.codec_opts=&codec_opts_es8311};
static int16_t *dma;
static int16_t rx[SLOTS][N];
static volatile uint32_t produced,consumed,overruns,active,closing;
static uint8_t pa_enabled;
static int samples_cb(uint8_t id,luat_i2s_event_t event,uint8_t *data,uint32_t len,void *arg){
    (void)id;(void)arg;
    if (!active) return 0;
    if (event==LUAT_I2S_EVENT_RX_DONE && data && len>=2){
        unsigned peak=0;
        const int16_t *p=(const int16_t *)data;
        /* The product plays a 1 kHz reference briefly. Accumulate only the
         * magnitude for a local acoustic check, without retaining raw recordings. */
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
        xt_counts.rx_blocks++;
        xt_counts.rx_samples+=n;
        uint32_t i=produced;
        if(n>=N && i-__atomic_load_n(&consumed,__ATOMIC_ACQUIRE)<SLOTS){
            memcpy(rx[i%SLOTS],p,N*2);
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
    if (dma) {luat_heap_opt_free(LUAT_HEAP_SRAM,dma);dma=NULL;}
    memset(rx,0,sizeof(rx));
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
    dma=luat_heap_opt_zalloc(LUAT_HEAP_SRAM,N*4);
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
    active=1;closing=0;consumed=produced=overruns=0;
    if ((rc=luat_i2s_modify(I2S,LUAT_I2S_CHANNEL_RIGHT,LUAT_I2S_BITS_16,FS))) goto failed;
    if ((rc=luat_i2s_transfer_loop(I2S,(uint8_t*)dma,N*2,2,1))) goto failed;
    return 0;
failed:
    stop(NULL);
    return rc;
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
    /* Diagnostic loop: repeat one complete 20 ms period. Change it while PA is muted. */
    if(pa_enabled) return -413;
    memcpy(dma,data,N*2);
    memcpy(dma+N,data,N*2);
    *bytes=2*N;
    return 0;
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
