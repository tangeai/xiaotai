// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct {
    uint8_t *begin, *end, *read_ptr;
    uint32_t total_len, data_len;
} cbuffer_t;

void cbuf_init(cbuffer_t *cb, void *data, uint32_t size);
uint32_t cbuf_get_data_len(cbuffer_t *cb);
uint32_t cbuf_read(cbuffer_t *cb, void *dst, uint32_t n);
uint32_t cbuf_write(cbuffer_t *cb, void *src, uint32_t n);
