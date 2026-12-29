#pragma once
#include <stddef.h>
typedef struct mbedtls_md_info_t mbedtls_md_info_t;
#define MBEDTLS_MD_SHA256 6
#define MBEDTLS_ERR_MD_BAD_INPUT_DATA -0x5100
/* BSP and HM callers use the base ABI. Only the pinned archive imports
 * the mbedtls_md_info_from_type symbol with its own enum numbering. */
const mbedtls_md_info_t *air_md_from_base(int);
#define mbedtls_md_info_from_type air_md_from_base
int mbedtls_md_hmac(const mbedtls_md_info_t *,const unsigned char *,size_t,const unsigned char *,size_t,unsigned char *);
