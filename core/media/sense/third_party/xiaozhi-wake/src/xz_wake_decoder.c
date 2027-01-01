/*
 * xiaozhi-wake — Generalized Decoupled Multi-Head CTC-DP Wake-Word Decoder
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#include "xz_wake_decoder.h"

#include <math.h>
#include <string.h>

#ifndef XZ_WAKE_NO_STDLIB
#include <stdlib.h>
static void* xz_default_alloc(size_t size, void* ctx) {
    (void)ctx;
    return malloc(size);
}
static void xz_default_free(void* ptr, void* ctx) {
    (void)ctx;
    free(ptr);
}
#endif

#define XZ_NEG_INF (-1e9f)
#define XZ_Q8_NEG_INF ((int16_t)-32768)

static inline int16_t xz_f2q8(float v) {
    if (v <= -127.5f)
        return XZ_Q8_NEG_INF;
    if (v >= 127.5f)
        return (int16_t)32640;
    float s = v * 256.0f;
    return (int16_t)(s >= 0.0f ? (s + 0.5f) : (s - 0.5f));
}

static inline float xz_q82f(int16_t q) {
    return (q == XZ_Q8_NEG_INF) ? XZ_NEG_INF : ((float)q * (1.0f / 256.0f));
}

static inline size_t xz_align2(size_t n) { return (n + 1u) & ~(size_t)1u; }
static inline size_t xz_align4(size_t n) { return (n + 3u) & ~(size_t)3u; }

static size_t xz_cstr_len(const char* s) {
    size_t n = 0;
    if (!s)
        return 0;
    while (s[n] != '\0')
        ++n;
    return n;
}

static inline xz_wake_dp_state_t* kw_dp(xz_wake_keyword_t* kw) {
    return (xz_wake_dp_state_t*)((uint8_t*)kw + kw->dp_off);
}

static inline const uint16_t* kw_alt_toks(const xz_wake_keyword_t* kw) {
    return (const uint16_t*)((const uint8_t*)kw + kw->alt_toks_off);
}

static inline uint16_t* kw_alt_toks_mut(xz_wake_keyword_t* kw) {
    return (uint16_t*)((uint8_t*)kw + kw->alt_toks_off);
}

static inline const uint8_t* kw_alt_offsets(const xz_wake_keyword_t* kw) {
    return (const uint8_t*)kw + kw->alt_offsets_off;
}

static inline uint8_t* kw_alt_offsets_mut(xz_wake_keyword_t* kw) {
    return (uint8_t*)kw + kw->alt_offsets_off;
}

static inline const uint8_t* kw_alt_cnt(const xz_wake_keyword_t* kw) {
    return (const uint8_t*)kw + kw->alt_cnt_off;
}

static inline uint8_t* kw_alt_cnt_mut(xz_wake_keyword_t* kw) {
    return (uint8_t*)kw + kw->alt_cnt_off;
}

static inline const uint8_t* kw_tok_head(const xz_wake_keyword_t* kw) {
    return (const uint8_t*)kw + kw->tok_head_off;
}

static inline uint8_t* kw_tok_head_mut(xz_wake_keyword_t* kw) {
    return (uint8_t*)kw + kw->tok_head_off;
}

static inline const xz_wake_dp_state_t* kw_dp_const(const xz_wake_keyword_t* kw) {
    return (const xz_wake_dp_state_t*)((const uint8_t*)kw + kw->dp_off);
}

static void clear_pending(xz_wake_decoder_t* dec) {
    dec->pending_id = -1;
    dec->pending_deadline = 0;
    dec->pending_score = XZ_NEG_INF;
    dec->pending_dur = 0;
    dec->pending_nb = 0;
    dec->pending_worst = XZ_NEG_INF;
    dec->pending_n_tokens = 0;
}

static int kw_pos_overlaps(const xz_wake_keyword_t* a, int pos_a, const xz_wake_keyword_t* b,
                           int pos_b) {
    const uint16_t* toks_a = kw_alt_toks(a);
    const uint16_t* toks_b = kw_alt_toks(b);
    const int off_a = (int)kw_alt_offsets(a)[pos_a];
    const int cnt_a = (int)kw_alt_cnt(a)[pos_a];
    const int off_b = (int)kw_alt_offsets(b)[pos_b];
    const int cnt_b = (int)kw_alt_cnt(b)[pos_b];
    for (int i = 0; i < cnt_a; ++i) {
        const uint16_t ta = toks_a[off_a + i];
        for (int j = 0; j < cnt_b; ++j) {
            if (ta == toks_b[off_b + j]) {
                return 1;
            }
        }
    }
    return 0;
}

static int kw_is_prefix_competitor(const xz_wake_keyword_t* shorter,
                                   const xz_wake_keyword_t* longer) {
    if (!shorter || !longer || shorter == longer)
        return 0;
    if (longer->n_tokens <= shorter->n_tokens || shorter->n_tokens < 2)
        return 0;
    const int n = (int)shorter->n_tokens;
    int matches = 0;
    for (int i = 0; i < n; ++i) {
        if (kw_pos_overlaps(shorter, i, longer, i)) {
            ++matches;
        }
    }
    if (matches == n)
        return 1;
    if (n >= 3 && matches >= n - 1 && kw_pos_overlaps(shorter, 0, longer, 0))
        return 1;
    return 0;
}

static int has_live_longer_competitor(const xz_wake_decoder_t* dec,
                                      const xz_wake_keyword_t* shorter, uint8_t forced_mask) {
    if (!dec->keywords || !shorter)
        return 0;
    const int start_s = 2 * ((int)shorter->n_tokens - 1);
    for (int k = 0; k < dec->num_keywords; ++k) {
        const xz_wake_keyword_t* other = dec->keywords[k];
        if (!other || !other->enabled || other == shorter)
            continue;
        if (forced_mask != 0 && (other->head_mask & ~forced_mask) != 0)
            continue;
        if (!kw_is_prefix_competitor(shorter, other))
            continue;
        const int end_s = 2 * (int)other->n_tokens - 2;
        if (end_s >= (int)other->n_states)
            continue;
        const xz_wake_dp_state_t* dp = kw_dp_const(other);
        for (int s = start_s; s <= end_s; ++s) {
            if (dp[s].score > XZ_NEG_INF * 0.5f) {
                return 1;
            }
        }
    }
    return 0;
}

static inline uint16_t kw_primary_tok(const xz_wake_keyword_t* kw, int i) {
    return kw_alt_toks(kw)[kw_alt_offsets(kw)[i]];
}

static int states_for_mode(int n_tokens, int decode_mode) {
    return (decode_mode == XZ_WAKE_DECODE_PEAK_STAY) ? (2 * n_tokens + 1) : (2 * n_tokens - 1);
}

/* Resolve which acoustic head owns token `tok` (defaults to head 0). */
static uint8_t resolve_token_head(const xz_wake_decoder_t* dec, uint16_t tok) {
    for (int h = 0; h < dec->num_heads; ++h) {
        const xz_wake_head_desc_t* hd = &dec->heads[h];
        if ((tok >= hd->start_id && tok < hd->end_id) || tok == hd->blank_id) {
            return (uint8_t)h;
        }
    }
    return 0;
}

static void refresh_single_keyword_heads(const xz_wake_decoder_t* dec, xz_wake_keyword_t* kw) {
    if (!kw || kw->n_tokens == 0)
        return;
    uint8_t* th = kw_tok_head_mut(kw);
    uint8_t mask = 0;
    for (int i = 0; i < (int)kw->n_tokens; ++i) {
        uint8_t h = (dec->num_heads > 0) ? resolve_token_head(dec, kw_primary_tok(kw, i)) : 0;
        th[i] = h;
        mask |= (uint8_t)(1u << h);
    }
    kw->head_mask = mask ? mask : 1u;
}

static void refresh_keyword_heads(xz_wake_decoder_t* dec) {
    if (!dec->keywords)
        return;
    for (int k = 0; k < dec->num_keywords; ++k) {
        if (dec->keywords[k]) {
            refresh_single_keyword_heads(dec, dec->keywords[k]);
        }
    }
}

void xz_wake_keyword_reset(xz_wake_keyword_t* kw, int decode_mode) {
    if (!kw || kw->n_states == 0)
        return;
    xz_wake_dp_state_t* dp = kw_dp(kw);
    for (int s = 0; s < (int)kw->n_states; ++s) {
        dp[s].score = XZ_NEG_INF;
        dp[s].prev_min_q8 = XZ_Q8_NEG_INF;
        dp[s].cur_peak_q8 = XZ_Q8_NEG_INF;
        dp[s].pref_q8 = 0;
        dp[s].pref_min_q8 = 0;
        dp[s].dur = 0;
        dp[s].gap = 0;
        dp[s].nb = 0;
        dp[s].nb_mask = 0;
    }
    if (decode_mode == XZ_WAKE_DECODE_PEAK_STAY) {
        dp[0].score = 0.0f;
        dp[0].prev_min_q8 = 0;
        dp[0].cur_peak_q8 = 0;
        dp[0].dur = 0;
        dp[0].gap = 0;
    }
}

