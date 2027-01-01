/*
 * xiaozhi-wake — Built-in Zero-RAM Uni448 Pronunciation Parser & Calibrator
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#include "xz_wake_vocab.h"

#include <stddef.h>
#include <string.h>
#include "xz_wake_format.h"

#define XZ_NUM_ZH_SYLS 405
#define XZ_NUM_EN_PHONES 39

static const char* const kZhSyllables[XZ_NUM_ZH_SYLS] = {
    "a", "ai", "an", "ang", "ao", "ba", "bai", "ban", "bang", "bao", "bei", "ben",
    "beng", "bi", "bian", "biao", "bie", "bin", "bing", "bo", "bu", "ca", "cai", "can",
    "cang", "cao", "ce", "cen", "ceng", "cha", "chai", "chan", "chang", "chao", "che", "chen",
    "cheng", "chi", "chong", "chou", "chu", "chuai", "chuan", "chuang", "chui", "chun", "chuo", "ci",
    "cong", "cou", "cu", "cuan", "cui", "cun", "cuo", "da", "dai", "dan", "dang", "dao",
    "de", "dei", "deng", "di", "dia", "dian", "diao", "die", "ding", "diu", "dong", "dou",
    "du", "duan", "dui", "dun", "duo", "e", "ei", "en", "eng", "er", "fa", "fan",
    "fang", "fei", "fen", "feng", "fo", "fou", "fu", "ga", "gai", "gan", "gang", "gao",
    "ge", "gei", "gen", "geng", "gong", "gou", "gu", "gua", "guai", "guan", "guang", "gui",
    "gun", "guo", "ha", "hai", "han", "hang", "hao", "he", "hei", "hen", "heng", "hong",
    "hou", "hu", "hua", "huai", "huan", "huang", "hui", "hun", "huo", "ji", "jia", "jian",
    "jiang", "jiao", "jie", "jin", "jing", "jiong", "jiu", "ju", "juan", "jue", "jun", "ka",
    "kai", "kan", "kang", "kao", "ke", "ken", "keng", "kong", "kou", "ku", "kua", "kuai",
    "kuan", "kuang", "kui", "kun", "kuo", "la", "lai", "lan", "lang", "lao", "le", "lei",
    "leng", "li", "lia", "lian", "liang", "liao", "lie", "lin", "ling", "liu", "long", "lou",
    "lu", "luan", "lun", "luo", "lv", "lve", "ma", "mai", "man", "mang", "mao", "me",
    "mei", "men", "meng", "mi", "mian", "miao", "mie", "min", "ming", "miu", "mo", "mou",
    "mu", "n", "na", "nai", "nan", "nang", "nao", "ne", "nei", "nen", "neng", "ni",
    "nian", "niang", "niao", "nie", "nin", "ning", "niu", "nong", "nou", "nu", "nuan", "nuo",
    "nv", "nve", "o", "ou", "pa", "pai", "pan", "pang", "pao", "pei", "pen", "peng",
    "pi", "pian", "piao", "pie", "pin", "ping", "po", "pou", "pu", "qi", "qia", "qian",
    "qiang", "qiao", "qie", "qin", "qing", "qiong", "qiu", "qu", "quan", "que", "qun", "ran",
    "rang", "rao", "re", "ren", "reng", "ri", "rong", "rou", "ru", "ruan", "rui", "run",
    "ruo", "sa", "sai", "san", "sang", "sao", "se", "sen", "seng", "sha", "shai", "shan",
    "shang", "shao", "she", "shei", "shen", "sheng", "shi", "shou", "shu", "shua", "shuai", "shuan",
    "shuang", "shui", "shun", "shuo", "si", "song", "sou", "su", "suan", "sui", "sun", "suo",
    "ta", "tai", "tan", "tang", "tao", "te", "teng", "ti", "tian", "tiao", "tie", "ting",
    "tong", "tou", "tu", "tuan", "tui", "tun", "tuo", "wa", "wai", "wan", "wang", "wei",
    "wen", "weng", "wo", "wu", "xi", "xia", "xian", "xiang", "xiao", "xie", "xin", "xing",
    "xiong", "xiu", "xu", "xuan", "xue", "xun", "ya", "yan", "yang", "yao", "ye", "yi",
    "yin", "ying", "yo", "yong", "you", "yu", "yuan", "yue", "yun", "za", "zai", "zan",
    "zang", "zao", "ze", "zei", "zen", "zeng", "zha", "zhai", "zhan", "zhang", "zhao", "zhe",
    "zhen", "zheng", "zhi", "zhong", "zhou", "zhu", "zhua", "zhuai", "zhuan", "zhuang", "zhui", "zhun",
    "zhuo", "zi", "zong", "zou", "zu", "zuan", "zui", "zun", "zuo",
};

static const char* const kEnPhones[XZ_NUM_EN_PHONES] = {
    "AA", "AE", "AH", "AO", "AW", "AY", "B", "CH", "D", "DH", "EH", "ER", "EY",
    "F", "G", "HH", "IH", "IY", "JH", "K", "L", "M", "N", "NG", "OW", "OY",
    "P", "R", "S", "SH", "T", "TH", "UH", "UW", "V", "W", "Y", "Z", "ZH",
};

static const char* const kEnPrefixedPhones[XZ_NUM_EN_PHONES] = {
    "en_AA", "en_AE", "en_AH", "en_AO", "en_AW", "en_AY", "en_B", "en_CH", "en_D", "en_DH",
    "en_EH", "en_ER", "en_EY", "en_F", "en_G", "en_HH", "en_IH", "en_IY", "en_JH", "en_K",
    "en_L", "en_M", "en_N", "en_NG", "en_OW", "en_OY", "en_P", "en_R", "en_S", "en_SH",
    "en_T", "en_TH", "en_UH", "en_UW", "en_V", "en_W", "en_Y", "en_Z", "en_ZH",
};

static size_t str_len(const char* s) {
    size_t n = 0;
    while (s[n] != '\0')
        ++n;
    return n;
}

static int str_cmp(const char* a, const char* b) {
    while (*a && (*a == *b)) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)(*a) - (int)(unsigned char)(*b);
}

static int bsearch_str(const char* const* table, int n, const char* key) {
    int lo = 0;
    int hi = n - 1;
    while (lo <= hi) {
        int mid = lo + ((hi - lo) >> 1);
        int cmp = str_cmp(table[mid], key);
        if (cmp == 0)
            return mid;
        if (cmp < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static int find_zh_id(const char* syl) {
    int idx = bsearch_str(kZhSyllables, XZ_NUM_ZH_SYLS, syl);
    return (idx >= 0) ? (idx + 1) : 0;
}

static int find_en_id(const char* phone) {
    int idx = bsearch_str(kEnPhones, XZ_NUM_EN_PHONES, phone);
    return (idx >= 0) ? ((int)XZ_WAKE_UNI448_EN_START + idx) : 0;
}

static int is_ascii_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ';';
}

int xz_wake_parse_pronunciation(const char* spec, uint16_t* out_tokens, int max_tokens) {
    if (!spec || !out_tokens || max_tokens <= 0)
        return -1;

    int count = 0;
    const char* p = spec;
    while (*p) {
        while (*p && is_ascii_space(*p))
            ++p;
        if (!*p)
            break;

        const char* start = p;
        while (*p && !is_ascii_space(*p))
            ++p;
        size_t raw_len = (size_t)(p - start);
        if (raw_len == 0)
            continue;

        char tok[24];
        size_t tlen = 0;
        int all_upper = 1;
        int has_alpha = 0;

        for (size_t i = 0; i < raw_len; ++i) {
            unsigned char c = (unsigned char)start[i];
            /* UTF-8 u-umlaut (0xC3 0xBC or 0xC3 0x9C) -> 'v' */
            if (c == 0xC3u && i + 1 < raw_len &&
                ((unsigned char)start[i + 1] == 0xBCu || (unsigned char)start[i + 1] == 0x9Cu)) {
                if (tlen + 1 < sizeof(tok)) {
                    tok[tlen++] = 'v';
                }
                all_upper = 0;
                has_alpha = 1;
                ++i;
                continue;
            }
            if (c >= '0' && c <= '9') {
                continue; /* Strip optional tone or ARPAbet stress digits */
            }
            if (c == ':') {
                /* Support "u:" -> "v" notation */
                if (tlen > 0 && (tok[tlen - 1] == 'u' || tok[tlen - 1] == 'U')) {
                    tok[tlen - 1] = 'v';
                    all_upper = 0;
                }
                continue;
            }
            if (c >= 'A' && c <= 'Z') {
                has_alpha = 1;
                if (tlen + 1 < sizeof(tok))
                    tok[tlen++] = (char)c;
            } else if (c >= 'a' && c <= 'z') {
                has_alpha = 1;
                all_upper = 0;
                if (tlen + 1 < sizeof(tok))
                    tok[tlen++] = (char)c;
            } else {
                return -1;
            }
        }
        tok[tlen] = '\0';
        if (!has_alpha || tlen == 0)
            return -1;

        int tid = 0;
        if (all_upper) {
            tid = find_en_id(tok);
        }
        if (tid == 0) {
            for (size_t i = 0; i < tlen; ++i) {
                if (tok[i] >= 'A' && tok[i] <= 'Z')
                    tok[i] = (char)(tok[i] - 'A' + 'a');
            }
            if (str_cmp(tok, "lue") == 0) {
                memcpy(tok, "lve", 4);
            } else if (str_cmp(tok, "nue") == 0) {
                memcpy(tok, "nve", 4);
            }
            tid = find_zh_id(tok);
        }
        if (tid <= 0)
            return -1;
        if (count >= max_tokens)
            return -2;
        out_tokens[count++] = (uint16_t)tid;
    }
    return count;
}

