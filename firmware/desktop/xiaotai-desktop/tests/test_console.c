#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "desktop_network.h"
#include "../desktop_console.h"

static unsigned dials, rooms;
static xiaotai_contact_type_t type;
static xiaotai_room_action_t action;

bool desktop_network_dial(desktop_network_t *network, const xiaotai_contact_t *contact)
{
    assert(network);
    ++dials;
    type = contact->type;
    return true;
}

bool desktop_network_room(desktop_network_t *network, xiaotai_room_action_t requested,
                          const char *code, const char *pw)
{
    assert(network);
    if (requested == XIAOTAI_ROOM_ACTION_JOIN)
        assert(code && !strcmp(code, "123456") && pw && !strcmp(pw, "4321"));
    ++rooms;
    action = requested;
    return true;
}

static desktop_network_view_t view;
static bool send_line(const char *input)
{
    char line[192];
    SDL_strlcpy(line, input, sizeof(line));
    bool room = false;
    const char *response = console_network(line, (desktop_network_t *)&view, &view, &room);
    return !strcmp(response, "requested");
}

int main(void)
{
    view.contacts_loaded = true;
    view.contacts.count = 2;
    view.contacts.entries[0] = (xiaotai_contact_t){.name="小一", .type=XIAOTAI_CONTACT_DEVICE};
    view.contacts.entries[1] = (xiaotai_contact_t){.name="小二", .type=XIAOTAI_CONTACT_VOIP};
    assert(!send_line("wechat-call"));
    view.binding = XIAOTAI_BINDING_ONLINE;
    assert(!send_line("device-call"));
    assert(!send_line("device-call 小二"));
    assert(!send_line("wechat-call \"小一\""));
    assert(!send_line("wechat-call \"\""));
    assert(dials == 0);
    assert(send_line("wechat-call") && type == XIAOTAI_CONTACT_VOIP);
    assert(send_line("device-call \"小一\"") && type == XIAOTAI_CONTACT_DEVICE);
    assert(!send_line("room-join 123456 1234x") && !rooms);
    assert(send_line("room-join 123456 4321") && action == XIAOTAI_ROOM_ACTION_JOIN);
    assert(send_line("room-talk-start") && action == XIAOTAI_ROOM_ACTION_TALK_START);
    view.binding = XIAOTAI_BINDING_FAILED;
    assert(send_line("room-talk-stop") && action == XIAOTAI_ROOM_ACTION_TALK_STOP);
    assert(!send_line("room-talk-start"));
    return 0;
}
