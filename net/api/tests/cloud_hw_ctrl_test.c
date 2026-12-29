// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_hw_ctrl.h"
#include "xiaotai/cloud_service.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define BAD XIAOTAI_ERR_INVALID_RESPONSE
#define LARGE XIAOTAI_ERR_INVALID_SIZE
#define PREFIX "{\"req_id\":\"r\",\"control\":\"center\",\"field\":\"x\",\"action\":\"click\","
#define REST "\"value\":\"v\",\"seq\":1,\"ts\":2}"

static void reject(const char *text, xiaotai_err_t reason)
{
    xiaotai_hw_ctrl_cmd_t cmd;
    memset(&cmd, 0xa5, sizeof cmd);
    assert(xiaotai_cloud_hw_ctrl_decode(text, strlen(text), 42, &cmd) == reason);
    static const unsigned char zero[sizeof cmd] = {0};
    assert(!memcmp(&cmd, zero, sizeof cmd));
}

static void commands(void)
{
    static const char *const slots[] = {"dpad_up", "dpad_right", "dpad_down", "dpad_left", "center",
                                        "k1", "k2", "k3", "k4", "k5", "k6", "k7"};
    static const char *const actions[] = {"click", "hold_start", "hold_ping", "hold_stop"};
    char text[1024];
    xiaotai_hw_ctrl_cmd_t cmd;
    for (unsigned i = 0; i < 12; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            int n = snprintf(text, sizeof text,
                "{\"control\":\"%s\",\"field\":\"方向\\uD83D\\uDE00\",\"action\":\"%s\","
                "\"value\":\"\\\"\\\\\\n\",\"req_id\":\"请求\",\"seq\":18446744073709551615,\"ts\":0}",
                slots[i], actions[j]);
            text[n] = '!';
            assert(!xiaotai_cloud_hw_ctrl_decode(text, (size_t)n, 42, &cmd));
            assert(cmd.generation == 42 && cmd.seq == UINT64_MAX && cmd.ts_ms == 0);
            assert(cmd.slot == i + 1 && cmd.action == j + 1 && !strcmp(cmd.control, slots[i]));
            assert(!strcmp(cmd.field, "方向😀") && !strcmp(cmd.req_id, "请求") && !strcmp(cmd.value, "\"\\\n"));
        }
    }
    const char stop[] = "{\"req_id\":\"a\",\"control\":\"k7\",\"action\":\"hold_stop\","
                        "\"ts\":2,\"seq\":3,\"field\":\"开关\"}";
    assert(!xiaotai_cloud_hw_ctrl_decode(stop, sizeof stop - 1, 1, &cmd) && !strcmp(cmd.value, "stop"));
    assert(xiaotai_cloud_hw_ctrl_decode(stop, sizeof stop, 1, &cmd) == BAD);
    assert(xiaotai_cloud_hw_ctrl_decode(stop, sizeof stop - 1, 0, &cmd) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_hw_ctrl_decode(NULL, 1, 1, &cmd) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_hw_ctrl_decode(stop, XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX + 1, 1, &cmd) == LARGE);
    reject("[1]", BAD);
    reject(PREFIX REST "{}", BAD);
    reject(PREFIX "\"seq\":0,\"ts\":2}", BAD);
    reject(PREFIX "\"seq\":0,\"ts\":2,\"seq\":3}", BAD);
    reject(PREFIX "\"value\":1,\"seq\":0,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"\\u0000\",\"seq\":0,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"\xed\xa0\x80\",\"seq\":0,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"\xf0\x90\",\"seq\":0,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"v\",\"seq\":18446744073709551616,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"v\",\"seq\":-1,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"v\",\"seq\":1.0,\"ts\":2}", BAD);
    reject(PREFIX "\"value\":\"v\",\"seq\":1,\"ts\":\"2\"}", BAD);
    reject(PREFIX "\"value\":\"v\",\"seq\":1,\"ts\":2,}", BAD);
    reject("{\"req_id\":\"r\",\"control\":\"k8\",\"field\":\"x\",\"action\":\"click\"," REST, BAD);
    reject("{\"req_id\":\"r\",\"control\":\"k1\",\"field\":\"x\",\"action\":\"repeat\"," REST, BAD);
    reject("{\"req_id\":\"r\",\"control\":\"k1\",\"field\":\"\",\"action\":\"click\"," REST, BAD);
    reject("{\"req_id\":\"\",\"control\":\"k1\",\"field\":\"x\",\"action\":\"click\"," REST, BAD);
    snprintf(text, sizeof text, PREFIX "\"value\":\"%065d\",\"seq\":1,\"ts\":2}", 0);
    reject(text, LARGE);
    for (int count = 32; count <= 33; ++count) {
        char field[140] = "";
        for (int i = 0; i < count; ++i) strcat(field, "😀");
        snprintf(text, sizeof text, "{\"req_id\":\"r\",\"control\":\"k1\",\"field\":\"%s\","
                  "\"action\":\"click\"," REST, field);
        if (count == 32) assert(!xiaotai_cloud_hw_ctrl_decode(text, strlen(text), 1, &cmd));
        else reject(text, LARGE);
    }
}

static void replies(void)
{
    xiaotai_hw_ctrl_ack_t ack = {.generation = 5, .control = "k2", .req_id = "r\"\\", .active = true,
                                  .message = "已停止\n\t\""};
    char buf[XIAOTAI_HW_CTRL_ACK_JSON_MAX + 1];
    size_t len;
    assert(!xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len));
    assert(len == strlen(buf) && !strcmp(buf, "{\"control\":\"k2\",\"req_id\":\"r\\\"\\\\\","
           "\"active\":true,\"ok\":false,\"message\":\"已停止\\n\\t\\\"\"}"));
    assert(xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, len, &len) == LARGE && !len);
    ack.message[0] = 0;
    assert(!xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len) && !strstr(buf, "message"));
    for (int i = 0; i < 160; ++i) strcat(ack.message, "中");
    assert(!xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len));
    strcat(ack.message, "中");
    assert(xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len) == LARGE && !len);
    strcpy(ack.message, "\xc0\x80");
    assert(xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len) == XIAOTAI_ERR_INVALID_ARG && !len);
    memset(ack.message, 1, 160);
    ack.message[160] = 0;
    memset(ack.req_id, 2, sizeof ack.req_id - 1);
    assert(!xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len));
    assert(len == strlen(buf) && len <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX);
    memset(ack.control, 'k', sizeof ack.control);
    assert(xiaotai_cloud_hw_ctrl_encode_ack(&ack, buf, sizeof buf, &len) == LARGE && !len);
}

int main(void)
{
    commands();
    replies();
    return 0;
}
