/** \file device_reference.h
 * \brief Reusable entry point for the Linux C reference runtime.
 */
#ifndef DEVICE_REFERENCE_H
#define DEVICE_REFERENCE_H

#ifdef __cplusplus
extern "C" {
#endif

/** Run the complete reference orchestration using command-line style options.
 * The product must register its DeviceAdapterV1 before use or supply the
 * installer hook. This call owns the runtime until exit is requested and
 * returns a process-style status code. It is not safe to call concurrently. */
int device_reference_run(int argc, char *argv[]);
/** Initialize process-wide adapter, curl and signal handling once, before
 * starting product workers or waiting for WiFi/time. Safe to repeat. */
int device_reference_init(void);
/** Thread-safe requests. Stop is permanent for this process; reconnect only
 * ends the current round. Neither function blocks or destroys resources. */
void device_reference_request_stop(void);
void device_reference_request_reconnect(void);
int device_reference_reconnect_pending(void);
int device_reference_should_exit(void);
/** Optional product-owned foreground policy, queried before Room workers
 * start. Without this hook the standalone runtime retains its automatic
 * room recovery policy. Products return their current page intent (0/1). */
int device_product_room_foreground(void);

#ifdef __cplusplus
}
#endif

#endif /* DEVICE_REFERENCE_H */
