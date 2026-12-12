#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "aquarium_assets.h"
#include "desktop_devices.h"
#include "desktop_network.h"
#include "xiaotai_scene2d.h"
#include "xiaotai_script_engine.h"

enum {
    SCALE = 2,
    WIDTH = LUA_APP_WIDTH * SCALE,
    CANVAS_HEIGHT = LUA_APP_HEIGHT * SCALE,
    HEADER = 35,
    FOOTER = 88,
    HEIGHT = HEADER + CANVAS_HEIGHT + FOOTER,
    DEVICE_TOP = HEADER + CANVAS_HEIGHT + 8,
    DEVICE_ROW = 24,
    CALL_BUTTON_LEFT = 410,
    CALL_BUTTON_WIDTH = 64,
};

typedef struct {
    script_engine_t business, renderer;
    lua_app_checkpoint_t checkpoint;
    lua_app_frame_t frame;
    int32_t saved[LUA_APP_SAVE_WORDS];
    script_host_pointer_t pointer;
    script_host_input_queue_t touch;
    scene2d_fb_t canvas;
    uint16_t pixels[LUA_APP_WIDTH * LUA_APP_HEIGHT];
    char *save_path;
    unsigned held_frames;
    bool dirty;
} aquarium_t;

static uint64_t clock_us(void *context)
{
    (void)context;
    return SDL_GetTicksNS() / 1000;
}

static lua_app_result_t aquarium_open_role(script_engine_t *engine, lua_app_package_t package,
                                           lua_app_checkpoint_role_t role,
                                           const uint8_t *chunk, size_t size)
{
    package.source = (const char *)chunk;
    package.length = size;
    package.expanded_length = 0;
    package.builtin_bytecode = true;
    engine->checkpoint_role = role;
    return script_engine_open(engine, &package, clock_us, NULL, NULL, NULL);
}

static lua_app_result_t aquarium_ensure_role(script_engine_t *engine, lua_app_checkpoint_role_t role)
{
    if (engine->lua.vm) return LUA_APP_OK;
    script_engine_close(engine);
    lua_app_package_t package;
    if (!script_host_parse(&package, aquarium_package, sizeof(aquarium_package))) return LUA_APP_INVALID;
    return role == LUA_APP_CHECKPOINT_BUSINESS ?
        aquarium_open_role(engine, package, role, aquarium_business, sizeof(aquarium_business)) :
        aquarium_open_role(engine, package, role, aquarium_render, sizeof(aquarium_render));
}

static void aquarium_load_save(aquarium_t *aquarium)
{
    SDL_PathInfo info;
    if (!aquarium->save_path || !SDL_GetPathInfo(aquarium->save_path, &info) || info.size > 80) return;
    char *data = SDL_LoadFile(aquarium->save_path, NULL);
    if (!data) return;
    int32_t words[LUA_APP_SAVE_WORDS];
    const char *field = data;
    bool valid = true;
    for (unsigned i = 0; i < LUA_APP_SAVE_WORDS; ++i) {
        char *end = NULL;
        const long long value = SDL_strtoll(field, &end, 10);
        if (end == field || value < INT32_MIN || value > INT32_MAX ||
            (i + 1 < LUA_APP_SAVE_WORDS && !SDL_isspace((unsigned char)*end))) {
            valid = false;
            break;
        }
        words[i] = (int32_t)value;
        field = end;
    }
    while (SDL_isspace((unsigned char)*field)) ++field;
    if (valid && !*field && words[0] >= 0 && words[0] <= 60 &&
        words[1] >= 0 && words[1] <= 864000 && words[2] >= 0 && words[2] <= 3)
        SDL_memcpy(aquarium->saved, words, sizeof(words));
    SDL_free(data);
}

