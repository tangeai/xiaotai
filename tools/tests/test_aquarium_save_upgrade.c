#include <assert.h>
#include <string.h>
#include "nvs.h"
#include "starter_aquarium_save.h"
#include "xiaotai_aquarium.h"

#define SCRIPT_NAMESPACE "scriptdual"
#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define ESP_LOGI(...) ((void)0)
enum { SCRIPT_ROUTES = 2, pdTRUE = 1, LUA_SAVE = 1, LEGACY_SAVE };
typedef struct { char id[XAP_ID_SIZE]; int32_t words[XAP_SAVE_WORDS]; } script_save_t;
typedef struct { char id[XAP_ID_SIZE]; uint64_t deadline; } script_save_request_t;
typedef struct {
    script_save_request_t request;
    script_save_t save;
    esp_err_t status;
} script_save_reply_t;

static esp_err_t (*s_seed_save)(const char *, int32_t *) = starter_aquarium_seed_save;

static const char id[XAP_ID_SIZE] = "aquarm";
static script_save_t lua_save, staged;
static size_t lua_size;
static uint8_t state1[AQUARIUM_SAVE_MAX], scene[AQUARIUM_SAVE_MAX];
static size_t state1_size, scene_size;
static esp_err_t lua_read_error, legacy_read_error, set_error, commit_error;
static bool foreign_type, writer_busy, write_locked;
static unsigned reads, writes, commits;
static script_save_reply_t result;
static int s_save_reads, s_save_replies;

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle)
{
    if (!strcmp(name, SCRIPT_NAMESPACE)) {
        if (mode == NVS_READONLY && !lua_size && !foreign_type && lua_read_error == ESP_OK)
            return ESP_ERR_NVS_NOT_FOUND;
        *handle = LUA_SAVE;
    } else {
        assert(!strcmp(name, "aquarium") && mode == NVS_READONLY);
        if (!state1_size && !scene_size) return ESP_ERR_NVS_NOT_FOUND;
        *handle = LEGACY_SAVE;
    }
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(handle == LUA_SAVE || handle == LEGACY_SAVE);
}

esp_err_t nvs_find_key(nvs_handle_t handle, const char *key, void *type)
{
    assert(handle == LUA_SAVE && !type);
    return foreign_type && !strcmp(key, "s_aquarm") ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size)
{
    const void *value;
    size_t length;
    if (handle == LUA_SAVE) {
        if (strcmp(key, "s_aquarm")) return ESP_ERR_NVS_NOT_FOUND;
        if (lua_read_error != ESP_OK) return lua_read_error;
        value = &lua_save;
        length = lua_size;
    } else {
        assert(handle == LEGACY_SAVE);
        ++reads;
        if (legacy_read_error != ESP_OK) return legacy_read_error;
        assert(!strcmp(key, "state1") || !strcmp(key, "scene"));
        const bool newer = !strcmp(key, "state1");
        value = newer ? state1 : scene;
        length = newer ? state1_size : scene_size;
    }
    if (!length) return ESP_ERR_NVS_NOT_FOUND;
    if (length > *size) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, value, length);
    *size = length;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size)
{
    assert(handle == LUA_SAVE && !strcmp(key, "s_aquarm") && size == sizeof(staged));
    assert(!lua_size && !foreign_type && write_locked);
    ++writes;
    if (set_error != ESP_OK) return set_error;
    memcpy(&staged, data, size);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == LUA_SAVE);
    ++commits;
    if (commit_error != ESP_OK) return commit_error;
    lua_save = staged;
    lua_size = sizeof(lua_save);
    return ESP_OK;
}

static bool esp_task_stack_is_sane_cache_disabled(void) { return true; }
static bool esp_ptr_internal(const void *value) { return value != NULL; }
static bool config_store_write_begin(void)
{
    assert(!write_locked);
    return write_locked = !writer_busy;
}
static void config_store_write_end(void)
{
    assert(write_locked);
    write_locked = false;
}
static bool flush_script_saves(void) { return true; }
static uint64_t now_us(void *unused) { return 1; }
static char opened_id[XAP_ID_SIZE];

static int xQueueReceive(int queue, script_save_request_t *request, unsigned ticks)
{
    assert(queue == s_save_reads && ticks == 0);
    memcpy(request->id, opened_id, sizeof(opened_id));
    request->deadline = 100;
    return pdTRUE;
}

static void xQueueOverwrite(int queue, const script_save_reply_t *reply)
{
    assert(queue == s_save_replies);
    result = *reply;
}

/* PRODUCTION_SAVE_PATH */

static void open_app(const char *app_id, esp_err_t status)
{
    memcpy(opened_id, app_id, sizeof(opened_id));
    assert(service_script_saves());
    assert(result.status == status);
    assert(!write_locked);
}

static void set_existing_save(int32_t progress, int32_t age, int32_t palette, int32_t unused)
{
    lua_save = (script_save_t){.words = {progress, age, palette, unused}};
    memcpy(lua_save.id, id, sizeof(id));
    lua_size = sizeof(lua_save);
}

