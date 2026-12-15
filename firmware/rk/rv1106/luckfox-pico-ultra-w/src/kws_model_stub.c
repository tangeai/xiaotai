/* Touch-only build: no wake-word worker, PCM subscription or saved preference. */
#include "app_wakeword.h"
#include "services/wakeword_store.h"

#include <errno.h>

int app_wakeword_init(const char *state_dir)
{
    (void)state_dir;
    return 0;
}

void app_wakeword_shutdown(void) {}

int app_wakeword_set_sensitivity(int level)
{
    if (level < APP_WAKEWORD_SENSITIVITY_OFF || level > APP_WAKEWORD_SENSITIVITY_LOW)
        return -EINVAL;
    return level == APP_WAKEWORD_SENSITIVITY_OFF ? 0 : -ENOTSUP;
}

int app_wakeword_set_enabled(int enabled)
{
    if (enabled != 0 && enabled != 1)
        return -EINVAL;
    return enabled ? -ENOTSUP : 0;
}

void app_wakeword_set_context(int online, int bound, int idle)
{
    (void)online;
    (void)bound;
    (void)idle;
}

void app_wakeword_invalidate_binding(void) {}

int app_wakeword_prepare_binding(int dirfd)
{
    int durable=0,has_choice;
    return revoke_wake_choice(dirfd,&durable,&has_choice);
}
void app_wakeword_binding_authenticated(void) {}

void app_wakeword_snapshot(AppWakewordSnapshot *out)
{
    if (out)
        *out = (AppWakewordSnapshot){.state = APP_WAKEWORD_OFF};
}
