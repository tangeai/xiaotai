#include "xiaotai_device_binding.h"

#include <assert.h>
#include <string.h>

typedef struct {
    unsigned reports, listeners, saves, acks, connects, closes;
    bool storage_available, signed_report;
} fixture_t;

static const char token[] = "header.eyJleHAiOjIwMH0.signature"; /* {"exp":200} */

static bool report(void *context, uint32_t generation, bool signed_report)
{
    fixture_t *fixture = context;
    assert(generation);
    ++fixture->reports;
    fixture->signed_report = signed_report;
    return true;
}

static bool listen(void *context, uint32_t generation, const char *client, const char *credential)
{
    fixture_t *fixture = context;
    assert(generation && !strcmp(client, "temporary") && !strcmp(credential, token));
    ++fixture->listeners;
    return true;
}

static bool save(void *context, const char *device, const char *key)
{
    fixture_t *fixture = context;
    assert(!strcmp(device, "device") && !strcmp(key, "secret"));
    if (!fixture->storage_available) return false;
    ++fixture->saves;
    return true;
}

static bool ack(void *context, uint32_t generation)
{
    fixture_t *fixture = context;
    assert(generation && fixture->saves);
    ++fixture->acks;
    return true;
}

static bool connect_identity(void *context, uint32_t generation)
{
    fixture_t *fixture = context;
    assert(generation && fixture->acks);
    ++fixture->connects;
    return true;
}

static void close_listener(void *context)
{
    fixture_t *fixture = context;
    ++fixture->closes;
}

static uint32_t start_report(xiaotai_device_binding_t *binding)
{
    xiaotai_device_binding_begin(binding, false);
    assert(binding->state == XIAOTAI_BINDING_REPORTING);
    const uint32_t generation = binding->generation;
    xiaotai_device_binding_reported(binding, generation, "123456", "temporary", token, 100);
    assert(binding->state == XIAOTAI_BINDING_SUBSCRIBING);
    xiaotai_device_binding_grant(binding, generation, "device", "secret");
    assert(binding->state == XIAOTAI_BINDING_SUBSCRIBING);
    xiaotai_device_binding_listening(binding, generation, true);
    assert(binding->state == XIAOTAI_BINDING_WAITING_GRANT && !strcmp(binding->code, "123456"));
    return generation;
}

int main(void)
{
    fixture_t fixture = {0};
    const xiaotai_device_binding_port_t port = {
        .context = &fixture, .report = report, .listen_grant = listen, .store_grant = save,
        .ack_grant = ack, .connect_identity = connect_identity, .close_grant = close_listener,
    };
    xiaotai_device_binding_t binding;
    xiaotai_device_binding_init(&binding, &port);
    const uint32_t failed = start_report(&binding);
    xiaotai_device_binding_grant(&binding, failed, "device", "secret");
    assert(binding.state == XIAOTAI_BINDING_FAILED && !fixture.acks && !fixture.connects && fixture.closes == 1);

    fixture.storage_available = true;
    const uint32_t successful = start_report(&binding);
    xiaotai_device_binding_grant(&binding, failed, "device", "secret");
    assert(!fixture.saves);
    xiaotai_device_binding_grant(&binding, successful, "device", "secret");
    assert(binding.state == XIAOTAI_BINDING_WAITING_ACK && fixture.saves == 1 && fixture.acks == 1);
    xiaotai_device_binding_grant(&binding, successful, "device", "secret");
    assert(fixture.saves == 1 && fixture.acks == 1 && !fixture.connects);
    xiaotai_device_binding_acknowledged(&binding, successful, true);
    assert(binding.state == XIAOTAI_BINDING_CONNECTING && fixture.connects == 1);
    const uint32_t network = binding.generation;
    xiaotai_device_binding_connected(&binding, successful, true, false);
    assert(binding.state == XIAOTAI_BINDING_CONNECTING);
    xiaotai_device_binding_connected(&binding, network, true, false);
    assert(binding.state == XIAOTAI_BINDING_ONLINE);
    xiaotai_device_binding_connected(&binding, network, false, true);
    assert(binding.state == XIAOTAI_BINDING_REPORTING && fixture.signed_report);
    const uint32_t rebound = binding.generation;
    xiaotai_device_binding_reported(&binding, rebound, "123456", "temporary", token, 100);
    xiaotai_device_binding_listening(&binding, rebound, true);
    xiaotai_device_binding_grant(&binding, rebound, NULL, NULL);
    assert(binding.state == XIAOTAI_BINDING_WAITING_ACK && fixture.saves == 1 && fixture.acks == 2);
    xiaotai_device_binding_tick(&binding, 200);
    assert(binding.state == XIAOTAI_BINDING_FAILED && !binding.code[0] && fixture.connects == 1);
}
