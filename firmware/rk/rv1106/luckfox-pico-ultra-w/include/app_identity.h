#ifndef APP_IDENTITY_H
#define APP_IDENTITY_H
#include "device_adapter.h"
typedef struct {
    int dirfd;
    int (*before_save)(void);
} AppIdentity;
/* SHA-256 of the exact private credential record, hex-encoded. */
int app_identity_fingerprint(int dirfd, char hex[65]);
/* A missing identity is allowed; a malformed/insecure identity fails startup. */
int app_identity_open(AppIdentity *identity, const char *directory);
void app_identity_install(AppIdentity *identity, DeviceAdapterV1 *adapter);
void app_identity_close(AppIdentity *identity);
#endif
