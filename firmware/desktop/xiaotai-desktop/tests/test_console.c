#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "desktop_network.h"
#include "../desktop_console.h"
#include "desktop_debug.h"

static unsigned dials, rooms;
static xiaotai_contact_type_t type;
static xiaotai_room_action_t action;

bool desktop_network_dial(desktop_network_t *network, const xiaotai_contact_t *contact)
{
    assert(network);
    ++dials;
    type = contact->type;
    return true;
}

bool desktop_network_room(desktop_network_t *network, xiaotai_room_action_t requested,
                          const char *code, const char *pw)
{
    assert(network);
    if (requested == XIAOTAI_ROOM_ACTION_JOIN)
        assert(code && !strcmp(code, "123456") && pw && !strcmp(pw, "4321"));
    ++rooms;
    action = requested;
    return true;
}

static desktop_network_view_t view;
static bool send_line(const char *input)
{
    char line[192];
    SDL_strlcpy(line, input, sizeof(line));
    bool room = false;
    const char *response = console_network(line, (desktop_network_t *)&view, &view, &room);
    return !strcmp(response, "requested");
}

static void test_log_levels(void)
{
    desktop_console_t c={0};
    c.log=tmpfile();
    assert(c.log);
    SDL_GetLogOutputFunction(&console_queue.previous,&console_queue.userdata);
    SDL_SetLogOutputFunction(console_output,NULL);
    console_level(&c,LOG_BUSINESS);
    SDL_Log("untrusted test text");
    SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM,"hidden trace");
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM,"session opened");
    console_drain(&c);
    assert(c.count==1 && strstr(console_recent(&c,0),"[INFO] session opened"));
    console_level(&c,LOG_WARNING_EVENT);
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM,"quiet event");
    SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM,"retry");
    console_drain(&c);
    assert(c.count==2 && strstr(console_recent(&c,0),"[WARN] retry"));
    console_level(&c,LOG_FAILURE);
    SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM,"quiet warning");
    SDL_LogError(SDL_LOG_CATEGORY_CUSTOM,"not connected");
    console_drain(&c);
    assert(c.count==3 && strstr(console_recent(&c,0),"[ERROR] not connected"));
    console_level(&c,LOG_DEVELOPMENT);
    SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM,"frame bytes=320");
    console_drain(&c);
    assert(c.count==4 && strstr(console_recent(&c,0),"[DEBUG] frame bytes=320"));
    console_level(&c,LOG_OFF);
    SDL_LogError(SDL_LOG_CATEGORY_CUSTOM,"quiet error");
    console_drain(&c);
    assert(c.count==4);
    rewind(c.log);
    char file[1024]={0};
    assert(fread(file,1,sizeof(file)-1,c.log)>0);
    for (unsigned i=0;i<c.count;i++) assert(strstr(file,console_recent(&c,i)));
    assert(!strstr(file,"untrusted") && !strstr(file,"quiet") && !strstr(file,"hidden"));
    fclose(c.log);
    SDL_SetLogOutputFunction(console_queue.previous,console_queue.userdata);
    console_level(&c,LOG_BUSINESS);
}

