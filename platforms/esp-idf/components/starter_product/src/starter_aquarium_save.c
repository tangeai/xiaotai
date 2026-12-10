#include "starter_aquarium_save.h"

#include <string.h>
#include "nvs.h"
#include "xiaotai_aquarium.h"

esp_err_t starter_aquarium_seed_save(const char id[XAP_ID_SIZE], int32_t words[XAP_SAVE_WORDS])
{
    if (memcmp(id, "aquarm", XAP_ID_SIZE)) return ESP_ERR_NVS_NOT_FOUND;

    nvs_handle_t handle;
    esp_err_t status = nvs_open("aquarium", NVS_READONLY, &handle);
    if (status != ESP_OK) return status;

    uint8_t bytes[AQUARIUM_SAVE_MAX];
    size_t size = sizeof(bytes);
    status = nvs_get_blob(handle, "state1", bytes, &size);
    nvs_close(handle);
    if (status == ESP_ERR_NVS_INVALID_LENGTH || status == ESP_ERR_NVS_TYPE_MISMATCH)
        return ESP_ERR_NVS_NOT_FOUND;
    if (status != ESP_OK) return status;

    aquarium_scene_t scene;
    aquarium_progress_t progress;
    if (!aquarium_save_decode(&scene, &progress, bytes, size)) return ESP_ERR_NVS_NOT_FOUND;

    /* aquarm stores consumed food (0..60) and running seconds (0..10 days).
     * AQS1 scene-only saves, native geometry, lighting and fish identity have
     * no corresponding save fields. Leave the palette and reserved word at 0. */
    const uint32_t max_age_seconds = 10U * 86400U;
    words[0] = progress.eaten; /* The AQP1 decoder already enforces 0..60. */
    words[1] = progress.grass_seconds < max_age_seconds ? progress.grass_seconds : max_age_seconds;
    return ESP_OK;
}
