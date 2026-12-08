#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai_signal.h"

static unsigned visits;
static xiaotai_signal_type_t last_type;
static char retained[32];
static char contact_action[16], contact_type[16], contact_peer[65];

static void visit(const xiaotai_signal_view_t *signal, void *context)
{
    (void)context;
    visits++;
    last_type = signal->type;
    snprintf(retained, sizeof(retained), "%s", signal->room_id);
    snprintf(contact_action, sizeof(contact_action), "%s", signal->contact_action);
    snprintf(contact_type, sizeof(contact_type), "%s", signal->contact_type);
    snprintf(contact_peer, sizeof(contact_peer), "%s", signal->peer_id);
}

int main(void)
{
    assert(!xiaotai_signal_decode("{}", visit, NULL));
    assert(visits == 0U);
    assert(xiaotai_signal_decode(
        "{\"type\":\"call_incoming\",\"channel\":\"device\","
        "\"payload\":{\"room_id\":\"room-1\",\"caller_id\":\"dev-1\"}}",
        visit, NULL));
    assert(visits == 1U && last_type == XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING);
    assert(strcmp(retained, "room-1") == 0);
    assert(xiaotai_signal_decode(
        "{\"type\":\"room_assignment_changed\"}", visit, NULL));
    assert(last_type == XIAOTAI_SIGNAL_ROOM_ASSIGNMENT_CHANGED);
    assert(xiaotai_signal_decode("{\"type\":\"ota_check\"}", visit, NULL));
    assert(last_type == XIAOTAI_SIGNAL_OTA_CHECK);
    assert(xiaotai_signal_decode("{\"type\":\"future_event\"}", visit,
                                 NULL));
    assert(last_type == XIAOTAI_SIGNAL_UNKNOWN);
    assert(xiaotai_signal_decode(
        "{\"type\":\"callers_update\",\"payload\":{\"action\":\"delete\","
        "\"contact_type\":\"device\",\"peer_id\":\"guest-1\"}}", visit, NULL));
    assert(last_type == XIAOTAI_SIGNAL_CONTACTS_CHANGED);
    assert(strcmp(contact_action, "delete") == 0);
    assert(strcmp(contact_type, "device") == 0);
    assert(strcmp(contact_peer, "guest-1") == 0);
    assert(xiaotai_signal_decode(
        "{\"type\":\"callers_update\",\"payload\":{\"action\":7}}", visit, NULL));
    assert(contact_action[0] == '\0' && contact_type[0] == '\0' && contact_peer[0] == '\0');
    return 0;
}