void xz_wake_decoder_default_cfg(xz_wake_decoder_cfg_t* cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->decode_mode = XZ_WAKE_DECODE_MULTI_HEAD;
    cfg->active_head_mask = 0; /* Auto: infer active heads from enabled keywords */
    cfg->threshold = -2.85f;
    cfg->sensitivity_offset = 0.0f;
    cfg->min_token_floor = -7.0f;
    cfg->zh3_min_token_floor = -4.5f;
    cfg->en_min_token_floor = -6.5f;
    cfg->filler_beta = 0.0f;
    cfg->fuzzy_penalty = -1.20f;
    cfg->len_bias = -1.5f;
    cfg->blank_penalty = 0.05f;
    cfg->zh_nb_blk_lp = -0.10f;
    cfg->en_nb_blk_lp = -0.35f;
    cfg->cross_head_alpha = 0.30f;
    cfg->en_prefix_min_avg = -4.0f;
    cfg->en_prefix_min_tok = -5.0f;
    cfg->enable_fuzzy = 1;
    cfg->mixed_require_all_heads = 1;
    cfg->min_frames_per_tok = 1;
    cfg->max_frames_per_tok = 6;
    cfg->max_blank_gap = 8;
    cfg->en_max_blank_gap = 5;
    cfg->max_tok_stay = 6;
    cfg->min_nb = 2;
    cfg->en_min_nb = 3;
    cfg->cooldown_frames = 35;
    cfg->prefix_defer_frames = 0;
}

void xz_wake_decoder_init_uni448_heads(xz_wake_decoder_t* dec) {
    if (!dec)
        return;
    xz_wake_head_desc_t heads[2];
    memset(heads, 0, sizeof(heads));

    /* Head 0: Chinese 405 whole-syllable head (blank=0, tokens 1..405) */
    memcpy(heads[0].lang, "zh", 3);
    heads[0].start_id = XZ_WAKE_UNI448_ZH_START;
    heads[0].end_id = XZ_WAKE_UNI448_ZH_END;
    heads[0].blank_id = XZ_WAKE_UNI448_ZH_BLANK;
    heads[0].granularity = XZ_WAKE_GRAN_SYLLABLE;
    heads[0].max_blank_gap = (uint8_t)((dec->cfg.max_blank_gap > 0) ? dec->cfg.max_blank_gap : 8);
    heads[0].min_nb = (uint8_t)((dec->cfg.min_nb >= 0) ? dec->cfg.min_nb : 2);
    heads[0].max_dur_mul = 9;
    heads[0].min_dur = 28;
    heads[0].max_dur_cap = 56;
    heads[0].nb_blank_thr = (dec->cfg.zh_nb_blk_lp < 0.0f) ? dec->cfg.zh_nb_blk_lp : -0.10f;
    heads[0].min_token_floor = (dec->cfg.min_token_floor < 0.0f) ? dec->cfg.min_token_floor : -7.0f;

    /* Head 1: English 39 ARPAbet phoneme head (blank=445, tokens 406..444) */
    memcpy(heads[1].lang, "en", 3);
    heads[1].start_id = XZ_WAKE_UNI448_EN_START;
    heads[1].end_id = XZ_WAKE_UNI448_EN_END;
    heads[1].blank_id = XZ_WAKE_UNI448_EN_BLANK;
    heads[1].granularity = XZ_WAKE_GRAN_PHONEME;
    heads[1].max_blank_gap =
        (uint8_t)((dec->cfg.en_max_blank_gap > 0) ? dec->cfg.en_max_blank_gap : 5);
    heads[1].min_nb = (uint8_t)((dec->cfg.en_min_nb >= 0) ? dec->cfg.en_min_nb : 3);
    heads[1].max_dur_mul = 5;
    heads[1].min_dur = 22;
    heads[1].max_dur_cap = 48;
    heads[1].nb_blank_thr = (dec->cfg.en_nb_blk_lp < 0.0f) ? dec->cfg.en_nb_blk_lp : -0.35f;
    heads[1].min_token_floor =
        (dec->cfg.en_min_token_floor < 0.0f) ? dec->cfg.en_min_token_floor : -6.5f;

    xz_wake_decoder_set_heads(dec, heads, 2);
}

int xz_wake_decoder_set_heads(xz_wake_decoder_t* dec, const xz_wake_head_desc_t* heads,
                              int num_heads) {
    if (!dec || !heads || num_heads <= 0 || num_heads > (int)XZ_WAKE_MAX_HEADS)
        return -1;
    memcpy(dec->heads, heads, (size_t)num_heads * sizeof(xz_wake_head_desc_t));
    dec->num_heads = num_heads;
    refresh_keyword_heads(dec);
    return 0;
}

int xz_wake_decoder_find_head(const xz_wake_decoder_t* dec, const char* lang) {
    if (!dec || !lang)
        return -1;
    for (int h = 0; h < dec->num_heads; ++h) {
        if (strncmp(dec->heads[h].lang, lang, sizeof(dec->heads[h].lang)) == 0) {
            return h;
        }
    }
    return -1;
}

void xz_wake_decoder_init(xz_wake_decoder_t* dec, const xz_wake_decoder_cfg_t* cfg) {
    memset(dec, 0, sizeof(*dec));
    if (cfg) {
        dec->cfg = *cfg;
    } else {
        xz_wake_decoder_default_cfg(&dec->cfg);
    }
    dec->owns_keywords = 1;
#ifndef XZ_WAKE_NO_STDLIB
    dec->alloc_fn = xz_default_alloc;
    dec->free_fn = xz_default_free;
#endif
    dec->last_best_score = XZ_NEG_INF;
    dec->last_best_id = -1;
    dec->last_dur_frames = 0;
    dec->last_active_nb = 0;
    dec->last_worst_token_lp = XZ_NEG_INF;
    clear_pending(dec);
}

void xz_wake_decoder_set_allocator(xz_wake_decoder_t* dec, xz_wake_alloc_fn alloc_fn,
                                   xz_wake_free_fn free_fn, void* ctx) {
    if (!dec)
        return;
    /* Release any previously managed blocks using the old allocator before switching */
    xz_wake_decoder_deinit(dec);
    dec->alloc_fn = alloc_fn;
    dec->free_fn = free_fn;
    dec->alloc_ctx = ctx;
    dec->owns_keywords = 1;
}

void xz_wake_decoder_reset(xz_wake_decoder_t* dec) {
    if (!dec)
        return;
    dec->frame_idx = 0;
    dec->cooldown_until = 0;
    dec->filler_cum = 0.0f;
    memset(dec->filler_prefix, 0, sizeof(dec->filler_prefix));
    dec->last_best_score = XZ_NEG_INF;
    dec->last_best_id = -1;
    dec->last_dur_frames = 0;
    dec->last_active_nb = 0;
    dec->last_worst_token_lp = XZ_NEG_INF;
    clear_pending(dec);
    if (dec->keywords) {
        for (int i = 0; i < dec->num_keywords; ++i) {
            if (dec->keywords[i]) {
                xz_wake_keyword_reset(dec->keywords[i], dec->cfg.decode_mode);
            }
        }
    }
}

void xz_wake_decoder_clear_keywords(xz_wake_decoder_t* dec) {
    if (!dec)
        return;
    if (dec->owns_keywords && dec->keywords) {
        if (dec->free_fn) {
            for (int i = 0; i < dec->num_keywords; ++i) {
                if (dec->keywords[i]) {
                    dec->free_fn(dec->keywords[i], dec->alloc_ctx);
                    dec->keywords[i] = NULL;
                }
            }
        }
        dec->num_keywords = 0;
    } else {
        dec->keywords = NULL;
        dec->num_keywords = 0;
        dec->keywords_cap = 0;
    }
    xz_wake_decoder_reset(dec);
}

void xz_wake_decoder_deinit(xz_wake_decoder_t* dec) {
    if (!dec)
        return;
    xz_wake_decoder_clear_keywords(dec);
    if (dec->owns_keywords && dec->keywords) {
        if (dec->free_fn) {
            dec->free_fn(dec->keywords, dec->alloc_ctx);
        }
        dec->keywords = NULL;
        dec->keywords_cap = 0;
    }
}

static int count_total_alts(const xz_wake_decoder_t* dec, const uint16_t* tokens, int n_tokens,
                            const uint16_t* alt_toks, const uint8_t* alt_cnts, int max_alts) {
    int total = 0;
    for (int i = 0; i < n_tokens; ++i) {
        uint16_t tok = tokens[i];
        int cnt = 1;
        if (dec->cfg.enable_fuzzy && alt_toks && alt_cnts && max_alts > 0) {
            int na = alt_cnts[i];
            for (int a = 0; a < na && cnt < XZ_WAKE_MAX_ALT_TOKENS; ++a) {
                uint16_t other = alt_toks[i * max_alts + a];
                if (other != 0 && other != tok) {
                    ++cnt;
                }
            }
        }
        total += cnt;
    }
    return total;
}

