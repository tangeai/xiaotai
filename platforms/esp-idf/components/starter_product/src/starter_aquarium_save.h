#ifndef STARTER_AQUARIUM_SAVE_H
#define STARTER_AQUARIUM_SAVE_H

#include "esp_err.h"
#include "xiaotai_script_app.h"

esp_err_t starter_aquarium_seed_save(const char id[XAP_ID_SIZE], int32_t words[XAP_SAVE_WORDS]);

#endif
