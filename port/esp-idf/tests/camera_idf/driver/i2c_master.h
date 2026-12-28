// SPDX-License-Identifier: MIT
#pragma once
#include "../../dsi_idf/driver/i2c_master.h"
esp_err_t i2c_master_get_bus_handle(int port, i2c_master_bus_handle_t *out);
