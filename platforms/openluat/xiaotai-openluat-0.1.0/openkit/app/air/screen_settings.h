#pragma once
#include "tirtc_ui.h"

/* Loaded by the application owner before the GUI starts. The callback
 * stages RAM only. File I/O belongs to the idle application loop. */
void air_screen_load(void);
void air_screen_restore(tirtc_ui_state_t *out);
int air_screen_change(const tirtc_ui_action_t *action);
void air_screen_poll(uint32_t now);
