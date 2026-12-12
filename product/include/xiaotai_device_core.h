#ifndef XIAOTAI_DEVICE_CORE_H
#define XIAOTAI_DEVICE_CORE_H

#include "xiaotai_call_state.h"
#include "xiaotai_runtime.h"
#include "xiaotai_signal.h"

/* One product event loop owns the core. Ports copy arguments they retain and
 * post results on that loop with the supplied generation. */
typedef struct {
    void *context;
    bool (*request_info)(void *context, uint32_t generation, const char *peer, const char *room);
    bool (*connect_rtc)(void *context, uint32_t generation, const char *peer, const char *token);
    bool (*start_audio)(void *context, uint32_t generation);
    void (*close_call)(void *context, uint32_t generation);
    void (*notify_end)(void *context, const char *room, const char *reason, bool accepted);
} xiaotai_device_call_port_t;

typedef enum {
    XIAOTAI_DEVICE_CALL_TRANSPORT_READY,
    XIAOTAI_DEVICE_CALL_UPLINK_READY,
    XIAOTAI_DEVICE_CALL_DOWNLINK_READY,
    XIAOTAI_DEVICE_CALL_FAILED,
    XIAOTAI_DEVICE_CALL_CLOSED,
} xiaotai_device_call_event_t;

typedef struct {
    xiaotai_runtime_t runtime;
    xiaotai_call_state_t call;
    xiaotai_device_call_port_t port;
    bool online, capture_available, playback_available;
    bool cancel_outbound;
    bool rtc_requested, transport_ready, uplink_ready, downlink_ready;
} xiaotai_device_core_t;

bool xiaotai_device_core_dial(xiaotai_device_core_t *core, bool wechat, const char *target, uint32_t now);
bool xiaotai_device_core_dial_result(xiaotai_device_core_t *core, uint32_t generation,
                                     const char *identifier, uint32_t now);
bool xiaotai_device_core_voip(xiaotai_device_core_t *core, const char *device_id,
                              const xiaotai_signal_view_t *signal, uint32_t now);
void xiaotai_device_core_init(xiaotai_device_core_t *core, const xiaotai_device_call_port_t *port);
void xiaotai_device_core_online(xiaotai_device_core_t *core, bool online, uint32_t now_ms);
void xiaotai_device_core_audio(xiaotai_device_core_t *core, bool capture, bool playback, uint32_t now_ms);
void xiaotai_device_core_signal(xiaotai_device_core_t *core, const xiaotai_signal_view_t *signal, uint32_t now_ms);
bool xiaotai_device_core_accept(xiaotai_device_core_t *core, uint32_t offer_generation, uint32_t now_ms);
bool xiaotai_device_core_reject(xiaotai_device_core_t *core, uint32_t offer_generation);
void xiaotai_device_core_call_info(xiaotai_device_core_t *core, uint32_t generation,
                                  const char *peer, const char *token, uint32_t now_ms);
void xiaotai_device_core_call_event(xiaotai_device_core_t *core, uint32_t generation,
                                   xiaotai_device_call_event_t event, uint32_t now_ms);
void xiaotai_device_core_hangup(xiaotai_device_core_t *core, uint32_t generation, uint32_t now_ms);
void xiaotai_device_core_tick(xiaotai_device_core_t *core, uint32_t now_ms);

#endif
