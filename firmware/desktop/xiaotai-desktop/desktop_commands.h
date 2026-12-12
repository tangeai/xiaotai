#pragma once
#include "desktop_wifi.h"
#include "desktop_clock.h"
#include "desktop_debug.h"
#include "../../../platforms/common/include/xiaotai_ntp_config.h"

static const char *console_help(const char *topic)
{
    if (!*topic) return "help call / room / audio / video\nhelp network / system / app\nhelp status / capture";
    if (!strcmp(topic, "status"))
        return "version status call-status task-diag\nlog-level [app 0..4 | tirtc 0..17]\nmedia-diag "
               "[on/off/show/reset]";
    if (!strcmp(topic, "call"))
        return "wechat-call [名称]  device-call 名称\nwechat-answer device-answer\ncall-answer call-hangup "
               "call-wideband";
    if (!strcmp(topic, "room"))
        return "room-status room-sync room-create\nroom-join 房间号 [密码]  room-leave\nroom-talk-start   "
               "room-talk-stop";
    if (!strcmp(topic, "audio"))
        return "ai-start ai-stop voice-config 50..990\nvoice-diag [5..30] voice-test self-test\naudio-control "
               "mic-on/off volume-up/down";
    if (!strcmp(topic, "video"))
        return "camera-snapshot capture/dump/clear\nvideo-submit pause/resume/show\nface-animation [on/off]";
    if (!strcmp(topic, "capture"))
        return "audio-trace audio-capture (arm)\nvideo-capture downlink-capture (start)\nstop / status / dump / "
               "clear";
    if (!strcmp(topic, "network"))
        return "wifi-change wifi-set wifi-clear\nep-show ep-set URL ep-reset\nntp-show ntp-set HOST ntp-reset";
    if (!strcmp(topic, "system"))
        return "tirtc-set ID KEY [client_id] tirtc-clear\nrestart ota-status ota-check\nWi-Fi 由操作系统管理";
    if (!strcmp(topic, "app"))
        return "aquarium-open aquarium-status\naquarium-return script-app status\nscript-app open";
    return "unknown help topic";
}

static bool console_number(const char *s, int low, int high)
{
    return *s && strlen(s) <= 3 && strspn(s, "0123456789") == strlen(s) && SDL_atoi(s) >= low &&
           SDL_atoi(s) <= high;
}

static bool wake_text(const char *phrase)
{
    return SDL_strncmp(phrase, "你好小钛", strlen("你好小钛")) == 0 ||
           SDL_strncmp(phrase, "小钛小钛", strlen("小钛小钛")) == 0 ||
           SDL_strncmp(phrase, "小钛同学", strlen("小钛同学")) == 0;
}

static const char *save_console_settings(desktop_console_t *c, desktop_preferences_store_t *prefs,
                                         desktop_preferences_t next, bool restart)
{
    desktop_preferences_t old = prefs->current;
    prefs->current = next;
    if (!desktop_preferences_store_save(prefs)) {
        prefs->current = old;
        return "storage failure";
    }
    c->restart = restart;
    return restart ? "saved, restarting" : "saved";
}

#if XIAOTAI_DESKTOP_THING_CONNECT
static const char *change_identity(desktop_console_t *c, desktop_network_t **connection, bool clear, char *args)
{
    char *id = args, *key = SDL_strchr(id, ' '), *client = NULL;
    desktop_thing_identity_t next = {0};
    if (!clear) {
        if (!key) return "tirtc-set ID KEY [client_id]";
        *key++ = 0;
        client = SDL_strchr(key, ' ');
        if (client) *client++ = 0;
        if (!*id || !*key || strlen(id) >= sizeof(next.id) || strlen(key) >= sizeof(next.key) ||
            strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:") != strlen(id) ||
            (client && (!*client || strlen(client) >= sizeof(next.rtc_client) || strchr(client, ' '))))
            return "invalid credentials or client ID";
    }
    desktop_network_close(*connection);
    *connection = NULL;
    bool ok;
    if (clear)
        ok = desktop_identity_clear();
    else {
        desktop_identity_result_t state = desktop_identity_load(&next);
        ok = state == DESKTOP_IDENTITY_FOUND ||
             (state == DESKTOP_IDENTITY_MISSING && desktop_thing_generate_mac(next.mac));
        SDL_strlcpy(next.id, id, sizeof(next.id));
        SDL_memset(next.key, 0, sizeof(next.key));
        SDL_strlcpy(next.key, key, sizeof(next.key));
        SDL_strlcpy(next.rtc_client, client ? client : "", sizeof(next.rtc_client));
        memset(next.pending_client, 0, sizeof(next.pending_client));
        memset(next.pending_token, 0, sizeof(next.pending_token));
        next.broker_confirmed = 0;
        ok = ok && desktop_identity_valid(&next) && desktop_identity_save(&next);
        SDL_memset(&next, 0, sizeof(next));
    }
    c->restart = ok;
    return ok ? "identity updated, restarting" : "storage failure, use restart";
}
#endif

