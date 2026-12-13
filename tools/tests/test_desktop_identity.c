#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include "desktop_thing_identity.h"

int main(void)
{
    desktop_thing_identity_t read = {0};
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_MISSING);
    FILE *file = fopen("device_creds.json", "wb");
    assert(file && fputs("{\"device_id\":\"demo\",\"device_key\":\"test-key\","
                         "\"client_id\":\"python-client\",\"serial_override\":true}", file) >= 0);
    assert(fclose(file) == 0);
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_FOUND);
    assert(!read.mac[0] && !strcmp(read.id, "demo") && !strcmp(read.rtc_client, "python-client"));
    strcpy(read.mac, "02:00:00:00:00:01");
    strcpy(read.pending_client, "pending");
    strcpy(read.pending_token, "test-token");
    read.broker_confirmed = true;
    assert(desktop_identity_save(&read));
#ifndef _WIN32
    struct stat info;
    assert(stat("device_creds.json", &info) == 0 && (info.st_mode & 0777) == 0600);
#endif
    desktop_thing_identity_t expected = read;
    memset(&read, 0, sizeof(read));
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_FOUND);
    assert(!memcmp(&read, &expected, sizeof(read)));
    read.key[0] = 0;
    assert(!desktop_identity_save(&read));
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_FOUND);
    assert(!memcmp(&read, &expected, sizeof(read)));
    file = fopen("device_creds.json", "wb");
    assert(file && fputs("{\"device_id\":\"unpaired\"}", file) >= 0);
    assert(fclose(file) == 0);
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_ERROR);
    assert(!memcmp(&read, &expected, sizeof(read)));
    assert(desktop_identity_clear() && desktop_identity_clear());
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_MISSING);
    return 0;
}
