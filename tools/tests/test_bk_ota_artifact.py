"""The SDK OTA file must contain the CP and AP binaries from the same build."""
import gzip
import struct
import sys
import unittest
import zlib
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/'platforms/beken/tools'))
from build_identity import verify_ota_image


class OtaIdentity(unittest.TestCase):
    def test_swapped_ap_or_corrupt_header_rejected(self):
        cp, ap = b'cp', b'new app'
        raw = cp.ljust(128, b'\xff') + ap
        raw = raw.ljust(192, b'\xff')
        compressed = gzip.compress(raw)
        iv = b'0123456789ABCDEF'
        body = subprocess.run(['openssl', 'enc', '-aes-256-cbc', '-K', (iv * 2).hex(),
                               '-iv', iv.hex()], input=compressed, stdout=subprocess.PIPE,
                              check=True).stdout
        header = bytearray(96)
        header[:4] = b'RBL\0'
        struct.pack_into('<H', header, 4, 258)
        header[12:16] = b'app\0'
        struct.pack_into('<I', header, 76, zlib.crc32(body))
        struct.pack_into('<III', header, 84, len(raw), len(body), 0)
        struct.pack_into('<I', header, 92, zlib.crc32(header[:92]))
        verify_ota_image(header + body, cp, ap, 128)
        with self.assertRaises(ValueError):
            verify_ota_image(header + body, cp, b'old app', 128)
        with self.assertRaises(ValueError):
            verify_ota_image(header + body[:-1], cp, ap, 128)


if __name__ == '__main__':
    unittest.main()
