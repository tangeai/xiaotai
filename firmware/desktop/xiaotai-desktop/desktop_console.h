#pragma once
#include <SDL3/SDL.h>
#include <stdio.h>
#include <time.h>
#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#else
#include <windows.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <stdlib.h>
#endif

typedef struct {
    bool open, stdin_done, discard, composing, unfocused, invalid_input;
    char line[768], pending[768], reply[512];
    bool restart, face_off, paused;
    char frozen[5][96];
    SDL_Thread *wifi_thread;
    char ssid[33], password[64];
    SDL_AtomicInt wifi_result;
    int app_level;
    Uint64 voice_end, sample_tick, snapshot_end;
    bool snapshot_native;
    double sample_cpu;
    unsigned sample_frames;
    size_t used;
    FILE *log;
    char directory[4096], recent[64][96];
    unsigned next, count, offset;
    int last_binding, last_owner, last_state, last_error;
    unsigned last_flags, last_wx;
    int last_wx_result;
    Uint64 next_stats;
} desktop_console_t;

static double console_cpu_seconds(void)
{
#ifdef _WIN32
    FILETIME start, exit_time, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(),&start,&exit_time,&kernel,&user)) return 0;
    ULARGE_INTEGER k={.LowPart=kernel.dwLowDateTime,.HighPart=kernel.dwHighDateTime};
    ULARGE_INTEGER u={.LowPart=user.dwLowDateTime,.HighPart=user.dwHighDateTime};
    return (k.QuadPart+u.QuadPart)*1e-7;
#else
    return (double)clock()/CLOCKS_PER_SEC;
#endif
}

static void console_toggle(desktop_console_t *c, SDL_Window *window)
{
    c->paused=false;
    c->open=!c->open;
    c->invalid_input=c->unfocused=false;
    c->composing=false;
    c->offset=0;
    if (c->open) {
        if (window) SDL_StartTextInput(window);
    } else {
        if (window) SDL_StopTextInput(window);
        memset(c->line,0,sizeof(c->line));
    }
}

static bool console_append(desktop_console_t *c, const char *text)
{
    if (!c->open || c->unfocused) return false;
    if (!text || !*text || strpbrk(text,"\r\n\t") ||
        strlen(c->line)+strlen(text)>=sizeof(c->line)) {
        c->invalid_input=true;
        memset(c->line,0,sizeof(c->line));
        return false;
    }
    c->invalid_input=false;
    SDL_strlcat(c->line,text,sizeof(c->line));
    return true;
}

static bool console_submit(const desktop_console_t *c)
{
    return c->open && !c->unfocused && !c->invalid_input && !c->composing && c->line[0];
}

static void console_focus(desktop_console_t *c, SDL_Window *window, bool focused)
{
    c->composing=false;
    c->unfocused=!focused;
    if (!c->open || !window) return;
    if (focused) SDL_StartTextInput(window);
    else SDL_StopTextInput(window);
}

/* Quoted SSIDs and empty passwords are valid. Reject incomplete commands. */
static char *console_token(char **cursor)
{
    char *s=*cursor;
    while (*s==' ') ++s;
    if (!*s) return NULL;
    bool quoted=*s=='"';
    if (quoted) ++s;
    char *end=strchr(s,quoted?'"':' ');
    if (quoted && (!end || (end[1] && end[1]!=' '))) return NULL;
    *cursor=end?end+1:s+strlen(s);
    if (end) *end=0;
    return s;
}

static bool console_wifi_args(char *args, char **ssid, char **password)
{
    *ssid=console_token(&args);
    *password=console_token(&args);
    return *ssid && **ssid && strlen(*ssid)<=32 && *password &&
        (!**password || (strlen(*password)>=8 && strlen(*password)<=63)) &&
        strspn(args," ")==strlen(args);
}

static const char *console_recent(const desktop_console_t *c, unsigned age)
{
    return age<c->count ? c->recent[(c->next+63-age)%64] : NULL;
}

static bool console_url(char *out, size_t cap, const char *path)
{
    if (!path || !*path || cap<10) return false;
    bool drive=SDL_isalpha((unsigned char)path[0]) && path[1]==':' &&
               (path[2]=='/' || path[2]=='\\');
    if (!drive && path[0]!='/') return false;
    size_t n=SDL_strlcpy(out,drive ? "file:///" : "file://",cap);
    const char *hex="0123456789ABCDEF";
    while (*path) {
        unsigned char ch=(unsigned char)*path++;
        if (drive && ch=='\\') ch='/';
        if (n+4>cap) return false;
        if (SDL_isalnum(ch) || SDL_strchr("/-._~:",ch)) out[n++]=(char)ch;
        else { out[n++]='%'; out[n++]=hex[ch>>4]; out[n++]=hex[ch&15]; }
    }
    out[n]=0;
    return true;
}

