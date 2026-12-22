"""ACE86S wake grammar regression without redistributing vendor SDK fixtures."""
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("wake", ROOT / "third_party/tools/install_byle_wake.py")
wake = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wake)


class ByleWakeTest(unittest.TestCase):
    def test_default_section_and_command_boundary(self):
        section = wake.SECTION.read_bytes()
        self.assertEqual(len(section), 504)
        self.assertEqual(wake.digest(section), "302241fad2279392292ae542b808eb030d608e6fcced6af355c7e9b25a0d87e1")
        original = section[:8] + struct.pack("<I", 4) + section[12:503] + b"!cmd2"
        self.assertEqual(wake.splice(original, section), original[:12] + section[12:] + b"cmd2")

    def test_install_without_private_kit_and_reject_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            k = sdk / "apps/bylesdk/byle_kws_app"
            src = k / "kwsA_source"
            src.mkdir(parents=True)
            (k / "kwsAmodel").mkdir()
            (sdk / "src").mkdir()
            auth = sdk / "src/tool_bylesdk_define.h"
            auth.write_bytes(b"#define Byle_Authorization_file Byle_Authorization_keyI\n")
            config = sdk / "src/tool_kws_define.h"
            config.write_bytes(b'#define Fix_Lib_size SIZE_XL\n#define kws_wakeup_table {{"' + wake.OLD + b'"}}\n')
            model = b"fixture"
            (src / "kwsmodel.bin").write_bytes(model)
            (k / "kwsAmodel/KwsA_USE_SDK_LIB_cn_SIZE_XL.bin").write_bytes(model)
            header = (b'#define kwsversion "6.1"\n#define kws_keyword_size 508\n'
                      b'{2846954666U,eCMD_wakeup_uni, "' + wake.OLD + b'"}\n' + wake.OLD * 3)
            mapping = src / "byle_kws_lib.h"
            mapping.write_bytes(header)
            (k / mapping.name).write_bytes(header)
            section = wake.SECTION.read_bytes()
            before = section[:8] + struct.pack("<I", 4) + section[12:500] + b"old!cmd2"
            after = before[:12] + section[12:] + b"cmd2"
            grammar = src / "keyword.bin"
            grammar.write_bytes(before)
            cached = src / "keyword.h"
            cached.write_bytes(b",".join(b"0x%02x" % n for n in before))
            with patch.multiple(wake, ORIGINAL=wake.digest(before), MERGED=wake.digest(after),
                                MAPPING=wake.digest(header), MODEL=wake.digest(model)):
                wake.install(sdk)
                wake.install(sdk)
                self.assertEqual(grammar.read_bytes(), after)
                self.assertEqual(mapping.read_bytes(), (k / mapping.name).read_bytes())
                self.assertIn(b"2097082204U", mapping.read_bytes())
                self.assertIn(wake.NEW, config.read_bytes())
                self.assertEqual(bytes(int(x, 16) for x in cached.read_bytes().split(b",")), after)
                image = sdk / "out.bin"
                image.write_bytes(b"prefix" + before)
                with self.assertRaises(ValueError):
                    wake.verify_image(sdk, image)
                image.write_bytes(b"prefix" + after)
                wake.verify_image(sdk, image)
                grammar.write_bytes(after[:-1] + b"?")
                with self.assertRaises(ValueError):
                    wake.install(sdk)
                grammar.write_bytes(before)
                mapping.write_bytes(header + b"unexpected")
                with self.assertRaises(ValueError):
                    wake.install(sdk)
                mapping.write_bytes(header)
                auth.write_bytes(b"#define Byle_Authorization_file Other\n")
                with self.assertRaises(ValueError):
                    wake.install(sdk)
                self.assertEqual(grammar.read_bytes(), before)
