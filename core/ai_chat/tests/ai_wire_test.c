// SPDX-License-Identifier: MIT
/* Check the service request generated for a named role. The full protocol
 * replay lives in net/api/tests/cloud_ai_wire_test.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/cloud_ai_wire.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

int main(void)
{
    xiaotai_cloud_ai_packet packet;
    CHECK(!xiaotai_cloud_ai_start("00000000deadbeef", "dev-1", "role-1", XIAOTAI_CLOUD_AI_G711A_8KHZ, &packet));
    static const char expected[] =
        "{\"jsonrpc\":\"2.0\",\"id\":\"00000000deadbeef\",\"method\":\"start_session\","
        "\"params\":{\"device_id\":\"dev-1\",\"role_id\":\"role-1\","
        "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}";
    CHECK(xiaotai_cloud_ai_is_command(packet.word));
    CHECK(packet.size == sizeof expected - 1);
    CHECK(!memcmp(packet.payload, expected, packet.size));
    return 0;
}
