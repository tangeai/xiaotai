"""Factory flash layout qualified on Waveshare ESP32-P4 rev 1.3."""
import hashlib
import re
import subprocess

UPDATER = 'c6-updater.img'
UPDATER_SHA = '0ac8433177004d83d8a7b5ad9c5fa62c5f307f7f4e8fac7204aaff478dbf374c'
TABLE_SHA = 'b13484e793585a199222e1f3675f1d0563bb008e2f5913e5db874726913a3f90'


def required(project, version):
    return project == 'xiaotai_esp32p4' and int(version.split('.')[0]) >= 2


def check_cpu(elf):
    attributes = subprocess.check_output(['readelf', '-A', str(elf)], text=True)
    arch = re.search(r'Tag_RISCV_arch:\s*"([^"]+)"', attributes)
    if not arch or not arch[1].startswith('rv32'):
        raise ValueError('P4 factory image needs RISC-V CPU attributes')
    if re.search(r'_(?:b|zba|zbb|zbs)\d', arch[1]):
        raise ValueError('P4 rev v1.3 cannot execute RISC-V B extensions; rebuild the TiRTC SDK for rev < 3')


def check_layout(flasher, payload):
    files = flasher['flash_files']
    if (files.get('0x10000') != UPDATER or files.get('0x740000') != flasher['app']['file']
            or flasher['app']['offset'] != '0x740000'):
        raise ValueError('invalid P4 factory application slots')
    if hashlib.sha256(payload(UPDATER)).hexdigest() != UPDATER_SHA:
        raise ValueError('incorrect P4 factory upgrader')
    if (hashlib.sha256(payload(files['0x8000'])).hexdigest() != TABLE_SHA
            or payload(files['0xd000']) != b'\xff' * 8192
            or len(payload(files['0x740000'])) > 0x730000):
        raise ValueError('incompatible P4 factory partition layout')
