/* TiRTC EC71x 2.6.3 mini (pinned SHA-256). GCC LTO inlines sha256_hmac
 * in _svcReq_s_: wrapping only sha256_hmac is insufficient. Resolve the
 * SDK import here. All native callers use air_md_from_base directly.
 * We never remap base, HM or TLS digest IDs. Never fall back to a different
 * algorithm if the pinned SDK starts requesting an unknown digest. */
#include "mbedtls/md.h"
#undef mbedtls_md_info_from_type
__attribute__((noinline,used))
const mbedtls_md_info_t *mbedtls_md_info_from_type(int sdk_type){
    if(sdk_type!=9)return NULL;
    return air_md_from_base(MBEDTLS_MD_SHA256);
}
