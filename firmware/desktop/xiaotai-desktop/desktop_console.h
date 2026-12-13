#pragma once
#include <SDL3/SDL.h>
#include <stdio.h>
#include <time.h>
#include <stdarg.h>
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
    char frozen[5][192];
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
    char directory[4096], recent[64][192];
    unsigned next, count, offset;
    int last_binding, last_owner, last_state, last_error;
    unsigned last_flags, last_wx;
    int last_wx_result;
    unsigned last_generation, last_watch_denied, last_viewers;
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

/* Match the serial console: 0=off, 1=error, 2=warn, 3=info, 4=debug. */
enum { LOG_OFF, LOG_FAILURE, LOG_WARNING_EVENT, LOG_BUSINESS, LOG_DEVELOPMENT };
static void console_level(desktop_console_t *c, int level)
{
    static const SDL_LogPriority priorities[] = {SDL_LOG_PRIORITY_COUNT, SDL_LOG_PRIORITY_ERROR,
        SDL_LOG_PRIORITY_WARN, SDL_LOG_PRIORITY_INFO, SDL_LOG_PRIORITY_DEBUG};
    c->app_level=level;
    SDL_SetLogPriority(SDL_LOG_CATEGORY_APPLICATION,priorities[level]);
    SDL_SetLogPriority(SDL_LOG_CATEGORY_CUSTOM,priorities[level]);
}

static void console_event(desktop_console_t *c,int level,const char *format,...)
{
    if (level>c->app_level || !level) return;
    static const char *const names[]={"","ERROR","WARN","INFO","DEBUG"};
    char text[150], stamp[32]="";
    va_list args;
    va_start(args,format);
    SDL_vsnprintf(text,sizeof(text),format,args);
    va_end(args);
    time_t now=time(NULL);
    struct tm *date=localtime(&now);
    if (date) strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",date);
    char *entry=c->recent[c->next];
    SDL_snprintf(entry,sizeof(c->recent[0]),"%s [%s] %s",stamp+11,names[level],text);
    if (c->log) {
        fprintf(c->log,"%.10s %s\n",stamp,entry);
        fflush(c->log);
    }
    c->next=(c->next+1)%64;
    if (c->count<64) ++c->count;
    if (c->offset && c->offset+5<c->count) ++c->offset;
}

/* Only audited media messages use CUSTOM. Never persist arbitrary SDL errors,
 * device names, commands, URLs or server payloads. Callbacks never touch the UI
 * or a FILE. The queue outlives a window, including late SDK callbacks. */
typedef struct { int level; char text[150]; } console_record_t;
static struct {
    SDL_SpinLock lock;
    console_record_t rows[64];
    unsigned head,count,dropped;
    SDL_LogOutputFunction previous;
    void *userdata;
} console_queue;

static void SDLCALL console_output(void *data,int category,SDL_LogPriority priority,const char *message)
{
    (void)data;
    if (console_queue.previous) console_queue.previous(console_queue.userdata,category,priority,message);
    if (category!=SDL_LOG_CATEGORY_CUSTOM || !message) return;
    console_record_t row={.level=priority>=SDL_LOG_PRIORITY_ERROR ? LOG_FAILURE :
        priority==SDL_LOG_PRIORITY_WARN ? LOG_WARNING_EVENT :
        priority==SDL_LOG_PRIORITY_INFO ? LOG_BUSINESS : LOG_DEVELOPMENT};
    SDL_strlcpy(row.text,message,sizeof(row.text));
    SDL_LockSpinlock(&console_queue.lock);
    if (console_queue.count<64)
        console_queue.rows[(console_queue.head+console_queue.count++)%64]=row;
    else ++console_queue.dropped;
    SDL_UnlockSpinlock(&console_queue.lock);
}

static void console_drain(desktop_console_t *c)
{
    for (unsigned i=0;i<64;++i) {
        SDL_LockSpinlock(&console_queue.lock);
        unsigned lost=console_queue.dropped;
        console_queue.dropped=0;
        bool empty=!console_queue.count;
        console_record_t row=console_queue.rows[console_queue.head];
        if (!empty) {
            console_queue.head=(console_queue.head+1)%64;
            --console_queue.count;
        }
        SDL_UnlockSpinlock(&console_queue.lock);
        if (lost) console_event(c,LOG_WARNING_EVENT,"log queue dropped %u events",lost);
        if (empty) break;
        console_event(c,row.level,"%s",row.text);
    }
}

