#!/usr/bin/env python3
"""Validate local firmware packages or publish a stable draft and sync its index."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import re
import sys
import zipfile

from firmware.firmware_version import FirmwareVersion
from firmware.publish_release import event_release, process_release
from merge_esp_firmware import verify_merged

BOARDS = {
    'm5stack-cores3-lite': ('M5Stack CoreS3-Lite', 'm5stack-cores3-lite'),
    'lckfb-bk7258': ('立创·实战派 BK7258', 'bk7258'),
    'mgkfb-bk7258': ('觅感 AI 玩具开发板 BK7258', 'mgkfb-bk7258'),
    'lckfb-esp32s3': ('立创·实战派 ESP32-S3', 'lckfb-esp32s3'),
    'waveshare-esp32p4-touch-lcd-43c-v10': ('微雪 ESP32-P4-WIFI6-Touch-LCD-4.3', 'waveshare-esp32p4-touch-lcd-43c-v10'),
}


RELEASE_NOTE_SECTIONS = {
    '中文': ('版本概览', '新增', '调整', '修复', '已知问题与遗留事项', '验证情况', '下载与升级'),
    'English': ('Overview', 'Added', 'Changed', 'Fixed',
                'Known issues and outstanding work', 'Validation', 'Downloads and upgrade'),
}


def validate_release_notes(body: str) -> None:
    """Validate structure, not the factual equivalence of translations."""
    if not isinstance(body, str):
        raise ValueError('release notes must be text')
    if re.search(r'\{\{.*?\}\}', body, flags=re.S):
        raise ValueError('release notes contain an unfilled placeholder')
    body = re.sub(r'<!--.*?-->', '', body, flags=re.S)
    languages = re.split(r'^## (.+?)\s*$', body, flags=re.M)
    if languages[1::2] != list(RELEASE_NOTE_SECTIONS):
        raise ValueError('release notes require Chinese followed by English')
    for language, content in zip(languages[1::2], languages[2::2]):
        sections = re.split(r'^### (.+?)\s*$', content, flags=re.M)
        if sections[1::2] != list(RELEASE_NOTE_SECTIONS[language]):
            raise ValueError(f'release notes have missing or misordered {language} sections')
        for title, text in zip(sections[1::2], sections[2::2]):
            if not re.sub(r'[\s*#>|`_-]', '', text):
                raise ValueError(f'release notes section is empty: {title}')


def release_plan(package: Path, merged: Path | None = None) -> dict:
    with zipfile.ZipFile(package) as archive:
        if len(archive.namelist()) != len(set(archive.namelist())):
            raise ValueError('duplicate archive entries')
        manifest = json.loads(archive.read('MANIFEST.json'))
        board = manifest['board_id']
        label, prefix = BOARDS[board]
        version = manifest['project_version']
        match = re.fullmatch(r'(.+)\+build\.([1-9][0-9]*)', version)
        if not match:
            raise ValueError('release requires an actual positive build number')
        product = str(FirmwareVersion.parse(match[1]))
        number = int(match[2])
        if package.name != f'{board}-{version}-validation.zip':
            raise ValueError('asset name does not match packaged identity')
        if manifest['verification_status'] not in ('BUILD_VERIFIED_HIL_PENDING', 'HIL_VERIFIED'):
            raise ValueError('unsupported verification status')
        records = manifest['files']
        if not records or len({r['path'] for r in records}) != len(records):
            raise ValueError('missing or duplicate file records')
        for record in records:
            payload = archive.read(record['path'])
            if (len(payload) != record['size_bytes'] or
                    hashlib.sha256(payload).hexdigest() != record['sha256']):
                raise ValueError(f"artifact checksum mismatch: {record['path']}")
        application = manifest['application']
        if not any(r['path'] == application['path'] and
                   r['sha256'] == application['sha256'] for r in records):
            raise ValueError('application missing from verified files')
    plan = {
        'board_id': board, 'product_version': product, 'build_number': number,
        'firmware_version': version, 'tag': f'{prefix}-v{product}',
        'title': f'{label} v{product} · build.{number}',
        'asset': package.name, 'package': str(package.resolve()),
        'sha256': hashlib.sha256(package.read_bytes()).hexdigest(),
        'application': application,
        'verification_status': manifest['verification_status'],
    }
    if merged is not None:
        plan['merged'] = verify_merged(package, merged)
    return plan


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument('--package', type=Path, help='validate a local firmware package')
    operation.add_argument('--stage-published-release', action='store_true',
                           help='stage the validated release event’s index branch in GitHub Actions')
    operation.add_argument('--publish-draft', metavar='TAG',
                           help='publish a stable draft and create or update its download index PR')
    operation.add_argument('--sync-download-index', metavar='TAG',
                           help='create or update the index PR for an already published stable release')
    operation.add_argument('--check-download-index', metavar='TAG',
                           help='check an already published stable release against local indexes')
    parser.add_argument('--merged', type=Path, help='verify a sibling ESP merged BIN against the ZIP')
    parser.add_argument('--notes-file', type=Path, help='validate bilingual release notes; required before publication')
    args = parser.parse_args()
    if args.package is None and (args.merged is not None or args.notes_file is not None):
        parser.error('--merged and --notes-file require --package')
    try:
        root = Path(__file__).resolve().parents[1]
        if args.stage_published_release:
            event_path = Path(os.environ['GITHUB_EVENT_PATH'])
            selected = event_release(json.loads(event_path.read_text(encoding='utf-8')))
            if selected is None:
                print('No stable release to synchronize.')
                return 0
            tag, release_id = selected
            process_release(root, tag, 'stage', validate_release_notes, event_id=release_id)
            return 0
        if args.package is None:
            for action, tag in (('publish', args.publish_draft), ('sync', args.sync_download_index),
                                ('check', args.check_download_index)):
                if tag is not None:
                    process_release(root, tag, action, validate_release_notes)
                    return 0
        if args.notes_file is not None:
            validate_release_notes(args.notes_file.read_text(encoding='utf-8'))
        plan = release_plan(args.package, args.merged)
        plan['notes_validated'] = args.notes_file is not None
        print(json.dumps(plan, ensure_ascii=False, indent=2))
        return 0
    except (OSError, ValueError, KeyError, TypeError, IndexError, zipfile.BadZipFile,
            subprocess.CalledProcessError) as exc:
        print(f'release validation failed: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
