// SPDX-License-Identifier: MIT
#pragma once
/* Build options of the desk business (xiaotai/config.h explains the scheme).
 * Private to core/desk: nothing outside it depends on these values. On ESP-IDF
 * they come from this component's Kconfig; elsewhere the defaults below apply,
 * and a host test overrides one on the compiler command line. */
#include "xiaotai/config.h"

/* Devices, and WeChat contacts, kept from the contacts book (16..64). Kconfig
 * default: 64 with external RAM, 16 without. */
#ifdef CONFIG_XIAOTAI_DESK_CONTACTS_MAX
#define XIAOTAI_DESK_CONTACTS_MAX CONFIG_XIAOTAI_DESK_CONTACTS_MAX
#else
#define XIAOTAI_DESK_CONTACTS_MAX 64
#endif
_Static_assert(XIAOTAI_DESK_CONTACTS_MAX >= 16 && XIAOTAI_DESK_CONTACTS_MAX <= 64,
               "XIAOTAI_DESK_CONTACTS_MAX is 16..64, as in Kconfig");
