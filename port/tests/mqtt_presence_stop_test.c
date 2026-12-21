// SPDX-License-Identifier: MIT
#include "xiaotai/presence.h"
#include "xiaotai_mqtt_host.h"
#include <assert.h>

int main(void)
{
    xiaotai_presence_t *p;
    xiaotai_presence_config_t cfg = {.uri = "mqtt://host", .client_id = "p", .status_topic = "status"};
    assert(xiaotai_presence_create(&cfg, &p) == XIAOTAI_OK);
    xiaotai_mqtt_t *c = xiaotai_presence_client(p);
    assert(xiaotai_presence_start(p) == XIAOTAI_OK);
    assert(xiaotai_mqtt_host_flush(c, 1000) == XIAOTAI_OK);
    xiaotai_mqtt_host_fail_stop(c, true);
    assert(xiaotai_presence_stop(p) == XIAOTAI_FAIL);
    xiaotai_presence_stats_t stats;
    xiaotai_presence_stats(p, &stats);
    assert(stats.online == 1 && !stats.offline);
    assert(xiaotai_presence_destroy(p) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_presence_start(p) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_presence_stop(p) == XIAOTAI_OK);
    xiaotai_presence_stats(p, &stats);
    assert(stats.offline == 1);
    assert(xiaotai_presence_destroy(p) == XIAOTAI_OK);
    return 0;
}
