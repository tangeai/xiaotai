// SPDX-License-Identifier: MIT
#include "wake.h"
#include <errno.h>
#include <string.h>

#if defined(XT_WAKE_XIAOZHI)
void xt_wake_configure(unsigned threshold_ppm, xiaotai_media_wake_status_t *view)
{
    static const char *const words[] = {XT_WAKE_WORDS NULL};
    xt_wake_words_t config = {words, sizeof(words) / sizeof(*words) - 1, XT_WAKE_PHRASE};
    xt_xiaozhi_configure(xiaozhi_wake_model, xiaozhi_wake_model_size, config, threshold_ppm, view);
}
#elif defined(XT_WAKE_MODEL)
#include "kws_features.h"
#include "classifier.h"
#include "xiaotai/port/os.h"
#include <math.h>

static struct {
    kws_features_t features;
    int16_t pcm[KWS_FEATURE_PCM_SAMPLES];
    int8_t input[KWS_FEATURE_INPUT_SIZE],output[KWS_FEATURE_OUTPUT_SIZE];
    uint64_t expected,until;
    size_t count,hop;
    bool opened;
} wake;
static bool fresh(uint64_t us,uint64_t stamp)
{
    return stamp<=us ? us-stamp<=300000 : stamp-us<=50000;
}
void xt_wake_suspend(void)
{
    rec_erase(wake.pcm,sizeof(wake.pcm));
    rec_erase(wake.input,sizeof(wake.input));
    rec_erase(wake.output,sizeof(wake.output));
    rec_erase(wake.features.real,sizeof(wake.features.real));
    rec_erase(wake.features.imag,sizeof(wake.features.imag));
    rec_erase(wake.features.power,sizeof(wake.features.power));
    rec_erase(wake.features.float_mel,sizeof(wake.features.float_mel));
    wake.count=wake.hop=wake.expected=0;
}
void xt_wake_configure(unsigned threshold_ppm,xiaotai_media_wake_status_t *v)
{
    xt_wake_suspend();
    /* A rejected layout can own a pending close even if open failed. */
    int rc = (!threshold_ppm || wake.opened) ? xt_classifier_close() : 0;
    wake.opened=false;
    wake.until=0;
    *v=(xiaotai_media_wake_status_t){.threshold_ppm=threshold_ppm};
    if (!threshold_ppm || rc) {
        v->error = rc;
        rec_erase(&wake.features,sizeof(wake.features));
        return;
    }
    v->threshold=(float)threshold_ppm/1000000.0f;
    v->error=kws_features_init(&wake.features);
    if (!v->error) v->error=xt_classifier_open(&v->used,&v->capacity);
    v->ready=wake.opened=!v->error;
}
void xt_wake_feed(const SensePcmFrame *frame,xiaotai_media_wake_status_t *v)
{
    if (!wake.opened || !v->threshold_ppm || v->error) return;
    uint64_t now=(uint64_t)xiaotai_time_us(),stamp=frame->monotonic_ns/1000;
    v->cooldown=now<wake.until;
    if (v->cooldown) return;
    if (frame->sample_count!=SENSE_PCM_SAMPLES || !fresh(now,stamp) ||
        (wake.expected && frame->sample_start!=wake.expected)) {
        xt_wake_suspend();
        v->warmed=false;
        v->gaps=rec_add(v->gaps,1);
        return;
    }
    unsigned n=frame->sample_count;
    wake.expected=frame->sample_start+n;
    if (wake.count+n>KWS_FEATURE_PCM_SAMPLES) {
        size_t drop=wake.count+n-KWS_FEATURE_PCM_SAMPLES;
        wake.count-=drop;
        memmove(wake.pcm,wake.pcm+drop,wake.count*sizeof(int16_t));
    }
    memcpy(wake.pcm+wake.count,frame->pcm,n*sizeof(int16_t));
    wake.count+=n;
    wake.hop+=n;
    v->valid_samples=rec_add(v->valid_samples,n);
    if (wake.count<KWS_FEATURE_PCM_SAMPLES || wake.hop<2560) return;
    wake.hop=0;
    v->warmed=true;
    double energy=0;
    int peak=0;
    for (unsigned i=0;i<KWS_FEATURE_PCM_SAMPLES;++i) {
        int value=wake.pcm[i];
        if (value<0) value=-value;
        if (peak<value) peak=value;
        energy+=(double)value*value;
    }
    v->peak=peak;
    v->rms=(float)sqrt(energy/KWS_FEATURE_PCM_SAMPLES);
    int rc=kws_features_extract(&wake.features,wake.pcm,KWS_FEATURE_PCM_SAMPLES,
                                wake.input,KWS_FEATURE_INPUT_SIZE);
    if (!rc) {
        v->input_min=127;
        v->input_max=-128;
        for (unsigned i=0;i<KWS_FEATURE_INPUT_SIZE;++i) {
            if (wake.input[i]<v->input_min) v->input_min=wake.input[i];
            if (wake.input[i]>v->input_max) v->input_max=wake.input[i];
        }
        rc=xt_classifier_run(wake.input,KWS_FEATURE_INPUT_SIZE,wake.output,KWS_FEATURE_OUTPUT_SIZE);
    }
    float score=0;
    if (!rc) rc=kws_features_score(wake.output,KWS_FEATURE_OUTPUT_SIZE,&score);
    uint64_t after=(uint64_t)xiaotai_time_us();
    if (rc || !isfinite(score)) { v->error=rc?rc:-EIO; return; }
    if (after<now || !fresh(after,stamp)) { v->gaps=rec_add(v->gaps,1); v->warmed=false; xt_wake_suspend(); return; }
    v->inferences=rec_add(v->inferences,1);
    v->total_us=rec_add(v->total_us,after-now);
    if (v->max_us<after-now) v->max_us=after-now;
    v->score=score;
    if (v->max_score<score) v->max_score=score;
    if (score>=v->threshold) {
        v->triggered=rec_add(v->triggered,1);
        v->cooldown=true;
        v->warmed=false;
        wake.until=rec_add(after,5000000);
        xt_wake_suspend();
    }
}
#else
void xt_wake_suspend(void) {}
void xt_wake_configure(unsigned threshold_ppm,xiaotai_media_wake_status_t *v)
{
    *v=(xiaotai_media_wake_status_t){.threshold_ppm=threshold_ppm,.error=threshold_ppm?-ENOTSUP:0};
}
void xt_wake_feed(const SensePcmFrame *f,xiaotai_media_wake_status_t *v) { (void)f; (void)v; }
#endif
