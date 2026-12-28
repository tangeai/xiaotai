// SPDX-License-Identifier: MIT
/* The standalone square panel replay has no loaded address book. */
#include "xiaotai/ui_contract.h"

xiaotai_err_t xiaotai_ui_contact_id(uint64_t generation, uint8_t channel, uint16_t index,
                                   xiaotai_ui_contact_id_t *out)
{
    (void)generation; (void)channel; (void)index; (void)out;
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_ui_find_contact(uint64_t generation, uint8_t channel,
                                     const xiaotai_ui_contact_id_t *id, uint16_t *out)
{
    (void)generation; (void)channel; (void)id; (void)out;
    return XIAOTAI_ERR_INVALID_STATE;
}
