// SPDX-License-Identifier: MIT
/* End-to-end host test (ASan+UBSan+LSan) for the full Beken AEC chain:
 *   hal/src/audio_aec.c (XIAOTAI_AUDIO_AEC=1)
 *     -> hal/beken/audio_aec_bk.c (xt_aec_*)
 *     -> port/beken/codec.c (XIAOTAI_CHIP_CODEC / XIAOTAI_CODEC_AEC)
 *     -> Armino aec_size / aec_init / aec_ctrl (10 params) / aec_proc. */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "beken_hooks.h"
#include "bk_internal.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_audio_aec.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/err.h"

#include <modules/aec.h>

static const xiaotai_board_ops_t s_stub_board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_stub_board; }

static bool s_codec_cap_enabled = true;

const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id)
{
    static const xiaotai_chip_cap_t k_codec_cap = {
        .struct_size = sizeof(xiaotai_chip_cap_t),
        .id = XIAOTAI_CHIP_CODEC,
        .major = XIAOTAI_CODEC_API_VERSION_MAJOR,
        .minor = XIAOTAI_CODEC_API_VERSION_MINOR,
        .patch = XIAOTAI_CODEC_API_VERSION_PATCH,
        .features = XIAOTAI_CODEC_AEC,
        .limit = BK_CODEC_LIMIT_BYTES,
        .ops_size = sizeof(bk_codec_ops),
        .ops = &bk_codec_ops,
    };
    if (id == XIAOTAI_CHIP_CODEC && s_codec_cap_enabled) return &k_codec_cap;
    return NULL;
}

static struct {
    int inits;
    int16_t last_rate;
    int procs;
    bool ctrl_seen[32];
    uint32_t ctrl_val[32];
    uint32_t next_size;
} s_mock = {.next_size = 512U};

uint32_t aec_size(uint32_t delay_max)
{
    (void)delay_max;
    return s_mock.next_size;
}

void aec_init(AECContext *aec, int16_t sample_rate)
{
    (void)aec;
    ++s_mock.inits;
    s_mock.last_rate = sample_rate;
    memset(s_mock.ctrl_seen, 0, sizeof(s_mock.ctrl_seen));
    memset(s_mock.ctrl_val, 0, sizeof(s_mock.ctrl_val));
}

void aec_ctrl(AECContext *aec, uint32_t cmd, uint32_t arg)
{
    (void)aec;
    if (cmd < 32U) {
        s_mock.ctrl_seen[cmd] = true;
        s_mock.ctrl_val[cmd] = arg;
    }
}

void aec_proc(AECContext *aec, int16_t *ref, int16_t *mic, int16_t *out)
{
    (void)aec;
    ++s_mock.procs;
    for (size_t i = 0U; i < 320U; ++i) {
        const int32_t diff = (int32_t)mic[i] - (int32_t)ref[i];
        out[i] = diff > INT16_MAX ? INT16_MAX : (diff < INT16_MIN ? INT16_MIN : (int16_t)diff);
    }
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);

    const xiaotai_hal_audio_aec_config_t cfg = {.rate_hz = 16000U, .sample_bits = 16U};
    xiaotai_hal_audio_aec_caps_t caps = {0};
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_OK);
    assert(caps.rate_hz == 16000U);
    assert(caps.frame_samples == 320U);
    assert(caps.reference_channels == 1U);
    assert(caps.supports_bypass);

    /* Unsupported rate or missing codec capability fails cleanly without leaks. */
    const xiaotai_hal_audio_aec_config_t bad_rate = {.rate_hz = 8000U, .sample_bits = 16U};
    xiaotai_hal_audio_aec_t *aec = NULL;
    assert(xiaotai_hal_audio_aec_open(&bad_rate, &aec) == XIAOTAI_ERR_NOT_SUPPORTED && !aec);

    s_codec_cap_enabled = false;
    assert(xiaotai_hal_audio_aec_open(&cfg, &aec) == XIAOTAI_ERR_NOT_SUPPORTED && !aec);
    s_codec_cap_enabled = true;

    /* Open real Beken AEC chain and verify all 10 Armino aec_ctrl() parameters. */
    assert(xiaotai_hal_audio_aec_open(&cfg, &aec) == XIAOTAI_OK && aec != NULL);
    assert(s_mock.inits == 1 && s_mock.last_rate == 16000);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_FLAGS] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_FLAGS] == 0x1fU);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_MIC_DELAY] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_MIC_DELAY] == 211U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_EC_DEPTH] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_EC_DEPTH] == 50U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_TxRxThr] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_TxRxThr] == 30U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_TxRxFlr] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_TxRxFlr] == 6U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_REF_SCALE] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_REF_SCALE] == 0U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_VOL] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_VOL] == 14U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_NS_LEVEL] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_NS_LEVEL] == 2U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_NS_PARA] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_NS_PARA] == 1U);
    assert(s_mock.ctrl_seen[AEC_CTRL_CMD_SET_DRC] && s_mock.ctrl_val[AEC_CTRL_CMD_SET_DRC] == 0x15U);

    int16_t mic[320], ref[320], clean[320];
    /* 1. Silent reference (< 16) bypasses aec_proc. */
    for (size_t i = 0U; i < 320U; ++i) { mic[i] = 500; ref[i] = 15; }
    assert(xiaotai_hal_audio_aec_process(aec, mic, ref, clean, 320U) == XIAOTAI_OK);
    assert(s_mock.procs == 0 && clean[0] == 500 && clean[319] == 500);

    /* 2. Active reference (>= 16) runs through port/beken/codec.c -> aec_proc. */
    for (size_t i = 0U; i < 320U; ++i) { mic[i] = 200; ref[i] = 50; }
    assert(xiaotai_hal_audio_aec_process(aec, mic, ref, clean, 320U) == XIAOTAI_OK);
    assert(s_mock.procs == 1 && clean[0] == 150 && clean[319] == 150);

    /* 3. INT16_MIN reference sample triggers aec_proc without UB. */
    memset(ref, 0, sizeof(ref));
    ref[7] = INT16_MIN;
    mic[7] = 100;
    assert(xiaotai_hal_audio_aec_process(aec, mic, ref, clean, 320U) == XIAOTAI_OK);
    assert(s_mock.procs == 2 && clean[7] == INT16_MAX);

    /* 4. NULL reference uses hal/src/audio_aec.c bypass directly. */
    assert(xiaotai_hal_audio_aec_process(aec, mic, NULL, clean, 320U) == XIAOTAI_OK);
    assert(s_mock.procs == 2 && memcmp(clean, mic, sizeof(mic)) == 0);

    /* 5. Wrong sample count (e.g. ESP-SR 512) rejected cleanly. */
    assert(xiaotai_hal_audio_aec_process(aec, mic, ref, clean, 512U) == XIAOTAI_ERR_INVALID_ARG);

    assert(xiaotai_hal_audio_aec_close(aec) == XIAOTAI_OK);
    puts("PASS hal_beken_aec");
    return 0;
}
