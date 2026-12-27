// SPDX-License-Identifier: MIT
#include "live_start_fixture.h"
#include "live_internal.h"

const live_start_fixture_t live_start_fixture = {
    .net_connected = xiaotai_live_net_connected,
    .set_contacts = xiaotai_live_set_contacts,
};
