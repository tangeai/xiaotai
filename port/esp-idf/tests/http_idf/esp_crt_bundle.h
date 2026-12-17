// SPDX-License-Identifier: MIT
/* Host stand-in: the certificate bundle hook only has to be recognisable. */
#pragma once
#include "esp_http_client.h"
esp_err_t esp_crt_bundle_attach(void *conf);
