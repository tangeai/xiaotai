// SPDX-License-Identifier: MIT
#include "peripherals.h"
#include <errno.h>

__attribute__((visibility("default")))
int xt_board_peripherals_v3(xt_device_ops_t *ops,size_t bytes)
{
    if (!ops || bytes!=sizeof(*ops)) return -EINVAL;
    *ops=(xt_device_ops_t){.av=*xt_port_av(),.begin=xt_port_scaler_open,
        .fit=xt_port_scaler_fit,.end=xt_port_scaler_close};
    return 0;
}
