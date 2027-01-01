/*
 * xiaozhi-wake — Unified High-Level Streaming Wake-Word Engine Facade
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#include "xz_wake.h"

#include <string.h>

static const char* find_keyword_label(const xz_wake_decoder_t* dec, int id) {
    if (!dec || !dec->keywords)
        return "";
    for (int i = 0; i < dec->num_keywords; ++i) {
        if (dec->keywords[i] && dec->keywords[i]->id == id) {
            return dec->keywords[i]->label ? dec->keywords[i]->label : "";
        }
    }
    return "";
}

void xz_wake_default_config(xz_wake_config_t* cfg) {
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    xz_wake_decoder_default_cfg(&cfg->decoder);
    cfg->min_pcm_peak = 250;
}

size_t xz_wake_net_required_arena(const void* model_blob, size_t blob_size) {
    return xz_wake_net_arena_size(model_blob, blob_size);
}

int xz_wake_init(xz_wake_t* wake, const void* model_blob, size_t blob_size, void* net_arena,
                 size_t net_arena_size, const xz_wake_config_t* cfg) {
    if (!wake || !model_blob || !net_arena)
        return -1;
    memset(wake, 0, sizeof(*wake));

    xz_wake_net_t* net = xz_wake_net_init(model_blob, blob_size, net_arena, net_arena_size);
    if (!net)
        return -2;
    wake->net = net;

    const xz_wake_model_header_t* hdr = xz_wake_net_header(net);
    xz_wake_fbank_init(&wake->fbank, hdr->fbank_mean_q8, hdr->fbank_scale_q12);

    xz_wake_config_t eff_cfg;
    if (cfg) {
        eff_cfg = *cfg;
    } else {
        xz_wake_default_config(&eff_cfg);
    }
    wake->min_pcm_peak = (eff_cfg.min_pcm_peak > 0) ? eff_cfg.min_pcm_peak : 0;
    xz_wake_decoder_init(&wake->decoder, &eff_cfg.decoder);

    if (eff_cfg.decoder.decode_mode == XZ_WAKE_DECODE_MULTI_HEAD &&
        hdr->vocab_size > XZ_WAKE_UNI448_EN_BLANK) {
        xz_wake_decoder_init_uni448_heads(&wake->decoder);
    }
    return 0;
}

void xz_wake_deinit(xz_wake_t* wake) {
    if (!wake)
        return;
    xz_wake_decoder_deinit(&wake->decoder);
    wake->net = NULL;
}

void xz_wake_reset(xz_wake_t* wake) {
    if (!wake)
        return;
    if (wake->net) {
        xz_wake_net_reset(wake->net);
    }
    xz_wake_fbank_reset(&wake->fbank);
    xz_wake_decoder_reset(&wake->decoder);
    memset(wake->energy_ring, 0, sizeof(wake->energy_ring));
    wake->energy_pos = 0;
    wake->cur_step_peak = 0;
    wake->pcm_rem_len = 0;
    wake->fbank_idx = 0;
}

const xz_wake_model_header_t* xz_wake_model_header(const xz_wake_t* wake) {
    return (wake && wake->net) ? xz_wake_net_header(wake->net) : NULL;
}

int xz_wake_set_heads(xz_wake_t* wake, const xz_wake_head_desc_t* heads, int num_heads) {
    return wake ? xz_wake_decoder_set_heads(&wake->decoder, heads, num_heads) : -1;
}

void xz_wake_set_allocator(xz_wake_t* wake, xz_wake_alloc_fn alloc_fn, xz_wake_free_fn free_fn,
                           void* ctx) {
    if (wake)
        xz_wake_decoder_set_allocator(&wake->decoder, alloc_fn, free_fn, ctx);
}

int xz_wake_set_keywords(xz_wake_t* wake, xz_wake_keyword_t** keywords, int num_keywords) {
    return wake ? xz_wake_decoder_set_keywords(&wake->decoder, keywords, num_keywords) : -1;
}

void xz_wake_clear_keywords(xz_wake_t* wake) {
    if (wake)
        xz_wake_decoder_clear_keywords(&wake->decoder);
}

int xz_wake_add_keyword_u16(xz_wake_t* wake, int id, const char* label, const uint16_t* tokens,
                            int n_tokens, const uint16_t* alt_toks, const uint8_t* alt_cnts,
                            int max_alts, float custom_threshold) {
    return wake ? xz_wake_decoder_add_keyword_u16(&wake->decoder, id, label, tokens, n_tokens,
                                                  alt_toks, alt_cnts, max_alts, custom_threshold)
                : -1;
}

int xz_wake_add_keyword(xz_wake_t* wake, int id, const char* label, const uint8_t* tokens,
                        int n_tokens, float custom_threshold) {
    return wake ? xz_wake_decoder_add_keyword(&wake->decoder, id, label, tokens, n_tokens,
                                              custom_threshold)
                : -1;
}

int xz_wake_remove_keyword(xz_wake_t* wake, int id) {
    return wake ? xz_wake_decoder_remove_keyword(&wake->decoder, id) : -1;
}

void xz_wake_set_sensitivity_offset(xz_wake_t* wake, float offset) {
    if (wake)
        xz_wake_decoder_set_sensitivity_offset(&wake->decoder, offset);
}

void xz_wake_set_cross_head_alpha(xz_wake_t* wake, float alpha) {
    if (wake)
        xz_wake_decoder_set_cross_head_alpha(&wake->decoder, alpha);
}

void xz_wake_set_prefix_defer_frames(xz_wake_t* wake, int frames) {
    if (wake)
        xz_wake_decoder_set_prefix_defer_frames(&wake->decoder, frames);
}

void xz_wake_set_min_pcm_peak(xz_wake_t* wake, int32_t min_pcm_peak) {
    if (wake)
        wake->min_pcm_peak = (min_pcm_peak > 0) ? min_pcm_peak : 0;
}

void xz_wake_set_active_head_mask(xz_wake_t* wake, uint8_t head_mask) {
    if (wake)
        xz_wake_decoder_set_active_head_mask(&wake->decoder, head_mask);
}

void xz_wake_set_language_mode(xz_wake_t* wake, int language_mode) {
    if (wake)
        xz_wake_decoder_set_language_mode(&wake->decoder, language_mode);
}

int xz_wake_set_keyword_threshold(xz_wake_t* wake, int id, float custom_threshold) {
    return wake ? xz_wake_decoder_set_keyword_threshold(&wake->decoder, id, custom_threshold) : -1;
}

int xz_wake_set_keyword_sensitivity(xz_wake_t* wake, int id, float offset) {
    return wake ? xz_wake_decoder_set_keyword_sensitivity(&wake->decoder, id, offset) : -1;
}

int xz_wake_set_keyword_enabled(xz_wake_t* wake, int id, int enabled) {
    return wake ? xz_wake_decoder_set_keyword_enabled(&wake->decoder, id, enabled) : -1;
}

static int process_pcm160(xz_wake_t* wake, const int16_t pcm160[XZ_WAKE_FBANK_FRAME_SHIFT],
                          xz_wake_result_t* res) {
    for (int i = 0; i < XZ_WAKE_FBANK_FRAME_SHIFT; ++i) {
        int32_t v = (pcm160[i] < 0) ? -(int32_t)pcm160[i] : (int32_t)pcm160[i];
        if (v > wake->cur_step_peak)
            wake->cur_step_peak = v;
    }

    xz_wake_fbank_process_frame(&wake->fbank, pcm160,
                                wake->fbank4 + wake->fbank_idx * XZ_WAKE_N_MELS, NULL);
    wake->fbank_idx++;
    if (wake->fbank_idx < 4) {
        return 0;
    }
    wake->fbank_idx = 0;

    int32_t clamped_pk = (wake->cur_step_peak > 32767) ? 32767 : wake->cur_step_peak;
    wake->energy_ring[wake->energy_pos] = (int16_t)clamped_pk;
    wake->energy_pos = (wake->energy_pos + 1) % 25;
    wake->cur_step_peak = 0;

    int32_t win_peak = 0;
    for (int i = 0; i < 25; ++i) {
        if (wake->energy_ring[i] > win_peak)
            win_peak = wake->energy_ring[i];
    }

    const int V = xz_wake_net_header(wake->net)->vocab_size;
    xz_wake_net_step(wake->net, wake->fbank4, NULL, wake->log_probs);
    res->steps_run++;

    float score = -1e9f;
    int hit = xz_wake_decoder_step(&wake->decoder, wake->log_probs, V, &score);
    if (hit >= 0) {
        res->keyword_id = hit;
        res->label = find_keyword_label(&wake->decoder, hit);
        res->score = score;
        res->pcm_peak = win_peak;
        res->dur_frames = wake->decoder.last_dur_frames;
        res->active_nb = wake->decoder.last_active_nb;
        res->worst_token_lp = wake->decoder.last_worst_token_lp;
        if (wake->min_pcm_peak > 0 && win_peak < wake->min_pcm_peak) {
            res->suppressed_quiet = 1;
            /* Do not block a real loud wake word right after a suppressed quiet trigger */
            wake->decoder.cooldown_until = wake->decoder.frame_idx;
            return 0;
        }
        res->triggered = 1;
        return 1;
    }
    return 0;
}