static void aquarium_open(aquarium_t *aquarium, bool persist, const char *test_profile)
{
    aquarium->checkpoint.version = LUA_APP_CHECKPOINT_VERSION;
    scene2d_fb_init(&aquarium->canvas, aquarium->pixels, NULL, LUA_APP_WIDTH, LUA_APP_HEIGHT, false);
    if (persist) {
        char *directory = test_profile ? SDL_strdup(test_profile) : SDL_GetPrefPath("Tange", "XiaoTai Desktop");
        if (directory && *directory) {
            const char last = directory[SDL_strlen(directory) - 1];
            SDL_asprintf(&aquarium->save_path, "%s%saquarium-save", directory,
                         last == '/' || last == '\\' ? "" : "/");
        }
        SDL_free(directory);
        aquarium_load_save(aquarium);
    }
}

static void aquarium_close(aquarium_t *aquarium)
{
    script_engine_close(&aquarium->renderer);
    script_engine_close(&aquarium->business);
    SDL_free(aquarium->save_path);
    aquarium->save_path = NULL;
}

static void aquarium_save(aquarium_t *aquarium)
{
    if (!aquarium->dirty || !aquarium->save_path) return;
    char *temporary = NULL;
    if (SDL_asprintf(&temporary, "%s.%08x.tmp", aquarium->save_path, SDL_rand_bits()) < 0) return;
    char data[80];
    const int size = SDL_snprintf(data, sizeof(data), "%d %d %d %d\n",
        aquarium->saved[0], aquarium->saved[1], aquarium->saved[2], aquarium->saved[3]);
    if (size > 0 && SDL_SaveFile(temporary, data, (size_t)size) &&
        SDL_RenamePath(temporary, aquarium->save_path)) {
        aquarium->dirty = false;
    } else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Save aquarium: %s", SDL_GetError());
        SDL_RemovePath(temporary);
    }
    SDL_free(temporary);
}

static bool aquarium_tick(aquarium_t *aquarium, int32_t elapsed_ms,
                          const desktop_devices_t *devices)
{
    lua_app_input_t input = {
        .ms = elapsed_ms, .x = -1, .y = -1,
        .width = LUA_APP_WIDTH, .height = LUA_APP_HEIGHT,
        .physical_width = WIDTH, .physical_height = CANVAS_HEIGHT,
        .capabilities = SCRIPT_HOST_EVENTS, .lifecycle = SCRIPT_RESUME,
    };
    if (devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN &&
        devices->info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_OPEN) {
        input.capabilities |= SCRIPT_HOST_AUDIO;
    }
    script_host_input_queue_t pending = aquarium->touch;
    script_host_touch_t event;
    if (script_host_take_touch(&pending, &event)) {
        input.gesture = event.kind;
        input.pointer_x = event.x;
        input.pointer_y = event.y;
        input.pointer = event.id;
        if (event.click) {
            input.x = event.x;
            input.y = event.y;
        }
    }
    lua_app_checkpoint_t proposal;
    lua_app_frame_t effects, frame;
    script_frame_timing_t timing;
    const uint64_t deadline = clock_us(NULL) + SCRIPT_PUBLISH_US;
    lua_app_result_t result = aquarium_ensure_role(&aquarium->business, LUA_APP_CHECKPOINT_BUSINESS);
    if (result == LUA_APP_OK)
        result = script_engine_checkpoint_step(&aquarium->business, &input,
            aquarium->saved, &aquarium->checkpoint, &proposal, &effects, deadline, &timing);
    if (result == LUA_APP_OK)
        result = aquarium_ensure_role(&aquarium->renderer, LUA_APP_CHECKPOINT_RENDER);
    if (result == LUA_APP_OK)
        result = script_engine_checkpoint_step(&aquarium->renderer, &input,
            effects.state, &proposal, NULL, &frame, deadline, &timing);
    if (result == LUA_APP_EXPIRED || result == LUA_APP_TIME || result == LUA_APP_CPU_TIME) {
        if (++aquarium->held_frames <= SCRIPT_FRAME_HOLD_LIMIT) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Holding aquarium frame: %s", lua_app_result_name(result));
            return true;
        }
    }
    if (result != LUA_APP_OK)
        return SDL_SetError("Aquarium frame: %s", lua_app_result_name(result));
    aquarium->held_frames = 0;
    aquarium->touch = pending;
    aquarium->checkpoint = proposal;
    aquarium->frame = frame;
    if (SDL_memcmp(aquarium->saved, effects.state, sizeof(aquarium->saved))) {
        SDL_memcpy(aquarium->saved, effects.state, sizeof(aquarium->saved));
        aquarium->dirty = true;
    }
    scene2d_fb_render_full(&aquarium->canvas, &aquarium->frame);
    return true;
}

