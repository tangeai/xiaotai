// SPDX-License-Identifier: MIT
#pragma once
#include "../include/xiaotai/presence.h"
#include "../include/xiaotai/signal_scan.h"

/* Stricter routing rules than the legacy first-member classifier. */
void presence_scan_begin(xiaotai_signal_scan_t *scan);

#define PRESENCE_SIGNAL_MAX 4095U
typedef enum {
    PRESENCE_CMD, PRESENCE_RETAINED_CMD, PRESENCE_NOTIFY, PRESENCE_UNBIND, PRESENCE_CONTACTS_RETRY
} presence_source_t;

/* MQTT owner publishes a non-reusable connection generation. Snapshot is
 * non-blocking. Retry only wakes the owner for a pending notification. */
xiaotai_err_t presence_connection(xiaotai_presence_t *p, uint64_t *out);
void presence_retry(xiaotai_presence_t *p);

/* MQTT receiver only. Coalesce hints until the full refresh hint is queued.
 * A pending unbind always gets the first chance at a free queue slot. */
bool presence_coalesce_contacts(xiaotai_presence_t *p);
void presence_defer_contacts(xiaotai_presence_t *p);

typedef struct {
    uint64_t online, connection;
} presence_origin_t;

/* Per-client receiver on the MQTT task. Borrow the bytes until return.
 * UNBIND and CONTACTS_RETRY carry only the generation and no raw bytes.
 * NOT_FOUND passes an ordinary protocol frame on unchanged. Other errors
 * count as dropped events. The caller keeps ctx alive through destroy. */
typedef xiaotai_err_t (*presence_receiver_t)(void *ctx, presence_source_t source, presence_origin_t origin,
                                              const char *data, size_t size);
xiaotai_err_t presence_create_receiver(const xiaotai_presence_config_t *config, xiaotai_presence_t **out,
                                       presence_receiver_t receiver, void *ctx, uint64_t online);

/* Outgoing capability reports may exceed the bidirectional protocol frame. */
#define PRESENCE_PROFILE_MAX 2560U
xiaotai_err_t presence_publish_profile(xiaotai_presence_t *p, const void *data, size_t size);
