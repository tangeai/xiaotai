// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

enum {
    XT_CONTACT_ANY, XT_CONTACT_WECHAT, XT_CONTACT_DEVICE
};

typedef struct {
    char rpc_id[97], target[257], expected_id[129];
    uint8_t scope;
    bool video, rpc_id_numeric;
} ai_call_request_t;

/* Input is already size/depth checked by the transport. A missing request
 * ID means that no command and no reply may be dispatched. */
bool ai_call_json_complete(const char *data, size_t length);
const char *xt_call_parse(const cJSON *root, bool video_capable, ai_call_request_t *out);
char *xt_call_reply(const char *id, bool ok, const char *status, const char *message,
                    bool wechat, bool video, bool numeric_id);
