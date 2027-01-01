/*
 * xiaozhi-wake — Zero-Copy Symmetric INT8 Streaming Dilated TCN Engine
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#include "xz_wake_net.h"

#include <math.h>
#include <string.h>

#define XZ_ALIGN16(x) (((size_t)(x) + 15u) & ~((size_t)15u))
#define XZ_WAKE_MAX_STEM1_CH 32u

/*
 * Single-cycle hardware-friendly fixed-point requantization (zero __ashrdi3 calls):
 *   effective multiplier = (mult / 2^31) * 2^(-shift)
 */
static inline int32_t xz_requant_s32(int32_t acc, int32_t bias, int32_t mult, int8_t shift) {
    int32_t sum = acc + bias;
    int64_t prod = (int64_t)sum * (int64_t)mult;
    int32_t hi = (int32_t)((prod + (prod >= 0 ? (1LL << 30) : -(1LL << 30))) >> 31);
    if (shift > 0) {
        int32_t rnd = 1 << (shift - 1);
        hi = (hi >= 0) ? ((hi + rnd) >> shift) : -(((-hi) + rnd) >> shift);
    } else if (shift < 0) {
        hi <<= (-shift);
    }
    return hi;
}

static inline int8_t xz_clamp_s8(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo)
        return (int8_t)lo;
    if (v > hi)
        return (int8_t)hi;
    return (int8_t)v;
}

static inline int16_t xz_clamp_s16(int32_t v) {
    if (v < -32768)
        return -32768;
    if (v > 32767)
        return 32767;
    return (int16_t)v;
}

/*
 * High-speed INT8 dot product for 16-byte aligned vectors with length n % 16 == 0.
 *   - ESP32-S3: Xtensa PIE 128-bit SIMD pipelined (2 cycles / 16 MACs).
 *   - Portable / ESP32-C3 / ARM / RISC-V / Host: 4x unrolled integer scalar loop.
 */
static inline int32_t xz_dot_s8_aligned16(const int8_t* x, const int8_t* w, int n) {
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    int32_t acc = 0;
    int32_t zero = 0;
    int32_t cnt = n >> 4;
    __asm__ __volatile__(
        "wur.accx_0 %[z]\n\t"
        "wur.accx_1 %[z]\n\t"
        "ee.vld.128.ip q0, %[x], 16\n\t"
        "loopnez %[cnt], 1f\n\t"
        "ee.vld.128.ip q1, %[w], 16\n\t"
        "ee.vmulas.s8.accx.ld.ip q0, %[x], 16, q0, q1\n\t"
        "1:\n\t"
        "rur.accx_0 %[acc]\n\t"
        : [acc] "=r"(acc), [x] "+r"(x), [w] "+r"(w)
        : [cnt] "r"(cnt), [z] "r"(zero)
        : "memory");
    return acc;
#else
    int32_t acc = 0;
    for (int i = 0; i < n; i += 4) {
        acc += (int32_t)x[i + 0] * (int32_t)w[i + 0];
        acc += (int32_t)x[i + 1] * (int32_t)w[i + 1];
        acc += (int32_t)x[i + 2] * (int32_t)w[i + 2];
        acc += (int32_t)x[i + 3] * (int32_t)w[i + 3];
    }
    return acc;
#endif
}

static inline int32_t xz_dot_s8_any(const int8_t* x, const int8_t* w, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        acc += (int32_t)x[i + 0] * (int32_t)w[i + 0];
        acc += (int32_t)x[i + 1] * (int32_t)w[i + 1];
        acc += (int32_t)x[i + 2] * (int32_t)w[i + 2];
        acc += (int32_t)x[i + 3] * (int32_t)w[i + 3];
    }
    for (; i < n; ++i) {
        acc += (int32_t)x[i] * (int32_t)w[i];
    }
    return acc;
}

typedef struct {
    const int8_t* w;
    const int32_t* bias;
    const int32_t* mult;
    const int8_t* shift;
} xz_layer_ptrs_t;

typedef struct {
    xz_layer_ptrs_t pw1;
    xz_layer_ptrs_t dw;
    xz_layer_ptrs_t pw2;
    int8_t* dw_ring;
    int8_t* skip_delay;
    uint16_t ring_len;
    uint16_t ring_pos;
    uint8_t dilation;
    uint8_t lookahead;
} xz_block_rt_t;

