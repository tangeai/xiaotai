from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from diagnostics.compare_script_display import decode, paired, summarize


def capture(mode=1, saved_age=41, final="return"):
    header = f"compare v=1 id=3 mode={mode} entry=2 gen=7 mhz=240 n=2 reason=reject"
    return "\n".join([
        header,
        f"compare-row id=3 i=0 seq=37 ms=4016 0,{saved_age},0,0 w=35100 c=5650 age=81000 "
        f"v=1 r=0 p={1 if mode==1 else 3} d=0 nr=6 tick=12 res=5800 probe=44000 h=6 wait=1 "
        "mask=61 draw=8 defer=1,700,1450 reject-at=none reject-us=0 empty=4294967295,4294967295 "
        "samples=700,0,2150,3400,4500,5560,0,0",
        header,
        f"compare-row id=3 i=1 seq=38 ms=4129 0,{saved_age},0,0 w=40882 c=6331 age=115138 "
        f"v=1 r=7 p=0 d=0 nr=7 tick=14 res=6939 probe=50916 h=6 wait=1 "
        f"mask=61 draw=8 defer=1,700,1450 reject-at={final} reject-us=6331 empty=4294967295,4294967295 "
        "samples=700,0,2150,3400,4500,5560,0,0",
    ])


def replay_capture(mode, *, stop=False, change=False):
    times = (0, 3153, 3266, 3394, 3529, 3652, 3775, 3898, 4016, 4129)
    if stop:
        times = times[:3]
    header = f"compare v=1 id=1 mode={mode} entry=2 gen=7 mhz=240 n={len(times)}"
    lines = [header + (" reason=reject" if stop else " reason=trajectory"),
             "compare-load id=1 edge=start stamp=100 metrics=1 lcd=5 pixels=30 call=0 "
             "played=0 drop=0 write-fail=0 dma-gap=0"]
    for i, ms in enumerate(times):
        failed = stop and i == 2
        presentation = 0 if failed else (3 if mode == 5 and i else 1)
        lines.append(
            f"compare-row id=1 i={i} seq={i+1} ms={ms} 0,41,0,0 w=9000 c=4000 age=10000 "
            f"v=1 r={7 if failed else 0} p={presentation} d=0 nr=1 tick=1 res=4200 probe=600 "
            f"h=2 wait=0 mask=1 draw=8 defer=0,65535,65535 "
            f"reject-at={'return' if failed else 'none'} reject-us={6331 if failed else 0} "
            f"empty=4294967295,4294967295 work={24 if change and i==1 else 23} samples=1,0,0,0,0,0,0,0")
    lines.append(f"compare-load id=1 edge=end stamp=200 metrics=1 lcd={9 if mode==4 else 6} "
                 "pixels=300 call=0 played=0 drop=0 write-fail=0 dma-gap=0")
    return decode("\n".join(lines))


class ScriptDisplayCompare(unittest.TestCase):
    def test_real_shape_of_partial_window(self):
        data = capture()
        report = summarize(decode(data + "\n" + data))
        self.assertEqual(report["shown"], 1)
        self.assertEqual(report["cpu_us"]["p100"], 6331)
        self.assertEqual(report["rejects"][0]["reject-at"], "return")
        self.assertIsNone(report["empty_cpu_us"])

    def test_loss_and_conflicting_page(self):
        data = capture()
        with self.assertRaisesRegex(ValueError, "missing"):
            decode("\n".join(data.splitlines()[:-1]))
        with self.assertRaisesRegex(ValueError, "conflicting"):
            decode(data + "\n" + capture(final="hook"))

    def test_pairs_require_same_input_and_save(self):
        normal = decode(capture())
        still = decode(capture(mode=2))
        self.assertEqual(paired(normal, still)[1]["suppressed"], 1)
        with self.assertRaisesRegex(ValueError, "save trajectory"):
            paired(normal, decode(capture(mode=2, saved_age=42)))


    def test_ram_replay_pairs_prepared_work_and_exports_load(self):
        result = paired(replay_capture(4), replay_capture(5))
        self.assertTrue(result["diagnostic_only"])
        self.assertTrue(result["complete"])
        self.assertEqual(result["paired_frames"], 9)
        self.assertEqual([w["lcd_media_delta"]["lcd"] for w in result["windows"]], [4, 1])

    def test_ram_replay_uses_only_successful_common_prefix(self):
        result = paired(replay_capture(4), replay_capture(5, stop=True))
        self.assertFalse(result["complete"])
        self.assertEqual(result["paired_frames"], 1)
        self.assertEqual(result["windows"][1]["rejects"][0]["reject-at"], "return")
        with self.assertRaisesRegex(ValueError, "prepared work differs"):
            paired(replay_capture(4), replay_capture(5, change=True))


if __name__ == "__main__":
    unittest.main()
