// SPDX-License-Identifier: MIT
#pragma once

#include "cloud_internal.h"
#include "cloud_ota_offer.h"
#include "xiaotai/port/http.h"

typedef xiaotai_cloud_ota_result OtaResult;
typedef xiaotai_cloud_ota_candidate OtaCandidate;
typedef xiaotai_cloud_ota_query_fields OtaQuery;

typedef struct {
    OtaQuery input;
    OtaCandidate snapshot;
    OtaExpiry expiry;
    int64_t issued_us;
    char url[1024];
} OtaOffer;

typedef struct {
    Session *session;
    OtaOffer *offer;
    int64_t deadline;
    xiaotai_cloud_ota_chunk_fn chunk;
    void *ctx;
} OtaTransfer;

bool cloud_ota_trusted_device(const char *body, size_t bytes);
void cloud_ota_reset(Session *s, bool destroying);
void cloud_ota_drain(Session *s);
OtaResult cloud_ota_request(OtaTransfer *transfer);
bool cloud_ota_cancelled(void *session);
bool cloud_ota_attach(Session *s, xiaotai_http_t *http);
void cloud_ota_detach(Session *s);
OtaResult cloud_ota_deliver(OtaTransfer *transfer, uint32_t offset, const uint8_t *data, uint32_t bytes);