struct xz_wake_net_s {
    const xz_wake_model_header_t* hdr;

    xz_layer_ptrs_t stem1;
    xz_layer_ptrs_t stem2;
    xz_layer_ptrs_t stem_proj;
    xz_layer_ptrs_t head;

    xz_block_rt_t blocks[XZ_WAKE_MAX_BLOCKS];

    int8_t* prev_fbank;
    int8_t* prev_h1;

    int8_t* scratch_a;
    int8_t* scratch_b;
    int8_t* scratch_c;
    int16_t* logits_scratch;
};

static const uint8_t* parse_layer(const uint8_t* p, const uint8_t* end, size_t w_bytes,
                                  size_t out_ch, xz_layer_ptrs_t* lp) {
    size_t w_sz = XZ_ALIGN16(w_bytes);
    size_t b_sz = XZ_ALIGN16(out_ch * sizeof(int32_t));
    size_t m_sz = XZ_ALIGN16(out_ch * sizeof(int32_t));
    size_t s_sz = XZ_ALIGN16(out_ch * sizeof(int8_t));
    size_t rem = (size_t)(end - p);
    if (rem < w_sz)
        return NULL;
    rem -= w_sz;
    if (rem < b_sz)
        return NULL;
    rem -= b_sz;
    if (rem < m_sz)
        return NULL;
    rem -= m_sz;
    if (rem < s_sz)
        return NULL;
    lp->w = (const int8_t*)p;
    p += w_sz;
    lp->bias = (const int32_t*)p;
    p += b_sz;
    lp->mult = (const int32_t*)p;
    p += m_sz;
    lp->shift = (const int8_t*)p;
    p += s_sz;
    return p;
}

static int validate_header(const xz_wake_model_header_t* h, size_t blob_size) {
    if (!h || blob_size < sizeof(xz_wake_model_header_t))
        return 0;
    if (h->magic != XZ_WAKE_MAGIC || h->version != XZ_WAKE_FORMAT_VERSION)
        return 0;
    if (h->n_mels != XZ_WAKE_N_MELS)
        return 0;
    if (h->stem1_ch == 0 || h->stem1_ch > XZ_WAKE_MAX_STEM1_CH)
        return 0;
    if (h->stem2_ch == 0)
        return 0;
    if (h->num_blocks == 0 || h->num_blocks > XZ_WAKE_MAX_BLOCKS)
        return 0;
    if (h->ch == 0 || (h->ch & 15) != 0)
        return 0;
    if (h->hidden == 0 || (h->hidden & 15) != 0)
        return 0;
    if (h->vocab_size == 0 || h->vocab_size > XZ_WAKE_MAX_VOCAB_SIZE)
        return 0;
    if (h->dw_kernel != 3 && h->dw_kernel != 5)
        return 0;
    if (h->total_size < sizeof(xz_wake_model_header_t) || h->total_size > blob_size)
        return 0;
    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        if (h->res_shift[b] > 30)
            return 0;
    }
    return 1;
}

static size_t max_sz(size_t a, size_t b) { return a > b ? a : b; }

size_t xz_wake_net_arena_size(const void* model_blob, size_t blob_size) {
    const xz_wake_model_header_t* h = (const xz_wake_model_header_t*)model_blob;
    if (!validate_header(h, blob_size))
        return 0;

    size_t sz = XZ_ALIGN16(sizeof(xz_wake_net_t));
    sz += XZ_ALIGN16(XZ_WAKE_N_MELS);
    sz += XZ_ALIGN16(20u * h->stem1_ch);

    size_t h1_sz = 20u * h->stem1_ch;
    size_t h2_sz = 10u * h->stem2_ch;
    size_t sc_a = max_sz(max_sz(2u * h1_sz, h2_sz), max_sz(h->ch, h->hidden));
    size_t sc_b = max_sz(max_sz(h1_sz, h2_sz), max_sz(h->ch, h->hidden));
    size_t sc_c = max_sz(h->ch, h->hidden);

    sz += XZ_ALIGN16(sc_a + 16u);
    sz += XZ_ALIGN16(sc_b + 16u);
    sz += XZ_ALIGN16(sc_c + 16u);
    sz += XZ_ALIGN16((size_t)h->vocab_size * sizeof(int16_t));

    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        uint16_t d = h->dilations[b] ? h->dilations[b] : 1;
        uint16_t rlen = (uint16_t)(d * (h->dw_kernel - 1u) + 1u);
        sz += XZ_ALIGN16((size_t)rlen * h->hidden);
        if (h->lookahead_mask & (1u << b)) {
            sz += XZ_ALIGN16(h->ch);
        }
    }
    return sz;
}

