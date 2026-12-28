// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/echo_canceller.h"
#include "xiaotai_mem_host.h"
#include <assert.h>

int main(void)
{
    assert(xiaotai_echo_canceller_available());
    xiaotai_echo_canceller_config_t cfg = {.rate_hz = 16000};
    xiaotai_echo_canceller_t *c;
    assert(!xiaotai_echo_canceller_create(&cfg, &c));
    assert(xiaotai_echo_canceller_chunk(c) == 512);
    int16_t mic[512] = {80}, ref[512] = {10};
    assert(!xiaotai_echo_canceller_process(c, mic, ref, mic));
    assert(mic[0] == 70);
    xiaotai_echo_canceller_destroy(c);
    assert(!xiaotai_mem_host_outstanding());
    return 0;
}