size_t xz_wake_keyword_required_bytes(int n_tokens, int total_alts, int decode_mode,
                                      size_t label_copy_len) {
    if (n_tokens <= 0 || n_tokens > XZ_WAKE_MAX_KW_TOKENS || total_alts < n_tokens ||
        total_alts > n_tokens * XZ_WAKE_MAX_ALT_TOKENS) {
        return 0;
    }
    int n_states = states_for_mode(n_tokens, decode_mode);
    size_t dp_off = xz_align4(sizeof(xz_wake_keyword_t));
    size_t alt_toks_off = xz_align2(dp_off + (size_t)n_states * sizeof(xz_wake_dp_state_t));
    size_t alt_offsets_off = alt_toks_off + (size_t)total_alts * sizeof(uint16_t);
    size_t alt_cnt_off = alt_offsets_off + (size_t)n_tokens;
    size_t tok_head_off = alt_cnt_off + (size_t)n_tokens;
    size_t label_off = tok_head_off + (size_t)n_tokens;
    return xz_align4(label_off + label_copy_len);
}

xz_wake_keyword_t* xz_wake_keyword_init(const xz_wake_decoder_t* dec, void* buf, size_t buf_size,
                                        int id, const char* label, int copy_label,
                                        const uint16_t* tokens, int n_tokens,
                                        const uint16_t* alt_toks, const uint8_t* alt_cnts,
                                        int max_alts, float custom_threshold) {
    if (!dec || !buf || !tokens || n_tokens <= 0 || n_tokens > XZ_WAKE_MAX_KW_TOKENS)
        return NULL;
    /* In Multi-Head mode, state 0 restarts whenever lp0 >= s_stay0, capping path-local dp_nb at 1
     * for single-token keywords. Reject impossible N=1 registrations when effective min_nb > 1. */
    if (dec->cfg.decode_mode == XZ_WAKE_DECODE_MULTI_HEAD && n_tokens == 1) {
        int eff_min_nb = (dec->cfg.min_nb >= 0) ? dec->cfg.min_nb : 2;
        if (eff_min_nb > 1)
            return NULL;
    }

    int total_alts = count_total_alts(dec, tokens, n_tokens, alt_toks, alt_cnts, max_alts);
    size_t label_bytes = (copy_label && label) ? (xz_cstr_len(label) + 1u) : 0u;
    size_t req = xz_wake_keyword_required_bytes(n_tokens, total_alts, dec->cfg.decode_mode,
                                                label_bytes);
    if (req == 0 || buf_size < req)
        return NULL;

    memset(buf, 0, req);
    xz_wake_keyword_t* kw = (xz_wake_keyword_t*)buf;
    int n_states = states_for_mode(n_tokens, dec->cfg.decode_mode);

    size_t dp_off = xz_align4(sizeof(xz_wake_keyword_t));
    size_t alt_toks_off = xz_align2(dp_off + (size_t)n_states * sizeof(xz_wake_dp_state_t));
    size_t alt_offsets_off = alt_toks_off + (size_t)total_alts * sizeof(uint16_t);
    size_t alt_cnt_off = alt_offsets_off + (size_t)n_tokens;
    size_t tok_head_off = alt_cnt_off + (size_t)n_tokens;
    size_t label_off = tok_head_off + (size_t)n_tokens;

    kw->id = id;
    kw->custom_threshold = custom_threshold;
    kw->sensitivity_offset = 0.0f;
    kw->n_tokens = (uint8_t)n_tokens;
    kw->n_states = (uint8_t)n_states;
    kw->total_alts = (uint8_t)total_alts;
    kw->enabled = 1;
    kw->flags = 0;
    kw->label_len = (uint16_t)label_bytes;
    kw->dp_off = (uint16_t)dp_off;
    kw->alt_toks_off = (uint16_t)alt_toks_off;
    kw->alt_offsets_off = (uint16_t)alt_offsets_off;
    kw->alt_cnt_off = (uint16_t)alt_cnt_off;
    kw->tok_head_off = (uint16_t)tok_head_off;
    kw->label_off = (uint16_t)label_off;

    if (copy_label && label && label_bytes > 0) {
        char* dst_lbl = (char*)((uint8_t*)kw + kw->label_off);
        memcpy(dst_lbl, label, label_bytes);
        kw->label = dst_lbl;
    } else {
        kw->label = label ? label : "";
    }

    uint16_t* dst_toks = kw_alt_toks_mut(kw);
    uint8_t* dst_offs = kw_alt_offsets_mut(kw);
    uint8_t* dst_cnts = kw_alt_cnt_mut(kw);

    int cursor = 0;
    for (int i = 0; i < n_tokens; ++i) {
        uint16_t tok = tokens[i];
        dst_offs[i] = (uint8_t)cursor;
        dst_toks[cursor++] = tok;
        int cnt = 1;
        if (dec->cfg.enable_fuzzy && alt_toks && alt_cnts && max_alts > 0) {
            int na = alt_cnts[i];
            for (int a = 0; a < na && cnt < XZ_WAKE_MAX_ALT_TOKENS; ++a) {
                uint16_t other = alt_toks[i * max_alts + a];
                if (other != 0 && other != tok) {
                    dst_toks[cursor++] = other;
                    ++cnt;
                }
            }
        }
        dst_cnts[i] = (uint8_t)cnt;
    }

    refresh_single_keyword_heads(dec, kw);
    xz_wake_keyword_reset(kw, dec->cfg.decode_mode);
    return kw;
}

int xz_wake_decoder_set_keywords(xz_wake_decoder_t* dec, xz_wake_keyword_t** keywords,
                                 int num_keywords) {
    if (!dec || num_keywords < 0 || (num_keywords > 0 && !keywords))
        return -1;
    if (dec->owns_keywords) {
        xz_wake_decoder_deinit(dec);
    }
    dec->keywords = keywords;
    dec->num_keywords = num_keywords;
    dec->keywords_cap = num_keywords;
    dec->owns_keywords = 0;
    clear_pending(dec);
    refresh_keyword_heads(dec);
    return 0;
}

int xz_wake_decoder_add_keyword_u16(xz_wake_decoder_t* dec, int id, const char* label,
                                    const uint16_t* tokens, int n_tokens, const uint16_t* alt_toks,
                                    const uint8_t* alt_cnts, int max_alts, float custom_threshold) {
    if (!dec || !tokens || n_tokens <= 0 || n_tokens > XZ_WAKE_MAX_KW_TOKENS)
        return -1;
    if (!dec->owns_keywords || !dec->alloc_fn)
        return -1;
    if (dec->cfg.decode_mode == XZ_WAKE_DECODE_MULTI_HEAD && n_tokens == 1) {
        int eff_min_nb = (dec->cfg.min_nb >= 0) ? dec->cfg.min_nb : 2;
        if (eff_min_nb > 1)
            return -1;
    }

    if (dec->num_keywords >= dec->keywords_cap) {
        int new_cap = (dec->keywords_cap > 0) ? (dec->keywords_cap * 2) : 8;
        xz_wake_keyword_t** new_arr = (xz_wake_keyword_t**)dec->alloc_fn(
            (size_t)new_cap * sizeof(xz_wake_keyword_t*), dec->alloc_ctx);
        if (!new_arr)
            return -1;
        if (dec->keywords && dec->num_keywords > 0) {
            memcpy(new_arr, dec->keywords, (size_t)dec->num_keywords * sizeof(xz_wake_keyword_t*));
        }
        if (dec->keywords && dec->free_fn) {
            dec->free_fn(dec->keywords, dec->alloc_ctx);
        }
        dec->keywords = new_arr;
        dec->keywords_cap = new_cap;
    }

    int total_alts = count_total_alts(dec, tokens, n_tokens, alt_toks, alt_cnts, max_alts);
    size_t label_bytes = label ? (xz_cstr_len(label) + 1u) : 0u;
    size_t req = xz_wake_keyword_required_bytes(n_tokens, total_alts, dec->cfg.decode_mode,
                                                label_bytes);
    if (req == 0)
        return -1;

    void* buf = dec->alloc_fn(req, dec->alloc_ctx);
    if (!buf)
        return -1;

    xz_wake_keyword_t* kw =
        xz_wake_keyword_init(dec, buf, req, id, label, 1, tokens, n_tokens, alt_toks, alt_cnts,
                             max_alts, custom_threshold);
    if (!kw) {
        if (dec->free_fn)
            dec->free_fn(buf, dec->alloc_ctx);
        return -1;
    }

    int idx = dec->num_keywords++;
    dec->keywords[idx] = kw;
    return idx;
}

