// SPDX-License-Identifier: MIT
/* xiaotai/drivers/echo_canceller.h without a canceller in the build: the
 * firmware project does not pin espressif/esp-sr. */
#include "xiaotai/drivers/echo_canceller.h"

bool xiaotai_echo_canceller_available(void) { return false; }

xiaotai_err_t xiaotai_echo_canceller_create(const xiaotai_echo_canceller_config_t *config,
                                            xiaotai_echo_canceller_t **out)
{
    (void)config;
    if (out) *out = NULL;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

size_t xiaotai_echo_canceller_chunk(const xiaotai_echo_canceller_t *canceller)
{
    (void)canceller;
    return 0;
}

xiaotai_err_t xiaotai_echo_canceller_process(xiaotai_echo_canceller_t *canceller, const int16_t *mic,
                                             const int16_t *reference, int16_t *out)
{
    (void)canceller;
    (void)mic;
    (void)reference;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_echo_canceller_destroy(xiaotai_echo_canceller_t *canceller) { (void)canceller; }