static void expect_words(int32_t progress, int32_t age, int32_t palette, int32_t unused)
{
    const int32_t expected[] = {progress, age, palette, unused};
    assert(!memcmp(result.save.id, id, sizeof(id)));
    assert(!memcmp(result.save.words, expected, sizeof(expected)));
}

int main(void)
{
    aquarium_scene_t tank;
    aquarium_default_scene(&tank, "old-fish", 10);
    aquarium_progress_t progress = {
        .layout_seed = 123, .grass_seconds = 4 * 86400 + 10, .checkpoint_epoch = 1796860800,
        .eaten = 42, .light_minute = 720, .automatic_layout = true,
    };
    int bytes = aquarium_save_encode(&tank, &progress, state1, sizeof(state1));
    assert(bytes > 0);
    state1_size = (size_t)bytes;
    uint8_t original[AQUARIUM_SAVE_MAX];
    memcpy(original, state1, sizeof(original));

    /* A valid Lua save wins, even when its four words are all zero. */
    set_existing_save(0, 0, 0, 0);
    open_app(id, ESP_OK);
    expect_words(0, 0, 0, 0);
    set_existing_save(23, 777, 3, -8);
    open_app(id, ESP_OK);
    expect_words(23, 777, 3, -8);
    assert(!reads && !writes);

    /* Unknown or malformed destination state cannot authorize replacement. */
    --lua_size;
    open_app(id, ESP_ERR_INVALID_CRC);
    ++lua_size;
    lua_save.id[0] = 'x';
    open_app(id, ESP_ERR_INVALID_CRC);
    lua_size = 0;
    foreign_type = true;
    open_app(id, ESP_ERR_INVALID_CRC);
    foreign_type = false;
    lua_read_error = ESP_ERR_TIMEOUT;
    open_app(id, ESP_ERR_TIMEOUT);
    lua_read_error = ESP_OK;
    open_app("blocks", ESP_ERR_NVS_NOT_FOUND);
    assert(!reads && !writes);

    /* A read or write failure never starts Lua with empty or half-saved words. */
    legacy_read_error = ESP_ERR_TIMEOUT;
    open_app(id, ESP_ERR_TIMEOUT);
    legacy_read_error = ESP_OK;
    writer_busy = true;
    open_app(id, ESP_ERR_INVALID_STATE);
    writer_busy = false;
    set_error = ESP_ERR_TIMEOUT;
    open_app(id, ESP_ERR_TIMEOUT);
    set_error = ESP_OK;
    commit_error = ESP_ERR_TIMEOUT;
    open_app(id, ESP_ERR_TIMEOUT);
    commit_error = ESP_OK;
    assert(!lua_size && writes == 2 && commits == 1);

    open_app(id, ESP_OK);
    expect_words(42, 345610, 0, 0);
    open_app(id, ESP_OK);
    expect_words(42, 345610, 0, 0);
    assert(writes == 3 && commits == 2 && !memcmp(state1, original, sizeof(original)));

    /* Rolling back to native firmware can still decode and update its save.
     * A subsequent upgrade must keep the separate Lua progress. */
    aquarium_scene_t restored;
    aquarium_progress_t restored_progress;
    assert(aquarium_save_decode(&restored, &restored_progress, state1, state1_size));
    assert(restored_progress.eaten == 42 && restored.background == tank.background);
    restored_progress.eaten = 60;
    restored_progress.grass_seconds = 14 * 86400;
    assert(aquarium_save_encode(&restored, &restored_progress, state1, sizeof(state1)) == bytes);
    set_existing_save(43, 345612, 2, 0);
    open_app(id, ESP_OK);
    expect_words(43, 345612, 2, 0);
    assert(writes == 3);

    /* A separate first upgrade clamps native maximum age to the Lua limit. */
    lua_size = 0;
    open_app(id, ESP_OK);
    expect_words(60, 864000, 0, 0);
    assert(writes == 4 && commits == 3);

    /* Early AQS1 contains no counters. Corruption or absence adds no record. */
    lua_size = 0;
    scene_size = (size_t)aquarium_scene_encode(&tank, scene, sizeof(scene));
    assert(scene_size > 0 && aquarium_scene_decode(&restored, scene, scene_size));
    state1[0] ^= 1;
    open_app(id, ESP_ERR_NVS_NOT_FOUND);
    assert(state1[0] == ('A' ^ 1));
    state1_size = sizeof(state1) + 1;
    open_app(id, ESP_ERR_NVS_NOT_FOUND);
    state1_size = 0;
    open_app(id, ESP_ERR_NVS_NOT_FOUND);
    assert(aquarium_scene_decode(&restored, scene, scene_size));
    scene_size = 0;
    open_app(id, ESP_ERR_NVS_NOT_FOUND);
    assert(!lua_size && writes == 4);
}
