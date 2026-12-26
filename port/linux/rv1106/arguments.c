// SPDX-License-Identifier: MIT
#include "boot.h"
#include "xt_linux.h"
#include "legacy_store.h"
#include "../local.h"
#include "xiaotai/port/log.h"
#include "xiaotai_platform_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(void)
{
    puts("luckfox-tirtc " XIAOTAI_FIRMWARE_VERSION "\n"
         "  [--check-config | --recover-media | --self-test | --offline]\n"
         "  [--state-dir DIR] [--run-dir DIR] [--ca-file PEM]\n"
         "  [--mac-interface wlan0] [--log-level info|warn|error]\n"
         "tirtcctl [--socket PATH] status | binding | ai | interrupt GEN | hangup GEN | exit\n"
         "  bind-confirm TICKET | bind-decline TICKET\n"
         "  accept TICKET | reject TICKET | contacts [refresh] | wxcontacts [refresh]\n"
         "  call INDEX audio BOOK | wxcall INDEX audio|video BOOK\n"
         "  microphone on|off GEN | camera on|off GEN | ai vision on|off GEN\n"
         "  reconnect | cancel GEN | volume N | brightness N\n"
         "  wakeword status | wakeword high|medium|low|off\n"
         "  recognition status|on|off|refresh|replay|stop\n"
         "  recognition cooldown 30|60|120 | recognition speech on|off\n"
         "  room refresh | room view on | room view off ROOM | room ptt down|up ROOM | room leave ROOM\n"
         "BOOK = contacts_generation, GEN = status.generation, ROOM = room.action_generation\n"
         "Use ticket from status.ringing or binding, and refresh the list on stale input.\n"
         "A command acknowledges admission only. Offline mode never starts radios or cloud access.");
}
static int client(int argc,char **argv)
{
    const char *path="/run/luckfox-tirtc/control.sock";
    int first=1;
    if (argc>1 && !strcmp(argv[1],"--socket")) {
        if (argc<4 || !argv[2][0]) return 2;
        path=argv[2]; first=3;
    }
    if (argc<=first || !strcmp(argv[first],"--help")) { usage(); return argc<=first?2:0; }
    char line[XT_LOCAL_LINE]={0};
    size_t n=0;
    for (int i=first;i<argc;++i) {
        size_t part=strlen(argv[i]);
        if (!part || part+1>=sizeof(line)-n || strpbrk(argv[i],"\n\r")) return 2;
        if (i!=first) line[n++]=' ';
        memcpy(line+n,argv[i],part);
        n+=part;
    }
    char *reply=malloc(XT_LOCAL_LIMIT);
    if (!reply) return 1;
    int rc=xt_local_send(path,line,reply,XT_LOCAL_LIMIT);
    if (!rc) {
        puts(reply);
        const char *success=!strcmp(line,"status")?"\"process_running\":true":"\"accepted\":true";
        if (!strstr(reply,success)) rc=1;
    } else fprintf(stderr,"local control unavailable (%d)\n",rc);
    free(reply);
    return rc?1:0;
}
int xt_boot_options(int argc,char **argv,xt_boot_t *o)
{
    if (argc<1 || !argv || !argv[0]) return 2;
    const char *name=strrchr(argv[0],'/');
    name=name?name+1:argv[0];
    if (!strcmp(name,"tirtcctl")) return client(argc,argv);
    *o=(xt_boot_t){.interface="wlan0",.ca="/etc/ssl/certs/ca-certificates.crt"};
    const char *level="warn";
    for (int i=1;i<argc;++i) {
        const char *s=argv[i];
        if (!strcmp(s,"--help")) { usage(); return 0; }
        if (!strcmp(s,"--version")) { puts(XIAOTAI_FIRMWARE_VERSION); return 0; }
        if (!strcmp(s,"--self-test")) { o->self_test=true; continue; }
        if (!strcmp(s,"--offline")) { o->offline=true; continue; }
        if (!strcmp(s,"--check-config")) { o->check=true; continue; }
        if (!strcmp(s,"--recover-media")) { o->recover=true; continue; }
        if (++i==argc || !argv[i][0]) return 2;
        if (!strcmp(s,"--mac-interface")) o->interface=argv[i];
        else if (!strcmp(s,"--run-dir")) o->run=argv[i];
        else if (!strcmp(s,"--state-dir")) o->state=argv[i];
        else if (!strcmp(s,"--ca-file")) o->ca=argv[i];
        else if (!strcmp(s,"--log-level")) level=argv[i];
        else return 2;
    }
    if (o->self_test+o->offline+o->check+o->recover>1 ||
        (strcmp(level,"info") && strcmp(level,"warn") && strcmp(level,"error"))) return 2;
    if (xt_linux_install_signals()) return 78;
    setvbuf(stdout,NULL,_IOLBF,0);
    setvbuf(stderr,NULL,_IOLBF,0);
    if (o->self_test) {
        o->offline=true;
        strcpy(o->private_dir,"/tmp/xt-self-XXXXXX");
        if (!mkdtemp(o->private_dir)) return 78;
        o->state=o->private_dir;
        o->run=o->private_dir;
    }
    if (o->offline && (!o->run || !o->state)) {
        fprintf(stderr,"--offline requires separate --run-dir and --state-dir\n");
        return 2;
    }
    if (!o->run) o->run="/run/luckfox-tirtc";
    if (!o->state) o->state="/userdata/tirtc";
    if (*o->state!='/' || *o->run!='/' || *o->ca!='/') return 2;
    const char *clear[]={"DEVICE_ID","DEVICE_KEY","DEVICE_MAC","TIRTC_INSECURE",
        "TIRTC_ENDPOINT","UP_AUDIO_FILE","UP_VIDEO_FILE","AI_AUDIO_FILE",NULL};
    for (int i=0;clear[i];++i) unsetenv(clear[i]);
    if (!xt_linux_map_legacy_storage()) return 78;
    if (setenv("HDR_MODE","0",1) || setenv("XIAOTAI_STATE_DIR",o->state,1) || setenv("XIAOTAI_CA_FILE",o->ca,1) ||
        setenv("TIRTC_CA_FILE",o->ca,1) || setenv("LUCKFOX_VQE_CONFIG",
        "/userdata/luckfox-tirtc/current/config/config_aivqe.json",0)) return 78;
    uint8_t selected=!strcmp(level,"info")?XIAOTAI_LOG_LEVEL_INFO:
        !strcmp(level,"error")?XIAOTAI_LOG_LEVEL_ERROR:XIAOTAI_LOG_LEVEL_WARN;
    if (xiaotai_log_set_level(selected) || xiaotai_log_set_system_level(selected)) return 78;
    return -1;
}
int xt_boot_finish(xt_boot_t *o,int status)
{
    if (o->private_dir[0]) (void)rmdir(o->private_dir);
    return status;
}
