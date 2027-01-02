// SPDX-License-Identifier: MIT
#pragma once
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, unsigned stack,
                                    void *arg, unsigned priority, void *handle, int core, unsigned caps);
void vTaskDeleteWithCaps(void *task);
