// SPDX-License-Identifier: MIT
#include "coprocessor_host.h"
#include "coprocessor_internal.h"
#include <stdbool.h>

static const host_coprocessor_t *device;
static uint32_t remaining_ms;
static bool ready;

void host_coprocessor_install(const host_coprocessor_t *sample)
{
    device = sample;
    remaining_ms = sample ? sample->ready_after_ms : 0;
    ready = false;
}

static xiaotai_err_t wait_ready(uint32_t ms, uint32_t *chip)
{
    if (!chip) return XIAOTAI_ERR_INVALID_ARG;
    if (!device) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (ms < remaining_ms) {
        remaining_ms -= ms;
        return XIAOTAI_ERR_TIMEOUT;
    }
    remaining_ms = 0;
    ready = true;
    *chip = device->chip_id;
    return XIAOTAI_OK;
}

static xiaotai_err_t identify(xiaotai_coprocessor_identity_t *out)
{
    xiaotai_err_t err = identity_validate(out);
    if (err) return err;
    if (!ready) return XIAOTAI_ERR_INVALID_STATE;
    if (device->read_error == XIAOTAI_ERR_INVALID_STATE) ready = false;
    if (device->read_error) return device->read_error;
    return identity_publish(out, device->project, device->version, device->platform,
                            device->protocol, device->elf_sha256);
}

const xiaotai_chip_cap_t *bus_coprocessor_query(void)
{
    static const xiaotai_coprocessor_ops_t ops = {wait_ready, identify};
    static const xiaotai_chip_cap_t cap = COPROCESSOR_CAP(ops);
    return device ? &cap : NULL;
}
