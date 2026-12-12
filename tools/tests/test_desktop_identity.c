#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "desktop_thing_identity.h"

int main(void)
{
    desktop_thing_identity_t saved = {.mac = "02:00:00:00:00:01", .id = "device", .key = "secret"};
    desktop_thing_identity_t read = {0};
    const size_t legacy_size = offsetof(desktop_thing_identity_t, pending_client);
    assert(desktop_identity_decode(&read, &saved, legacy_size));
    assert(strcmp(read.id, "device") == 0 && !read.pending_token[0]);

    strcpy(saved.pending_client, "temporary");
    strcpy(saved.pending_token, "token");
    assert(desktop_identity_decode(&read, &saved, sizeof(saved)) && !read.broker_confirmed);
    saved.broker_confirmed = 1;
    assert(desktop_identity_decode(&read, &saved, sizeof(saved)) && read.broker_confirmed == 1);
    assert(strcmp(read.pending_token, "token") == 0);

    strcpy(saved.rtc_client,"board-client");
    assert(desktop_identity_decode(&read,&saved,offsetof(desktop_thing_identity_t, rtc_client)));
    assert(!read.rtc_client[0] && read.broker_confirmed);
    assert(desktop_identity_decode(&read,&saved,sizeof(saved)) && !strcmp(read.rtc_client,"board-client"));
    const desktop_thing_identity_t prior = read;
    saved.pending_client[0] = '\0';
    assert(!desktop_identity_decode(&read, &saved, sizeof(saved)));
    assert(!desktop_identity_decode(&read, &saved, legacy_size - 1));
    assert(memcmp(&read, &prior, sizeof(read)) == 0);
    return 0;
}
