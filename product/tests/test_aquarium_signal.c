#include "xiaotai_aquarium.h"
#include "xiaotai_signal.h"

#include <assert.h>
#include <string.h>

typedef struct {
    aquarium_t aquarium;
    bool platform_authenticated;
    unsigned hangups;
} fixture_t;

static int control(aquarium_call_action_t action, const char *peer,
                   const char *visit, void *context)
{
    fixture_t *fixture = context;
    (void)peer;
    (void)visit;
    if (action == AQUARIUM_HANGUP) fixture->hangups++;
    return 0;
}

static void decoded(const xiaotai_signal_view_t *signal, void *context)
{
    fixture_t *fixture = context;
    if (signal->type == XIAOTAI_SIGNAL_CONTACTS_CHANGED) {
        aquarium_contact_event(&fixture->aquarium, signal->name,
            signal->contact_type, signal->contact_action, signal->peer_id,
            fixture->platform_authenticated);
    }
}

int main(void)
{
    fixture_t fixture = {0};
    aquarium_scene_t scene;
    aquarium_default_scene(&scene, "host-fish", 11);
    aquarium_port_t port = {.call=control, .ctx=&fixture};
    aquarium_init(&fixture.aquarium, &scene, &port);
    assert(aquarium_incoming(&fixture.aquarium, "guest", "server-call-1", true));

    const char *deletion = "{\"type\":\"callers_update\",\"payload\":{"
        "\"action\":\"delete\",\"contact_type\":\"device\",\"peer_id\":\"guest\"}}";
    /* The JSON itself provides no authentication. RTC content cannot grant it. */
    assert(xiaotai_signal_decode(deletion, decoded, &fixture));
    assert(fixture.aquarium.phase == AQUARIUM_PENDING && fixture.hangups == 0);
    fixture.platform_authenticated = true;
    assert(xiaotai_signal_decode("{\"type\":\"callers_update\",\"payload\":{"
        "\"action\":\"delete\",\"contact_type\":\"device\",\"peer_id\":\"other\"}}",
        decoded, &fixture));
    assert(fixture.aquarium.phase == AQUARIUM_PENDING);
    assert(xiaotai_signal_decode(deletion, decoded, &fixture));
    assert(fixture.aquarium.phase == AQUARIUM_HOME && fixture.hangups == 1);
    assert(xiaotai_signal_decode(deletion, decoded, &fixture));
    assert(fixture.hangups == 1);
    assert(memcmp(&scene, &fixture.aquarium.local, sizeof(scene)) == 0);
    return 0;
}