static unsigned aquarium_pointer(aquarium_t *aquarium, unsigned gesture, int x, int y)
{
    const bool in_canvas = x >= 0 && x < WIDTH && y >= HEADER && y < DEVICE_TOP - 8;
    const int row = (y - DEVICE_TOP) / DEVICE_ROW;
    const bool in_devices = x >= 0 && x < WIDTH && y >= DEVICE_TOP && row < DESKTOP_DEVICE_COUNT;
    const bool in_call_control = y >= 0 && y < HEADER && x >= CALL_BUTTON_LEFT && x < WIDTH;
    const unsigned target = in_canvas ? 1 : in_devices ? (unsigned)row + 2 :
        in_call_control ? (unsigned)(x - CALL_BUTTON_LEFT) / CALL_BUTTON_WIDTH + 5 : 0;
    const int canvas_x = x / SCALE, canvas_y = (y - HEADER) / SCALE;
    const unsigned clicked = script_host_pointer(&aquarium->pointer, gesture, 1, canvas_x, canvas_y, target);
    if (in_canvas || gesture == SCRIPT_TOUCH_CANCEL)
        script_host_push_touch(&aquarium->touch, (script_host_touch_t){
            .kind = gesture, .id = 1, .x = canvas_x, .y = canvas_y, .click = clicked == 1,
        });
    return clicked;
}

static void draw_header(SDL_Renderer *renderer, const desktop_network_view_t *network)
{
    if (!network) {
        SDL_RenderDebugText(renderer, 12, 13, "XiaoTai Aquarium  |  Click to feed  |  R: Refresh devices");
    } else if (network->offer_generation) {
        SDL_RenderDebugTextFormat(renderer, 12, 7, "Device call: %.34s", network->caller);
        if (!network->audio_available)
            SDL_RenderDebugText(renderer, 12, 20, "Allow microphone access and connect audio");
        SDL_RenderDebugText(renderer, CALL_BUTTON_LEFT, 13, "Accept  Reject");
    } else if (network->call == XIAOTAI_STATE_CALL_CONNECTING || network->call == XIAOTAI_STATE_CALL_ACTIVE) {
        SDL_RenderDebugText(renderer, 12, 13,
            network->call == XIAOTAI_STATE_CALL_ACTIVE ? "Device voice call" : "Connecting device voice call");
        SDL_RenderDebugText(renderer, CALL_BUTTON_LEFT + 2 * CALL_BUTTON_WIDTH, 13, "Hang up");
    } else if (network->code_remaining) {
        SDL_RenderDebugTextFormat(renderer, 12, 13, "Bind at xiaotai.chat: %s (%u s)",
                                  network->code, network->code_remaining);
    } else if (network->binding == XIAOTAI_BINDING_ONLINE && network->pairing_pending &&
               network->call == XIAOTAI_STATE_WAITING) {
        SDL_RenderDebugText(renderer, 12, 7, network->error == DESKTOP_BINDING_STORAGE ?
            "Could not save pairing confirmation" : "Online. Pairing result unconfirmed.");
        SDL_RenderDebugText(renderer, 12, 20, "B: Retry pairing    C: Confirm pairing app showed success");
    } else {
        const char *state = "Connecting to XiaoTai";
        if (network->binding == XIAOTAI_BINDING_ONLINE) state = "XiaoTai online";
        if (network->binding == XIAOTAI_BINDING_FAILED) {
            state = network->retrying ? "Service unavailable. Retrying..." : "Unable to initialize Thing Connect";
            if (network->error == DESKTOP_BINDING_STORAGE) state = "Protected identity unavailable. Retrying...";
            if (network->error == DESKTOP_BINDING_EXPIRED) state = "Binding code expired. Requesting a new code...";
            if (network->error == DESKTOP_BINDING_GRANT_INTERRUPTED) state = "Binding interrupted. Retrying...";
        }
        if (network->call == XIAOTAI_STATE_CALL_ENDING) state = "Ending device voice call";
        SDL_RenderDebugText(renderer, 12, 13, state);
    }
}

