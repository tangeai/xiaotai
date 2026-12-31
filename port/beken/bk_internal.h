// SPDX-License-Identifier: MIT
#pragma once
/* Internal helpers shared across port/beken/ translation units only.
 * In Armino SMP, <os/os.h> transitively provides bk_err_t and BK_* codes. */
#include <stdbool.h>
#include <stddef.h>
#include <os/os.h>
#include "xiaotai/port/err.h"
#include "xiaotai/port/stream.h"

/* On BK7258 SMP, exclusive atomics must reside in the SDK spinlock SRAM region.
 * Host unit tests compile without custom linker sections. */
#if defined(XIAOTAI_BEKEN_HOST_TEST)
#define XIAOTAI_BK_SPINLOCK_ATTR
#else
#define XIAOTAI_BK_SPINLOCK_ATTR __attribute__((section(".sram_spinlock_section"), aligned(4)))
#endif

/* Terminal, called only before reboot. Reject new KV writes and give the
 * worker at most timeout_ms to close an already admitted transaction. */
void xiaotai_bk_kv_quiesce(uint32_t timeout_ms);

static inline xiaotai_err_t bk_err_to_xiaotai(bk_err_t err)
{
    switch (err) {
    case BK_OK: return XIAOTAI_OK;
    case BK_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case BK_ERR_PARAM: return XIAOTAI_ERR_INVALID_ARG;
    case BK_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case BK_ERR_BUSY: return XIAOTAI_ERR_BUSY;
    case BK_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case BK_ERR_NOT_INIT:
    case BK_ERR_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case BK_ERR_NOT_SUPPORT: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

/* Stream channel op tables published by chip_bk.c. */
extern const xiaotai_stream_ops_t bk_pcm_ops;
extern const xiaotai_stream_ops_t bk_display_ops;
extern const xiaotai_stream_ops_t bk_camera_ops;
extern const xiaotai_stream_ops_t bk_codec_ops;

/* Refcounted platform PEM root CA store shared by http.c and mqtt.c.
 * Acquire before mbedtls_x509_crt_parse() and release immediately afterwards
 * so concurrent xiaotai_bk_tls_set_ca_pem() swaps can never UAF active readers. */
typedef struct bk_tls_ca bk_tls_ca_t;
bk_tls_ca_t *bk_tls_ca_acquire(const char **out_pem, size_t *out_len);
void bk_tls_ca_release(bk_tls_ca_t *ref);
bool xiaotai_bk_tls_has_ca(void);

enum {
    BK_PCM_LIMIT_BYTES = 16384U,
    BK_DISPLAY_LIMIT_BYTES = 320U * 240U * 2U,
    BK_CAMERA_LIMIT_BYTES = 256U * 1024U,
    BK_CODEC_LIMIT_BYTES = 4096U,
};
