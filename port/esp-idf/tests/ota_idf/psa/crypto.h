// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef int32_t psa_status_t;
typedef uint32_t psa_algorithm_t;
typedef struct {
    size_t bytes;
    int mismatch;
} psa_hash_operation_t;

#define PSA_SUCCESS 0
#define PSA_ALG_SHA_256 0x02000009U
#define PSA_HASH_OPERATION_INIT {0}

psa_status_t psa_crypto_init(void);
psa_status_t psa_hash_setup(psa_hash_operation_t *, psa_algorithm_t);
psa_status_t psa_hash_update(psa_hash_operation_t *, const uint8_t *, size_t);
psa_status_t psa_hash_finish(psa_hash_operation_t *, uint8_t *, size_t, size_t *);
psa_status_t psa_hash_abort(psa_hash_operation_t *);
