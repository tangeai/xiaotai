// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
enum { AEC_MODE_FD_LOW_COST = 11, AEC_MODE_FD_HIGH_PERF, AEC_NLP_LEVEL_NORMAL,
       AEC_NLP_LEVEL_AGGR, AEC_NLP_LEVEL_VERYAGGR };
typedef struct {
    int mic_num, ref_num, out_num, filter_length, sample_rate, caps, mode, nlp_level;
} aec_config_t;
typedef struct { int samples; } aec_handle_t;
aec_handle_t *aec_create_from_config(aec_config_t *);
int aec_get_chunksize(aec_handle_t *);
void aec_process(aec_handle_t *, int16_t *, int16_t *, int16_t *);
void aec_destroy(aec_handle_t *);
const char *aec_get_mode_string(int mode);
const char *aec_get_nlp_string(int level);
