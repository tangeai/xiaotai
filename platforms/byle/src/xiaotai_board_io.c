/* Board indicator and button GPIO for the ACE86S baseboard.
 *
 * The baseboard V3 schematic has not been registered in the repository yet,
 * so no pin is hardcoded here. The indicator is a no-op and the single key
 * reads as released; both are explicit TODOs for the hardware bring-up pass.
 * Wake (KWS) remains the primary interaction until the key pin is confirmed. */
#include "board_indicator.h"
#include "board_button.h"

#include "byle_compat.h"
#include "xiaotai_log.h"

#define TAG "xiaotai_board_io"

int xiaotai_board_indicator_init(void)
{
    BK_LOGW(TAG, "indicator GPIO not registered; LED disabled (TODO)\n");
    return 0;
}

int xiaotai_board_indicator_set(bool red, bool green)
{
    (void)red;
    (void)green;
    return 0;
}

int xiaotai_board_button_init(void)
{
    BK_LOGW(TAG, "key GPIO not registered; single key reads released (TODO)\n");
    return 0;
}

bool xiaotai_board_key_released(unsigned index)
{
    (void)index;
    return true;
}
