/* Serial console placeholder for Byle.
 *
 * The Beken CLI component is not available. Commands are not registered yet;
 * diagnostics remain on the PA6 log stream. The product app tolerates a
 * console that starts successfully but exposes no commands. */
#include "xiaotai_console.h"

#include "xiaotai_log.h"

#define TAG "xiaotai_console"

int xiaotai_console_start(void)
{
    BK_LOGI(TAG, "console commands unavailable on Byle (log stream only)\n");
    return 0;
}