static bool console_folder(const desktop_console_t *c)
{
    char url[3*sizeof(c->directory)+16];
    return console_url(url,sizeof(url),c->directory) && SDL_OpenURL(url);
}

static bool console_copy(const desktop_console_t *c)
{
    char text[sizeof(c->recent)+128]="";
    for (unsigned i=c->count;i;i--) {
        SDL_strlcat(text,console_recent(c,i-1),sizeof(text));
        SDL_strlcat(text,"\n",sizeof(text));
    }
    return c->count && SDL_SetClipboardText(text);
}

static bool console_log_open(desktop_console_t *c, const char *root)
{
    char dir[4096], file[4096], old[4096];
    if (!root || !*root || SDL_snprintf(dir, sizeof(dir), "%s/logs", root) >= (int)sizeof(dir) ||
        !SDL_CreateDirectory(dir) ||
        SDL_snprintf(file, sizeof(file), "%s/xiaotai.log", dir) >= (int)sizeof(file) ||
        SDL_snprintf(old, sizeof(old), "%s/xiaotai.previous.log", dir) >= (int)sizeof(old)) return false;
    SDL_PathInfo info;
    if (SDL_GetPathInfo(file, &info) && info.size >= 1024 * 1024) {
        SDL_RemovePath(old);
        if (!SDL_RenamePath(file, old)) return false;
    }
    c->log = fopen(file, "a");
    if (c->log) {
        SDL_strlcpy(c->directory,dir,sizeof(c->directory));
        SDL_Log("Desktop log: %s", file);
    }
    return c->log != NULL;
}

static void console_init(desktop_console_t *c)
{
    c->app_level = 3;
    c->last_binding = -1;
#ifdef __APPLE__
    char path[4096];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) == 0) {
        char *suffix = SDL_strstr(path, ".app/Contents/MacOS/");
        if (suffix) {
            *suffix = 0;
            char *slash = SDL_strrchr(path, '/');
            if (slash) {
                *slash = 0;
                char *absolute=realpath(path,NULL);
                bool opened=console_log_open(c,absolute);
                free(absolute);
                if (opened) return;
            }
        }
    }
#else
    if (console_log_open(c, SDL_GetBasePath())) return;
#endif
    char *fallback = SDL_GetPrefPath("Tange", "XiaoTai Desktop");
    if (!console_log_open(c, fallback)) SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "File logging unavailable");
    SDL_free(fallback);
}

/* Never write raw commands, server payloads, tokens, contacts or speech. */
static void console_monitor(desktop_console_t *c, const desktop_network_view_t *net, Uint64 now)
{

    if (c->app_level < (net->error ? 1 : 3)) return;
    const unsigned flags = net->mqtt_ready | (net->rtc_ready << 1) | (net->dial_error << 2) |
        (net->room_error << 3) | (net->room.joined << 4) | (net->room.talking << 5) |
        (net->contacts_error << 6) | (net->audio_available << 7) | (net->watch_count << 8);
    if (c->last_wx_result == net->wx_result && c->last_wx == net->wx_trace && c->last_flags == flags && c->last_binding == (int)net->binding && c->last_owner == (int)net->owner &&
        c->last_state == (int)net->call && c->last_error == (int)net->error &&
        now < c->next_stats) return;
    c->last_wx_result = net->wx_result;
    c->last_wx = net->wx_trace;
    c->last_flags = flags;
    c->last_binding = net->binding;
    c->last_owner = net->owner;
    c->last_state = net->call;
    c->last_error = net->error;
    c->next_stats = now + (net->owner == XIAOTAI_OWNER_AI ? 5000 : c->app_level==4 ? 1000 : 60000);
    time_t stamp = time(NULL);
    char date[40] = "";
    struct tm *local = localtime(&stamp);
    if (local) strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", local);
    SDL_snprintf(c->recent[c->next], sizeof(c->recent[0]),
                 "%.8s  MQTT %d  RTC %d  err=%d  view=%u  %u/%u",
                 date+11,net->mqtt_ready,net->rtc_ready,net->error,net->watch_count,
                 net->ai_tx_frames,net->ai_rx_frames);
    c->next=(c->next+1)%64;
    if (c->count<64) ++c->count;
    if (c->offset && c->offset+5<c->count) ++c->offset;
    if (!c->log) return;
    fprintf(c->log, "%s binding=%d mqtt=%d rtc=%d error=%d owner=%d state=%d generation=%u ai_tx=%u ai_rx=%u "
            "dial_error=%d contacts_error=%d room_error=%d joined=%d talking=%d members=%u viewers=%u audio=%d wx_trace=0x%x wx_result=%d\n",
            date, c->last_binding, net->mqtt_ready, net->rtc_ready, c->last_error, c->last_owner,
            c->last_state, net->call_generation, net->ai_tx_frames, net->ai_rx_frames,
            net->dial_error, net->contacts_error, net->room_error, net->room.joined,
            net->room.talking, net->room.members, net->watch_count, net->audio_available, net->wx_trace, net->wx_result);
    fflush(c->log);
}

