from config_store_fixture import config_store_fixture
"""Replay manual recovery versus delayed background credential persistence."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

COMMON = ROOT/'platforms/common/include'

class RecoveryIdentity(unittest.TestCase):
    def test_platform_storage_recovery_excludes_background_writers(self):
        p=ROOT/'platforms/esp-idf/components/runtime_config/src/runtime_config.c'
        src=p.read_text()
        save='runtime_config_save_tirtc'
        clear='runtime_config_clear_tirtc'
        recovery='runtime_config_recover_tirtc'
        typ='runtime_tirtc_config_t'
        rawsave='save_tirtc_unlocked'
        rawclear='clear_tirtc_unlocked'
        run_c(config_store_fixture() + r'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "xiaotai_identity_gate.h"
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE -2
typedef int esp_err_t;
typedef struct {int identity;} runtime_tirtc_config_t;
static xiaotai_identity_gate_t s_identity_gate;
static int stored,fail,overlap,writes;
''' + f'static int {rawsave}(const {typ} *v);\nstatic int {rawclear}(void);\n' +
              function(src,save)+function(src,clear)+function(src,recovery)+f'''
static int {rawsave}(const {typ} *v){{
 if(overlap){{overlap=0;assert({recovery}(NULL)!=0);}}
 if(fail)return -1;
 stored=v->identity;writes++;return 0;
}}
static int {rawclear}(void){{if(fail)return -1;stored=0;writes++;return 0;}}
int main(void){{
 {typ} background={{.identity=1}},manual={{.identity=2}};
 overlap=1;assert({save}(&background)==0 && stored==1);
 fail=1;assert({recovery}(NULL)!=0);fail=0;
 assert({save}(&background)==0);
 assert({recovery}(NULL)==0 && stored==0);
 int before=writes;
 assert({save}(&background)!=0 && stored==0 && writes==before);
 assert({clear}()!=0 && writes==before);
 /* Reboot scheduling failure may leave the console running: retry must work. */
 assert({recovery}(&manual)==0 && stored==2);
 fail=1;assert({recovery}(NULL)!=0);fail=0;
 assert({save}(&background)!=0 && stored==2);
 assert({recovery}(NULL)==0 && stored==0);
}}
''',[COMMON])

    def test_serial_identity_commands_use_recovery_transaction(self):
        esp=(ROOT/'platforms/esp-idf/components/starter_console/src/starter_console.c').read_text()
        self.assertIn('runtime_config_recover_tirtc(&config)',function(esp,'command_tirtc_set'))
        self.assertIn('runtime_config_recover_tirtc(NULL)',function(esp,'command_tirtc_clear'))

if __name__=='__main__':unittest.main()