static int wifi_worker(void *opaque)
{
    desktop_console_t *c = opaque;
    bool ok = *c->ssid ? desktop_wifi_join(c->ssid, c->password) : desktop_wifi_clear();
    SDL_memset(c->password, 0, sizeof(c->password));
    SDL_SetAtomicInt(&c->wifi_result, ok ? 1 : -1);
    return 0;
}

static const char *wifi_request(desktop_console_t *c, bool join, char *arg)
{
    char *ssid = NULL, *password = NULL;
    if (join && !console_wifi_args(arg, &ssid, &password)) return "wifi-set SSID password";
    if (SDL_getenv("XIAOTAI_DESKTOP_TEST_PROFILE")) return "disabled in isolated profile";
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "取消"},
                                                {0, 1, "继续"}};
    const SDL_MessageBoxData box = {.flags = SDL_MESSAGEBOX_WARNING,
                                    .title = "小钛 Wi-Fi",
                                    .message = join ? "将切换电脑的 Wi-Fi 连接，可能导致断网。"
                                                    : "将断开本次由小钛连接的 Wi-Fi，不删除系统已存网络。",
                                    .numbuttons = 2,
                                    .buttons = buttons};
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice) || choice != 1) return "cancelled";
    SDL_strlcpy(c->ssid, join ? ssid : "", sizeof(c->ssid));
    SDL_strlcpy(c->password, join ? password : "", sizeof(c->password));
    SDL_SetAtomicInt(&c->wifi_result, 0);
    c->wifi_thread = SDL_CreateThread(wifi_worker, "desktop-wifi", c);
    if (!c->wifi_thread) SDL_memset(c->password, 0, sizeof(c->password));
    return c->wifi_thread ? "requested" : "worker failed";
}