/* Poll without a reader thread so closing the window never waits for stdin. */
static bool console_read(desktop_console_t *c)
{
    if (c->stdin_done || c->open) return false;
    for (unsigned n = 0; n < 256; ++n) {
        char ch;
#ifdef _WIN32
        HANDLE input=GetStdHandle(STD_INPUT_HANDLE);
        DWORD available=0, got=0;
        if (!input || input==INVALID_HANDLE_VALUE || GetFileType(input)!=FILE_TYPE_PIPE ||
            !PeekNamedPipe(input,NULL,0,NULL,&available,NULL) || !available) return false;
        if (!ReadFile(input,&ch,1,&got,NULL) || got!=1) return false;
#else
        struct pollfd fd = {STDIN_FILENO, POLLIN, 0};
        if (poll(&fd,1,0)<=0) return false;
        if (!(fd.revents & POLLIN) || read(STDIN_FILENO, &ch, 1) != 1) {
            c->stdin_done = true;
            return false;
        }
#endif
        if (ch == '\r') continue;
        if (ch == '\n') {
            c->pending[c->used] = 0;
            c->used = 0;
            if (c->discard) { c->discard = false; continue; }
            SDL_strlcpy(c->line, c->pending, sizeof(c->line));
            memset(c->pending, 0, sizeof(c->pending));
            return true;
        }
        if (!ch || c->used + 1 >= sizeof(c->pending)) c->discard = true;
        else c->pending[c->used++] = ch;
    }
    return false;
}

#if XIAOTAI_DESKTOP_THING_CONNECT
static bool console_digits(const char *s, size_t n)
{
    return strlen(s) == n && strspn(s, "0123456789") == n;
}

/* Match the firmware command grammar. Resolve against the latest snapshot,
 * then let the networking thread revalidate it before dialing. */
static const char *console_network(char *line, desktop_network_t *network,
                                   const desktop_network_view_t *view, bool *room_page)
{
    if (!network || (view->binding != XIAOTAI_BINDING_ONLINE && strcmp(line, "room-talk-stop"))) return "设备未上线";
    char *arg = strchr(line, ' ');
    if (arg) {
        *arg++ = 0;
        while (*arg == ' ') ++arg;
    }
    const bool wx = !strcmp(line, "wechat-call");
    if (wx || !strcmp(line, "device-call")) {
        xiaotai_contact_t target;
        if (!view->contacts_loaded) return "通讯录尚未加载";
        if (arg && *arg == '"') {
            const size_t n = strlen(arg);
            if (n < 3 || arg[n - 1] != '"') return "联系人名称格式错误";
            arg[n - 1] = 0;
            ++arg;
        }
        if (arg && !*arg) return "缺少联系人名称";
        if (!arg && !wx) return "请指定设备联系人";
        const int match = arg ? xiaotai_contacts_match(&view->contacts, arg, NULL,
            wx ? "wechat" : "device", &target) :
            xiaotai_contacts_first_of_type(&view->contacts, XIAOTAI_CONTACT_VOIP, &target);
        if (match != XIAOTAI_CONTACT_MATCH_OK) return "没有唯一匹配的联系人";
        if (!wx && !target.online) return "设备离线";
        return desktop_network_dial(network, &target) ? "requested" : "呼叫请求失败";
    }
    xiaotai_room_action_t action;
    char *pw = NULL;
    if (!strcmp(line, "room-join")) {
        if (!arg) return "缺少房间号";
        pw = strchr(arg, ' ');
        if (pw) *pw++ = 0;
        if (!console_digits(arg, 6) || (pw && !console_digits(pw, 4))) return "房间号或密码格式错误";
        action = XIAOTAI_ROOM_ACTION_JOIN;
    } else if (arg) return "不支持此参数";
    else if (!strcmp(line, "room-sync")) action = XIAOTAI_ROOM_ACTION_SYNC;
    else if (!strcmp(line, "room-create")) action = XIAOTAI_ROOM_ACTION_CREATE;
    else if (!strcmp(line, "room-talk-start")) action = XIAOTAI_ROOM_ACTION_TALK_START;
    else if (!strcmp(line, "room-talk-stop")) action = XIAOTAI_ROOM_ACTION_TALK_STOP;
    else if (!strcmp(line, "room-leave")) action = XIAOTAI_ROOM_ACTION_LEAVE;
    else return "命令不支持或当前状态不允许";
    if (!desktop_network_room(network, action, arg, pw)) return "房间请求失败";
    *room_page = action != XIAOTAI_ROOM_ACTION_LEAVE;
    return "requested";
}
#endif
