// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/presence.h"

/* Per-client receiver on the MQTT task. Borrow the bytes until return.
 * NOT_FOUND passes an ordinary protocol frame on unchanged. Other errors
 * count as dropped events. The caller keeps ctx alive through destroy. */
typedef xiaotai_err_t (*presence_receiver_t)(void *ctx, const char *data, size_t size);
xiaotai_err_t presence_create_receiver(const xiaotai_presence_config_t *config, xiaotai_presence_t **out,
                                       presence_receiver_t receiver, void *ctx);