static bool draw(SDL_Renderer *renderer, SDL_Texture *texture, const aquarium_t *aquarium,
                 const desktop_devices_t *devices, const desktop_network_view_t *network)
{
    const SDL_FRect view = {0, HEADER, WIDTH, CANVAS_HEIGHT};
    if (!SDL_UpdateTexture(texture, NULL, aquarium->pixels, LUA_APP_WIDTH * sizeof(uint16_t)) ||
        !SDL_SetRenderDrawColor(renderer, 13, 27, 35, 255) || !SDL_RenderClear(renderer) ||
        !SDL_RenderTexture(renderer, texture, NULL, &view)) return false;
    SDL_SetRenderDrawColor(renderer, 233, 245, 241, 255);
    draw_header(renderer, network);
    for (unsigned i = 0; i < aquarium->frame.text_count; ++i) {
        const uint32_t color = aquarium->frame.texts[i].color;
        SDL_SetRenderDrawColor(renderer, color >> 16, color >> 8, color, 255);
        SDL_RenderDebugText(renderer, aquarium->frame.texts[i].x * SCALE,
            HEADER + aquarium->frame.texts[i].y * SCALE, aquarium->frame.texts[i].text);
    }
    static const char *labels[] = {"Microphone", "Speaker", "Camera (optional)"};
    for (unsigned i = 0; i < DESKTOP_DEVICE_COUNT; ++i) {
        SDL_FRect row = {8, DEVICE_TOP + i * DEVICE_ROW, WIDTH - 16, 20};
        SDL_SetRenderDrawColor(renderer, 30, 54, 65, 255);
        SDL_RenderFillRect(renderer, &row);
        SDL_SetRenderDrawColor(renderer, 233, 245, 241, 255);
        SDL_RenderDebugTextFormat(renderer, 12, row.y + 6, "%s  %s  [%d]  %s%s", labels[i],
            desktop_device_status_name(devices->info[i].status), devices->info[i].count,
            devices->requested[i] ? "Stop test" : "Run test",
            i == DESKTOP_MICROPHONE && devices->capture && devices->captured_bytes ? "  PCM received" : "");
    }
    return SDL_RenderPresent(renderer);
}

static void exceed_test_frame_budget(void)
{
    SDL_Delay(12);
}

static bool smoke_hold(aquarium_t *aquarium, script_engine_t *role, int32_t elapsed,
                       const desktop_devices_t *devices)
{
    const lua_app_checkpoint_t checkpoint = aquarium->checkpoint;
    const lua_app_frame_t frame = aquarium->frame;
    const script_host_input_queue_t touch = aquarium->touch;
    int32_t saved[LUA_APP_SAVE_WORDS];
    SDL_memcpy(saved, aquarium->saved, sizeof(saved));
    role->leave_vm = exceed_test_frame_budget;
    const bool ticked = aquarium_tick(aquarium, elapsed, devices);
    role->leave_vm = NULL;
    return (ticked && aquarium->held_frames == 1 && !role->lua.vm &&
            SDL_memcmp(&aquarium->checkpoint, &checkpoint, sizeof(checkpoint)) == 0 &&
            SDL_memcmp(&aquarium->frame, &frame, sizeof(frame)) == 0 &&
            SDL_memcmp(&aquarium->touch, &touch, sizeof(touch)) == 0 &&
            SDL_memcmp(aquarium->saved, saved, sizeof(saved)) == 0) ||
           SDL_SetError("Aquarium published a timed-out frame or lost its pending input");
}

