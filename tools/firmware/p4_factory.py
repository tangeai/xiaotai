"""Factory flash layout qualified on Waveshare ESP32-P4 rev 1.3."""
import hashlib
import re
import subprocess

UPDATER = 'c6-updater.img'
UPDATER_SHA = 'c01f23cabe20dddb87f574b8649cb28a35bfb8ac45819ce7d6160b036fd0d092'
PRODUCT_SLOT_BYTES = 0x730000
TABLE_SHA = '784cc45352dcf60ce071dc4af9d1343ae3b4a282eff051f6eaa82164c32e9d43'


def required(project, version):
    return project == 'xiaotai_esp32p4' and int(version.split('.')[0]) >= 2


def check_cpu(elf):
    attributes = subprocess.check_output(['readelf', '-A', str(elf)], text=True)
    arch = re.search(r'Tag_RISCV_arch:\s*"([^"]+)"', attributes)
    if not arch or not arch[1].startswith('rv32'):
        raise ValueError('P4 factory image needs RISC-V CPU attributes')
    if re.search(r'_(?:b|zba|zbb|zbs)\d', arch[1]):
        raise ValueError('P4 rev v1.3 cannot execute RISC-V B extensions; rebuild the TiRTC SDK for rev < 3')


def check_layout(flasher, payload, *, allow_archived=False):
    files = flasher['flash_files']
    product = flasher['app']['file']
    offset = flasher['app']['offset']
    if files.get('0x10000') != UPDATER or files.get(offset) != product:
        raise ValueError('invalid P4 factory application slots')
    updater = payload(UPDATER)
    updater_sha = hashlib.sha256(updater).hexdigest()
    table_sha = hashlib.sha256(payload(files['0x8000'])).hexdigest()
    if allow_archived and offset == '0x740000':
        valid = (table_sha == 'b13484e793585a199222e1f3675f1d0563bb008e2f5913e5db874726913a3f90'
                 and updater_sha in {
                     '0ac8433177004d83d8a7b5ad9c5fa62c5f307f7f4e8fac7204aaff478dbf374c',
                     'f9906045a6cb6d7ed5326db10383415d3d0928648bb3fb5aa54cf4c42b534c3a'})
    else:
        valid = (offset == '0x200000' and table_sha == TABLE_SHA
                 and updater_sha == UPDATER_SHA and len(updater) <= 0x1f0000)
    if (not valid or set(files) != {'0x2000', '0x8000', '0xd000', '0x10000', offset}
            or payload(files['0xd000']) != b'\xff' * 8192 or len(payload(product)) > PRODUCT_SLOT_BYTES):
        raise ValueError('incompatible P4 factory partition layout')