static void console_init(desktop_console_t *c)
{
    console_level(c,LOG_BUSINESS);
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

    (void)now;
    console_drain(c);
    bool first=c->last_binding<0;
    static const char *const binding[]={"idle","reporting","subscribing","waiting for grant",
        "waiting for confirmation","connecting","online","failed"};
    static const char *const errors[]={"none","network","code expired","identity storage",
        "grant interrupted","profile"};
    static const char *const owners[]={"idle","H5","AI","device","WeChat","room"};
    static const char *const states[]={"idle","viewing","connecting","active","incoming",
        "dialing","active","ending","room connecting","room active"};
#define NAME(table,n) ((unsigned)(n)<SDL_arraysize(table) ? table[(unsigned)(n)] : "unknown")
    const unsigned flags=net->mqtt_ready | (net->rtc_ready<<1) | (net->dial_error<<2) |
        (net->room_error<<3) | (net->room.joined<<4) | (net->room.talking<<5) |
        (net->contacts_error<<6) | (net->audio_available<<7) | (net->retrying<<8) |
        (net->sdk_missing<<9);
    const unsigned changed=first ? flags : flags^c->last_flags;
    if (first || c->last_binding!=(int)net->binding || c->last_error!=(int)net->error) {
        if (net->error || net->binding==XIAOTAI_BINDING_FAILED)
            console_event(c,net->error==DESKTOP_BINDING_EXPIRED || net->retrying ?
                LOG_WARNING_EVENT : LOG_FAILURE,"binding %s: %s (error=%d)",
                NAME(binding,net->binding),NAME(errors,net->error),net->error);
        else console_event(c,LOG_BUSINESS,"binding %s",NAME(binding,net->binding));
    }
    if (changed&3) console_event(c,(!first && (c->last_flags & ~flags & 3)) ? LOG_WARNING_EVENT :
        LOG_BUSINESS,"MQTT %s, RTC %s",net->mqtt_ready?"connected":"offline",net->rtc_ready?"ready":"offline");
    if (changed&128) console_event(c,net->audio_available?LOG_BUSINESS:LOG_WARNING_EVENT,
                                 "audio %s",net->audio_available?"available":"unavailable");
    if (changed&flags&256) console_event(c,LOG_WARNING_EVENT,"network retry");
    if (changed&flags&512) console_event(c,LOG_FAILURE,"TiRTC SDK missing");
    if ((changed&flags&4) && !net->wx_result) console_event(c,LOG_FAILURE,"dial failed");
    if (changed&flags&8) console_event(c,LOG_FAILURE,"room request failed");
    if (changed&flags&64) console_event(c,LOG_FAILURE,"contacts request failed");
    if (changed&16) console_event(c,LOG_BUSINESS,"room %s",net->room.joined?"joined":"left");
    if (changed&32) console_event(c,LOG_BUSINESS,"PTT %s",net->room.talking?"started":"stopped");
    if (net->watch_denied!=c->last_watch_denied && net->watch_denied)
        console_event(c,LOG_WARNING_EVENT,"H5 request denied");
    if ((!first || net->owner) && (c->last_owner!=(int)net->owner ||
            c->last_state!=(int)net->call || c->last_generation!=net->call_generation)) {
        if (net->owner==XIAOTAI_OWNER_NONE)
            console_event(c,LOG_BUSINESS,"%s ended",NAME(owners,c->last_owner));
        else console_event(c,LOG_BUSINESS,"%s %s%s",NAME(owners,net->owner),
            net->video?"video ":"",NAME(states,net->call));
    }
    if (c->last_wx!=net->wx_trace || c->last_wx_result!=net->wx_result) {
        if (net->wx_trace & (WX_TIMEOUT|WX_MISMATCH|WX_INVALID|WX_OVERSIZE))
            console_event(c,LOG_WARNING_EVENT,"WeChat timeout or invalid signal trace=0x%x",net->wx_trace);
        if (net->wx_result && c->last_wx_result!=net->wx_result)
            console_event(c,LOG_FAILURE,"WeChat dial failed result=%d",net->wx_result);
        console_event(c,LOG_DEVELOPMENT,"WeChat trace=0x%x result=%d",net->wx_trace,net->wx_result);
    }
    if (c->last_viewers!=net->watch_count)
        console_event(c,LOG_BUSINESS,"H5 view=%u",net->watch_count);
    c->last_flags=flags;
    c->last_viewers=net->watch_count;
    c->last_watch_denied=net->watch_denied;
    c->last_generation=net->call_generation;
    c->last_owner=net->owner;
    c->last_state=net->call;
    c->last_error=net->error;
    c->last_binding=net->binding;
    c->last_wx=net->wx_trace;
    c->last_wx_result=net->wx_result;
#undef NAME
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