static bool smoke_test(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture)
{
    const desktop_devices_t devices = {0};
    if (!aquarium_tick(aquarium, 0, &devices) || !aquarium->frame.count) return false;
    const int32_t original_palette = aquarium->saved[2], original_growth = aquarium->saved[0];
    aquarium_pointer(aquarium, SCRIPT_TOUCH_DOWN, 16, HEADER + 16);
    aquarium_pointer(aquarium, SCRIPT_TOUCH_UP, 16, HEADER + 16);
    if (!aquarium_tick(aquarium, 30, &devices) ||
        !smoke_hold(aquarium, &aquarium->business, 60, &devices) ||
        !aquarium_tick(aquarium, 90, &devices)) return false;
    if (!aquarium->business.lua.vm || aquarium->saved[2] != (original_palette + 1) % 4)
        return SDL_SetError("Aquarium did not recover and apply pointer input");
    aquarium_pointer(aquarium, SCRIPT_TOUCH_DOWN, 116, HEADER + 160);
    aquarium_pointer(aquarium, SCRIPT_TOUCH_UP, 116, HEADER + 160);
    if (!aquarium_tick(aquarium, 120, &devices) ||
        !smoke_hold(aquarium, &aquarium->renderer, 150, &devices)) return false;
    for (int ms = 180; ms <= 3600; ms += 30)
        if (!aquarium_tick(aquarium, ms, &devices)) return false;
    if (!aquarium->renderer.lua.vm || aquarium->saved[0] != original_growth + 1)
        return SDL_SetError("Aquarium did not recover and consume exactly one pellet");
    SDL_Log("Aquarium retained both timed-out frames and consumed one pellet, saved growth=%d", aquarium->saved[0]);
    return draw(renderer, texture, aquarium, &devices, NULL);
}

static bool smoke_save(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture)
{
    char path[80];
    SDL_snprintf(path, sizeof(path), "aquarium-smoke-%llu.sav",
                 (unsigned long long)SDL_GetPerformanceCounter());
    SDL_PathInfo info;
    if (SDL_GetPathInfo(path, &info)) return SDL_SetError("Save test path is already in use");
    static const char original[] = "7 120 2 0\n";
    if (!SDL_SaveFile(path, original, sizeof(original) - 1)) return false;
    aquarium->save_path = SDL_strdup(path);
    aquarium_load_save(aquarium);
    bool success = aquarium->saved[0] == 7 && aquarium->saved[1] == 120 && aquarium->saved[2] == 2 &&
                   smoke_test(aquarium, renderer, texture);
    if (success) {
        char *path_before_failure = aquarium->save_path;
        SDL_asprintf(&aquarium->save_path, "%s/aquarium-save", path);
        aquarium_save(aquarium);
        success = aquarium->dirty;
        SDL_free(aquarium->save_path);
        aquarium->save_path = path_before_failure;
        aquarium_save(aquarium);
        success = success && !aquarium->dirty;
    }
    aquarium_close(aquarium);
    success = success && !aquarium->business.lua.vm && !aquarium->renderer.lua.vm;
    *aquarium = (aquarium_t){0};
    aquarium_open(aquarium, false, NULL);
    aquarium->save_path = SDL_strdup(path);
    aquarium_load_save(aquarium);
    success = success && aquarium->saved[0] == 8 && aquarium->saved[1] >= 120 && aquarium->saved[2] == 3;
    aquarium_close(aquarium);
    *aquarium = (aquarium_t){0};
    aquarium_open(aquarium, false, NULL);
    aquarium->save_path = SDL_strdup(path);
    static const char corrupt[] = "8 9999999999999999999999999 3 0";
    success = SDL_SaveFile(path, corrupt, sizeof(corrupt) - 1) && success;
    aquarium_load_save(aquarium);
    success = success && aquarium->saved[0] == 0 && aquarium->saved[1] == 0 && aquarium->saved[2] == 0;
    SDL_RemovePath(path);
    return success || SDL_SetError("Aquarium save did not restore or reject corrupted input");
}

