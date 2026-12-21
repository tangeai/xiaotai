// SPDX-License-Identifier: MIT
#include "identity_binding_fixture.h"
#include "first_identity.h"

const identity_binding_fixture_t identity_binding_fixture = {
    .hold = first_identity_hold, .release = first_identity_release,
    .read = first_identity_read, .install = first_identity_install, .check = first_identity_check,
};
