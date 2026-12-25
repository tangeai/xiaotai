// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/gpio_expander_pca9557.h"
#include <assert.h>
#include <stddef.h>

typedef xiaotai_gpio_expander_pca9557_t expander_t;
typedef xiaotai_gpio_expander_pca9557_config_t config_t;
typedef xiaotai_err_t (*open_t)(const config_t *, expander_t **);
typedef xiaotai_err_t (*write_t)(expander_t *, uint8_t, bool);

_Static_assert(_Generic(&xiaotai_gpio_expander_pca9557_open, open_t: 1, default: 0), "open");
_Static_assert(_Generic(&xiaotai_gpio_expander_pca9557_write, write_t: 1, default: 0), "write");
_Static_assert(offsetof(config_t, bus) == 0, "shared bus");
_Static_assert(sizeof(((config_t *)0)->outputs) == 1 && sizeof(((config_t *)0)->levels) == 1,
               "one bit for each of the 8 lines");

int main(void)
{
    /* A panel select (active low), an amplifier (active high) and a supply
     * (active low) all start switched off. */
    const config_t config = {.address = 0x19, .outputs = 0x07, .levels = 0x05};
    assert(config.address >= 0x18 && config.address <= 0x1f);
    assert((config.levels & ~config.outputs) == 0);
    return 0;
}
