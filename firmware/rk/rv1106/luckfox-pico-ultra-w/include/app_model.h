#ifndef APP_MODEL_H
#define APP_MODEL_H
#include "app_ui_model.h"
int app_model_start(const char *state_directory);
int app_model_prepare_identity_save(void);
void app_model_stop(void);
void app_model_phase(AppUiPhase phase, const char *status, const char *error);
void app_model_runtime_reset(void);
#endif
