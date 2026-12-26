// SPDX-License-Identifier: MIT
#include "companion_actions.h"

void companion_wipe(void *ptr, size_t len)
{
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    if (!p) return;
    while (len--) *p++ = 0U;
}

xiaotai_err_t companion_post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted,
                                    const xiaotai_ui_room_invite_t *invite)
{
    xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = (uint16_t)sizeof(req),
        .action = action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    if (invite) req.invite = *invite;
    const xiaotai_err_t err = xiaotai_ui_post(&req);
    companion_wipe(&req.invite, sizeof req.invite);
    return err;
}
