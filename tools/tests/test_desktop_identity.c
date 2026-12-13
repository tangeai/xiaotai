#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include "desktop_thing_identity.h"
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

int main(void)
{
    desktop_thing_identity_t read = {0};
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_MISSING);
    FILE *file = fopen("device_creds.json", "wb");
    assert(file && fputs("{\"device_id\":\"demo\",\"device_key\":\"test-key\"}", file) >= 0);
    assert(fclose(file) == 0);
    assert(desktop_identity_load(&read) == DESKTOP_IDENTITY_ERROR);
    strcpy(read.mac, "02:00:00:00:00:01");
    strcpy(read.id, "demo");
    strcpy(read.key, "test-key");
    strcpy(read.pending_client, "pending");
    strcpy(read.pending_token, "test-token");
    read.broker_confirmed = true;
#ifdef _WIN32
    assert(!_mkdir("other") && !_chdir("other"));
#else
    assert(!mkdir("other", 0700) && !chdir("other"));
#endif
    assert(desktop_identity_save(&read));
    assert(!fopen("device_creds.json", "rb"));
#ifdef _WIN32
    assert(!_chdir(".."));
#else
    assert(!chdir(".."));
#endif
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