xz_wake_net_t* xz_wake_net_init(const void* model_blob, size_t blob_size, void* arena_buf,
                                size_t arena_size) {
    if (!model_blob || !arena_buf)
        return NULL;
    size_t needed = xz_wake_net_arena_size(model_blob, blob_size);
    if (needed == 0 || arena_size < needed)
        return NULL;

    const xz_wake_model_header_t* h = (const xz_wake_model_header_t*)model_blob;
    const uint8_t* base = (const uint8_t*)model_blob;
    const uint8_t* end = base + h->total_size;
    const uint8_t* p = base + XZ_ALIGN16(sizeof(xz_wake_model_header_t));

    memset(arena_buf, 0, needed);
    uint8_t* ap = (uint8_t*)arena_buf;
    xz_wake_net_t* net = (xz_wake_net_t*)ap;
    ap += XZ_ALIGN16(sizeof(xz_wake_net_t));
    net->hdr = h;

    p = parse_layer(p, end, (size_t)h->stem1_ch * 9u, h->stem1_ch, &net->stem1);
    if (!p)
        return NULL;
    p = parse_layer(p, end, (size_t)h->stem2_ch * 9u * h->stem1_ch, h->stem2_ch, &net->stem2);
    if (!p)
        return NULL;
    p = parse_layer(p, end, (size_t)h->ch * 10u * h->stem2_ch, h->ch, &net->stem_proj);
    if (!p)
        return NULL;

    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        xz_block_rt_t* blk = &net->blocks[b];
        blk->dilation = h->dilations[b] ? h->dilations[b] : 1;
        blk->lookahead = (uint8_t)((h->lookahead_mask >> b) & 1u);
        blk->ring_len = (uint16_t)(blk->dilation * (h->dw_kernel - 1u) + 1u);
        blk->ring_pos = 0;

        p = parse_layer(p, end, (size_t)h->hidden * h->ch, h->hidden, &blk->pw1);
        if (!p)
            return NULL;
        p = parse_layer(p, end, (size_t)h->hidden * h->dw_kernel, h->hidden, &blk->dw);
        if (!p)
            return NULL;
        p = parse_layer(p, end, (size_t)h->ch * h->hidden, h->ch, &blk->pw2);
        if (!p)
            return NULL;
    }

    p = parse_layer(p, end, (size_t)h->vocab_size * h->ch, h->vocab_size, &net->head);
    if (!p)
        return NULL;

    net->prev_fbank = (int8_t*)ap;
    ap += XZ_ALIGN16(XZ_WAKE_N_MELS);
    net->prev_h1 = (int8_t*)ap;
    ap += XZ_ALIGN16(20u * h->stem1_ch);

    size_t h1_sz = 20u * h->stem1_ch;
    size_t h2_sz = 10u * h->stem2_ch;
    size_t sc_a = max_sz(max_sz(2u * h1_sz, h2_sz), max_sz(h->ch, h->hidden));
    size_t sc_b = max_sz(max_sz(h1_sz, h2_sz), max_sz(h->ch, h->hidden));
    size_t sc_c = max_sz(h->ch, h->hidden);

    net->scratch_a = (int8_t*)ap;
    ap += XZ_ALIGN16(sc_a + 16u);
    net->scratch_b = (int8_t*)ap;
    ap += XZ_ALIGN16(sc_b + 16u);
    net->scratch_c = (int8_t*)ap;
    ap += XZ_ALIGN16(sc_c + 16u);
    net->logits_scratch = (int16_t*)ap;
    ap += XZ_ALIGN16((size_t)h->vocab_size * sizeof(int16_t));

    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        xz_block_rt_t* blk = &net->blocks[b];
        blk->dw_ring = (int8_t*)ap;
        ap += XZ_ALIGN16((size_t)blk->ring_len * h->hidden);
        if (blk->lookahead) {
            blk->skip_delay = (int8_t*)ap;
            ap += XZ_ALIGN16(h->ch);
        } else {
            blk->skip_delay = NULL;
        }
    }

    return net;
}

