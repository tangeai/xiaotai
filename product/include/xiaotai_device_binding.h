#ifndef XIAOTAI_DEVICE_BINDING_H
#define XIAOTAI_DEVICE_BINDING_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    XIAOTAI_BINDING_IDLE,
    XIAOTAI_BINDING_REPORTING,
    XIAOTAI_BINDING_SUBSCRIBING,
    XIAOTAI_BINDING_WAITING_GRANT,
    XIAOTAI_BINDING_WAITING_ACK,
    XIAOTAI_BINDING_CONNECTING,
    XIAOTAI_BINDING_ONLINE,
    XIAOTAI_BINDING_FAILED,
} xiaotai_device_binding_state_t;

typedef struct {
    void *context;
    bool (*report)(void *context, uint32_t generation, bool signed_report);
    bool (*listen_grant)(void *context, uint32_t generation, const char *client, const char *token);
    bool (*store_grant)(void *context, const char *id, const char *key);
    bool (*ack_grant)(void *context, uint32_t generation);
    bool (*connect_identity)(void *context, uint32_t generation);
    void (*close_grant)(void *context);
} xiaotai_device_binding_port_t;

typedef struct {
    xiaotai_device_binding_port_t port;
    xiaotai_device_binding_state_t state;
    uint32_t generation, code_expiry;
    char code[7];
    bool rebinding;
} xiaotai_device_binding_t;

void xiaotai_device_binding_init(xiaotai_device_binding_t *binding, const xiaotai_device_binding_port_t *port);
void xiaotai_device_binding_begin(xiaotai_device_binding_t *binding, bool stored_identity);
/* Open a signed pairing exchange for the current identity. */
void xiaotai_device_binding_pair_again(xiaotai_device_binding_t *binding);
void xiaotai_device_binding_reported(xiaotai_device_binding_t *binding, uint32_t generation,
    const char *code, const char *client_id, const char *temporary_token, uint32_t wall_seconds);
void xiaotai_device_binding_listening(xiaotai_device_binding_t *binding, uint32_t generation, bool ready);
void xiaotai_device_binding_grant(xiaotai_device_binding_t *binding, uint32_t generation,
    const char *device_id, const char *device_key);
void xiaotai_device_binding_acknowledged(xiaotai_device_binding_t *binding, uint32_t generation, bool success);
void xiaotai_device_binding_connected(xiaotai_device_binding_t *binding, uint32_t generation,
    bool ready, bool identity_revoked);
void xiaotai_device_binding_tick(xiaotai_device_binding_t *binding, uint32_t wall_seconds);

#endif