static bool run_window(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       bool startup_test, desktop_network_t **connection)
{
    desktop_network_t *network = *connection;
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    desktop_network_view_t network_view = {0};
    const Uint64 start = SDL_GetTicks();
    Uint64 next_frame = start, next_save = start + 15000;
    bool running = true, paused = false, success = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            desktop_devices_event(&devices, &event);
            switch (event.type) {
            case SDL_EVENT_QUIT: running = false; break;
            case SDL_EVENT_WINDOW_MINIMIZED: paused = true; break;
            case SDL_EVENT_WINDOW_RESTORED: paused = false; break;
            case SDL_EVENT_KEY_DOWN:
                if (event.key.key == SDLK_R && !event.key.repeat) desktop_devices_rescan(&devices);
#if XIAOTAI_DESKTOP_THING_CONNECT
                if (network && !event.key.repeat) {
                    if (event.key.key == SDLK_B) desktop_network_pairing(network, DESKTOP_PAIRING_RETRY);
                    if (event.key.key == SDLK_C) desktop_network_pairing(network, DESKTOP_PAIRING_USER_CONFIRMED);
                }
#endif
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                aquarium_pointer(aquarium, SCRIPT_TOUCH_CANCEL, 0, 0);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (event.button.button == SDL_BUTTON_LEFT && SDL_ConvertEventToRenderCoordinates(renderer, &event)) {
                    unsigned target = aquarium_pointer(aquarium,
                        event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? SCRIPT_TOUCH_DOWN : SCRIPT_TOUCH_UP,
                        (int)event.button.x, (int)event.button.y);
                    if (target >= 2 && target <= 4)
                        desktop_devices_toggle(&devices, (desktop_device_kind_t)(target - 2));
#if XIAOTAI_DESKTOP_THING_CONNECT
                    if (network && target == 5) {
                        if (devices.capture) desktop_devices_toggle(&devices, DESKTOP_MICROPHONE);
                        if (devices.playback) desktop_devices_toggle(&devices, DESKTOP_SPEAKER);
                        desktop_network_intent(network, DESKTOP_NETWORK_ACCEPT, network_view.offer_generation);
                    }
                    if (network && target == 6)
                        desktop_network_intent(network, DESKTOP_NETWORK_REJECT, network_view.offer_generation);
                    if (network && target == 7)
                        desktop_network_intent(network, DESKTOP_NETWORK_HANGUP, network_view.call_generation);
#endif
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (aquarium->pointer.active && SDL_ConvertEventToRenderCoordinates(renderer, &event))
                    aquarium_pointer(aquarium, SCRIPT_TOUCH_MOVE, (int)event.motion.x, (int)event.motion.y);
                break;
            }
        }
        desktop_devices_update(&devices);
#if XIAOTAI_DESKTOP_THING_CONNECT
        const desktop_device_status_t mic = devices.info[DESKTOP_MICROPHONE].status;
        const desktop_device_status_t speaker = devices.info[DESKTOP_SPEAKER].status;
        desktop_network_audio(network, mic == DESKTOP_DEVICE_DETECTED || mic == DESKTOP_DEVICE_OPEN,
                             speaker == DESKTOP_DEVICE_DETECTED || speaker == DESKTOP_DEVICE_OPEN);
        network_view = desktop_network_view(network);
#endif
        const Uint64 now = SDL_GetTicks();
        if (!paused && now >= next_frame) {
            success = aquarium_tick(aquarium, (int32_t)(now - start), &devices) &&
                      draw(renderer, texture, aquarium, &devices, network ? &network_view : NULL);
            if (!success) break;
            if (startup_test && aquarium->frame.count) {
                SDL_Log("Native window presented. Camera: %s (%d). Aquarium growth=%d palette=%d",
                        desktop_device_status_name(devices.info[DESKTOP_CAMERA].status),
                        devices.info[DESKTOP_CAMERA].count, aquarium->saved[0], aquarium->saved[2]);
                break;
            }
            next_frame = now + 30;
        }
        if (now >= next_save) {
            aquarium_save(aquarium);
            next_save = now + 15000;
        }
        SDL_Delay(5);
    }
#if XIAOTAI_DESKTOP_THING_CONNECT
    desktop_network_close(network);
    *connection = NULL;
#endif
    desktop_devices_close(&devices);
    aquarium_save(aquarium);
    return success;
}