static void add_unique_alt(uint16_t* dst, int* cnt, int max_alts, uint16_t primary, uint16_t cand) {
    if (cand == 0 || cand == primary || *cnt >= max_alts)
        return;
    for (int i = 0; i < *cnt; ++i) {
        if (dst[i] == cand)
            return;
    }
    dst[(*cnt)++] = cand;
}

static void try_prefix_swap(const char* syl, const char* a, const char* b, uint16_t primary,
                            uint16_t* dst, int* cnt, int max_alts) {
    size_t la = str_len(a);
    size_t lb = str_len(b);
    size_t ls = str_len(syl);
    char buf[16];

    if (ls >= la && strncmp(syl, a, la) == 0 && !(la == 1 && a[0] == 'n' && ls == 1)) {
        if (lb + (ls - la) < sizeof(buf)) {
            memcpy(buf, b, lb);
            memcpy(buf + lb, syl + la, ls - la + 1);
            add_unique_alt(dst, cnt, max_alts, primary, (uint16_t)find_zh_id(buf));
        }
    } else if (ls >= lb && strncmp(syl, b, lb) == 0) {
        if (la + (ls - lb) < sizeof(buf)) {
            memcpy(buf, a, la);
            memcpy(buf + la, syl + lb, ls - lb + 1);
            add_unique_alt(dst, cnt, max_alts, primary, (uint16_t)find_zh_id(buf));
        }
    }
}

