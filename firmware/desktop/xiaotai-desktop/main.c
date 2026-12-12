#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "aquarium_assets.h"
#include "desktop_devices.h"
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

static bool aquarium_open(aquarium_t *aquarium, bool persist)
{
    lua_app_package_t package;
    lua_app_result_t result = LUA_APP_INVALID;
    if (script_host_parse(&package, aquarium_package, sizeof(aquarium_package))) {
        result = aquarium_open_role(&aquarium->business, package, LUA_APP_CHECKPOINT_BUSINESS,
                                    aquarium_business, sizeof(aquarium_business));
        if (result == LUA_APP_OK)
            result = aquarium_open_role(&aquarium->renderer, package, LUA_APP_CHECKPOINT_RENDER,
                                        aquarium_render, sizeof(aquarium_render));
    }
    if (result != LUA_APP_OK) {
        SDL_SetError("Aquarium load: %s", lua_app_result_name(result));
        return false;
    }
    aquarium->checkpoint.version = LUA_APP_CHECKPOINT_VERSION;
    scene2d_fb_init(&aquarium->canvas, aquarium->pixels, NULL, LUA_APP_WIDTH, LUA_APP_HEIGHT, false);
    if (persist) {
        char *directory = SDL_GetPrefPath("Tange", "XiaoTai Desktop");
        if (directory) SDL_asprintf(&aquarium->save_path, "%saquarium-save", directory);
        SDL_free(directory);
        SDL_PathInfo info;
        if (aquarium->save_path && SDL_GetPathInfo(aquarium->save_path, &info) && info.size <= 80) {
            size_t length = 0;
            char *data = SDL_LoadFile(aquarium->save_path, &length);
            int growth, age, palette, reserved;
            if (data && SDL_sscanf(data, "%d %d %d %d", &growth, &age, &palette, &reserved) == 4 &&
                growth >= 0 && growth <= 60 && age >= 0 && age <= 864000 && palette >= 0 && palette <= 3) {
                aquarium->saved[0] = growth;
                aquarium->saved[1] = age;
                aquarium->saved[2] = palette;
                aquarium->saved[3] = reserved;
            }
            SDL_free(data);
        }
    }
    return true;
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
    script_host_touch_t event;
    if (script_host_take_touch(&aquarium->touch, &event)) {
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
    lua_app_frame_t effects;
    script_frame_timing_t timing;
    const uint64_t deadline = clock_us(NULL) + SCRIPT_PUBLISH_US;
    lua_app_result_t result = script_engine_checkpoint_step(&aquarium->business, &input,
        aquarium->saved, &aquarium->checkpoint, &proposal, &effects, deadline, &timing);
    if (result == LUA_APP_OK)
        result = script_engine_checkpoint_step(&aquarium->renderer, &input,
            effects.state, &proposal, NULL, &aquarium->frame, deadline, &timing);
    if (result != LUA_APP_OK)
        return SDL_SetError("Aquarium frame: %s", lua_app_result_name(result));
    aquarium->checkpoint = proposal;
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
    const unsigned target = in_canvas ? 1 : in_devices ? (unsigned)row + 2 : 0;
    const int canvas_x = x / SCALE, canvas_y = (y - HEADER) / SCALE;
    const unsigned clicked = script_host_pointer(&aquarium->pointer, gesture, 1, canvas_x, canvas_y, target);
    if (in_canvas || gesture == SCRIPT_TOUCH_CANCEL)
        script_host_push_touch(&aquarium->touch, (script_host_touch_t){
            .kind = gesture, .id = 1, .x = canvas_x, .y = canvas_y, .click = clicked == 1,
        });
    return clicked;
}

static bool draw(SDL_Renderer *renderer, SDL_Texture *texture, const aquarium_t *aquarium,
                 const desktop_devices_t *devices)
{
    const SDL_FRect view = {0, HEADER, WIDTH, CANVAS_HEIGHT};
    if (!SDL_UpdateTexture(texture, NULL, aquarium->pixels, LUA_APP_WIDTH * sizeof(uint16_t)) ||
        !SDL_SetRenderDrawColor(renderer, 13, 27, 35, 255) || !SDL_RenderClear(renderer) ||
        !SDL_RenderTexture(renderer, texture, NULL, &view)) return false;
    SDL_SetRenderDrawColor(renderer, 233, 245, 241, 255);
    SDL_RenderDebugText(renderer, 12, 13, "XiaoTai Aquarium  |  Click the water to feed");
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

static bool smoke_test(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture)
{
    const desktop_devices_t devices = {0};
    if (!aquarium_tick(aquarium, 0, &devices) || !aquarium->frame.count) return false;
    aquarium_pointer(aquarium, SCRIPT_TOUCH_DOWN, 16, HEADER + 16);
    aquarium_pointer(aquarium, SCRIPT_TOUCH_UP, 16, HEADER + 16);
    if (!aquarium_tick(aquarium, 30, &devices) || !aquarium_tick(aquarium, 60, &devices) ||
        aquarium->saved[2] != 1) return SDL_SetError("Aquarium did not apply pointer input");
    aquarium_pointer(aquarium, SCRIPT_TOUCH_DOWN, 116, HEADER + 160);
    aquarium_pointer(aquarium, SCRIPT_TOUCH_UP, 116, HEADER + 160);
    for (int ms = 90; ms <= 3600; ms += 30)
        if (!aquarium_tick(aquarium, ms, &devices)) return false;
    if (aquarium->saved[0] != 1) return SDL_SetError("Aquarium did not consume one pellet");
    SDL_Log("Aquarium rendered, pointer applied, pellet consumed, saved growth=%d", aquarium->saved[0]);
    return draw(renderer, texture, aquarium, &devices);
}

static bool run_window(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       bool startup_test)
{
    desktop_devices_t devices;
    desktop_devices_init(&devices);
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
                    if (target >= 2) desktop_devices_toggle(&devices, (desktop_device_kind_t)(target - 2));
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (aquarium->pointer.active && SDL_ConvertEventToRenderCoordinates(renderer, &event))
                    aquarium_pointer(aquarium, SCRIPT_TOUCH_MOVE, (int)event.motion.x, (int)event.motion.y);
                break;
            }
        }
        desktop_devices_update(&devices);
        const Uint64 now = SDL_GetTicks();
        if (!paused && now >= next_frame) {
            success = aquarium_tick(aquarium, (int32_t)(now - start), &devices) &&
                      draw(renderer, texture, aquarium, &devices);
            if (!success) break;
            if (startup_test) {
                SDL_Log("Native window presented. Camera: %s (%d)",
                        desktop_device_status_name(devices.info[DESKTOP_CAMERA].status),
                        devices.info[DESKTOP_CAMERA].count);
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
    const bool inspect = argc == 2 && SDL_strcmp(argv[1], "--inspect-devices") == 0;
    const bool probe_input = argc == 2 && SDL_strcmp(argv[1], "--probe-input") == 0;
    const bool startup = argc == 2 && SDL_strcmp(argv[1], "--startup-test") == 0;
    if (argc > 1 && !smoke && !inspect && !probe_input && !startup) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Usage: xiaotai-desktop [--smoke-test | --startup-test | --inspect-devices | --probe-input]");
        return 2;
    }
    if (inspect || probe_input) return inspect_devices(probe_input);
    if (smoke) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL: %s", SDL_GetError());
        return 1;
    }
    static aquarium_t aquarium;
    SDL_Window *window = SDL_CreateWindow("XiaoTai Desktop", WIDTH, HEIGHT,
        smoke ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, smoke ? "software" : NULL) : NULL;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING, LUA_APP_WIDTH, LUA_APP_HEIGHT) : NULL;
    const bool success = texture && SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST) &&
        SDL_SetRenderLogicalPresentation(renderer, WIDTH, HEIGHT, SDL_LOGICAL_PRESENTATION_LETTERBOX) &&
        aquarium_open(&aquarium, !smoke && !startup) &&
        (smoke ? smoke_test(&aquarium, renderer, texture) : run_window(&aquarium, renderer, texture, startup));
    if (!success) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", SDL_GetError());
    script_engine_close(&aquarium.renderer);
    script_engine_close(&aquarium.business);
    SDL_free(aquarium.save_path);
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return success ? 0 : 1;
}