static const char *maintenance(ui_state_t *ui, desktop_devices_t *devices, desktop_preferences_store_t *prefs,
                               desktop_network_t **connection, const desktop_network_view_t *net, char *line,
                               ui_action_t *act)
{
    desktop_console_t *c = &ui->console;
    char copy[sizeof(c->line)];
    SDL_strlcpy(copy, line, sizeof(copy));
    char *name = copy, *arg = SDL_strchr(copy, ' ');
    if (arg) {
        *arg++ = 0;
        while (*arg == ' ')
            ++arg;
    } else
        arg = copy + strlen(copy);
    const bool busy = net->owner != XIAOTAI_OWNER_NONE || net->offer_generation || net->watch_count;
    desktop_preferences_t next = prefs->current;
    char *out = c->reply;
    size_t cap = sizeof(c->reply);
    (void)connection;
    if (c->wifi_thread) return "Wi-Fi operation pending";
    if (!strcmp(name, "help")) return console_help(arg);
    if (!strcmp(name, "version") && !*arg) {
        SDL_snprintf(out, cap, "xiaotai-desktop %s\nTiRTC %s", DESKTOP_VERSION,
                     desktop_debug_command("sdk-version", "", false, false, out, cap));
        return out;
    }
    if (!strcmp(name, "call-status") && !*arg) {
        SDL_snprintf(out, cap, "owner=%d state=%d video=%d\ngeneration=%u pending=%u\nwechat=%d error=%d",
                     net->owner, net->call, net->video, net->call_generation, net->offer_generation, net->wechat,
                     net->dial_error);
        return out;
    }
    if (!strcmp(name, "log-level")) {
        if (!*arg) {
            int level = desktop_debug_log_level();
            SDL_snprintf(out, cap, "app=%d tirtc=%s", c->app_level,
                         level < 0 ? "SDK default" : SDL_itoa(level, copy, 10));
            return out;
        }
        if (!strncmp(arg, "tirtc ", 6)) return desktop_debug_command("sdk-level", arg + 6, busy, false, out, cap);
        if (strncmp(arg, "app ", 4) || !console_number(arg + 4, 0, 4)) return "log-level app 0..4 / tirtc 0..17";
        static const SDL_LogPriority priorities[] = {SDL_LOG_PRIORITY_COUNT, SDL_LOG_PRIORITY_ERROR,
                                                     SDL_LOG_PRIORITY_WARN, SDL_LOG_PRIORITY_INFO,
                                                     SDL_LOG_PRIORITY_DEBUG};
        c->app_level = SDL_atoi(arg + 4);
        SDL_SetLogPriority(SDL_LOG_CATEGORY_APPLICATION, priorities[c->app_level]);
        return "updated";
    }
    if (!strcmp(name, "task-diag") && !*arg) {
        if (!c->sample_tick) {
            c->sample_tick = SDL_GetTicks() + 5000;
            c->sample_cpu = console_cpu_seconds();
            c->sample_frames = 0;
        }
        return "sampling process CPU for 5s";
    }
    if (!strcmp(name, "face-animation")) {
        if (!strcmp(arg, "off"))
            c->face_off = true;
        else if (!strcmp(arg, "on"))
            c->face_off = false;
        else if (*arg)
            return "face-animation on/off";
        return c->face_off ? "off" : "on";
    }
    if (!strcmp(name, "voice-config")) {
        if (!console_number(arg, 50, 990)) return "voice-config 50..990";
        devices->threshold = (unsigned)SDL_atoi(arg);
        return "updated";
    }
    if (!strcmp(name, "voice-test")) {
        if (!strcmp(arg, "self-test"))
            return wake_text("你好小钛") && wake_text("小钛小钛，天气") && wake_text("小钛同学，故事") &&
                           !wake_text("测试")
                       ? "wake parser passed"
                       : "wake parser failed";
        if (!wake_text(arg)) return "voice-test self-test / 你好小钛";
        *act = ACT_AI_START;
        return NULL;
    }
    if (!strcmp(name, "voice-diag")) {
        if (*arg && !console_number(arg, 5, 30)) return "voice-diag [5..30]";
        if (busy || next.mic_muted || devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_DENIED)
            return "microphone muted, denied or busy";
        devices->peak = devices->level = 0;
        c->voice_end = SDL_GetTicks() + 1000U * (*arg ? SDL_atoi(arg) : 5);
        return "sampling microphone level";
    }
    if (!strcmp(name, "audio-control")) {
        if (!strcmp(arg, "mic-off"))
            next.mic_muted = true;
        else if (!strcmp(arg, "mic-on"))
            next.mic_muted = false;
        else if (!strcmp(arg, "volume-up"))
            desktop_preferences_step_volume(&next, 1);
        else if (!strcmp(arg, "volume-down"))
            desktop_preferences_step_volume(&next, -1);
        else
            return "mic-on/off or volume-up/down";
        return save_console_settings(c, prefs, next, false);
    }
    if (!strcmp(name, "ep-show") && !*arg)
        return !strcmp(next.endpoint, DESKTOP_DEFAULT_ENDPOINT) ? "default" : prefs->current.endpoint;
    if (!strcmp(name, "ntp-show") && !*arg) {
        SDL_snprintf(out, cap, "%s\n%s", *next.ntp ? next.ntp : "default", desktop_clock_status());
        return out;
    }
    if (!strcmp(name, "ep-set") || (!strcmp(name, "ep-reset") && !*arg)) {
        if (ui->cli_platform_mode) return "endpoint fixed by --platform";
        if (!desktop_preferences_set_endpoint(&next, !strcmp(name, "ep-reset") ? DESKTOP_DEFAULT_ENDPOINT : arg))
            return "requires HTTPS base URL";
        return save_console_settings(c, prefs, next, true);
    }
    if (!strcmp(name, "ntp-set") || (!strcmp(name, "ntp-reset") && !*arg)) {
        if (!strcmp(name, "ntp-set") && !xiaotai_ntp_server_valid(arg)) return "invalid NTP host";
        SDL_strlcpy(next.ntp, arg, sizeof(next.ntp));
        return save_console_settings(c, prefs, next, true);
    }
    if (!strcmp(name, "restart") && !*arg) {
        c->restart = true;
        return "restarting";
    }
    if (!strcmp(name, "tirtc-set") || (!strcmp(name, "tirtc-clear") && !*arg)) {
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (busy) return "end active session first";
        if (SDL_getenv("XIAOTAI_DESKTOP_TEST_PROFILE")) return "disabled in isolated profile";
        const char *result = change_identity(c, connection, !strcmp(name, "tirtc-clear"), arg);
        SDL_memset(copy, 0, sizeof(copy));
        return result;
#else
        return "requires Thing Connect";
#endif
    }
    if (!strcmp(name, "wifi-change") || !strcmp(name, "wifi-set") || !strcmp(name, "wifi-clear") ||
        !strcmp(name, "wificlear")) {
        if (busy) return "end active session first";
        if (strcmp(name, "wifi-set") && *arg) return "unexpected argument";
        if (strcmp(name, "wifi-change")) {
            const char *result = wifi_request(c, !strcmp(name, "wifi-set"), arg);
            SDL_memset(copy, 0, sizeof(copy));
            return result;
        }
#ifdef _WIN32
        const char *url = "ms-settings:network-wifi";
#else
        const char *url = "x-apple.systempreferences:com.apple.wifi-settings-extension";
#endif
        return SDL_OpenURL(url) ? "请在系统 Wi-Fi 设置中操作\n未自动保存或删除网络" : "请手动打开系统 Wi-Fi 设置";
    }
    if (!strcmp(name, "ota-status") && !*arg) return "desktop " DESKTOP_VERSION "\nMCU OTA disabled";
    if (!strcmp(name, "ota-check")) return "desktop excluded from MCU OTA";
    if (!strcmp(name, "script-app") && strcmp(arg, "open") && strcmp(arg, "status"))
        return "built-in aquarium only, no USB install";
    if (!strcmp(line, "aquarium-status") || !strcmp(line, "script-app status"))
        return ui->page == PAGE_AQUARIUM ? "aquarium foreground" : "aquarium background";
    if (!strcmp(line, "aquarium-open") || !strcmp(line, "script-app open")) {
        if (busy) return "busy";
        *act = ACT_MENU_AQUARIUM;
        return NULL;
    }
    if (!strcmp(line, "aquarium-return")) {
        if (ui->page != PAGE_AQUARIUM) return "aquarium not active";
        *act = ACT_AQUARIUM_BACK;
        return NULL;
    }
    if (!strcmp(line, "wechat-answer") || !strcmp(line, "device-answer")) {
        if (!net->offer_generation || net->wechat != (!strcmp(line, "wechat-answer"))) return "no matching offer";
        *act = ACT_CALL_ACCEPT;
        return NULL;
    }
    if (!strcmp(name, "camera-snapshot")) {
        if (!strcmp(arg, "capture") || !strcmp(arg, "capture-full") || !strcmp(arg, "capture-native")) {
            if (busy || c->snapshot_end || devices->requested[DESKTOP_CAMERA]) return "camera busy";
            desktop_devices_toggle(devices, DESKTOP_CAMERA);
            c->snapshot_end = SDL_GetTicks() + 8000;
            c->snapshot_native = strcmp(arg, "capture") != 0;
            return "camera requested";
        }
        if (c->snapshot_end) return "camera pending";
    }
    if ((!strcmp(name, "video-capture") || !strcmp(name, "downlink-capture")) && !strcmp(arg, "start") &&
        !(net->watch_count || (net->video && net->call == XIAOTAI_STATE_CALL_ACTIVE)))
        return "requires active video";
    if (!strcmp(name, "sdk-level") || !strcmp(name, "sdk-version")) return "unknown command";
#if !XIAOTAI_MAC_VIDEO
    if (!strcmp(name, "video-capture") || !strcmp(name, "downlink-capture") || !strcmp(name, "video-submit"))
        return "video unavailable on this build";
#endif
    return desktop_debug_command(
        name, arg, busy,
        net->video && net->owner == XIAOTAI_OWNER_DEVICE_CALL && net->call == XIAOTAI_STATE_CALL_ACTIVE, out, cap);
}
