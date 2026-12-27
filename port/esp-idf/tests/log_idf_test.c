// SPDX-License-Identifier: MIT
#include <assert.h>
#include <string.h>
#include "esp_log.h"
#include "xiaotai/port/log.h"

static esp_log_level_t wifi, platform;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    /* IDF clears per-tag overrides when the global threshold changes. */
    if (!strcmp(tag, "*")) wifi = platform = level;
    if (!strcmp(tag, "eh_wifi")) wifi = level;
    if (!strcmp(tag, "i2s_platform")) platform = level;
}

uint8_t xiaotai_log_level(void) { return XIAOTAI_LOG_LEVEL_DEBUG; }
xiaotai_err_t xiaotai_log_set_level(uint8_t level) { (void)level; return XIAOTAI_OK; }

int main(void)
{
    /* Even before application glue starts or loads settings. */
    assert(wifi == ESP_LOG_WARN && platform == ESP_LOG_ERROR);
    xiaotai_log_start();
    assert(wifi == ESP_LOG_WARN && platform == ESP_LOG_ERROR);
    for (unsigned level = ESP_LOG_NONE; level <= ESP_LOG_DEBUG; ++level) {
        assert(xiaotai_log_set_system_level(level) == XIAOTAI_OK);
        assert(wifi == (level < ESP_LOG_WARN ? level : ESP_LOG_WARN));
        assert(platform == (level < ESP_LOG_ERROR ? level : ESP_LOG_ERROR));
    }
    assert(xiaotai_log_set_system_level(5) == XIAOTAI_ERR_INVALID_ARG);
    assert(wifi == ESP_LOG_WARN && platform == ESP_LOG_ERROR);
    return 0;
}
