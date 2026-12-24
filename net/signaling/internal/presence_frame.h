// SPDX-License-Identifier: MIT
#pragma once
#include "../include/xiaotai/presence.h"

#define PRESENCE_SIGNAL_MAX 4095U
typedef enum { PRESENCE_CMD, PRESENCE_RETAINED_CMD, PRESENCE_NOTIFY } presence_source_t;

/* Per-client receiver on the MQTT task. Borrow the bytes until return.
 * NOT_FOUND passes an ordinary protocol frame on unchanged. Other errors
 * count as dropped events. The caller keeps ctx alive through destroy. */
typedef xiaotai_err_t (*presence_receiver_t)(void *ctx, presence_source_t source, const char *data, size_t size);
xiaotai_err_t presence_create_receiver(const xiaotai_presence_config_t *config, xiaotai_presence_t **out,
                                       presence_receiver_t receiver, void *ctx);

/* Outgoing capability reports may exceed the bidirectional protocol frame. */
#define PRESENCE_PROFILE_MAX 2560U
xiaotai_err_t presence_publish_profile(xiaotai_presence_t *p, const void *data, size_t size);
