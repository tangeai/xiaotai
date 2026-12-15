#ifndef APP_CONTROL_H
#define APP_CONTROL_H
#include "device_adapter.h"
int app_control_start(const char *run_directory);
void app_control_install(DeviceAdapterV1 *adapter);
/* Main-thread shutdown: finish local requests while services are available.
 * Keep the single-instance lock until app_control_stop after media cleanup. */
void app_control_quiesce(void);
void app_control_stop(void);
int app_control_client(const char *socket_path, int argc, char **argv);
int app_control_submit(const DeviceProductAction *action);
void app_control_clear_actions(void);
/* Defaults to ready for standalone adapters. Products set offline before
 * startup; going offline purges queued starts while retaining release actions. */
void app_control_set_ready(int ready);
/* Local KWS admission: register once before starting its worker. Guard must
 * only read atomics (permission/generation), take no locks and return promptly.
 * Revoke permission before stopping KWS. token is its nonzero local generation.
 * A queued hit expires after 750ms and can only claim an idle RTC once. */
void app_control_set_wake_guard(int (*guard)(uint64_t token));
int app_control_submit_wake(uint64_t token);
struct cJSON;
void app_control_status_writer(void (*writer)(struct cJSON *object));
/* Optional product-local commands, independent of SDK action/online queues.
 * Return 1 after filling a bounded reply, or 0 for an unknown command. Called
 * without control.lock; must not wait for network, SDK or hardware teardown. */
void app_control_local_handler(int (*handler)(const char *line,struct cJSON *reply));
/* A process-level exit handler makes local exit work while the SDK is offline.
 * It is invoked without the control mutex and must return promptly. */
void app_control_set_exit_handler(void (*callback)(void));
/* Install before starting the service; callback must return without SDK calls. */
void app_control_observe(void (*callback)(const DeviceProductEvent *event));
#endif