int xz_wake_decoder_add_keyword(xz_wake_decoder_t* dec, int id, const char* label,
                                const uint8_t* tokens, int n_tokens, float custom_threshold) {
    if (!tokens || n_tokens <= 0 || n_tokens > XZ_WAKE_MAX_KW_TOKENS)
        return -1;
    uint16_t tmp[XZ_WAKE_MAX_KW_TOKENS];
    for (int i = 0; i < n_tokens; ++i) {
        tmp[i] = tokens[i];
    }
    return xz_wake_decoder_add_keyword_u16(dec, id, label, tmp, n_tokens, NULL, NULL, 0,
                                           custom_threshold);
}

int xz_wake_decoder_remove_keyword(xz_wake_decoder_t* dec, int id) {
    if (!dec || !dec->owns_keywords || !dec->keywords)
        return -1;
    for (int i = 0; i < dec->num_keywords; ++i) {
        if (dec->keywords[i] && dec->keywords[i]->id == id) {
            if (dec->free_fn) {
                dec->free_fn(dec->keywords[i], dec->alloc_ctx);
            }
            for (int j = i + 1; j < dec->num_keywords; ++j) {
                dec->keywords[j - 1] = dec->keywords[j];
            }
            dec->num_keywords--;
            dec->keywords[dec->num_keywords] = NULL;
            if (dec->pending_id == id) {
                clear_pending(dec);
            }
            return 0;
        }
    }
    return -1;
}

void xz_wake_decoder_set_sensitivity_offset(xz_wake_decoder_t* dec, float offset) {
    if (dec)
        dec->cfg.sensitivity_offset = offset;
}

void xz_wake_decoder_set_cross_head_alpha(xz_wake_decoder_t* dec, float alpha) {
    if (dec)
        dec->cfg.cross_head_alpha = (alpha > 0.0f) ? alpha : 0.0f;
}

void xz_wake_decoder_set_prefix_defer_frames(xz_wake_decoder_t* dec, int frames) {
    if (!dec)
        return;
    if (frames <= 0) {
        dec->cfg.prefix_defer_frames = 0;
        clear_pending(dec);
    } else {
        dec->cfg.prefix_defer_frames = frames;
    }
}

void xz_wake_decoder_set_active_head_mask(xz_wake_decoder_t* dec, uint8_t head_mask) {
    if (dec)
        dec->cfg.active_head_mask = head_mask;
}

void xz_wake_decoder_set_language_mode(xz_wake_decoder_t* dec, int language_mode) {
    if (!dec)
        return;
    switch (language_mode) {
        case XZ_WAKE_LANG_ZH_ONLY:
            dec->cfg.active_head_mask = (uint8_t)(1u << 0);
            break;
        case XZ_WAKE_LANG_EN_ONLY:
            dec->cfg.active_head_mask = (uint8_t)(1u << 1);
            break;
        case XZ_WAKE_LANG_BILINGUAL:
            dec->cfg.active_head_mask = (uint8_t)((1u << 0) | (1u << 1));
            break;
        default:
            dec->cfg.active_head_mask = 0;
            break;
    }
}

int xz_wake_decoder_set_keyword_threshold(xz_wake_decoder_t* dec, int id, float custom_threshold) {
    if (!dec || !dec->keywords)
        return -1;
    for (int i = 0; i < dec->num_keywords; ++i) {
        if (dec->keywords[i] && dec->keywords[i]->id == id) {
            dec->keywords[i]->custom_threshold = custom_threshold;
            return 0;
        }
    }
    return -1;
}

int xz_wake_decoder_set_keyword_sensitivity(xz_wake_decoder_t* dec, int id, float offset) {
    if (!dec || !dec->keywords)
        return -1;
    for (int i = 0; i < dec->num_keywords; ++i) {
        if (dec->keywords[i] && dec->keywords[i]->id == id) {
            dec->keywords[i]->sensitivity_offset = offset;
            return 0;
        }
    }
    return -1;
}

int xz_wake_decoder_set_keyword_enabled(xz_wake_decoder_t* dec, int id, int enabled) {
    if (!dec || !dec->keywords)
        return -1;
    for (int i = 0; i < dec->num_keywords; ++i) {
        if (dec->keywords[i] && dec->keywords[i]->id == id) {
            dec->keywords[i]->enabled = enabled ? 1 : 0;
            if (!dec->keywords[i]->enabled) {
                xz_wake_keyword_reset(dec->keywords[i], dec->cfg.decode_mode);
                if (dec->pending_id == id) {
                    clear_pending(dec);
                }
            }
            return 0;
        }
    }
    return -1;
}

static inline float eval_kw_token_lp(const xz_wake_decoder_t* dec, const xz_wake_keyword_t* kw,
                                     int tok_pos, const float* log_probs, int vocab_size) {
    float best = XZ_NEG_INF;
    const uint16_t* toks = kw_alt_toks(kw);
    const int off = (int)kw_alt_offsets(kw)[tok_pos];
    const int cnt = (int)kw_alt_cnt(kw)[tok_pos];
    const float fpen = dec->cfg.fuzzy_penalty;
    for (int a = 0; a < cnt; ++a) {
        int tid = toks[off + a];
        if (tid < vocab_size) {
            float v = log_probs[tid] + ((a == 0) ? 0.0f : fpen);
            if (v > best)
                best = v;
        }
    }
    return best;
}

static int count_bits_u8(uint8_t m) {
    int c = 0;
    while (m) {
        c += (m & 1u);
        m >>= 1;
    }
    return c;
}

static void ensure_heads_initialized(xz_wake_decoder_t* dec, int vocab_size) {
    if (dec->num_heads > 0)
        return;
    if (dec->cfg.decode_mode == XZ_WAKE_DECODE_MULTI_HEAD &&
        vocab_size > (int)XZ_WAKE_UNI448_EN_BLANK) {
        xz_wake_decoder_init_uni448_heads(dec);
    } else {
        xz_wake_head_desc_t h0;
        memset(&h0, 0, sizeof(h0));
        memcpy(h0.lang, "default", 8);
        h0.start_id = 1;
        h0.end_id = (uint16_t)vocab_size;
        h0.blank_id = 0;
        h0.granularity = XZ_WAKE_GRAN_SYLLABLE;
        h0.max_blank_gap = (uint8_t)((dec->cfg.max_blank_gap > 0) ? dec->cfg.max_blank_gap : 8);
        h0.min_nb = (uint8_t)((dec->cfg.min_nb >= 0) ? dec->cfg.min_nb : 2);
        h0.max_dur_mul = 9;
        h0.min_dur = 28;
        h0.max_dur_cap = 56;
        h0.nb_blank_thr = (dec->cfg.zh_nb_blk_lp < 0.0f) ? dec->cfg.zh_nb_blk_lp : -0.10f;
        h0.min_token_floor = (dec->cfg.min_token_floor < 0.0f) ? dec->cfg.min_token_floor : -7.0f;
        xz_wake_decoder_set_heads(dec, &h0, 1);
    }
}

/*
 * Generalized Decoupled Multi-Head CTC-DP Decoder (1..8 acoustic heads):
 *   - Lazy head execution: skips softmax & activity tracking for unused heads.
 *   - Per-head independent blank, granularity (syllable vs phoneme), blank-gap & duration bounds.
 *   - Multi-head mixed keywords require real non-blank activity across every referenced head.
 */
