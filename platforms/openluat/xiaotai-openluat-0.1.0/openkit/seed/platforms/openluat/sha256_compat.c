/* The pinned EC71x library uses Mbed TLS 2.x's legacy (void) entry points.
 * This BSP defines MBEDTLS_DEPRECATED_REMOVED but provides all *_ret versions.
 * Retain the original 2.x calling convention without enabling other deprecated APIs. */
#include "mbedtls/sha256.h"
#if defined(MBEDTLS_DEPRECATED_REMOVED)
__attribute__((noinline,externally_visible))
void mbedtls_sha256(const unsigned char *input, size_t len, unsigned char out[32], int is224) {
    (void)mbedtls_sha256_ret(input,len,out,is224);
}
void mbedtls_sha256_starts(mbedtls_sha256_context *ctx,int is224) {
    (void)mbedtls_sha256_starts_ret(ctx,is224);
}
void mbedtls_sha256_update(mbedtls_sha256_context *ctx,const unsigned char *input,size_t len) {
    (void)mbedtls_sha256_update_ret(ctx,input,len);
}
void mbedtls_sha256_finish(mbedtls_sha256_context *ctx,unsigned char out[32]) {
    (void)mbedtls_sha256_finish_ret(ctx,out);
}
#endif
