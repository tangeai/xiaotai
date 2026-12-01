"""Replay media ownership and enrollment at OTA admission."""
import subprocess
import tempfile
import unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[2]


class Idle(unittest.TestCase):
    def test_only_bound_idle_owner_allows_upgrade(self):
        code = '''
#include <assert.h>
#include "xiaotai_runtime.h"
int main(void) {
    xiaotai_runtime_t r;
    xiaotai_runtime_init(&r);
    assert(xiaotai_ota_idle(&r,true,false));
    assert(!xiaotai_ota_idle(&r,false,false));
    assert(!xiaotai_ota_idle(&r,true,true));
    for (int owner=XIAOTAI_OWNER_STREAM;owner<=XIAOTAI_OWNER_ROOM;owner++) {
        r.owner=owner;
        assert(!xiaotai_ota_idle(&r,true,false));
    }
    r.owner=XIAOTAI_OWNER_NONE;
    assert(xiaotai_runtime_offer_incoming(&r,XIAOTAI_OWNER_WECHAT_VOIP,0,100));
    assert(!xiaotai_ota_idle(&r,true,false));
}'''
        with tempfile.TemporaryDirectory() as tmp:
            binary=Path(tmp)/'idle'
            subprocess.run(['cc','-Werror','-x','c','-','-I',str(ROOT/'product/include'),
                            str(ROOT/'product/src/xiaotai_runtime.c'),'-o',str(binary)],
                           input=code,text=True,check=True)
            subprocess.run([binary],check=True)


if __name__=='__main__':
    unittest.main()
