// SPDX-License-Identifier: MIT
#pragma once
#include "cloud_internal.h"
#include "xiaotai/json.h"

/* Profile, outgoing request and late-ring guard share one interval. */
#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
#define CLOUD_RING_TIMEOUT_S XIAOTAI_PRODUCT_RING_TIMEOUT_S
#else
#define CLOUD_RING_TIMEOUT_S 30
#endif

typedef struct {
    xiaotai_api_result_t result;
    const char *failed_field;
    char json[2304], body[8192];
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
} Request;

xiaotai_err_t cloud_request_business_result(xiaotai_err_t err, const xiaotai_api_result_t *r);

/* Never echo server text, even truncated. Emit only recognized constant phrases. */
static inline const char *safe_message(Request *r)
{
    size_t count;
    if (!r || !r->result.body_bytes ||
        xiaotai_json_parse(r->body, r->result.body_bytes, r->tokens, 128, &count, &r->doc))
        return "unavailable";
    int msg = xiaotai_json_get(&r->doc, 0, "message");
    if (msg < 0) msg = xiaotai_json_get(&r->doc, 0, "msg");
    static const char *const allowed[] = {"invalid parameter", "bad request", "invalid params", "forbidden",
                                           "参数错误", "请求参数错误", "参数校验失败"};
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; ++i)
        if (msg >= 0 && xiaotai_json_equals(&r->doc, msg, allowed[i])) return allowed[i];
    return "redacted";
}