static void try_suffix_swap(const char* syl, const char* a, const char* b, uint16_t primary,
                            uint16_t* dst, int* cnt, int max_alts) {
    size_t la = str_len(a);
    size_t lb = str_len(b);
    size_t ls = str_len(syl);
    char buf[16];

    if (ls >= la && str_cmp(syl + ls - la, a) == 0) {
        size_t stem = ls - la;
        if (stem + lb < sizeof(buf)) {
            memcpy(buf, syl, stem);
            memcpy(buf + stem, b, lb + 1);
            add_unique_alt(dst, cnt, max_alts, primary, (uint16_t)find_zh_id(buf));
        }
    } else if (ls >= lb && str_cmp(syl + ls - lb, b) == 0) {
        size_t stem = ls - lb;
        if (stem + la < sizeof(buf)) {
            memcpy(buf, syl, stem);
            memcpy(buf + stem, a, la + 1);
            add_unique_alt(dst, cnt, max_alts, primary, (uint16_t)find_zh_id(buf));
        }
    }
}

int xz_wake_expand_fuzzy_alts(const uint16_t* tokens, int n_tokens, uint16_t* out_alt_toks,
                              uint8_t* out_alt_cnts, int max_alts) {
    if (!tokens || n_tokens <= 0 || !out_alt_toks || !out_alt_cnts || max_alts <= 0)
        return -1;

    int total = 0;
    for (int i = 0; i < n_tokens; ++i) {
        uint16_t tid = tokens[i];
        uint16_t* row = out_alt_toks + i * max_alts;
        for (int a = 0; a < max_alts; ++a)
            row[a] = 0;
        int cnt = 0;

        if (tid >= 1 && tid <= XZ_NUM_ZH_SYLS) {
            const char* syl = kZhSyllables[tid - 1];
            try_prefix_swap(syl, "zh", "z", tid, row, &cnt, max_alts);
            try_prefix_swap(syl, "ch", "c", tid, row, &cnt, max_alts);
            try_prefix_swap(syl, "sh", "s", tid, row, &cnt, max_alts);
            try_prefix_swap(syl, "n", "l", tid, row, &cnt, max_alts);
            try_prefix_swap(syl, "f", "h", tid, row, &cnt, max_alts);
            try_suffix_swap(syl, "ing", "in", tid, row, &cnt, max_alts);
            try_suffix_swap(syl, "eng", "en", tid, row, &cnt, max_alts);
            try_suffix_swap(syl, "ang", "an", tid, row, &cnt, max_alts);

            /* Insertion-sort alternates by ascending token ID for deterministic parity */
            for (int a = 1; a < cnt; ++a) {
                uint16_t v = row[a];
                int j = a - 1;
                while (j >= 0 && row[j] > v) {
                    row[j + 1] = row[j];
                    --j;
                }
                row[j + 1] = v;
            }
        }
        out_alt_cnts[i] = (uint8_t)cnt;
        total += cnt;
    }
    return total;
}

