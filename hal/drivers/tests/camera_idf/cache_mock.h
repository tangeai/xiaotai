// SPDX-License-Identifier: MIT
#pragma once
#include "camera_query.h"
#include "xiaotai/port/mem.h"

static xiaotai_err_t clean_result, invalidate_result;
static const void *cleaned;
static void *invalidated;
static uint32_t cleaned_bytes, invalidated_bytes;

static xiaotai_err_t mock_clean(const void *ptr, uint32_t bytes)
{
    cleaned = ptr;
    cleaned_bytes = bytes;
    return clean_result;
}

static xiaotai_err_t mock_invalidate(void *ptr, uint32_t bytes)
{
    invalidated = ptr;
    invalidated_bytes = bytes;
    return invalidate_result;
}

static const xiaotai_cache_ops_t cache_ops = {mock_clean, mock_invalidate};
static xiaotai_chip_cap_t discovery = {
    .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY, .major = 1, .minor = 7};
static xiaotai_chip_cap_t cache = {
    .struct_size = sizeof(cache), .id = XIAOTAI_CHIP_CACHE, .major = 1,
    .features = XIAOTAI_CACHE_BULK | XIAOTAI_CACHE_PARTIAL_CLEAN,
    .limit = 64, .ops_size = sizeof(cache_ops), .ops = &cache_ops};

static const xiaotai_chip_cap_t *camera_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
    return id == XIAOTAI_CHIP_CACHE ? &cache : NULL;
}

const xiaotai_chip_query_t xiaotai_camera_query = camera_query;
