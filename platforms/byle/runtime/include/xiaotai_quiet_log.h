#ifndef XIAOTAI_QUIET_LOG_H
#define XIAOTAI_QUIET_LOG_H
/* Output-only experiment. Leave media and diagnostic sampling switches alone. */
#if __has_include("xiaotai_page_diag_config.h")
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_QUIET_LOG
#define XIAOTAI_QUIET_LOG 0
#endif
#if XIAOTAI_QUIET_LOG
void xiaotai_quiet_boot_identity(void);
/* Blackbox end only; chunks form one line outside IRQ/playback. */
void xiaotai_quiet_summary_text(const char *text);
#endif
#endif
