// SPDX-License-Identifier: MIT
#include "port_conformance.h"
#include "xiaotai/port/gpio.h"
#ifdef XIAOTAI_BEKEN_HOST_TEST
#include "bus_bk.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"
#else
#include "byle_gpio.h"
#endif

int main(void)
{
    const port_requirement_t required[] = {
        {XIAOTAI_CHIP_GPIO, 1, XIAOTAI_GPIO_PULL, NULL},
#ifdef XIAOTAI_BEKEN_HOST_TEST
        {XIAOTAI_CHIP_PCM, 0, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK, NULL},
        {XIAOTAI_CHIP_CAMERA, 0, XIAOTAI_CAMERA_CAPTURE, NULL},
#endif
    };
    return port_conformance(xiaotai_chip_query, required, sizeof(required) / sizeof(*required));
}
