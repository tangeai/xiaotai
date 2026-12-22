import os
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]


class Release(unittest.TestCase):
    def test_provisioning_does_not_log_credentials_or_advertise_a_hotspot(self):
        byle = ROOT / "platforms/byle"
        network = (byle / "runtime/src/xiaotai_network.c").read_text(encoding="utf8")
        ui = (byle / "src/xiaotai_headless_ui.c").read_text(encoding="utf8")
        self.assertIn('xiaotai_ui_show_network_setup("BLE:', network)
        self.assertNotRegex(network, r"(?s)BK_LOG\w*\([^;]*credentials->password")
        self.assertNotIn("XIAOTAI_PROVISION_UART_SHOW_PASSWORD", network)
        self.assertNotRegex(ui, r"(?s)BK_LOG\w*\([^;]*,\s*code\b")
        self.assertNotIn("192.168.6.1", ui)
        self.assertNotIn("provisioning hotspot", ui)

    def test_release_overrides_inherited_diagnostics(self):
        sys.path.insert(0, str(ROOT/'tools'))
        try:
            from build import build_environment
        finally:
            sys.path.pop(0)
        env = build_environment(True, dict(os.environ, BYLE_PROFILE='diagnostic'))
        result = subprocess.check_output(
            ['bash', '-c', 'source third_party/tools/byle_profile.sh && '
             'echo "$BYLE_PROFILE $XIAOTAI_NET_DIAG $XIAOTAI_START209"'],
            cwd=ROOT, text=True, env=env)
        self.assertEqual(result.strip(), 'release 0 0')

    @unittest.skipIf(os.name == 'nt', 'validation packager uses POSIX file locks')
    def test_validation_board_selection(self):
        from unittest.mock import patch
        sys.path.insert(0, str(ROOT/'tools'))
        try:
            import package_validation_firmware as pack
        finally:
            sys.path.pop(0)
        with patch.object(pack, 'package_candidates', return_value=[]) as package:
            with patch.object(sys, 'argv', ['package_validation_firmware.py']):
                pack.main()
            boards, selected = package.call_args.args[1:3]
            self.assertTrue(any(b.data['platform'] == 'byle' for b in boards))
            self.assertEqual(selected, [b for b in boards if b.data['platform'] != 'byle'])
            with patch.object(sys, 'argv', ['package_validation_firmware.py',
                                            '--board', 'ace86s-baseboard-v3']):
                with self.assertRaises(SystemExit) as failed:
                    pack.main()
                self.assertEqual(failed.exception.code, 2)
            package.assert_called_once()

    def test_board_dispatch(self):
        run = subprocess.run([sys.executable, '-B', str(ROOT/'tools/build.py'),
                              '--board', 'ace86s-baseboard-v3', '--dry-run'],
                             cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn('bash tools/build.sh', run.stdout)

    def test_standalone_diagnostics_do_not_request_private_snapshots(self):
        audio = (ROOT/'platforms/byle/runtime/src/xiaotai_audio.c').read_text()
        self.assertNotIn('tgtrp_stats_', audio)
        self.assertIn('sample.trp_rc = -1;', audio)
        self.assertIn('xiaotai_diag_net_submit(&sample)', audio)
        src = ROOT/'platforms/byle/src'
        for file in ('byle_transport.inc', 'xiaotai_audio_blackbox.inc'):
            self.assertNotIn('os_sem_create(&sem197', (src/file).read_text())
        self.assertNotIn('br28_wx197_ready', (src/'xiaotai_wx196.inc').read_text())

    def test_legacy_wakeup_in_isolation(self):
        from test_s3_product_regressions import function, run_c
        src = ROOT/'platforms/byle/src'
        prod = (src/'byle_transport.inc').read_text()
        tx = (src/'xiaotai_tx197.inc').read_text()
        state = ['byle_transport_end', 'byle_transport_begin', 'x7_audio',
                 'byle_transport_rx', 'xbb7_stage', 'xbb7_restore']
        wake = ['owner197', 'br28_wx197_ready', 'br28_wx197_wait']
        run_c('''
#include <assert.h>
typedef unsigned xbb_word;
static unsigned x4_active, x7_owner, x7_phase, dq196[1], generation;
static unsigned seen197, posted197, armed197, ready197=1, postpoll197;
static unsigned self=8, tx197[1][8], sem197, waits;
#define T197_WAKE 0
#define X7_SELF() self
#define xbb_store(p,v) (*(p)=(v))
#define xbb_load(p) (*(p))
static void x7_inc(unsigned *p) { (void)p; }
static void reset197(void) { seen197=posted197; postpoll197=0; }
unsigned x195_seq(void) { return 3; }
unsigned x196_paced(void) { return 1; }
static int os_sem_post(unsigned *s) { ++*s; return 0; }
static int os_sem_pend(unsigned *s, unsigned t) {
    assert(armed197 && t==1); ++waits; return 1;
}
''' + '\n'.join(function(prod, name) for name in state)
    + '\n'.join(function(tx, name) for name in wake) + '''
int main(void) {
    byle_transport_begin();
    assert(!xbb7_stage(7));
    byle_transport_rx();
    unsigned poll=xbb7_stage(7);
    br28_wx197_ready();
    xbb7_restore(poll);
    unsigned after=xbb7_stage(5);
    self=9;
    assert(br28_wx197_wait()==-1);
    self=8;
    assert(br28_wx197_wait()==1 && waits==0);
    assert(br28_wx197_wait()==-1);
    xbb7_restore(after);
    xbb7_restore(xbb7_stage(7));
    after=xbb7_stage(5);
    assert(br28_wx197_wait()==1 && waits==1);
    xbb7_restore(after);
    byle_transport_end();
    assert(!xbb7_stage(7) && br28_wx197_wait()==-1);
}
''')

    def test_local_fw_has_no_public_bin_alias(self):
        from types import SimpleNamespace
        sys.path.insert(0, str(ROOT/'tools'))
        try:
            from firmware.download_index import filenames
        finally:
            sys.path.pop(0)
        local = SimpleNamespace(id='ace86s-baseboard-v3', data={'platform': 'byle'})
        self.assertEqual(filenames('v2.1.6', [local]), {})

    def test_headless_room_exception(self):
        files = (ROOT/'firmware/byle/br28/ace86s-xiaotai/app/filelist.inc').read_text()
        self.assertIn('/xiaotai_room_disabled153.c', files)
        self.assertNotIn('/xiaotai_room.c', files)
        self.assertIn('不提供视频和多人房间',
                      (ROOT/'docs/boards/ace86s-baseboard-v3/README.md').read_text())

    def test_profile_isolation(self):
        entry = ROOT/'third_party/tools/byle_profile.sh'
        for profile in ('', 'release', 'diagnostic', '209', 'invalid'):
            env = dict(os.environ, BYLE_PROFILE=profile, XIAOTAI_AUDIO_BLACKBOX='1',
                       XIAOTAI_START209='1', XIAOTAI_UDP205='1')
            command = 'source "$1"; echo "$XIAOTAI_AUDIO_BLACKBOX $XIAOTAI_NET_DIAG $XIAOTAI_MEM_DIAG $XIAOTAI_START209"; echo "$XIAOTAI_SDK_DEFINES"'
            run = subprocess.run(['bash','-eu','-c',command,'profile',str(entry)],
                                 env=env, text=True, capture_output=True)
            if profile in ('209','invalid'):
                self.assertNotEqual(run.returncode, 0)
                continue
            self.assertEqual(run.returncode, 0, run.stderr)
            flags, defines = run.stdout.splitlines()
            diag = profile == 'diagnostic'
            self.assertEqual(flags, '1 1 1 1' if diag else '0 0 0 0')
            for feature in ('VOLUME_RPC', 'PACE206', 'GREETING207', 'ECHO208', 'AEC194', '203D1'):
                self.assertIn('-DXIAOTAI_'+feature+'=1', defines)
            self.assertEqual('XIAOTAI_START209' in defines, diag)
            self.assertIn(f'-DXIAOTAI_BLE_BENCH={int(diag)}', defines)
            self.assertNotIn('XIAOTAI_REC205', defines)
            self.assertNotIn('XIAOTAI_UDP205', defines)


if __name__ == '__main__':
    unittest.main()
