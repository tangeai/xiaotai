#ifndef DEVICE_WAKE_ACTION_H
#define DEVICE_WAKE_ACTION_H
#include "device_adapter.h"
/* Optional product hook; no field is added to DeviceAdapterV1. CHECK is for
 * queue/dispatch validation, CLAIM is one-shot at atomic idle admission, and
 * CONTINUE rechecks consent/online state after asynchronous token retrieval. */
enum { DEVICE_WAKE_CHECK=0, DEVICE_WAKE_CLAIM=1, DEVICE_WAKE_CONTINUE=2 };
int device_product_wake_check(const DeviceProductAction *action,int phase);
#endif
