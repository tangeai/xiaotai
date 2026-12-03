"""Replay reconnects against the OTA admission code on both ESP and BK."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from test_s3_product_regressions import function, run_c

ROOT = Path(__file__).resolve().parents[2]
BK = ROOT / 'platforms/beken/runtime/src/xiaotai_platform_client.c'
ESP = ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c'


class OtaAdmission(unittest.TestCase):
    def test_bk_mqtt_ack_precedes_ota_notification(self):
        source = BK.read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define BK_OK 0
#define BK_FAIL -1
#define BK_LOGD(...) ((void)0)
typedef void (*xiaotai_platform_signal_fn)(const char *,size_t,void *);
static unsigned pubacks, acknowledgements, notifications;
static const char command[]="device/sn_test/cmd";
static const char ack[]="device/sn_test/ack";
static const char payload[]="{\"type\":\"ota_check\"}";
static int mqtt_send_frame(int socket,uint8_t header,const uint8_t *data,size_t size) {
    assert(header==0x40 && size==2 && data[0]==0 && data[1]==9);
    pubacks++;
    return BK_OK;
}
static int mqtt_send_publish(int socket,const char *topic,const char *data,uint16_t id,bool qos) {
    assert(pubacks==1 && !strcmp(topic,ack) && !strcmp(data,"{\"ack\":true}") && id==1 && qos);
    acknowledgements++;
    return BK_OK;
}
static void on_signal(const char *data,size_t size,void *ctx) {
    assert(acknowledgements==1 && size==sizeof(payload)-1 && !memcmp(data,payload,size));
    notifications++;
}
''' + function(source, 'mqtt_handle_online_publish') + r'''
int main(void) {
    uint8_t packet[2+sizeof(command)-1+2+sizeof(payload)-1] = {0,sizeof(command)-1};
    const size_t topic_end=2+sizeof(command)-1;
    memcpy(packet+2,command,sizeof(command)-1);
    packet[topic_end+1]=9;
    memcpy(packet+topic_end+2,payload,sizeof(payload)-1);
    uint16_t outgoing_id=0;
    assert(mqtt_handle_online_publish(0,0x32,packet,sizeof(packet),command,
                "device/sn_test/notify",ack,&outgoing_id,on_signal,NULL)==BK_OK);
    assert(pubacks==1 && acknowledgements==1 && notifications==1);
}
''')

    def test_platform_notifications_coalesce_and_wait_for_idle(self):
        bk_app = BK.with_name('xiaotai_app.c')
        for path, predicate in (
            (ESP, r'strcmp\(signal, XIAOTAI_SIGNAL_NAME_OTA_CHECK\) == 0'),
            (bk_app, r'signal->type == XIAOTAI_SIGNAL_OTA_CHECK'),
        ):
            with self.subTest(platform=path):
                source = path.read_text()
                branch = re.search(r'if \(' + predicate + r'\) \{[^}]+\}', source)
                service = re.search(
                    r'xiaotai_ota_notification_service\(&s_ota_notification,[^;]+;', source,
                )
                adapter = ('const char *signal = "ota_check";' if path == ESP else
                           'const xiaotai_signal_view_t *signal = &ota_signal;')
                code = r'''
#include <assert.h>
#include <string.h>
#include "xiaotai_ota_interval.h"
#include "xiaotai_signal.h"
static xiaotai_ota_notification_t s_ota_notification __attribute__((unused));
static const xiaotai_signal_view_t ota_signal __attribute__((unused)) = {
    .type = XIAOTAI_SIGNAL_OTA_CHECK,
};
static uint32_t clock_ms;
static unsigned submissions;
static int result;
static int check_firmware_update(void) { submissions++; return result; }
static int xiaotai_platform_ota_check(void) { return check_firmware_update(); }
static uint32_t now_ms(void) { return clock_ms; }
static uint32_t rtos_get_time(void) { return clock_ms; }
#define cJSON_Delete(root) ((void)0)
static void receive_notification(void) {
''' + adapter + '(void)signal;\n' + (branch[0] if branch else '') + r'''
}
static void runtime_tick(bool idle, bool queue_empty) {
''' + (service[0] if service else '') + r'''
}
int main(void) {
    clock_ms = UINT32_MAX - 5;
    receive_notification();
    receive_notification();
    runtime_tick(false,true);
    runtime_tick(true,false);
    assert(submissions == 0);
    result = -1;
    runtime_tick(true,true);
    assert(submissions == 1);
    receive_notification();
    runtime_tick(true,true);
    clock_ms += XIAOTAI_OTA_NOTIFICATION_RETRY_MS - 1;
    runtime_tick(true,true);
    assert(submissions == 1);
    clock_ms++;
    result = 0;
    runtime_tick(true,true);
    assert(submissions == 2);
    clock_ms += XIAOTAI_OTA_INTERVAL_MS;
    runtime_tick(true,true);
    assert(submissions == 2);
    receive_notification();
    runtime_tick(true,true);
    assert(submissions == 3);
}
'''
                run_c(code, include_dirs=(ROOT / 'product/include',))

    def test_both_platforms_reserve_interval_before_submitting(self):
        for path in (BK, ESP):
            with self.subTest(platform=path), tempfile.TemporaryDirectory() as tmp:
                source = path.read_text()
                body = function(source, 'schedule_firmware_check')
                code = """
#include <assert.h>
#include "xiaotai_ota_interval.h"
static uint32_t clock_ms;
static unsigned submissions;
static uint32_t now_ms(void){return clock_ms;}
static uint32_t rtos_get_time(void){return clock_ms;}
static void check_firmware_update(void){submissions++;}
static void submit_ota_worker(void){submissions++;}
""" + body + """
int main(void){
    clock_ms = UINT32_MAX - 5;
    schedule_firmware_check();
    schedule_firmware_check();
    assert(submissions == 1);
    clock_ms += XIAOTAI_OTA_INTERVAL_MS - 1;
    schedule_firmware_check();
    assert(submissions == 1);
    clock_ms++;
    schedule_firmware_check();
    assert(submissions == 2);
}
"""
                p = Path(tmp)
                (p/'main.c').write_text(code)
                subprocess.run(['cc','-std=c11','-I',str(ROOT/'product/include'),str(p/'main.c'),'-o',str(p/'test')],check=True)
                subprocess.run([str(p/'test')],check=True)
                owner = function(source, 'mqtt_online_session' if path == BK else 'handle_voip_profile')
                self.assertIn('schedule_firmware_check();',owner)
                self.assertNotIn('check_firmware_update(',owner)
                if path == BK:
                    submit = function(source,'submit_ota_worker')
                    self.assertIn('rtos_create_thread(',submit)
                    self.assertNotIn('check_firmware_update(',submit)
                    self.assertIn('check_firmware_update(',function(source,'ota_check_worker'))


if __name__ == '__main__':
    unittest.main()
