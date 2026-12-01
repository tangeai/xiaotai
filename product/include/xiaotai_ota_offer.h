#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char version[32];
    char url[512];
    uint8_t digest[32];
    uint32_t build;
    uint32_t size;
} xiaotai_ota_offer_t;

/* 1: accepted, 0: no update, negative: invalid or inapplicable offer. */
int xiaotai_ota_parse_offer(const char *json, const char *running_version,
                           uint32_t running_build, size_t capacity,
                           xiaotai_ota_offer_t *out);
