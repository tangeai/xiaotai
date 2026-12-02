"""Replay OTA check responses at the shared firmware parser boundary."""
import ctypes
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class OfferTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        lib = Path(tmp.name) / 'offer.so'
        subprocess.run(['cc', '-shared', '-fPIC', '-Wall', '-Werror', '-I/usr/include/cjson',
                        '-I', str(ROOT/'product/include'), str(ROOT/'product/src/xiaotai_ota_offer.c'),
                        '-lcjson', '-o', str(lib)], check=True)
        cls.parse = ctypes.CDLL(str(lib)).xiaotai_ota_parse_offer
        cls.parse.restype = ctypes.c_int
        cls.parse.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint32,
                              ctypes.c_size_t, ctypes.c_void_p]

    def parse_data(self, changes=None, drop=None, code=0):
        data = dict(has_update=True, firmware_version='2.0.0', build_number=102,
                    url='https://host/update.bin', size=8192, sha256='ab'*32)
        data.update(changes or {})
        if drop:
            del data[drop]
        return self.parse(json.dumps(dict(code=code, data=data)).encode(), b'2.0.0', 101,
                          8192, ctypes.create_string_buffer(1024))

    def test_only_newer_valid_offers_are_accepted(self):
        self.assertEqual(self.parse_data(), 1)
        self.assertEqual(self.parse_data(dict(firmware_version='2.1.0', build_number=1), code=200), 1)
        self.assertEqual(self.parse_data(dict(has_update=False)), 0)
        for key in ('has_update', 'firmware_version', 'build_number', 'url', 'size', 'sha256'):
            with self.subTest(missing=key):
                self.assertLess(self.parse_data(drop=key), 0)
        for key, values in {'firmware_version': ['2.0', '1.99.0', '2.0.0+build.102'],
                            'build_number': [100, 101, 0, 101.5, '102', True],
                            'url': ['file://host/x', 'https://', 'http:///p', 'x'*512],
                            'size': [0, 8193, '8192', 7.5],
                            'sha256': ['a'*63, 'z'*64], 'has_update': [1]}.items():
            for value in values:
                with self.subTest(key=key, value=value):
                    self.assertLess(self.parse_data({key:value}), 0)
        self.assertLess(self.parse_data(code=500), 0)


if __name__ == '__main__':
    unittest.main()
