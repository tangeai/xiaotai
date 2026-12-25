"""Replay public AI requests and assert actionable global-mute feedback."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

RUNTIME = ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c'

class AIGlobalMuteFeedback(unittest.TestCase):
    def test_ai_rejection_explains_global_mute_and_how_to_reenable(self):
        source = RUNTIME.read_text()
        start = function(source, 'begin_ai_session')
        # SDK/media acquisition follows this boundary; rejected starts must never reach it.
        start = start[:start.index('    starter_tirtc_accept_h5(false);')] + 'accepted++;}'
        run_c('#include \"' + str(ROOT / 'product/include/xiaotai_ai_feedback.h') + '\"\n' + r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ESP_OK 0
#define EVENT_AI_START 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGW(tag,...) snprintf(log_text,sizeof(log_text),__VA_ARGS__)
#define STARTER_RUNTIME_WAITING 0
#define STARTER_RUNTIME_H5_ACTIVE 1
#define STARTER_RUNTIME_AI_CONNECTING 2
#define STARTER_RUNTIME_AI_ACTIVE 3
#define STARTER_RUNTIME_CALL_ACTIVE 6
#define STARTER_RUNTIME_ROOM_CONNECTING 8
#define STARTER_RUNTIME_ROOM_ACTIVE 9
#define AI_READY_WAIT_TIMEOUT_MS 15000
typedef int starter_runtime_state_t;
typedef int esp_err_t;
static int state, queued, accepted, cancelled;
static bool ready=true, muted, s_room_page_active, s_ai_start_pending;
static int64_t s_ai_ready_deadline_ms;
static char message[193],log_text[512];
static int64_t now_ms(void){return 100;}
static int session_state(void){return state;}
static const char *starter_runtime_state_name(int s){return "test";}
static bool platform_client_ready(void){return ready;}
static bool starter_tirtc_started(void){return ready;}
static struct {bool microphone_muted;} starter_media_status(void){return (__typeof__(starter_media_status())){muted};}
static void starter_media_cancel_ai_preroll(uint32_t token){cancelled++;}
static void product_set_ai_start_pending(bool pending,const char *text){snprintf(message,sizeof(message),"%s",text);}
static void room_set_foreground(bool active){s_room_page_active=active;}
static int enqueue_simple(int event,const char *action){queued=event;return ESP_OK;}
''' + function(source, 'starter_runtime_ai_start') + start + r'''
static void request(void){
 assert(starter_runtime_ai_start()==ESP_OK && queued==EVENT_AI_START);
 begin_ai_session(0, false);
}
int main(void){
 int states[]={STARTER_RUNTIME_WAITING,STARTER_RUNTIME_H5_ACTIVE,STARTER_RUNTIME_ROOM_ACTIVE};
 for(unsigned i=0;i<sizeof(states)/sizeof(states[0]);i++){
  state=states[i];muted=true;s_ai_start_pending=true;s_ai_ready_deadline_ms=123;
  for(int j=0;j<2;j++){
   request();assert(accepted==0 && muted);
   assert(!s_ai_start_pending && s_ai_ready_deadline_ms==0);
   assert(strcmp(message,"麦克风已关闭，请在设置中开启")==0);
   assert(strstr(log_text,"global microphone muted"));
  }
 }
 muted=false;state=STARTER_RUNTIME_CALL_ACTIVE;request();
 assert(strcmp(message,"现在暂时不能开始对话")==0 && accepted==0);
 state=STARTER_RUNTIME_WAITING;ready=false;request();
 assert(s_ai_start_pending && strstr(message,"AI 服务启动中"));
 ready=true;request();assert(accepted==1 && !muted);
 assert(cancelled==7);
}
''')


if __name__ == '__main__':
    unittest.main()