void xz_wake_net_reset(xz_wake_net_t* net) {
    if (!net)
        return;
    const xz_wake_model_header_t* h = net->hdr;
    memset(net->prev_fbank, 0, XZ_WAKE_N_MELS);
    memset(net->prev_h1, 0, 20u * h->stem1_ch);
    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        xz_block_rt_t* blk = &net->blocks[b];
        blk->ring_pos = 0;
        memset(blk->dw_ring, 0, (size_t)blk->ring_len * h->hidden);
        if (blk->skip_delay) {
            memset(blk->skip_delay, 0, h->ch);
        }
    }
}

const xz_wake_model_header_t* xz_wake_net_header(const xz_wake_net_t* net) {
    return net ? net->hdr : NULL;
}

static void run_stem1_step(const xz_wake_net_t* net, const int8_t* f0, const int8_t* f1,
                           const int8_t* f2, int8_t* out_h1) {
    const int s1 = net->hdr->stem1_ch;
    const int8_t* rows[3] = {f0, f1, f2};
    for (int f_out = 0; f_out < 20; ++f_out) {
        int fc = 2 * f_out;
        int8_t patch[9];
        for (int kt = 0; kt < 3; ++kt) {
            const int8_t* r = rows[kt];
            patch[kt * 3 + 0] = (fc - 1 >= 0) ? r[fc - 1] : 0;
            patch[kt * 3 + 1] = r[fc];
            patch[kt * 3 + 2] = (fc + 1 < 40) ? r[fc + 1] : 0;
        }
        int8_t* dst = out_h1 + f_out * s1;
        for (int oc = 0; oc < s1; ++oc) {
            const int8_t* w = net->stem1.w + oc * 9;
            int32_t acc = 0;
            for (int k = 0; k < 9; ++k)
                acc += (int32_t)patch[k] * (int32_t)w[k];
            int32_t q =
                xz_requant_s32(acc, net->stem1.bias[oc], net->stem1.mult[oc], net->stem1.shift[oc]);
            dst[oc] = xz_clamp_s8(q, 0, 127);
        }
    }
}

static void run_stem2_step(const xz_wake_net_t* net, const int8_t* h0, const int8_t* h1,
                           const int8_t* h2, int8_t* out_h2) {
    const int s1 = net->hdr->stem1_ch;
    const int s2 = net->hdr->stem2_ch;
    const int8_t* rows[3] = {h0, h1, h2};
    const int w_stride = 9 * s1;
    int8_t patch[9 * XZ_WAKE_MAX_STEM1_CH + 16] __attribute__((aligned(16)));

    for (int f_out = 0; f_out < 10; ++f_out) {
        int fc = 2 * f_out;
        for (int kt = 0; kt < 3; ++kt) {
            const int8_t* r = rows[kt];
            for (int kf = 0; kf < 3; ++kf) {
                int fi = fc + kf - 1;
                int8_t* dst_p = patch + (kt * 3 + kf) * s1;
                if (fi >= 0 && fi < 20) {
                    memcpy(dst_p, r + fi * s1, (size_t)s1);
                } else {
                    memset(dst_p, 0, (size_t)s1);
                }
            }
        }
        int8_t* dst = out_h2 + f_out * s2;
        int aligned16 = ((w_stride & 15) == 0);
        for (int oc = 0; oc < s2; ++oc) {
            const int8_t* w = net->stem2.w + oc * w_stride;
            int32_t acc = aligned16 ? xz_dot_s8_aligned16(patch, w, w_stride)
                                    : xz_dot_s8_any(patch, w, w_stride);
            int32_t q =
                xz_requant_s32(acc, net->stem2.bias[oc], net->stem2.mult[oc], net->stem2.shift[oc]);
            dst[oc] = xz_clamp_s8(q, 0, 127);
        }
    }
}

static void run_pw_s8(const xz_layer_ptrs_t* lp, const int8_t* x, int8_t* y, int in_ch, int out_ch,
                      int32_t lo, int32_t hi) {
    for (int oc = 0; oc < out_ch; ++oc) {
        const int8_t* w = lp->w + (size_t)oc * (size_t)in_ch;
        int32_t acc = xz_dot_s8_aligned16(x, w, in_ch);
        int32_t q = xz_requant_s32(acc, lp->bias[oc], lp->mult[oc], lp->shift[oc]);
        y[oc] = xz_clamp_s8(q, lo, hi);
    }
}