int main(void)
{
    test_log_levels();
    char wifi[]="\"guest wifi\" \"\"", bad[]="guest 12345678 extra";
    char *ssid, *password;
    assert(console_wifi_args(wifi,&ssid,&password) && !strcmp(ssid,"guest wifi") && !*password);
    assert(!console_wifi_args(bad,&ssid,&password));
    char reply[160];
#define CMD(name,arg) desktop_debug_command(name,arg,false,false,reply,sizeof(reply))
    assert(strstr(CMD("video-capture","start"), "requires"));
    assert(strstr(CMD("audio-trace","arm"),"armed=1"));
    assert(strstr(CMD("audio-capture","arm"),"armed=1"));
    desktop_debug_begin(11);
    desktop_debug_video(true, true);
    desktop_debug_packet(DBG_AUDIO_TX,1,"abc",3);
    assert(strstr(CMD("audio-trace","status"),"bytes=16"));
    assert(strstr(CMD("audio-capture","status"),"bytes=19"));
    assert(strstr(CMD("media-diag","show"),"audio=1/0"));
    assert(strstr(CMD("media-diag","reset"),"audio=0/0"));
    assert(strstr(desktop_debug_command("video-capture","start",true,true,reply,sizeof(reply)),"armed=1"));
    assert(strstr(desktop_debug_command("downlink-capture","start",true,true,reply,sizeof(reply)),"armed=1"));
    desktop_debug_packet(DBG_VIDEO_RX,1,"abc",3);
    assert(strstr(CMD("video-capture","status"),"frames=0"));
    assert(strstr(CMD("downlink-capture","status"),"frames=1"));
    assert(strstr(CMD("video-submit","pause"),"requires"));
    desktop_debug_command("video-submit","pause",true,true,reply,sizeof(reply));
    assert(desktop_debug_paused());
    desktop_debug_finish(10);
    assert(desktop_debug_paused());
    desktop_debug_finish(11);
    assert(!desktop_debug_paused());
    desktop_debug_begin(12);
    desktop_debug_packet(DBG_AUDIO_TX,1,"abc",3);
    desktop_debug_packet(DBG_VIDEO_RX,1,"abc",3);
    assert(strstr(CMD("audio-capture","status"),"frames=1"));
    assert(strstr(CMD("downlink-capture","status"),"frames=1"));
    desktop_debug_finish(12);
    assert(strstr(CMD("audio-capture","status"),"armed=0"));
    assert(!strcmp(CMD("audio-capture","clear"),"cleared"));
    SDL_Surface *frame=SDL_CreateSurface(800,480,SDL_PIXELFORMAT_RGB24);
    assert(frame && desktop_debug_snapshot(frame,false));
    assert(strstr(CMD("camera-snapshot","status"),"frames=1"));
    assert(desktop_debug_snapshot(frame,true));
    SDL_DestroySurface(frame);
    desktop_debug_reset();
#undef CMD
    desktop_console_t console = {.last_binding=-1,.app_level=3};
    console_toggle(&console,NULL);
    assert(console_append(&console,"status"));
    assert(!console_append(&console,"\nwechat-call") && !console_submit(&console) && !*console.line);
    assert(console_append(&console,"status"));
    console.composing=true;
    assert(!console_submit(&console));
    console_focus(&console,NULL,false);
    assert(!console_submit(&console) && !console_append(&console,"x"));
    console_focus(&console,NULL,true);
    assert(console_submit(&console));
    console_toggle(&console,NULL);
    assert(!console.open && !console_submit(&console) && !*console.line);
    assert(!console_append(&console,"status"));
    console_monitor(&console,&view,10);
    assert(console.count==1);
    console_monitor(&console,&view,11);
    assert(console.count==1);
    console_monitor(&console,&view,90000);
    assert(console.count==1); /* INFO never repeats idle snapshots */
    view.binding=XIAOTAI_BINDING_FAILED;
    view.error=DESKTOP_BINDING_STORAGE;
    console_monitor(&console,&view,91000);
    assert(strstr(console_recent(&console,0),"ERROR") && strstr(console_recent(&console,0),"storage"));
    view.error=DESKTOP_BINDING_EXPIRED;
    console_monitor(&console,&view,92000);
    assert(strstr(console_recent(&console,0),"WARN"));
    view.binding=XIAOTAI_BINDING_ONLINE;
    view.error=DESKTOP_BINDING_NO_ERROR;
    console_monitor(&console,&view,93000);
    assert(strstr(console_recent(&console,0),"INFO") && strstr(console_recent(&console,0),"online"));
    console.app_level=1;
    unsigned kept=console.count;
    view.retrying=true;
    console_monitor(&console,&view,94000);
    assert(console.count==kept);
    console.app_level=3;
    view.retrying=false;
    for (unsigned i=1;i<=70;i++) {
        view.watch_count=i%5;
        console_monitor(&console,&view,12+i);
    }
    assert(console.count==64 && strstr(console_recent(&console,0),"view=0"));
    assert(!console_recent(&console,64));
    assert(strstr(console_recent(&console,1),"view=4"));
    view=(desktop_network_view_t){0};
    char url[128];
    assert(console_url(url,sizeof url,"/tmp/a b#1%"));
    assert(!strcmp(url,"file:///tmp/a%20b%231%25"));
    assert(!console_url(url,10,"/tmp/a b#1%"));
    assert(!console_url(url,sizeof url,"relative/logs"));
    view.contacts_loaded = true;
    view.contacts.count = 2;
    view.contacts.entries[0] = (xiaotai_contact_t){.name="小一", .type=XIAOTAI_CONTACT_DEVICE};
    view.contacts.entries[1] = (xiaotai_contact_t){.name="小二", .type=XIAOTAI_CONTACT_VOIP};
    assert(!send_line("wechat-call"));
    view.binding = XIAOTAI_BINDING_ONLINE;
    assert(!send_line("device-call"));
    assert(!send_line("device-call 小二"));
    assert(!send_line("wechat-call \"小一\""));
    assert(!send_line("wechat-call \"\""));
    assert(dials == 0);
    assert(send_line("wechat-call") && type == XIAOTAI_CONTACT_VOIP);
    assert(!send_line("device-call 小一"));
    view.contacts.entries[0].online=true;
    assert(send_line("device-call \"小一\"") && type == XIAOTAI_CONTACT_DEVICE);
    assert(!send_line("room-join 123456 1234x") && !rooms);
    assert(send_line("room-join 123456 4321") && action == XIAOTAI_ROOM_ACTION_JOIN);
    assert(send_line("room-talk-start") && action == XIAOTAI_ROOM_ACTION_TALK_START);
    view.binding = XIAOTAI_BINDING_FAILED;
    assert(send_line("room-talk-stop") && action == XIAOTAI_ROOM_ACTION_TALK_STOP);
    assert(!send_line("room-talk-start"));
    return 0;
}