int xz_wake_feed(xz_wake_t* wake, const int16_t* pcm, size_t num_samples,
                 xz_wake_result_t* out_result) {
    if (!wake || !wake->net || (!pcm && num_samples > 0))
        return -1;

    xz_wake_result_t local;
    memset(&local, 0, sizeof(local));
    local.keyword_id = -1;
    local.score = -1e9f;

    size_t off = 0;
    if (wake->pcm_rem_len > 0 && num_samples > 0) {
        size_t need = (size_t)(XZ_WAKE_FBANK_FRAME_SHIFT - wake->pcm_rem_len);
        size_t take = (num_samples < need) ? num_samples : need;
        memcpy(wake->pcm_rem + wake->pcm_rem_len, pcm, take * sizeof(int16_t));
        wake->pcm_rem_len += (int)take;
        off += take;
        if (wake->pcm_rem_len == XZ_WAKE_FBANK_FRAME_SHIFT) {
            wake->pcm_rem_len = 0;
            if (process_pcm160(wake, wake->pcm_rem, &local)) {
                if (out_result)
                    *out_result = local;
                return 1;
            }
        }
    }

    while (off + XZ_WAKE_FBANK_FRAME_SHIFT <= num_samples) {
        if (process_pcm160(wake, pcm + off, &local)) {
            if (out_result)
                *out_result = local;
            return 1;
        }
        off += XZ_WAKE_FBANK_FRAME_SHIFT;
    }

    if (off < num_samples) {
        size_t rem = num_samples - off;
        memcpy(wake->pcm_rem, pcm + off, rem * sizeof(int16_t));
        wake->pcm_rem_len = (int)rem;
    }

    if (out_result)
        *out_result = local;
    return 0;
}

