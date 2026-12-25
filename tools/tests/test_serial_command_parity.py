"""Both platform registries and both handbooks must expose portable service commands."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ESP = ROOT / 'platforms/esp-idf/components/starter_console/src/starter_console.c'
PORTABLE = set('ota-check ota-status help status version restart wifi-change wifi-set wifi-clear wificlear tirtc-set tirtc-clear log-level task-diag ai-start ai-stop device-call device-answer wechat-call wechat-answer call-answer call-hangup call-status room-status room-sync room-join room-leave room-talk-start room-talk-stop ep-show ep-set ep-reset ntp-show ntp-set ntp-reset'.split())


class SerialCommandParity(unittest.TestCase):
    def test_platform_registries_and_manuals(self):
        esp = set(re.findall(r'register_command\(\s*"([a-z-]+)"', ESP.read_text())) | {'help'}
        self.assertFalse(PORTABLE - esp, sorted(PORTABLE - esp))
        esp_probes = set('video-submit media-diag audio-trace audio-capture face-animation voice-config voice-diag voice-test'.split())
        esp_experimental = {'aquarium-open', 'aquarium-status', 'aquarium-return',
                            'script-app', 'call-wideband'}
        self.assertEqual(esp - PORTABLE, esp_probes | esp_experimental | {"audio-control"})
        for suffix in ('md', 'en.md'):
            text = (ROOT / f'docs/development/SERIAL_COMMANDS.{suffix}').read_text()
            commands = set(re.findall(r'`([a-z][a-z-]+)(?=[ `])', text))
            self.assertFalse(esp - commands, sorted(esp - commands))


    def test_register_full_esp_console_with_packet_trace(self):
        from test_s3_product_regressions import function, run_c
        source = ESP.read_text()
        registry = function(source, 'register_console_commands')
        handlers = set(re.findall(r'\b(command_[a-z_]+)\)', registry))
        entries = re.search(r'static console_entry_t s_command_entries\[\d+\];', source)[0]
        run_c("""
#include <assert.h>
#include <string.h>
typedef int esp_err_t;
typedef int (*esp_console_cmd_func_t)(int,char**);
typedef struct {const char *command,*help;esp_console_cmd_func_t func;} esp_console_cmd_t;
typedef struct {const char *name;esp_console_cmd_func_t function;} console_entry_t;
static size_t s_command_count;
#define CONFIG_STARTER_AUDIO_PACKET_TRACE 1
#define CONFIG_STARTER_AQUARIUM 1
#define CONFIG_STARTER_SCRIPT_APP 1
#define CONFIG_STARTER_CALL_WIDEBAND_TRIAL 1
#define CONFIG_IDF_TARGET_ESP32S3 1
#define ESP_OK 0
#define ESP_ERR_NO_MEM 1
#define ESP_RETURN_ON_ERROR(expr,tag,msg) do {int rc=(expr);if(rc)return rc;} while(0)
static int dispatch_command(int n,char**v){return 0;}
static int esp_console_cmd_register(const esp_console_cmd_t *c){return 0;}
""" + entries + '\n' + '\n'.join(f'#define {h} dispatch_command' for h in handlers)
              + '\n' + function(source, 'register_command') + registry
              + '\nint main(void){assert(register_console_commands()==ESP_OK);}')

    def test_esp_commands_submit_intents_and_propagate_failure(self):
        from test_s3_product_regressions import run_c, function
        source = ESP.read_text()
        handlers = ''.join(function(source, name) for name in (
            'request_result', 'command_dial', 'command_call_control', 'command_room_control',
            'command_wifi_change', 'command_log_level'))
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int esp_err_t;
typedef int esp_log_level_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define STARTER_RUNTIME_WAITING 0
#define STARTER_CONTACT_WECHAT 1
#define STARTER_CONTACT_DEVICE 0
#define CONFIG_LOG_MAXIMUM_LEVEL 3
static int last, fail, source, pressed, app=3, sdk=4;
static const char *esp_err_to_name(int err){return "error";}
static const char *name_arg, *password_arg;
static struct {int state;} network;
#define starter_runtime_status_snapshot() network
static int wifi_manager_request_provisioning(void){last=1;return fail;}
static int starter_runtime_wechat_quick_call(void){last=2;return fail;}
static int starter_runtime_dial_named(int src,const char *name){last=3;source=src;name_arg=name;return fail;}
static int starter_runtime_call_accept(void){last=4;return fail;}
static int starter_runtime_call_hangup(void){last=5;return fail;}
static int starter_runtime_accept_from(int src){last=6;source=src;return fail;}
static int starter_runtime_room_join(const char *name,const char *pw){last=7;name_arg=name;password_arg=pw;return fail;}
static int starter_runtime_room_refresh(void){last=8;return fail;}
static int starter_runtime_room_leave(void){last=9;return fail;}
static int starter_runtime_room_ptt(bool down){last=10;pressed=down;return fail;}
static int esp_log_level_get(const char *tag){return app;}
static void esp_log_level_set(const char *tag,int level){app=level;}
static int starter_tirtc_log_level(void){return sdk;}
static void starter_tirtc_set_log_level(int level){sdk=level;}
''' + handlers + r'''
#define RUN(handler,...) handler(sizeof((char*[]){__VA_ARGS__})/sizeof(char*),(char*[]){__VA_ARGS__})
int main(void){
 assert(RUN(command_wifi_change,"wifi-change")==0 && last==1);
 network.state=1;last=0;assert(RUN(command_wifi_change,"wifi-change")==1 && !last);
 assert(RUN(command_dial,"wechat-call")==0 && last==2);
 assert(RUN(command_dial,"device-call","sister")==0 && last==3 && source==0 && !strcmp(name_arg,"sister"));
 assert(RUN(command_dial,"wechat-call","test")==0 && last==3 && source==1);
 last=0;assert(RUN(command_dial,"device-call")==1 && !last);
 assert(RUN(command_call_control,"call-answer")==0 && last==4);
 assert(RUN(command_call_control,"call-hangup")==0 && last==5);
 assert(RUN(command_call_control,"device-answer")==0 && last==6 && source==0);
 assert(RUN(command_call_control,"wechat-answer")==0 && last==6 && source==1);
 assert(RUN(command_room_control,"room-join","123456","0000")==0 && last==7 && !strcmp(password_arg,"0000"));
 assert(RUN(command_room_control,"room-join","123456")==0 && password_arg==NULL);
 assert(RUN(command_room_control,"room-sync")==0 && last==8);
 assert(RUN(command_room_control,"room-leave")==0 && last==9);
 assert(RUN(command_room_control,"room-talk-start")==0 && last==10 && pressed);
 assert(RUN(command_room_control,"room-talk-stop")==0 && !pressed);
 fail=1;assert(RUN(command_room_control,"room-sync")==1);
 assert(RUN(command_log_level,"log-level","app","4")==0 && app==4);
 assert(RUN(command_log_level,"log-level","tirtc","17")==0 && sdk==17);
 assert(RUN(command_log_level,"log-level","app","5")==1 && app==4);
 assert(RUN(command_log_level,"log-level","tirtc","3x")==1 && sdk==17);
 assert(RUN(command_log_level,"log-level","tirtc","-1")==1 && sdk==17);
}
''')


if __name__ == '__main__':
    unittest.main()