float xz_wake_recommend_threshold(const uint16_t* tokens, int n_tokens, int is_tiny) {
    if (!tokens || n_tokens <= 0)
        return -2.80f;
    int has_zh = 0;
    int has_en = 0;
    for (int i = 0; i < n_tokens; ++i) {
        if (tokens[i] >= XZ_WAKE_UNI448_EN_START)
            has_en = 1;
        else if (tokens[i] >= XZ_WAKE_UNI448_ZH_START)
            has_zh = 1;
    }
    if (has_zh && has_en) {
        if (n_tokens <= 3)
            return -2.05f;
        if (n_tokens == 4)
            return is_tiny ? -2.15f : -2.25f;
        return is_tiny ? -2.55f : -2.65f;
    }
    if (has_zh) {
        if (n_tokens <= 2)
            return is_tiny ? -2.35f : -2.05f;
        if (n_tokens == 3)
            return is_tiny ? -2.65f : -2.45f;
        if (n_tokens == 4)
            return is_tiny ? -2.85f : -2.80f;
        return -3.15f;
    }
    if (n_tokens <= 5)
        return is_tiny ? -1.95f : -1.90f;
    if (n_tokens <= 7)
        return is_tiny ? -2.60f : -2.55f;
    return is_tiny ? -2.75f : -2.65f;
}

const char* xz_wake_token_name(uint16_t token_id) {
    if (token_id == XZ_WAKE_UNI448_ZH_BLANK)
        return "<zh_blk>";
    if (token_id >= 1 && token_id <= XZ_NUM_ZH_SYLS)
        return kZhSyllables[token_id - 1];
    if (token_id >= XZ_WAKE_UNI448_EN_START &&
        token_id < XZ_WAKE_UNI448_EN_START + XZ_NUM_EN_PHONES)
        return kEnPrefixedPhones[token_id - XZ_WAKE_UNI448_EN_START];
    if (token_id == XZ_WAKE_UNI448_EN_BLANK)
        return "<en_blk>";
    return "";
}
