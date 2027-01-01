/*
 * xiaozhi-wake — Built-in Zero-RAM Uni448 Pronunciation Parser & Calibrator
 *
 * Parses space-separated Mandarin toneless pinyin ("ni hao xiao zhi") and/or
 * uppercase English ARPAbet phonemes ("HH EY N OW V AH", "S IH T D AW N")
 * directly into Uni448 token IDs using ~2.3 KB Flash (.rodata) and 0 bytes RAM.
 *
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#ifndef XZ_WAKE_VOCAB_H_
#define XZ_WAKE_VOCAB_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Parse space-separated toneless Mandarin pinyin (lowercase) and/or English
 * ARPAbet phonemes (UPPERCASE, optional trailing stress digit 0/1/2) into
 * Uni448 token IDs.
 *
 * Examples:
 *   "ni hao xiao zhi"    -> 4 Mandarin syllable IDs
 *   "S IH T D AW N"      -> 6 English phoneme IDs
 *   "HH EY1 N OW0 V AH0" -> 6 English phoneme IDs
 *
 * Returns:
 *   > 0  number of parsed tokens
 *    0   empty input
 *   -1   unrecognized token or invalid arguments
 *   -2   output buffer too small (exceeds max_tokens)
 */
int xz_wake_parse_pronunciation(const char* spec, uint16_t* out_tokens, int max_tokens);

/*
 * Expand Mandarin dialect-confusable fuzzy alternates (zh/z, ch/c, sh/s, n/l,
 * f/h, in/ing, en/eng, an/ang) for each token in tokens[0..n_tokens-1].
 * English phonemes (406..444) remain exact.
 *
 * out_alt_toks has layout [n_tokens * max_alts]; out_alt_cnts has length n_tokens.
 * Returns total number of alternate tokens written, or -1 on invalid arguments.
 */
int xz_wake_expand_fuzzy_alts(const uint16_t* tokens, int n_tokens, uint16_t* out_alt_toks,
                              uint8_t* out_alt_cnts, int max_alts);

/*
 * Return calibrated per-keyword Multi-Head threshold matching pack_xz_assets.py.
 * Set is_tiny = 1 for tiny-tier models (ch < 96), 0 for small-tier models.
 */
float xz_wake_recommend_threshold(const uint16_t* tokens, int n_tokens, int is_tiny);

/*
 * Return human-readable token name for a Uni448 token ID ("ni", "en_HH",
 * "<zh_blk>", "<en_blk>"), or "" if out of range.
 */
const char* xz_wake_token_name(uint16_t token_id);

#ifdef __cplusplus
}
#endif

#endif /* XZ_WAKE_VOCAB_H_ */