void xz_wake_net_step(xz_wake_net_t* net, const int8_t fbank4x40[4 * XZ_WAKE_N_MELS],
                      int16_t* out_logits_q8, float* out_log_probs) {
    const xz_wake_model_header_t* h = net->hdr;
    const int s1 = h->stem1_ch;
    const int s2 = h->stem2_ch;
    const int ch = h->ch;
    const int hid = h->hidden;
    const int k = h->dw_kernel;
    const size_t h1_sz = 20u * (size_t)s1;

    const int8_t* f0 = fbank4x40 + 0 * XZ_WAKE_N_MELS;
    const int8_t* f1 = fbank4x40 + 1 * XZ_WAKE_N_MELS;
    const int8_t* f2 = fbank4x40 + 2 * XZ_WAKE_N_MELS;
    const int8_t* f3 = fbank4x40 + 3 * XZ_WAKE_N_MELS;

    int8_t* h1_0 = net->scratch_a;
    int8_t* h1_1 = net->scratch_a + h1_sz;
    run_stem1_step(net, net->prev_fbank, f0, f1, h1_0);
    run_stem1_step(net, f1, f2, f3, h1_1);
    memcpy(net->prev_fbank, f3, XZ_WAKE_N_MELS);

    int8_t* h2 = net->scratch_b;
    run_stem2_step(net, net->prev_h1, h1_0, h1_1, h2);
    memcpy(net->prev_h1, h1_1, h1_sz);

    int8_t* x = net->scratch_c;
    const int stem_flat = 10 * s2;
    if ((stem_flat & 15) == 0) {
        run_pw_s8(&net->stem_proj, h2, x, stem_flat, ch, -128, 127);
    } else {
        for (int oc = 0; oc < ch; ++oc) {
            int32_t acc =
                xz_dot_s8_any(h2, net->stem_proj.w + (size_t)oc * (size_t)stem_flat, stem_flat);
            int32_t q = xz_requant_s32(acc, net->stem_proj.bias[oc], net->stem_proj.mult[oc],
                                       net->stem_proj.shift[oc]);
            x[oc] = xz_clamp_s8(q, -128, 127);
        }
    }

    int8_t* u_buf = net->scratch_a;
    int8_t* dw_out = net->scratch_b;

    for (uint16_t b = 0; b < h->num_blocks; ++b) {
        xz_block_rt_t* blk = &net->blocks[b];

        run_pw_s8(&blk->pw1, x, u_buf, ch, hid, 0, 127);

        int rlen = blk->ring_len;
        int cur_pos = blk->ring_pos;
        memcpy(blk->dw_ring + (size_t)cur_pos * (size_t)hid, u_buf, (size_t)hid);

        const int d = blk->dilation;
        const int8_t* tap[5];
        for (int j = 0; j < k; ++j) {
            int back = (k - 1 - j) * d;
            int idx = cur_pos - back;
            if (idx < 0)
                idx += rlen;
            tap[j] = blk->dw_ring + (size_t)idx * (size_t)hid;
        }
        blk->ring_pos = (uint16_t)((cur_pos + 1 == rlen) ? 0 : (cur_pos + 1));

        const int8_t* dw_w = blk->dw.w;
        if (k == 3) {
            const int8_t* t0 = tap[0];
            const int8_t* t1 = tap[1];
            const int8_t* t2 = tap[2];
            for (int c = 0; c < hid; ++c) {
                const int8_t* wc = dw_w + c * 3;
                int32_t acc =
                    (int32_t)t0[c] * wc[0] + (int32_t)t1[c] * wc[1] + (int32_t)t2[c] * wc[2];
                int32_t q = xz_requant_s32(acc, blk->dw.bias[c], blk->dw.mult[c], blk->dw.shift[c]);
                dw_out[c] = xz_clamp_s8(q, 0, 127);
            }
        } else {
            const int8_t* t0 = tap[0];
            const int8_t* t1 = tap[1];
            const int8_t* t2 = tap[2];
            const int8_t* t3 = tap[3];
            const int8_t* t4 = tap[4];
            for (int c = 0; c < hid; ++c) {
                const int8_t* wc = dw_w + c * 5;
                int32_t acc = (int32_t)t0[c] * wc[0] + (int32_t)t1[c] * wc[1] +
                              (int32_t)t2[c] * wc[2] + (int32_t)t3[c] * wc[3] +
                              (int32_t)t4[c] * wc[4];
                int32_t q = xz_requant_s32(acc, blk->dw.bias[c], blk->dw.mult[c], blk->dw.shift[c]);
                dw_out[c] = xz_clamp_s8(q, 0, 127);
            }
        }

        run_pw_s8(&blk->pw2, dw_out, u_buf, hid, ch, -128, 127);

        const int32_t ra = h->res_a[b];
        const int32_t rb = h->res_b[b];
        const int rsh = h->res_shift[b];
        const int32_t rnd = (rsh > 0) ? (1 << (rsh - 1)) : 0;

        if (blk->lookahead) {
            for (int c = 0; c < ch; ++c) {
                int8_t skip_c = blk->skip_delay[c];
                blk->skip_delay[c] = x[c];
                int32_t sum = ra * (int32_t)skip_c + rb * (int32_t)u_buf[c];
                int32_t q = (sum >= 0) ? ((sum + rnd) >> rsh) : -(((-sum) + rnd) >> rsh);
                x[c] = xz_clamp_s8(q, -128, 127);
            }
        } else {
            for (int c = 0; c < ch; ++c) {
                int32_t sum = ra * (int32_t)x[c] + rb * (int32_t)u_buf[c];
                int32_t q = (sum >= 0) ? ((sum + rnd) >> rsh) : -(((-sum) + rnd) >> rsh);
                x[c] = xz_clamp_s8(q, -128, 127);
            }
        }
    }

    const int V = h->vocab_size;
    int16_t* dst_logits = out_logits_q8 ? out_logits_q8 : net->logits_scratch;
    for (int v = 0; v < V; ++v) {
        const int8_t* w = net->head.w + (size_t)v * (size_t)ch;
        int32_t acc = xz_dot_s8_aligned16(x, w, ch);
        int32_t q = xz_requant_s32(acc, net->head.bias[v], net->head.mult[v], net->head.shift[v]);
        dst_logits[v] = xz_clamp_s16(q);
    }

    if (out_log_probs) {
        int32_t max_q8 = dst_logits[0];
        for (int v = 1; v < V; ++v) {
            if (dst_logits[v] > max_q8)
                max_q8 = dst_logits[v];
        }
        float sum_exp = 0.0f;
        for (int v = 0; v < V; ++v) {
            int32_t diff_q8 = (int32_t)dst_logits[v] - max_q8;
            if (diff_q8 >= -3584) {
                sum_exp += expf((float)diff_q8 * (1.0f / 256.0f));
            }
        }
        float offset = -(float)max_q8 * (1.0f / 256.0f) - logf(sum_exp);
        for (int v = 0; v < V; ++v) {
            out_log_probs[v] = (float)dst_logits[v] * (1.0f / 256.0f) + offset;
        }
    }
}

#if !defined(ESP_PLATFORM)
int xz_wake_net_forward_batch(const void* model_blob, size_t blob_size, const int8_t* fbank_frames,
                              int num_fbank_frames, int16_t* out_logits_q8, float* out_log_probs) {
    size_t arena_sz = xz_wake_net_arena_size(model_blob, blob_size);
    if (arena_sz == 0 || !fbank_frames || num_fbank_frames < 4)
        return 0;

    static uint8_t s_arena[65536] __attribute__((aligned(16)));
    if (arena_sz > sizeof(s_arena))
        return -1;

    xz_wake_net_t* net = xz_wake_net_init(model_blob, blob_size, s_arena, arena_sz);
    if (!net)
        return -1;

    const int V = net->hdr->vocab_size;
    int n_steps = num_fbank_frames / 4;
    for (int t = 0; t < n_steps; ++t) {
        xz_wake_net_step(net, fbank_frames + (size_t)t * 4u * XZ_WAKE_N_MELS,
                         out_logits_q8 ? (out_logits_q8 + (size_t)t * (size_t)V) : NULL,
                         out_log_probs ? (out_log_probs + (size_t)t * (size_t)V) : NULL);
    }
    return n_steps;
}
#endif