static int inspect_devices(bool probe_input)
{
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    if (probe_input) {
        desktop_devices_toggle(&devices, DESKTOP_MICROPHONE);
        const Uint64 deadline = SDL_GetTicks() + 5000;
        while (SDL_GetTicks() < deadline && devices.captured_bytes == 0) {
            const desktop_device_status_t status = devices.info[DESKTOP_MICROPHONE].status;
            if (status != DESKTOP_DEVICE_PENDING && status != DESKTOP_DEVICE_OPEN) break;
            SDL_Event event;
            while (SDL_PollEvent(&event)) desktop_devices_event(&devices, &event);
            desktop_devices_update(&devices);
            SDL_Delay(5);
        }
        SDL_Log("Microphone check received %llu bytes of PCM",
                (unsigned long long)devices.captured_bytes);
    }
    static const char *labels[] = {"microphone", "speaker", "camera"};
    for (unsigned i = 0; i < DESKTOP_DEVICE_COUNT; ++i)
        SDL_Log("%s: %s, %d detected, default %s", labels[i],
                desktop_device_status_name(devices.info[i].status), devices.info[i].count,
                devices.info[i].name[0] ? devices.info[i].name : "(none)");
    const bool success = !probe_input || devices.captured_bytes > 0;
    desktop_devices_close(&devices);
    SDL_Quit();
    return success ? 0 : 1;
}

int main(int argc, char **argv)
{
    const bool smoke = argc == 2 && SDL_strcmp(argv[1], "--smoke-test") == 0;
    const bool save_test = argc == 2 && SDL_strcmp(argv[1], "--save-test") == 0;
    const bool inspect = argc == 2 && SDL_strcmp(argv[1], "--inspect-devices") == 0;
    const bool probe_input = argc == 2 && SDL_strcmp(argv[1], "--probe-input") == 0;
    const bool startup = argc == 2 && SDL_strcmp(argv[1], "--startup-test") == 0;
    bool platform = false;
#if XIAOTAI_DESKTOP_THING_CONNECT
    platform = argc == 4 && SDL_strcmp(argv[1], "--platform") == 0;
    if (argc == 4 && SDL_strcmp(argv[1], "--platform-preflight") == 0) {
        if (desktop_network_preflight(argv[2], argv[3])) return 0;
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Platform preflight: %s", SDL_GetError());
        return 1;
    }
#endif
    if (argc > 1 && !smoke && !save_test && !inspect && !probe_input && !startup && !platform) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Usage: xiaotai-desktop [--smoke-test | --save-test | --startup-test | --inspect-devices | --probe-input]");
#if XIAOTAI_DESKTOP_THING_CONNECT
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Platform mode: xiaotai-desktop --platform HTTPS_ENDPOINT TIRTC_LIBRARY");
#endif
        return 2;
    }
    if (inspect || probe_input) return inspect_devices(probe_input);
    const bool headless = smoke || save_test;
    if (headless) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL: %s", SDL_GetError());
        return 1;
    }
    static aquarium_t aquarium;
    SDL_Window *window = SDL_CreateWindow("XiaoTai Desktop", WIDTH, HEIGHT,
        headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, headless ? "software" : NULL) : NULL;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING, LUA_APP_WIDTH, LUA_APP_HEIGHT) : NULL;
    const char *test_profile = (smoke || startup) ? SDL_getenv("XIAOTAI_DESKTOP_TEST_PROFILE") : NULL;
    if (test_profile && !*test_profile) test_profile = NULL;
    aquarium_open(&aquarium, test_profile || (!headless && !startup), test_profile);
    desktop_network_t *network = NULL;
#if XIAOTAI_DESKTOP_THING_CONNECT
    if (platform && texture) network = desktop_network_open(argv[2], argv[3]);
#endif
    bool success = texture && SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST) &&
        SDL_SetRenderLogicalPresentation(renderer, WIDTH, HEIGHT, SDL_LOGICAL_PRESENTATION_LETTERBOX) &&
        (!platform || network);
    if (success) {
        if (smoke) {
            success = smoke_test(&aquarium, renderer, texture);
            if (success) aquarium_save(&aquarium);
        }
        else if (save_test) success = smoke_save(&aquarium, renderer, texture);
        else success = run_window(&aquarium, renderer, texture, startup, &network);
    }
    if (!success) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", SDL_GetError());
#if XIAOTAI_DESKTOP_THING_CONNECT
    desktop_network_close(network);
#endif
    aquarium_close(&aquarium);
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return success ? 0 : 1;
}