int xz_wake_feed_interleaved(xz_wake_t* wake, const int16_t* pcm, size_t total_samples,
                             int channels, int ch_index, xz_wake_result_t* out_result) {
    if (!wake || !pcm || channels <= 0 || ch_index < 0 || ch_index >= channels)
        return -1;
    if (channels == 1) {
        return xz_wake_feed(wake, pcm, total_samples, out_result);
    }

    xz_wake_result_t agg;
    memset(&agg, 0, sizeof(agg));
    agg.keyword_id = -1;
    agg.score = -1e9f;

    int16_t tmp[XZ_WAKE_FBANK_FRAME_SHIFT];
    size_t n_frames = total_samples / (size_t)channels;
    size_t pos = 0;
    while (pos < n_frames) {
        size_t chunk = n_frames - pos;
        if (chunk > XZ_WAKE_FBANK_FRAME_SHIFT)
            chunk = XZ_WAKE_FBANK_FRAME_SHIFT;
        for (size_t i = 0; i < chunk; ++i) {
            tmp[i] = pcm[(pos + i) * (size_t)channels + (size_t)ch_index];
        }
        xz_wake_result_t step_res;
        int ret = xz_wake_feed(wake, tmp, chunk, &step_res);
        agg.steps_run += step_res.steps_run;
        if (step_res.suppressed_quiet) {
            agg.suppressed_quiet = 1;
            agg.keyword_id = step_res.keyword_id;
            agg.label = step_res.label;
            agg.score = step_res.score;
            agg.pcm_peak = step_res.pcm_peak;
            agg.dur_frames = step_res.dur_frames;
            agg.active_nb = step_res.active_nb;
            agg.worst_token_lp = step_res.worst_token_lp;
        }
        if (ret > 0) {
            agg.triggered = 1;
            agg.keyword_id = step_res.keyword_id;
            agg.label = step_res.label;
            agg.score = step_res.score;
            agg.pcm_peak = step_res.pcm_peak;
            agg.dur_frames = step_res.dur_frames;
            agg.active_nb = step_res.active_nb;
            agg.worst_token_lp = step_res.worst_token_lp;
            if (out_result)
                *out_result = agg;
            return 1;
        }
        pos += chunk;
    }

    if (out_result)
        *out_result = agg;
    return 0;
}
