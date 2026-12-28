// SPDX-License-Identifier: MIT
#include "xiaotai/framework.h"
#include <assert.h>

int main(void)
{
    xiaotai_event_t event = {0};
    assert(!event.name && !event.data && !event.size && !event.args.value && !event.args.text[0]);
    assert(!xiaotai_event_meta(NULL).id);
    assert(!xiaotai_event_meta(&event).id);
    event.name = "custom.unregistered";
    xiaotai_event_meta_t meta = xiaotai_event_meta(&event);
    assert(!meta.id && !meta.payload_type && !meta.payload_ver && !meta.payload_size);

    static const struct {
        uint16_t id;
        const char *name;
    } routes[] = {
#define ROUTE(number, route, tag, version) {number, route},
        XIAOTAI_EVENT_CATALOG(ROUTE)
#undef ROUTE
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; ++i) {
        event.name = routes[i].name;
        assert(xiaotai_event_meta(&event).id == routes[i].id);
        for (size_t j = 0; j < i; ++j) assert(routes[i].id != routes[j].id);
    }

    char name[] = "lease.changed";
    const xiaotai_event_t legacy = {name, {0, ""}, NULL, 0};
    meta = xiaotai_event_meta(&legacy);
    assert(meta.id == 3 && meta.payload_type == XIAOTAI_EVENT_PAYLOAD_LEASE &&
           meta.payload_ver == 1 && meta.payload_size == 24);
    event.name = XIAOTAI_EVENT_LEASE_IDLE;
    meta = xiaotai_event_meta(&event);
    assert(meta.id == 4 && meta.payload_type == XIAOTAI_EVENT_PAYLOAD_NONE &&
           meta.payload_ver == 1 && !meta.payload_size);
    event.name = XIAOTAI_EVENT_SETTING_NOT_SAVED;
    meta = xiaotai_event_meta(&event);
    assert(meta.payload_type == XIAOTAI_EVENT_PAYLOAD_SETTING_REVISION && meta.payload_size == 4);
    event.name = "presence.frame";
    meta = xiaotai_event_meta(&event);
    assert(meta.payload_type == XIAOTAI_EVENT_PAYLOAD_BYTES && meta.payload_size == XIAOTAI_EVENT_VARIABLE_SIZE);
    event.name = "cloud.service.unbind";
    meta = xiaotai_event_meta(&event);
    assert(meta.id == 60 && meta.payload_type == XIAOTAI_EVENT_PAYLOAD_CLOUD_CONNECTION &&
           meta.payload_ver == 1 && meta.payload_size == 16);
    return 0;
}
