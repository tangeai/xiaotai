// SPDX-License-Identifier: MIT
/* Refcounted platform PEM root CA store shared by port/beken/http.c and
 * port/beken/mqtt.c.
 *
 * Firmware may embed a default PEM bundle via XIAOTAI_BK_DEFAULT_CA_PEM or
 * install/swap one at runtime via xiaotai_bk_tls_set_ca_pem(). Readers call
 * bk_tls_ca_acquire() / bk_tls_ca_release() so concurrent replacement never
 * frees a PEM buffer while mbedtls_x509_crt_parse() is still borrowing it. */
#include "bk_internal.h"
#include "wifi_bk.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#if !defined(XIAOTAI_BK_DEFAULT_CA_PEM) && !defined(XIAOTAI_BK_DISABLE_DEFAULT_CA)
#include "bk_default_ca_pem.h"
#endif

#include <stdatomic.h>
#include <string.h>

enum {
    CA_LOCK_EMPTY = 0U,
    CA_LOCK_INIT = 1U,
    CA_LOCK_READY = 2U,
};

struct bk_tls_ca {
    /* Protected by s_ca_lock (no exclusive atomics inside XIAOTAI_MEM_BULK). */
    unsigned refs;
    size_t len;
    char pem[];
};

static atomic_uint s_ca_lock_state XIAOTAI_BK_SPINLOCK_ATTR;
static xiaotai_mutex_t s_ca_lock;
static bk_tls_ca_t *s_runtime_ca;

#ifdef XIAOTAI_BK_DEFAULT_CA_PEM
static const char s_default_ca_pem[] = XIAOTAI_BK_DEFAULT_CA_PEM;
#endif

static bool ensure_ca_lock(void)
{
    unsigned state = atomic_load_explicit(&s_ca_lock_state, memory_order_acquire);
    if (state == CA_LOCK_READY) return true;

    unsigned expected = CA_LOCK_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_ca_lock_state, &expected, CA_LOCK_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        if (xiaotai_mutex_init(&s_ca_lock) != XIAOTAI_OK) {
            atomic_store_explicit(&s_ca_lock_state, CA_LOCK_EMPTY, memory_order_release);
            return false;
        }
        atomic_store_explicit(&s_ca_lock_state, CA_LOCK_READY, memory_order_release);
        return true;
    }

    for (unsigned spin = 0U; spin < 100U; ++spin) {
        state = atomic_load_explicit(&s_ca_lock_state, memory_order_acquire);
        if (state == CA_LOCK_READY) return true;
        if (state == CA_LOCK_EMPTY) return false;
        xiaotai_delay_ms(1U);
    }
    return false;
}

void bk_tls_ca_release(bk_tls_ca_t *ref)
{
    if (!ref) return;
    bool should_free = false;
    if (ensure_ca_lock()) {
        (void)xiaotai_mutex_lock(&s_ca_lock, XIAOTAI_WAIT_FOREVER);
        if (ref->refs > 0U && --ref->refs == 0U) {
            should_free = true;
        }
        xiaotai_mutex_unlock(&s_ca_lock);
    }
    if (should_free) {
        xiaotai_mem_free(ref);
    }
}

xiaotai_err_t xiaotai_bk_tls_set_ca_pem(const char *pem, size_t pem_len)
{
    if (!pem && pem_len != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (pem && pem_len == 0U) return XIAOTAI_ERR_INVALID_ARG;

    bk_tls_ca_t *next = NULL;
    if (pem) {
        /* mbedtls_x509_crt_parse() requires PEM input length to include trailing NUL. */
        const bool has_nul = pem[pem_len - 1U] == '\0';
        const size_t total = has_nul ? pem_len : (pem_len + 1U);
        if (total <= 1U) return XIAOTAI_ERR_INVALID_ARG;
        next = (bk_tls_ca_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*next) + total);
        if (!next) return XIAOTAI_ERR_NO_MEM;
        next->refs = 1U;
        next->len = total;
        memcpy(next->pem, pem, pem_len);
        if (!has_nul) next->pem[pem_len] = '\0';
    }

    if (!ensure_ca_lock()) {
        xiaotai_mem_free(next);
        return XIAOTAI_ERR_BUSY;
    }
    (void)xiaotai_mutex_lock(&s_ca_lock, XIAOTAI_WAIT_FOREVER);
    bk_tls_ca_t *old = s_runtime_ca;
    s_runtime_ca = next;
    xiaotai_mutex_unlock(&s_ca_lock);

    bk_tls_ca_release(old);
    return XIAOTAI_OK;
}

bk_tls_ca_t *bk_tls_ca_acquire(const char **out_pem, size_t *out_len)
{
    if (out_pem) *out_pem = NULL;
    if (out_len) *out_len = 0U;

    if (ensure_ca_lock()) {
        (void)xiaotai_mutex_lock(&s_ca_lock, XIAOTAI_WAIT_FOREVER);
        bk_tls_ca_t *ref = s_runtime_ca;
        if (ref) {
            ++ref->refs;
            if (out_pem) *out_pem = ref->pem;
            if (out_len) *out_len = ref->len;
            xiaotai_mutex_unlock(&s_ca_lock);
            return ref;
        }
        xiaotai_mutex_unlock(&s_ca_lock);
    }

#ifdef XIAOTAI_BK_DEFAULT_CA_PEM
    if (sizeof(s_default_ca_pem) > 1U) {
        if (out_pem) *out_pem = s_default_ca_pem;
        if (out_len) *out_len = sizeof(s_default_ca_pem);
    }
#endif
    return NULL;
}

bool xiaotai_bk_tls_has_ca(void)
{
    const char *pem = NULL;
    size_t len = 0U;
    bk_tls_ca_t *ref = bk_tls_ca_acquire(&pem, &len);
    const bool present = (pem != NULL && len > 1U);
    bk_tls_ca_release(ref);
    return present;
}