static int step_multi_head(xz_wake_decoder_t* dec, const float* log_probs, int vocab_size,
                           float* out_score) {
    ensure_heads_initialized(dec, vocab_size);

    const int32_t t = dec->frame_idx;
    const int n_heads = dec->num_heads;
    const uint8_t forced_mask = dec->cfg.active_head_mask;
    const float blank_pen = dec->cfg.blank_penalty;
    const int global_min_nb = (dec->cfg.min_nb >= 0) ? dec->cfg.min_nb : 2;

    uint8_t needed_mask = forced_mask;
    if (needed_mask == 0 && dec->keywords) {
        for (int k = 0; k < dec->num_keywords; ++k) {
            const xz_wake_keyword_t* kw = dec->keywords[k];
            if (kw && kw->enabled && kw->n_tokens > 0) {
                needed_mask |= kw->head_mask;
            }
        }
    }

    const float cross_alpha = (dec->cfg.cross_head_alpha > 0.0f) ? dec->cfg.cross_head_alpha : 0.0f;

    float head_boost[XZ_WAKE_MAX_HEADS];
    float head_lp_blk[XZ_WAKE_MAX_HEADS];
    float head_indep_nb[XZ_WAKE_MAX_HEADS];
    float head_cross_pen[XZ_WAKE_MAX_HEADS];
    uint8_t head_is_nb[XZ_WAKE_MAX_HEADS];
    for (int h = 0; h < n_heads; ++h) {
        head_boost[h] = 0.0f;
        head_lp_blk[h] = -blank_pen;
        head_indep_nb[h] = 0.0f;
        head_cross_pen[h] = 0.0f;
        head_is_nb[h] = 0;

        const xz_wake_head_desc_t* hd = &dec->heads[h];
        int blk_id = (hd->blank_id < vocab_size) ? hd->blank_id : 0;
        int v_start = hd->start_id;
        int v_end = (hd->end_id <= vocab_size) ? hd->end_id : vocab_size;
        const int head_needed = (needed_mask & (1u << h)) != 0;

        if (head_needed || (cross_alpha > 0.0f && n_heads >= 2)) {
            float max_v = log_probs[blk_id];
            int argmax_v = blk_id;
            for (int v = v_start; v < v_end; ++v) {
                if (log_probs[v] > max_v) {
                    max_v = log_probs[v];
                    argmax_v = v;
                }
            }
            float sum_e = 0.0f;
            if (log_probs[blk_id] - max_v >= -14.0f) {
                sum_e += expf(log_probs[blk_id] - max_v);
            }
            for (int v = v_start; v < v_end; ++v) {
                if (v == blk_id)
                    continue;
                float d = log_probs[v] - max_v;
                if (d >= -14.0f) {
                    sum_e += expf(d);
                }
            }
            float lse = (sum_e > 0.0f) ? (max_v + logf(sum_e)) : 0.0f;
            float indep_blk_lp = log_probs[blk_id] - lse;
            if (indep_blk_lp > 0.0f)
                indep_blk_lp = 0.0f;
            if (cross_alpha > 0.0f && n_heads >= 2) {
                float p_blk = expf(indep_blk_lp);
                head_indep_nb[h] = (p_blk < 1.0f) ? (1.0f - p_blk) : 0.0f;
            }
            if (head_needed) {
                float b = -lse;
                head_boost[h] = (b > 0.0f) ? b : 0.0f;
                float blk_lp = log_probs[blk_id] + head_boost[h];
                if (hd->granularity == XZ_WAKE_GRAN_PHONEME) {
                    head_is_nb[h] = (blk_lp < hd->nb_blank_thr && argmax_v != blk_id) ? 1 : 0;
                } else {
                    head_is_nb[h] = (blk_lp < hd->nb_blank_thr) ? 1 : 0;
                }
                float lb = blk_lp - blank_pen;
                head_lp_blk[h] = (lb > -blank_pen) ? -blank_pen : lb;
            }
        }
    }

    if (cross_alpha > 0.0f && n_heads >= 2) {
        for (int h = 0; h < n_heads; ++h) {
            if (!(needed_mask & (1u << h)))
                continue;
            float other_nb = 0.0f;
            for (int j = 0; j < n_heads; ++j) {
                if (j != h && head_indep_nb[j] > other_nb) {
                    other_nb = head_indep_nb[j];
                }
            }
            if (other_nb > 0.05f) {
                float ratio = (head_indep_nb[h] + 0.05f) / (head_indep_nb[h] + other_nb + 0.05f);
                float lp_r = logf(ratio);
                if (lp_r < -4.0f)
                    lp_r = -4.0f;
                head_cross_pen[h] = cross_alpha * lp_r;
            }
        }
    }

    int triggered_id = -1;
    const xz_wake_keyword_t* triggered_kw = NULL;
    float best_trig_score = XZ_NEG_INF;
    int trig_dur = 0;
    int trig_nb = 0;
    float trig_worst = XZ_NEG_INF;

    const int defer_frames = (dec->cfg.prefix_defer_frames > 0) ? dec->cfg.prefix_defer_frames : 0;
    const xz_wake_keyword_t* pending_kw = NULL;
    if (defer_frames > 0 && dec->pending_id >= 0 && dec->keywords) {
        for (int k = 0; k < dec->num_keywords; ++k) {
            const xz_wake_keyword_t* kw = dec->keywords[k];
            if (kw && kw->enabled && kw->id == dec->pending_id &&
                (forced_mask == 0 || (kw->head_mask & ~forced_mask) == 0)) {
                pending_kw = kw;
                break;
            }
        }
        if (!pending_kw) {
            clear_pending(dec);
        }
    }
    const xz_wake_keyword_t* longer_kw = NULL;
    int longer_is_prefix = 0;
    float longer_score = XZ_NEG_INF;
    int longer_dur = 0;
    int longer_nb = 0;
    float longer_worst = XZ_NEG_INF;

    float best_score = XZ_NEG_INF;
    int best_id = -1;
    int best_dur = 0;
    int best_nb = 0;
    float best_worst = XZ_NEG_INF;

    xz_wake_dp_state_t* next = dec->scratch_next;

    for (int k = 0; dec->keywords && k < dec->num_keywords; ++k) {
        xz_wake_keyword_t* kw = dec->keywords[k];
        if (!kw || !kw->enabled || kw->n_tokens < 1 || kw->n_states < (uint8_t)(2 * kw->n_tokens - 1))
            continue;
        if (forced_mask != 0 && (kw->head_mask & ~forced_mask) != 0)
            continue;

        const int N = (int)kw->n_tokens;
        const int S = 2 * N - 1;
        const uint8_t* tok_head = kw_tok_head(kw);
        xz_wake_dp_state_t* dp = kw_dp(kw);

        const int n_used_heads = count_bits_u8(kw->head_mask);
        const int is_mixed = (n_used_heads >= 2);
        const xz_wake_head_desc_t* primary_hd = &dec->heads[tok_head[0]];

        int max_dur;
        if (!is_mixed) {
            int mul = primary_hd->max_dur_mul ? primary_hd->max_dur_mul : 9;
            int mn = primary_hd->min_dur ? primary_hd->min_dur : 28;
            int cap = primary_hd->max_dur_cap ? primary_hd->max_dur_cap : 56;
            max_dur = (N * mul > mn) ? (N * mul) : mn;
            if (max_dur > cap)
                max_dur = cap;
        } else {
            max_dur = (N * 9 > 28) ? (N * 9) : 28;
            if (max_dur > 56)
                max_dur = 56;
        }

        int eff_min_nb = global_min_nb;
        if (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_PHONEME && N >= 5 &&
            global_min_nb > 0 && (int)primary_hd->min_nb > eff_min_nb) {
            eff_min_nb = (int)primary_hd->min_nb;
        } else if (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_SYLLABLE && N >= 4 &&
                   global_min_nb > 0 && eff_min_nb < 3) {
            eff_min_nb = 3;
        }
        int min_dur = N;
        if (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_SYLLABLE && N >= 3) {
            min_dur = 2 * N - 1;
        } else if (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_PHONEME && N >= 6) {
            min_dur = (7 * N) / 4;
        }
        if (min_dur > max_dur)
            min_dur = max_dur;
        const int pref_k =
            (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_PHONEME && N >= 6 &&
             (dec->cfg.en_prefix_min_avg > -90.0f || dec->cfg.en_prefix_min_tok > -90.0f))
                ? 2
                : 0;

        for (int s = 0; s < S; ++s) {
            next[s].score = XZ_NEG_INF;
            next[s].prev_min_q8 = XZ_Q8_NEG_INF;
            next[s].cur_peak_q8 = XZ_Q8_NEG_INF;
            next[s].pref_q8 = 0;
            next[s].pref_min_q8 = 0;
            next[s].dur = 0;
            next[s].gap = 0;
            next[s].nb = 0;
            next[s].nb_mask = 0;
        }

        /* State 0: token 0 (free start or stay) */
        uint8_t h0_tok = tok_head[0];
        uint8_t nb0_inc = head_is_nb[h0_tok];
        uint8_t nbm0_inc = nb0_inc ? (uint8_t)(1u << h0_tok) : 0u;
        float raw0 = eval_kw_token_lp(dec, kw, 0, log_probs, vocab_size) + head_boost[h0_tok];
        if (raw0 > 0.0f)
            raw0 = 0.0f;
        int16_t raw0_q8 = xz_f2q8(raw0);
        float lp0 = raw0 + head_cross_pen[h0_tok];
        float s_stay0 = (dp[0].score > XZ_NEG_INF * 0.5f && (int)dp[0].dur < max_dur)
                            ? (dp[0].score + lp0)
                            : XZ_NEG_INF;
        if (lp0 >= s_stay0) {
            next[0].score = lp0;
            next[0].cur_peak_q8 = raw0_q8;
            next[0].prev_min_q8 = 0;
            next[0].pref_q8 = 0;
            next[0].pref_min_q8 = 0;
            next[0].dur = 1;
            next[0].gap = 0;
            next[0].nb = nb0_inc;
            next[0].nb_mask = nbm0_inc;
        } else {
            next[0].score = s_stay0;
            next[0].cur_peak_q8 = (raw0_q8 > dp[0].cur_peak_q8) ? raw0_q8 : dp[0].cur_peak_q8;
            next[0].prev_min_q8 = 0;
            next[0].pref_q8 = 0;
            next[0].pref_min_q8 = 0;
            next[0].dur = (uint8_t)(dp[0].dur + 1u);
            next[0].gap = 0;
            uint8_t cnb = dp[0].nb;
            next[0].nb = (cnb < 255) ? (uint8_t)(cnb + nb0_inc) : 255;
            next[0].nb_mask = (uint8_t)(dp[0].nb_mask | nbm0_inc);
        }

        for (int i = 0; i < N; ++i) {
            if (i > 0) {
                int s = 2 * i;
                uint8_t hi_tok = tok_head[i];
                uint8_t nbi_inc = head_is_nb[hi_tok];
                uint8_t nbmi_inc = nbi_inc ? (uint8_t)(1u << hi_tok) : 0u;
                float rawi =
                    eval_kw_token_lp(dec, kw, i, log_probs, vocab_size) + head_boost[hi_tok];
                if (rawi > 0.0f)
                    rawi = 0.0f;
                int16_t rawi_q8 = xz_f2q8(rawi);
                float lpi = rawi + head_cross_pen[hi_tok];
                float bs = XZ_NEG_INF;
                int16_t bcp = XZ_Q8_NEG_INF, bpm = XZ_Q8_NEG_INF, bpref = 0, bpref_min = 0;
                uint8_t bd = 0, bnb = 0, bnbm = 0;

                if (dp[s].score > XZ_NEG_INF * 0.5f && (int)dp[s].dur < max_dur) {
                    float cand = dp[s].score + lpi;
                    if (cand > bs) {
                        bs = cand;
                        bd = (uint8_t)(dp[s].dur + 1u);
                        bcp = (rawi_q8 > dp[s].cur_peak_q8) ? rawi_q8 : dp[s].cur_peak_q8;
                        bpm = dp[s].prev_min_q8;
                        bpref = dp[s].pref_q8;
                        bpref_min = dp[s].pref_min_q8;
                        uint8_t cnb = dp[s].nb;
                        bnb = (cnb < 255) ? (uint8_t)(cnb + nbi_inc) : 255;
                        bnbm = (uint8_t)(dp[s].nb_mask | nbmi_inc);
                    }
                }
                if (dp[s - 1].score > XZ_NEG_INF * 0.5f && (int)dp[s - 1].dur < max_dur) {
                    float cand = dp[s - 1].score + lpi;
                    if (cand > bs) {
                        bs = cand;
                        bd = (uint8_t)(dp[s - 1].dur + 1u);
                        bcp = rawi_q8;
                        bpm = dp[s - 1].prev_min_q8;
                        bpref = dp[s - 1].pref_q8;
                        bpref_min = dp[s - 1].pref_min_q8;
                        uint8_t cnb = dp[s - 1].nb;
                        bnb = (cnb < 255) ? (uint8_t)(cnb + nbi_inc) : 255;
                        bnbm = (uint8_t)(dp[s - 1].nb_mask | nbmi_inc);
                    }
                }
                if (kw_primary_tok(kw, i) != kw_primary_tok(kw, i - 1) &&
                    dp[s - 2].score > XZ_NEG_INF * 0.5f && (int)dp[s - 2].dur < max_dur) {
                    float cand = dp[s - 2].score + lpi;
                    if (cand > bs) {
                        bs = cand;
                        bd = (uint8_t)(dp[s - 2].dur + 1u);
                        bcp = rawi_q8;
                        int16_t prev_cp = dp[s - 2].cur_peak_q8;
                        bpm = (prev_cp < dp[s - 2].prev_min_q8) ? prev_cp : dp[s - 2].prev_min_q8;
                        if (i - 1 < pref_k) {
                            int32_t sum_q8 = (int32_t)dp[s - 2].pref_q8 + (int32_t)prev_cp;
                            bpref = (sum_q8 <= -32640) ? XZ_Q8_NEG_INF : (int16_t)sum_q8;
                            bpref_min = (i - 1 == 0) ? prev_cp
                                                     : ((prev_cp < dp[s - 2].pref_min_q8)
                                                            ? prev_cp
                                                            : dp[s - 2].pref_min_q8);
                        } else {
                            bpref = dp[s - 2].pref_q8;
                            bpref_min = dp[s - 2].pref_min_q8;
                        }
                        uint8_t cnb = dp[s - 2].nb;
                        bnb = (cnb < 255) ? (uint8_t)(cnb + nbi_inc) : 255;
                        bnbm = (uint8_t)(dp[s - 2].nb_mask | nbmi_inc);
                    }
                }
                next[s].score = bs;
                next[s].cur_peak_q8 = bcp;
                next[s].prev_min_q8 = bpm;
                next[s].pref_q8 = bpref;
                next[s].pref_min_q8 = bpref_min;
                next[s].dur = bd;
                next[s].gap = 0;
                next[s].nb = bnb;
                next[s].nb_mask = bnbm;
            }
            if (i < N - 1) {
                int sb = 2 * i + 1;
                float bs = XZ_NEG_INF;
                int16_t bpm = XZ_Q8_NEG_INF, bpref = 0, bpref_min = 0;
                uint8_t bd = 0, bg = 0, bnb = 0, bnbm = 0;

                uint8_t h0 = tok_head[i];
                uint8_t h1 = tok_head[i + 1];
                float step_blk;
                int step_gap_lim;
                uint8_t nbb_inc, nbmb_inc;
                if (h0 == h1) {
                    step_blk = head_lp_blk[h0];
                    step_gap_lim = dec->heads[h0].max_blank_gap ? dec->heads[h0].max_blank_gap : 8;
                    nbb_inc = head_is_nb[h0];
                    nbmb_inc = nbb_inc ? (uint8_t)(1u << h0) : 0u;
                } else {
                    step_blk =
                        (head_lp_blk[h0] > head_lp_blk[h1]) ? head_lp_blk[h0] : head_lp_blk[h1];
                    int g0 = dec->heads[h0].max_blank_gap ? dec->heads[h0].max_blank_gap : 8;
                    int g1 = dec->heads[h1].max_blank_gap ? dec->heads[h1].max_blank_gap : 8;
                    step_gap_lim = (g0 > g1) ? g0 : g1;
                    nbb_inc = (head_is_nb[h0] | head_is_nb[h1]) ? 1u : 0u;
                    nbmb_inc = (uint8_t)((head_is_nb[h0] ? (1u << h0) : 0u) |
                                         (head_is_nb[h1] ? (1u << h1) : 0u));
                }

                if (dp[sb].score > XZ_NEG_INF * 0.5f && (int)dp[sb].gap < step_gap_lim &&
                    (int)dp[sb].dur < max_dur) {
                    float cand = dp[sb].score + step_blk;
                    if (cand > bs) {
                        bs = cand;
                        bd = (uint8_t)(dp[sb].dur + 1u);
                        bg = (uint8_t)(dp[sb].gap + 1u);
                        bpm = dp[sb].prev_min_q8;
                        bpref = dp[sb].pref_q8;
                        bpref_min = dp[sb].pref_min_q8;
                        uint8_t cnb = dp[sb].nb;
                        bnb = (cnb < 255) ? (uint8_t)(cnb + nbb_inc) : 255;
                        bnbm = (uint8_t)(dp[sb].nb_mask | nbmb_inc);
                    }
                }
                if (dp[sb - 1].score > XZ_NEG_INF * 0.5f && (int)dp[sb - 1].dur < max_dur) {
                    float cand = dp[sb - 1].score + step_blk;
                    if (cand > bs) {
                        bs = cand;
                        bd = (uint8_t)(dp[sb - 1].dur + 1u);
                        bg = 1;
                        int16_t prev_cp = dp[sb - 1].cur_peak_q8;
                        bpm = (prev_cp < dp[sb - 1].prev_min_q8) ? prev_cp : dp[sb - 1].prev_min_q8;
                        if (i < pref_k) {
                            int32_t sum_q8 = (int32_t)dp[sb - 1].pref_q8 + (int32_t)prev_cp;
                            bpref = (sum_q8 <= -32640) ? XZ_Q8_NEG_INF : (int16_t)sum_q8;
                            bpref_min = (i == 0) ? prev_cp
                                                 : ((prev_cp < dp[sb - 1].pref_min_q8)
                                                        ? prev_cp
                                                        : dp[sb - 1].pref_min_q8);
                        } else {
                            bpref = dp[sb - 1].pref_q8;
                            bpref_min = dp[sb - 1].pref_min_q8;
                        }
                        uint8_t cnb = dp[sb - 1].nb;
                        bnb = (cnb < 255) ? (uint8_t)(cnb + nbb_inc) : 255;
                        bnbm = (uint8_t)(dp[sb - 1].nb_mask | nbmb_inc);
                    }
                }
                next[sb].score = bs;
                next[sb].prev_min_q8 = bpm;
                next[sb].pref_q8 = bpref;
                next[sb].pref_min_q8 = bpref_min;
                next[sb].dur = bd;
                next[sb].gap = bg;
                next[sb].nb = bnb;
                next[sb].nb_mask = bnbm;
            }
        }

        memcpy(dp, next, (size_t)S * sizeof(xz_wake_dp_state_t));

        int fend = S - 1;
        int active_nb = (int)dp[fend].nb;
        int nb_ok = (active_nb >= eff_min_nb);
        if (is_mixed && dec->cfg.mixed_require_all_heads && global_min_nb > 0) {
            if ((dp[fend].nb_mask & kw->head_mask) != kw->head_mask) {
                nb_ok = 0;
            }
        }
        int pref_ok = 1;
        if (pref_k > 0) {
            if (dec->cfg.en_prefix_min_avg > -90.0f &&
                xz_q82f(dp[fend].pref_q8) < dec->cfg.en_prefix_min_avg * (float)pref_k) {
                pref_ok = 0;
            }
            if (dec->cfg.en_prefix_min_tok > -90.0f &&
                xz_q82f(dp[fend].pref_min_q8) < dec->cfg.en_prefix_min_tok) {
                pref_ok = 0;
            }
        }
        if (dp[fend].score > XZ_NEG_INF * 0.5f && (int)dp[fend].dur >= min_dur && nb_ok &&
            pref_ok) {
            int16_t worst_q8 = (dp[fend].cur_peak_q8 < dp[fend].prev_min_q8) ? dp[fend].cur_peak_q8
                                                                             : dp[fend].prev_min_q8;
            float worst = xz_q82f(worst_q8);
            float floor_req = (!is_mixed && primary_hd->min_token_floor < 0.0f)
                                  ? primary_hd->min_token_floor
                                  : dec->cfg.min_token_floor;
            if (!is_mixed && primary_hd->granularity == XZ_WAKE_GRAN_SYLLABLE && N == 3 &&
                dec->cfg.zh3_min_token_floor > -90.0f && floor_req > -90.0f) {
                float zh3_floor = dec->cfg.zh3_min_token_floor;
                float eff_sens = dec->cfg.sensitivity_offset + kw->sensitivity_offset;
                if (eff_sens < 0.0f) {
                    zh3_floor += eff_sens;
                }
                if (floor_req < zh3_floor) {
                    floor_req = zh3_floor;
                }
            }
            if (N <= 2 && floor_req < -7.5f) {
                floor_req = -7.5f;
            }
            if (worst >= floor_req) {
                float sc = dp[fend].score / (float)N;
                if (sc > best_score) {
                    best_score = sc;
                    best_id = kw->id;
                    best_dur = (int)dp[fend].dur;
                    best_nb = active_nb;
                    best_worst = worst;
                }
                float base_thr =
                    (kw->custom_threshold > -90.0f) ? kw->custom_threshold : dec->cfg.threshold;
                float thr = base_thr + dec->cfg.sensitivity_offset + kw->sensitivity_offset;
                if (sc >= thr && t >= dec->cooldown_until) {
                    int take = 0;
                    if (triggered_id < 0) {
                        take = 1;
                    } else if (defer_frames > 0 && kw_is_prefix_competitor(triggered_kw, kw)) {
                        take = 1;
                    } else if (defer_frames > 0 && kw_is_prefix_competitor(kw, triggered_kw)) {
                        take = 0;
                    } else if (sc > best_trig_score) {
                        take = 1;
                    }
                    if (take) {
                        triggered_id = kw->id;
                        triggered_kw = kw;
                        best_trig_score = sc;
                        trig_dur = (int)dp[fend].dur;
                        trig_nb = active_nb;
                        trig_worst = worst;
                    }
                    if (pending_kw && kw->n_tokens > dec->pending_n_tokens) {
                        int is_pref = kw_is_prefix_competitor(pending_kw, kw);
                        if (!longer_kw || (is_pref && !longer_is_prefix) ||
                            (is_pref == longer_is_prefix && sc > longer_score)) {
                            longer_kw = kw;
                            longer_is_prefix = is_pref;
                            longer_score = sc;
                            longer_dur = (int)dp[fend].dur;
                            longer_nb = active_nb;
                            longer_worst = worst;
                        }
                    }
                }
            }
        }
    }

    if (defer_frames > 0) {
        if (pending_kw) {
            if (longer_kw) {
                clear_pending(dec);
                if (has_live_longer_competitor(dec, longer_kw, forced_mask)) {
                    dec->pending_id = longer_kw->id;
                    dec->pending_deadline = t + defer_frames;
                    dec->pending_score = longer_score;
                    dec->pending_dur = longer_dur;
                    dec->pending_nb = longer_nb;
                    dec->pending_worst = longer_worst;
                    dec->pending_n_tokens = longer_kw->n_tokens;
                    triggered_id = -1;
                } else {
                    triggered_id = longer_kw->id;
                    triggered_kw = longer_kw;
                    best_trig_score = longer_score;
                    trig_dur = longer_dur;
                    trig_nb = longer_nb;
                    trig_worst = longer_worst;
                }
            } else {
                if (triggered_id == dec->pending_id && best_trig_score > dec->pending_score) {
                    dec->pending_score = best_trig_score;
                    dec->pending_dur = trig_dur;
                    dec->pending_nb = trig_nb;
                    dec->pending_worst = trig_worst;
                }
                if (t >= dec->pending_deadline ||
                    !has_live_longer_competitor(dec, pending_kw, forced_mask)) {
                    triggered_id = dec->pending_id;
                    best_trig_score = dec->pending_score;
                    trig_dur = dec->pending_dur;
                    trig_nb = dec->pending_nb;
                    trig_worst = dec->pending_worst;
                    clear_pending(dec);
                } else {
                    triggered_id = -1;
                }
            }
        } else if (triggered_id >= 0 && triggered_kw &&
                   has_live_longer_competitor(dec, triggered_kw, forced_mask)) {
            dec->pending_id = triggered_id;
            dec->pending_deadline = t + defer_frames;
            dec->pending_score = best_trig_score;
            dec->pending_dur = trig_dur;
            dec->pending_nb = trig_nb;
            dec->pending_worst = trig_worst;
            dec->pending_n_tokens = triggered_kw->n_tokens;
            triggered_id = -1;
        }
    }

    if (triggered_id >= 0) {
        dec->last_best_score = best_trig_score;
        dec->last_best_id = triggered_id;
        dec->last_dur_frames = trig_dur;
        dec->last_active_nb = trig_nb;
        dec->last_worst_token_lp = trig_worst;
        if (out_score)
            *out_score = best_trig_score;
    } else {
        dec->last_best_score = best_score;
        dec->last_best_id = best_id;
        dec->last_dur_frames = best_dur;
        dec->last_active_nb = best_nb;
        dec->last_worst_token_lp = best_worst;
        if (out_score)
            *out_score = best_score;
    }

    dec->frame_idx++;
    if (triggered_id >= 0) {
        dec->cooldown_until = dec->frame_idx + dec->cfg.cooldown_frames;
        for (int k = 0; dec->keywords && k < dec->num_keywords; ++k) {
            if (dec->keywords[k]) {
                xz_wake_keyword_reset(dec->keywords[k], dec->cfg.decode_mode);
            }
        }
    }
    return triggered_id;
}

