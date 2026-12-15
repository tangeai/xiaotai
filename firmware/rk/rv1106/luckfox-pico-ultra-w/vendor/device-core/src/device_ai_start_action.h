#ifndef DEVICE_AI_START_ACTION_H
#define DEVICE_AI_START_ACTION_H
#include "device_action_scope.h"
/* Optional product-local permission for the synchronous AI-token phase. No
 * adapter ABI or SDK structure changes. Only the exact startup lease may be
 * cancelled; a stale UI action cannot revoke a replacement AI startup. */
/* COMMIT is the final submission boundary. A stop before it revokes token use;
 * a stop after it uses the ordinary scoped hangup queue for the connection. */
enum { DEVICE_AI_START_BEGIN=0, DEVICE_AI_START_CHECK=1, DEVICE_AI_START_END=2,
       DEVICE_AI_START_COMMIT=3 };
int device_product_ai_start_scope(const DeviceActionScope *scope,int phase);
#endif
