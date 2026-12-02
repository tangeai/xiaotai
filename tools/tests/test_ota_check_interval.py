"""Replay reconnects against the OTA admission code on both ESP and BK."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_s3_product_regressions import function

ROOT = Path(__file__).resolve().parents[2]
BK = ROOT / 'platforms/beken/runtime/src/xiaotai_platform_client.c'
ESP = ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c'


class OtaAdmission(unittest.TestCase):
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