/* Legacy Peak-Stay CTC decoder (for 112-vocab v1 models) */
static int step_peak_stay(xz_wake_decoder_t* dec, const float* log_probs, int vocab_size,
                          float* out_score) {
    const int32_t t = dec->frame_idx;
    float blank_lp = log_probs[0];
    float best_any = blank_lp;
    for (int v = 1; v < vocab_size; ++v) {
        if (log_probs[v] > best_any)
            best_any = log_probs[v];
    }
    dec->filler_cum += best_any;
    dec->filler_prefix[t & (XZ_WAKE_FILLER_HIST_LEN - 1)] = dec->filler_cum;

    int triggered_id = -1;
    float best_trig_score = XZ_NEG_INF;
    int trig_dur = 0;
    float trig_worst = XZ_NEG_INF;
    float best_score = XZ_NEG_INF;
    int best_id = -1;
    int best_dur = 0;
    float best_worst = XZ_NEG_INF;
    const int max_blank_gap = dec->cfg.max_blank_gap;
    const int max_tok_stay = dec->cfg.max_tok_stay;
    xz_wake_dp_state_t* next = dec->scratch_next;

    for (int k = 0; dec->keywords && k < dec->num_keywords; ++k) {
        xz_wake_keyword_t* kw = dec->keywords[k];
        if (!kw || !kw->enabled || kw->n_states < (uint8_t)(2 * kw->n_tokens + 1))
            continue;
        const int L = (int)kw->n_tokens;
        const int S = 2 * L + 1;
        xz_wake_dp_state_t* dp = kw_dp(kw);

        memset(&next[0], 0, sizeof(next[0]));
        next[0].score = 0.0f;

        for (int s = 1; s < S; ++s) {
            int is_tok = (s & 1);
            int tok_pos = s >> 1;

            if (is_tok) {
                float tok_lp = eval_kw_token_lp(dec, kw, tok_pos, log_probs, vocab_size);
                int16_t tok_q8 = xz_f2q8(tok_lp);
                float best_sc = XZ_NEG_INF;
                int16_t best_pm = XZ_Q8_NEG_INF, best_cp = XZ_Q8_NEG_INF;
                uint8_t best_dur_u8 = 0, best_g = 0;

                if (dp[s].score > XZ_NEG_INF * 0.5f &&
                    (max_tok_stay <= 0 || (int)dp[s].gap < max_tok_stay)) {
                    float prev_cp = xz_q82f(dp[s].cur_peak_q8);
                    int16_t cp_q8 = (tok_q8 > dp[s].cur_peak_q8) ? tok_q8 : dp[s].cur_peak_q8;
                    float upgrade = (tok_lp > prev_cp) ? (tok_lp - prev_cp) : 0.0f;
                    float guard = (tok_lp < best_any) ? (tok_lp - best_any) : 0.0f;
                    best_sc = dp[s].score + upgrade + guard;
                    best_pm = dp[s].prev_min_q8;
                    best_cp = cp_q8;
                    best_dur_u8 = (dp[s].dur < 255) ? (uint8_t)(dp[s].dur + 1u) : 255;
                    best_g = (dp[s].gap < 255) ? (uint8_t)(dp[s].gap + 1u) : 255;
                }
                if (dp[s - 1].score > XZ_NEG_INF * 0.5f) {
                    float sc = dp[s - 1].score + tok_lp;
                    if (sc > best_sc) {
                        best_sc = sc;
                        best_pm = (s == 1) ? 0 : dp[s - 1].prev_min_q8;
                        best_cp = tok_q8;
                        best_dur_u8 = (s == 1)
                                          ? 1u
                                          : ((dp[s - 1].dur < 255) ? (uint8_t)(dp[s - 1].dur + 1u)
                                                                   : 255u);
                        best_g = 1;
                    }
                }
                if (s >= 3 && kw_primary_tok(kw, tok_pos) != kw_primary_tok(kw, tok_pos - 1) &&
                    dp[s - 2].score > XZ_NEG_INF * 0.5f) {
                    float sc = dp[s - 2].score + tok_lp;
                    if (sc > best_sc) {
                        int16_t prev_done_min =
                            (s == 3) ? dp[s - 2].cur_peak_q8
                                     : ((dp[s - 2].cur_peak_q8 < dp[s - 2].prev_min_q8)
                                            ? dp[s - 2].cur_peak_q8
                                            : dp[s - 2].prev_min_q8);
                        best_sc = sc;
                        best_pm = prev_done_min;
                        best_cp = tok_q8;
                        best_dur_u8 =
                            (dp[s - 2].dur < 255) ? (uint8_t)(dp[s - 2].dur + 1u) : 255u;
                        best_g = 1;
                    }
                }
                next[s].score = best_sc;
                next[s].prev_min_q8 = best_pm;
                next[s].cur_peak_q8 = best_cp;
                next[s].pref_q8 = 0;
                next[s].pref_min_q8 = 0;
                next[s].dur = best_dur_u8;
                next[s].gap = best_g;
                next[s].nb = 0;
                next[s].nb_mask = 0;
            } else {
                if (s == S - 1) {
                    next[s].score = XZ_NEG_INF;
                    next[s].prev_min_q8 = XZ_Q8_NEG_INF;
                    next[s].cur_peak_q8 = XZ_Q8_NEG_INF;
                    next[s].dur = 0;
                    next[s].gap = 0;
                    continue;
                }
                float best_sc = XZ_NEG_INF;
                int16_t best_pm = XZ_Q8_NEG_INF;
                uint8_t best_dur_u8 = 0, best_g = 0;
                if (dp[s].score > XZ_NEG_INF * 0.5f &&
                    (max_blank_gap <= 0 || (int)dp[s].gap < max_blank_gap)) {
                    best_sc = dp[s].score + blank_lp;
                    best_pm = dp[s].prev_min_q8;
                    best_dur_u8 = (dp[s].dur < 255) ? (uint8_t)(dp[s].dur + 1u) : 255u;
                    best_g = (dp[s].gap < 255) ? (uint8_t)(dp[s].gap + 1u) : 255u;
                }
                if (dp[s - 1].score > XZ_NEG_INF * 0.5f) {
                    float sc = dp[s - 1].score + blank_lp;
                    if (sc > best_sc) {
                        int16_t done_min =
                            (s == 2) ? dp[s - 1].cur_peak_q8
                                     : ((dp[s - 1].cur_peak_q8 < dp[s - 1].prev_min_q8)
                                            ? dp[s - 1].cur_peak_q8
                                            : dp[s - 1].prev_min_q8);
                        best_sc = sc;
                        best_pm = done_min;
                        best_dur_u8 =
                            (dp[s - 1].dur < 255) ? (uint8_t)(dp[s - 1].dur + 1u) : 255u;
                        best_g = 1;
                    }
                }
                next[s].score = best_sc;
                next[s].prev_min_q8 = best_pm;
                next[s].cur_peak_q8 = 0;
                next[s].dur = best_dur_u8;
                next[s].gap = best_g;
            }
        }

        memcpy(dp, next, (size_t)S * sizeof(xz_wake_dp_state_t));

        const int end_s = S - 2;
        float end_score = dp[end_s].score;
        int dur = (int)dp[end_s].dur;

        if (end_score > XZ_NEG_INF * 0.5f && dur > 0) {
            int16_t true_min_q8 =
                (L == 1) ? dp[end_s].cur_peak_q8
                         : ((dp[end_s].cur_peak_q8 < dp[end_s].prev_min_q8) ? dp[end_s].cur_peak_q8
                                                                            : dp[end_s].prev_min_q8);
            float true_min = xz_q82f(true_min_q8);
            int32_t st_f = t - dur + 1;
            int min_dur = L * dec->cfg.min_frames_per_tok;
            int max_dur = L * dec->cfg.max_frames_per_tok;
            if (max_dur >= XZ_WAKE_FILLER_HIST_LEN - 2)
                max_dur = XZ_WAKE_FILLER_HIST_LEN - 2;

            if (dur >= min_dur && dur <= max_dur && true_min >= dec->cfg.min_token_floor) {
                float num = end_score;
                if (dec->cfg.filler_beta != 0.0f) {
                    float filler_prev =
                        (st_f > 0) ? dec->filler_prefix[(st_f - 1) & (XZ_WAKE_FILLER_HIST_LEN - 1)]
                                   : 0.0f;
                    num -= dec->cfg.filler_beta * (dec->filler_cum - filler_prev);
                }
                float denom = (float)L + dec->cfg.len_bias;
                if (denom < 1.0f)
                    denom = 1.0f;
                float sc = num / denom;
                if (sc > best_score) {
                    best_score = sc;
                    best_id = kw->id;
                    best_dur = dur;
                    best_worst = true_min;
                }
                float base_thr =
                    (kw->custom_threshold > -90.0f) ? kw->custom_threshold : dec->cfg.threshold;
                float thr = base_thr + dec->cfg.sensitivity_offset + kw->sensitivity_offset;
                if (sc >= thr && t >= dec->cooldown_until) {
                    if (triggered_id < 0 || sc > best_trig_score) {
                        triggered_id = kw->id;
                        best_trig_score = sc;
                        trig_dur = dur;
                        trig_worst = true_min;
                    }
                }
            }
        }
    }

    if (triggered_id >= 0) {
        dec->last_best_score = best_trig_score;
        dec->last_best_id = triggered_id;
        dec->last_dur_frames = trig_dur;
        dec->last_active_nb = 0;
        dec->last_worst_token_lp = trig_worst;
        if (out_score)
            *out_score = best_trig_score;
    } else {
        dec->last_best_score = best_score;
        dec->last_best_id = best_id;
        dec->last_dur_frames = best_dur;
        dec->last_active_nb = 0;
        dec->last_worst_token_lp = best_worst;
        if (out_score)
            *out_score = best_score;
    }
    dec->frame_idx++;
    if (triggered_id >= 0) {
        dec->cooldown_until = dec->frame_idx + dec->cfg.cooldown_frames;
        for (int k = 0; dec->keywords && k < dec->num_keywords; ++k) {
            if (dec->keywords[k]) {
                xz_wake_keyword_reset(dec->keywords[k], dec->cfg.decode_mode);
            }
        }
    }
    return triggered_id;
}

int xz_wake_decoder_step(xz_wake_decoder_t* dec, const float* log_probs, int vocab_size,
                         float* out_score) {
    if (!dec || !log_probs || vocab_size <= 1)
        return -1;
    if (dec->cfg.decode_mode == XZ_WAKE_DECODE_PEAK_STAY) {
        return step_peak_stay(dec, log_probs, vocab_size, out_score);
    }
    return step_multi_head(dec, log_probs, vocab_size, out_score);
}
