#include "xiaotai_device_binding.h"

#include "xiaotai_binding_countdown.h"

static void close_grant(xiaotai_device_binding_t *binding)
{
    if (binding->state == XIAOTAI_BINDING_SUBSCRIBING ||
        binding->state == XIAOTAI_BINDING_WAITING_GRANT || binding->state == XIAOTAI_BINDING_WAITING_ACK)
        binding->port.close_grant(binding->port.context);
    binding->code[0] = '\0';
    binding->code_expiry = 0U;
}

static void fail(xiaotai_device_binding_t *binding)
{
    close_grant(binding);
    binding->state = XIAOTAI_BINDING_FAILED;
}

static bool valid_code(const char *code)
{
    if (!code || strlen(code) != 6) return false;
    return strspn(code, "0123456789") == 6;
}

void xiaotai_device_binding_init(xiaotai_device_binding_t *binding, const xiaotai_device_binding_port_t *port)
{
    *binding = (xiaotai_device_binding_t){.port = *port};
}

static void begin(xiaotai_device_binding_t *binding, bool connect, bool rebinding)
{
    close_grant(binding);
    if (++binding->generation == 0) binding->generation = 1;
    const uint32_t generation = binding->generation;
    binding->rebinding = rebinding;
    if (connect) {
        binding->state = XIAOTAI_BINDING_CONNECTING;
        if (!binding->port.connect_identity(binding->port.context, generation)) fail(binding);
    } else {
        binding->state = XIAOTAI_BINDING_REPORTING;
        if (!binding->port.report(binding->port.context, generation, rebinding)) fail(binding);
    }
}

void xiaotai_device_binding_begin(xiaotai_device_binding_t *binding, bool stored_identity)
{
    begin(binding, stored_identity, false);
}

void xiaotai_device_binding_pair_again(xiaotai_device_binding_t *binding)
{
    if (binding->state == XIAOTAI_BINDING_ONLINE) begin(binding, false, true);
}

void xiaotai_device_binding_reported(xiaotai_device_binding_t *binding, uint32_t generation,
    const char *code, const char *client, const char *token, uint32_t now)
{
    if (binding->generation != generation || binding->state != XIAOTAI_BINDING_REPORTING) return;
    const uint32_t expiry = xiaotai_binding_token_expiry(token);
    if (!valid_code(code) || !client || !*client || expiry <= now) {
        fail(binding);
        return;
    }
    if (!binding->port.listen_grant(binding->port.context, generation, client, token)) {
        fail(binding);
        return;
    }
    memcpy(binding->code, code, sizeof(binding->code));
    binding->code_expiry = expiry;
    binding->state = XIAOTAI_BINDING_SUBSCRIBING;
}

void xiaotai_device_binding_listening(xiaotai_device_binding_t *binding, uint32_t generation, bool ready)
{
    if (binding->generation != generation || binding->state != XIAOTAI_BINDING_SUBSCRIBING) return;
    if (ready) binding->state = XIAOTAI_BINDING_WAITING_GRANT;
    else fail(binding);
}

void xiaotai_device_binding_grant(xiaotai_device_binding_t *binding, uint32_t generation,
    const char *device_id, const char *device_key)
{
    if (binding->generation != generation || binding->state != XIAOTAI_BINDING_WAITING_GRANT) return;
    const bool has_id = device_id && *device_id;
    const bool has_key = device_key && *device_key;
    if (!((has_id && has_key && binding->port.store_grant(binding->port.context, device_id, device_key)) ||
          (binding->rebinding && !has_id && !has_key))) {
        fail(binding);
        return;
    }
    binding->state = XIAOTAI_BINDING_WAITING_ACK;
    binding->code[0] = '\0';
    if (!binding->port.ack_grant(binding->port.context, generation)) fail(binding);
}

void xiaotai_device_binding_acknowledged(xiaotai_device_binding_t *binding, uint32_t generation, bool success)
{
    if (binding->generation != generation || binding->state != XIAOTAI_BINDING_WAITING_ACK) return;
    if (success) xiaotai_device_binding_begin(binding, true);
    else fail(binding);
}

void xiaotai_device_binding_connected(xiaotai_device_binding_t *binding, uint32_t generation,
    bool ready, bool identity_revoked)
{
    if (binding->generation != generation ||
        (binding->state != XIAOTAI_BINDING_CONNECTING && binding->state != XIAOTAI_BINDING_ONLINE)) return;
    if (identity_revoked) begin(binding, false, true);
    else binding->state = ready ? XIAOTAI_BINDING_ONLINE : XIAOTAI_BINDING_FAILED;
}

void xiaotai_device_binding_tick(xiaotai_device_binding_t *binding, uint32_t now)
{
    if ((binding->state == XIAOTAI_BINDING_SUBSCRIBING ||
         binding->state == XIAOTAI_BINDING_WAITING_GRANT || binding->state == XIAOTAI_BINDING_WAITING_ACK) &&
        now >= binding->code_expiry) fail(binding);
}
