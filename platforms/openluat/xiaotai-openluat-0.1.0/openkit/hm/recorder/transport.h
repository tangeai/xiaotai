/* SPDX-License-Identifier: MIT */
#ifndef HM_REC_TRANSPORT_H
#define HM_REC_TRANSPORT_H
#include "device_binding.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define REC_HOST "srv-open.tangeopen.com"
#define REC_NEGOTIATE_PATH "/v1/recognition/device/negotiate"
#define REC_HTTP_MAX (32U * 1024U)
/* No large multipart allocation, even with a full rolling journal. */
#define REC_POST_MAX (8U * 1024U * 1024U)
#define REC_FORM_MAX 1536U
#define REC_BOUNDARY "hmP_4f9512c8740b4e11a9de7753"
typedef struct {
    const uint8_t *head, *tail;
    size_t head_size, file_size, tail_size, size;
    void *source;
    bool (*next)(void *source, const uint8_t **bytes, size_t *size);
    void (*progress)(uint32_t sent, uint32_t total);
} rec_body_t;

/* Fingerprint the binding locally, without exporting the device key. */
bool rec_binding_hash(uint8_t digest[16]);
/* Both calls are synchronous. The caller owns the buffers throughout. */
int rec_exchange(const demo_binding_service_context_t *identity, const char *path,
                 const char *token, uint8_t cid, const rec_body_t *body,
                 char *response, int *status);
int rec_http(const demo_binding_service_context_t *expected, const char *path,
             rec_body_t *body, char *response, int *status);
#endif
