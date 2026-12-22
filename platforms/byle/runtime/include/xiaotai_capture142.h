#ifndef XIAOTAI_CAPTURE142_H
#define XIAOTAI_CAPTURE142_H
#include <stdint.h>
typedef struct {
 uint32_t produced,callbacks,first_ms,last_ms,first_samples;
 uint32_t overflow_events,overflow_samples,read_samples,gate_flush_samples;
 uint32_t short_reads,short_samples,read_errors,ring_samples;
 uint32_t requested_rate,handle_rate,adc_con,adc_con1,aud_con,adda_con,pll_con;
 uint32_t gain,hardware_gain;
} byle_capture142_t;
void byle_capture142_snapshot(byle_capture142_t *out);
void byle_capture142_discard(void);
#endif
