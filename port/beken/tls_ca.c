// SPDX-License-Identifier: MIT
/* Platform PEM root CA store shared by port/beken/http.c and port/beken/mqtt.c.
 *
 * Firmware may embed a default PEM bundle via XIAOTAI_BK_DEFAULT_CA_PEM or
 * install one at startup via xiaotai_bk_tls_set_ca_pem(). Without a CA bundle,
 * https:// and mqtts:// refuse to connect with XIAOTAI_ERR_NOT_SUPPORTED
 * rather than silently disabling peer certificate verification. */
#include "bk_internal.h"
#include "wifi_bk.h"
#include "xiaotai/port/mem.h"

#include <string.h>

static char *s_runtime_ca_pem;
static size_t s_runtime_ca_len;

#ifdef XIAOTAI_BK_DEFAULT_CA_PEM
static const char s_default_ca_pem[] = XIAOTAI_BK_DEFAULT_CA_PEM;
#endif

xiaotai_err_t xiaotai_bk_tls_set_ca_pem(const char *pem, size_t pem_len)
{
    if (!pem && pem_len == 0U) {
        xiaotai_mem_free(s_runtime_ca_pem);
        s_runtime_ca_pem = NULL;
        s_runtime_ca_len = 0U;
        return XIAOTAI_OK;
    }
    if (!pem || pem_len == 0U) return XIAOTAI_ERR_INVALID_ARG;

    /* mbedtls_x509_crt_parse() requires PEM input length to include trailing NUL. */
    const bool has_nul = pem[pem_len - 1U] == '\0';
    const size_t total = has_nul ? pem_len : (pem_len + 1U);
    char *copy = (char *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, total);
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    memcpy(copy, pem, pem_len);
    if (!has_nul) copy[pem_len] = '\0';

    xiaotai_mem_free(s_runtime_ca_pem);
    s_runtime_ca_pem = copy;
    s_runtime_ca_len = total;
    return XIAOTAI_OK;
}

const char *bk_tls_ca_pem(size_t *out_len)
{
    if (s_runtime_ca_pem && s_runtime_ca_len > 1U) {
        if (out_len) *out_len = s_runtime_ca_len;
        return s_runtime_ca_pem;
    }
#ifdef XIAOTAI_BK_DEFAULT_CA_PEM
    if (sizeof(s_default_ca_pem) > 1U) {
        if (out_len) *out_len = sizeof(s_default_ca_pem);
        return s_default_ca_pem;
    }
#endif
    if (out_len) *out_len = 0U;
    return NULL;
}

bool xiaotai_bk_tls_has_ca(void)
{
    return bk_tls_ca_pem(NULL) != NULL;
}
