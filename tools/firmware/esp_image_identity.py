"""Validate the ESP-IDF application image and its matching symbol file.

Layout follows ESP-IDF esp_image_header_t/esp_app_desc_t and esptool's
segment checksum and appended SHA-256 format. These checks are offline.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import tempfile

from firmware import app_only_flash, product_build
from firmware.firmware_version import esp_build_version, require_build_identity

CHIP_IDS = {'esp32s3': 9, 'esp32p4': 18}
# Keep the legacy publish_release allowlist separate from internal validation.
VALIDATION_CHIPS = {**CHIP_IDS, 'esp32c3': 5, 'esp32c6': 13, 'esp32s31': 0x0020}


def validate_application(project: Path, app: Path, elf: Path,
                         description: dict, chip: str) -> dict:
    if project.parts[-3:] == ('firmware', 'esp-idf', 'app'):
        raise ValueError('invalid firmware version source: shared ESP projects require --build-dir')
    match = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)',
                      (project / 'CMakeLists.txt').read_text(encoding="utf-8"))
    if match is None:
        raise ValueError('missing project firmware version')
    version = esp_build_version(project, match.group(1))
    require_build_identity(version)
    if version != description['project_version']:
        raise ValueError('stale build: project and build versions differ')
    return _validate_image(project, app, elf, description, chip, CHIP_IDS)


def _validate_image(project, app, elf, description, chip, chips):
    version = description['project_version']
    if chip not in chips or chip != description.get('target'):
        raise ValueError('unsupported or mismatched image target')
    sdkconfig = project / 'sdkconfig'
    if sdkconfig.exists():
        target = re.search(r'^CONFIG_IDF_TARGET="([^"]+)"$',
                           sdkconfig.read_text(encoding='utf-8'), re.MULTILINE)
        if target is None or target.group(1) != chip:
            raise ValueError('image target differs from project configuration')
    data = app.read_bytes()
    symbols = elf.read_bytes()
    if not symbols.startswith(b'\x7fELF'):
        raise ValueError('invalid ELF symbol file')
    if (len(data) < 32 or data[0] != 0xe9 or not 1 <= data[1] <= 16 or
            struct.unpack_from('<H', data, 12)[0] != chips[chip] or
            data[23] not in (0, 1)):
        raise ValueError('invalid ESP application image header or chip')
    offset, checksum = 24, 0xef
    descriptor = None
    for index in range(data[1]):
        if offset + 8 > len(data):
            raise ValueError('truncated ESP segment header')
        length = struct.unpack_from('<I', data, offset + 4)[0]
        offset += 8
        if offset + length > len(data):
            raise ValueError('truncated ESP segment')
        segment = data[offset:offset + length]
        if index == 0:
            if length < 256 or struct.unpack_from('<I', segment)[0] != 0xabcd5432:
                raise ValueError('missing ESP application descriptor')
            descriptor = segment[:256]
        for byte in segment:
            checksum ^= byte
        offset += length
    checksum_offset = offset + (15 - offset % 16)
    if checksum_offset >= len(data) or data[checksum_offset] != checksum:
        raise ValueError('invalid ESP image checksum')
    end = checksum_offset + 1
    if data[23]:
        if data[end:end + 32] != hashlib.sha256(data[:end]).digest():
            raise ValueError('invalid ESP image SHA-256')
        end += 32
    # This packager supports the repository's unsigned native applications.
    if end != len(data):
        raise ValueError('unexpected image trailer; signed images need explicit validation')
    def string_at(offset: int) -> str:
        try:
            return descriptor[offset:offset + 32].split(b'\0', 1)[0].decode('utf-8')
        except UnicodeDecodeError as exc:
            raise ValueError('invalid application descriptor text') from exc
    if string_at(16) != version:
        raise ValueError('application descriptor version differs from project version')
    if string_at(48) != description.get('project_name'):
        raise ValueError('application descriptor project name differs from build')
    idf = string_at(112)
    if version.startswith('3.') and idf != description.get('git_revision'):
        raise ValueError('application ESP-IDF version differs from git_revision')
    if version.startswith('1.') and not re.fullmatch(r'v5\.5(?:\.\d+)?', idf):
        raise ValueError(f'XiaoTai {version} requires ESP-IDF 5.5.x, found {idf!r}')
    if version.startswith('2.') and idf != 'v6.1.1':
        raise ValueError(f'XiaoTai {version} requires ESP-IDF 6.1.1, found {idf!r}')
    elf_digest = hashlib.sha256(symbols).digest()
    if descriptor[144:176] != elf_digest:
        raise ValueError('application and ELF SHA-256 do not match')
    return {'version': version, 'target': chip, 'elf_sha256': elf_digest.hex()}


def check_generated_identity(project, source):
    """Both generated inputs carry separate version and build fields."""
    generated = project / 'generated'
    header = (generated / 'xiaotai_product_config.h').read_text(encoding='utf-8')
    cmake = (generated / 'xiaotai_3_0.cmake').read_text(encoding='utf-8')
    fields = {'BOARD_ID': 'board_id', 'PRODUCT_ID': 'product', 'BOARD_TARGET': 'chip',
              'FIRMWARE_VERSION': 'firmware_version', 'FIRMWARE_BUILD': 'build_number'}
    for macro, field in fields.items():
        literal = json.dumps(source[field])
        expected = literal + ('u' if macro == 'FIRMWARE_BUILD' else '')
        defines = re.findall(rf'^#define XIAOTAI_{macro}[ \t]+(.+)$', header, re.MULTILINE)
        values = re.findall(rf'^set\(XIAOTAI_{macro}[ \t]+(.+)\)$', cmake, re.MULTILINE)
        if defines != [expected] or values != [literal]:
            raise ValueError(f'generated {macro} differs from validation identity')


def _expected_partitions(board, profile, standalone):
    # Standalone products size the application from the board flash budget;
    # the chip profile alone is not their partition authority.
    with tempfile.TemporaryDirectory() as tmp:
        reference = Path(tmp)
        if not product_build.write_declared_partitions(reference, board):
            if not standalone:
                return app_only_flash.read_csv(profile / 'partitions.csv')
            (reference / 'main').mkdir()
            for name in ('sdkconfig.defaults', 'main/idf_component.yml'):
                shutil.copyfile(profile / name, reference / name)
            product_build.configure(reference, board)
        return app_only_flash.read_csv(reference / 'partitions.csv')


def check_generated_layout(project, build, board, profile, standalone, flasher, app_size):
    if flasher['extra_esptool_args']['chip'] != board['target']:
        raise ValueError('flasher chip differs from board target')
    expected = _expected_partitions(board, profile, standalone)
    table = build / 'partition_table/partition-table.bin'
    rows = app_only_flash.read_board_table(table)
    if (rows != expected or table.stat().st_size % 32 or
            rows != app_only_flash.read_csv(project / 'partitions.csv')):
        raise ValueError('partition table differs from board layout')
    slot = 'ota_0' if any(row[0] == 'ota_0' for row in rows) else 'factory'
    files = flasher['flash_files']
    app = flasher['app']
    for role, name in [('app', 'xiaotai_app.bin'), ('partition-table', 'partition_table/partition-table.bin')]:
        entry = flasher[role]
        if (entry['file'] != name or files.get(entry['offset']) != name or
                list(files.values()).count(name) != 1 or entry.get('encrypted', 'false') != 'false'):
            raise ValueError(f'invalid flash mapping for {role}')
    if int(flasher['partition-table']['offset'], 0) != 0x8000:
        raise ValueError('unexpected partition table offset')
    app_only_flash.check_board(rows, slot, int(app['offset'], 0), app_size)
    return slot


def validate_generated_application(project, build, description, source):
    target = source['chip']
    expected = dict(project_name='xiaotai_app', target=target, project_version=source['firmware_version'],
                    app_bin='xiaotai_app.bin', app_elf='xiaotai_app.elf', git_revision='v6.1.1')
    for key, value in expected.items():
        if description.get(key) != value:
            raise ValueError(f'project_description.json: unexpected {key}')
    for key, path in [('project_path', project), ('build_dir', build), ('config_file', project / 'sdkconfig')]:
        if not description.get(key) or Path(description[key]).resolve() != path:
            raise ValueError(f'project_description.json: unexpected {key}')
    check_generated_identity(project, source)
    elf = build / description['app_elf']
    with elf.open('rb') as stream:
        head = stream.read(52)
    # ELF32 little-endian executable: Xtensa for S3, RISC-V for P4/C3/C6/S31.
    if (len(head) != 52 or head[:7] != b'\x7fELF\x01\x01\x01' or
            struct.unpack_from('<HH', head, 16) != (2, 94 if target == 'esp32s3' else 243)):
        raise ValueError('unexpected application ELF architecture')
    return _validate_image(project, build / description['app_bin'], elf, description, target, VALIDATION_CHIPS)


def check_s3_slots(flasher, payload, version):
    if flasher['extra_esptool_args']['chip'] != 'esp32s3' or version.startswith('1.'):
        return
    files = {int(offset, 0): name for offset, name in flasher['flash_files'].items()}
    table = payload(files[0x8000])
    partitions = {}
    for pos in range(0, len(table) - 31, 32):
        magic, kind, subtype, offset, size, _, _ = struct.unpack_from('<HBBII16sI', table, pos)
        if magic != 0x50aa:
            break
        partitions[kind, subtype] = (offset, size)
    slots = [partitions.get((0, subtype)) for subtype in (16, 17)]
    if (slots != [(0x20000, 0x700000), (0x720000, 0x700000)] or (0, 0) in partitions
            or files.get(0x20000) != flasher['app']['file']
            or len(payload(files[0x20000])) > slots[0][1]):
        raise ValueError('invalid S3 OTA application slots')
    if (partitions.get((1, 0)) != (0x10000, 8192) or 0x10000 not in files
            or payload(files[0x10000]) != bytes([255]) * 8192):
        raise ValueError('invalid S3 initial otadata')
