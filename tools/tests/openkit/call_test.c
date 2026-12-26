// SPDX-License-Identifier: MIT
#include "call_compat.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define REQUEST(params) "{\"jsonrpc\":\"2.0\",\"id\":31,\"method\":\"device_action\",\"params\":{" params "}}"
#define DIAL "\"action\":\"call_contact\",\"target\":\"  Desk  \""

static ai_call_request_t parse(const char *text, bool video, const char *error)
{
    ai_call_request_t request;
    cJSON *doc = cJSON_ParseWithOpts(text, NULL, true);
    assert(doc);
    const char *status = xt_call_parse(doc, video, &request);
    assert(error ? status && !strcmp(status, error) : !status);
    cJSON_Delete(doc);
    return request;
}

int main(void)
{
    const char *plain = REQUEST(DIAL);
    ai_call_request_t selected;
    cJSON *doc = cJSON_ParseWithOpts(plain, NULL, true);
    assert(doc && !ai_call_parse(doc, &selected));
    cJSON_Delete(doc);
    assert(selected.video == XT_TEST_VIDEO);
    char *result = ai_call_reply_json(selected.rpc_id, true, "calling", "ok", true,
#if XT_TEST_VIDEO
                                      selected.video,
#endif
                                      selected.rpc_id_numeric);
    assert(result && strstr(result, XT_TEST_VIDEO ? "\"call_type\":\"video\"" : "\"call_type\":\"audio\""));
    cJSON_free(result);
    assert(ai_call_json_complete(plain, strlen(plain)));
    assert(ai_call_json_complete(plain, strlen(plain) + 1));
    assert(!ai_call_json_complete("x\0y", 3));
    assert(!ai_call_json_complete("\\u0000", 6));
    assert(!ai_call_json_complete("", 0));
    ai_call_request_t r = parse(plain, false, NULL);
    assert(!r.video && r.scope == XT_CONTACT_ANY && !strcmp(r.target, "Desk"));
    assert(r.rpc_id_numeric && !strcmp(r.rpc_id, "31"));
    assert(parse(plain, true, NULL).video);
    assert(!parse(REQUEST(DIAL ",\"call_type\":\"voice\""), true, NULL).video);
    r = parse(REQUEST(DIAL ",\"type\":\"wechat\",\"media\":\"audio\""), true, NULL);
    assert(r.scope == XT_CONTACT_WECHAT && !r.video);
    r = parse(REQUEST(DIAL ",\"route\":\"device\",\"target_id\":\"abc\""), true, NULL);
    assert(r.video && r.scope == XT_CONTACT_DEVICE && !strcmp(r.expected_id, "abc"));
    parse(REQUEST(DIAL ",\"media\":\"video\""), false, "unsupported_call_type");
    parse(REQUEST(DIAL ",\"target\":\"second\""), true, "invalid_params");
    parse(REQUEST(DIAL ",\"route\":\"other\""), false, "invalid_params");
    parse(REQUEST("\"action\":\"call_wechat\",\"route\":\"device\",\"target\":\"x\""), true, "invalid_params");
    parse(REQUEST("\"action\":\"call_contact\",\"target\":\"   \""), true, "invalid_params");
    assert(!parse("{}", true, "invalid_params").rpc_id[0]);
    r = parse("{\"id\":\"001\",\"jsonrpc\":\"2.0\",\"method\":\"call_intent\","
              "\"params\":{\"arguments\":{\"target_name\":\"Desk\",\"type\":\"audio\"}}}", true, NULL);
    assert(!r.video && !r.rpc_id_numeric && !strcmp(r.rpc_id, "001"));
    char *reply = xt_call_reply(r.rpc_id, true, "calling", "ok", false, r.video, false);
    assert(reply && strstr(reply, "\"id\":\"001\"") && strstr(reply, "\"call_type\":\"audio\""));
    cJSON_free(reply);
    reply = xt_call_reply("9007199254740991", false, "busy", "busy", false, false, true);
    assert(reply && strstr(reply, "\"id\":9007199254740991") && strstr(reply, "\"error\""));
    cJSON_free(reply);
    return 0;
}
