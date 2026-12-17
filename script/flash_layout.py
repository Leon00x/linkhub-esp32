#!/usr/bin/env python3
"""Validate LinkHub flash layout, guard routine USB updates, prepare offline migration."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

FLASH_SIZE = 0x400000
TABLE = 0x8000
SECTOR = 0x1000
NEW = (
    ('nvs', 1, 2, 0x9000, 0x5000),
    ('factory', 0, 0, 0x10000, 0x2D0000),
    ('userdata', 1, 0x82, 0x2E0000, 0xD0000),
    ('web', 1, 0x82, 0x3B0000, 0x40000),
    ('coredump', 1, 3, 0x3F0000, 0x10000),
)
LEGACY = (
    ('nvs', 1, 2, 0x9000, 0x5000),
    ('otadata', 1, 0, 0xE000, 0x2000),
    ('app0', 0, 0x10, 0x10000, 0x1D0000),
    ('app1', 0, 0x11, 0x1E0000, 0x1D0000),
    ('spiffs', 1, 0x82, 0x3B0000, 0x40000),
    ('coredump', 1, 3, 0x3F0000, 0x10000),
)
PUBLIC_ASSETS = {
    'index.html.gz', 'wifi.html.gz', 'sms.html.gz', 'push.html.gz',
    'settings.html.gz', 'mobile.html.gz', 'agents.html.gz', 'shared.js.gz',
    'shared.css.gz', 'tools-diagnostics.html.gz', 'tools-maintenance.html.gz',
    'tools-ota.html.gz', 'skills/esp32-sms-forwarder/SKILL.md',
}
# Also strip discontinued public helpers when migrating older shared filesystems.
LEGACY_PUBLIC_ASSETS = PUBLIC_ASSETS | {
    'skills/esp32-sms-forwarder/install.sh',
    'skills/esp32-sms-forwarder/scripts/sms_api.py',
}
WEB_ASSETS = PUBLIC_ASSETS | {"login.html.gz"}


def partition_rows(raw):
    if len(raw) not in (0xC00, SECTOR):
        raise ValueError('Wrong partition table size')
    rows = []
    for pos in range(0, len(raw), 32):
        entry = raw[pos:pos+32]
        if entry[:2] == b'\xeb\xeb':
            if entry[2:16] != b'\xff'*14 or hashlib.md5(raw[:pos]).digest() != entry[16:]:
                raise ValueError('Invalid partition table checksum')
            if any(b != 0xff for b in raw[pos+32:]):
                raise ValueError('Unexpected entries after partition table checksum')
            return tuple(rows)
        magic, typ, sub, offset, size, label, flags = struct.unpack('<HBBII16sI', entry)
        if magic != 0x50AA or flags:
            raise ValueError('Unknown table format or flags')
        if not size or offset % SECTOR or size % SECTOR or offset + size > FLASH_SIZE:
            raise ValueError('Unaligned or out-of-bounds partition')
        if (typ == 0 and offset % 0x10000) or (rows and offset < rows[-1][3] + rows[-1][4]):
            raise ValueError('Unaligned app or overlapping partitions')
        rows.append((label.rstrip(b'\0').decode('ascii'), typ, sub, offset, size))
    raise ValueError('Missing partition table checksum')


def expect_layout(raw, expected):
    if partition_rows(raw) != expected:
        raise ValueError('Partition table mismatch. Nothing written; use the offline migration plan.')


def usb(args):
    if not args.port or args.port == 'None':
        raise ValueError('Pass an explicit --upload-port for the correct board')
    entry = {'firmware.bin': NEW[1], 'littlefs.bin': NEW[3]}.get(args.image.name)
    if not entry:
        raise ValueError('Refusing unknown image type')
    _, _, _, offset, size = entry
    n = args.image.stat().st_size
    if not n or n > size or (entry == NEW[3] and n != size):
        raise ValueError('Image does not fit its assigned partition')
    base = [sys.executable, args.esptool, '--chip', 'esp32c3', '--port', args.port, '--baud', '115200']
    with tempfile.TemporaryDirectory(prefix='linkhub-table-') as td:
        table = Path(td) / 'table.bin'
        # Never write the table, NVS, bootloader, or userdata from routine USB.
        subprocess.run(base + ['--after', 'no_reset', 'read_flash', hex(TABLE), hex(SECTOR), str(table)], check=True)
        try:
            expect_layout(table.read_bytes(), NEW)
        except ValueError:
            # No flash writes. A reset exits the serial loader after rejecting the layout.
            subprocess.run(base + ['--before', 'no_reset', '--after', 'hard_reset', 'read_mac'], check=False, stdout=subprocess.DEVNULL)
            raise
        subprocess.run(base + ['--before', 'no_reset', '--after', 'hard_reset',
                               'write_flash', '--flash_mode', 'keep', '--flash_freq', 'keep',
                               '--flash_size', 'keep', hex(offset), str(args.image)], check=True)


def mkfs(tool, flag, dest, image, size):
    options = ['-a'] if flag == '-c' else []
    subprocess.run([tool, *options, flag, str(dest), '-p', '256', '-b', '4096', '-s', str(size), str(image)],
                   check=True, stdout=subprocess.DEVNULL)


def records(path):
    return {str(p.relative_to(path)): p for p in path.rglob('*') if p.is_file()}


def migrate(args):
    saved = args.backup.read_bytes()
    if len(saved) != FLASH_SIZE:
        raise ValueError('Expected a complete offline 4 MiB backup of the legacy flash')
    expect_layout(saved[TABLE:TABLE+SECTOR], LEGACY)
    expect_layout(args.table.read_bytes(), NEW)
    web = args.web.read_bytes()
    app = args.app.read_bytes()
    if not app or app[0] != 0xE9 or len(app) > NEW[1][4] or len(web) != NEW[3][4]:
        raise ValueError('Missing, oversized, or invalid app/web image')
    if args.output.exists():
        raise ValueError('Output must be a new directory')
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix='linkhub-migrate-') as td:
        tmp = Path(td)
        legacy = tmp / 'legacy.bin'
        legacy.write_bytes(saved[0x3B0000:0x3F0000])
        old, stage, verify, web_tree = (tmp/x for x in ('old', 'stage', 'verify', 'web'))
        for path in (old, stage, verify, web_tree):
            path.mkdir()
        mkfs(args.mklittlefs, '-u', old, legacy, LEGACY[4][4])
        mkfs(args.mklittlefs, '-u', web_tree, args.web, NEW[3][4])
        if set(records(web_tree)) != WEB_ASSETS:
            raise ValueError('New Web image contains unexpected or missing assets')
        keep = {n:p for n,p in records(old).items() if n not in LEGACY_PUBLIC_ASSETS}
        for name, src in keep.items():
            dst = stage / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
        data = tmp / 'userdata.bin'
        mkfs(args.mklittlefs, '-c', stage, data, NEW[2][4])
        mkfs(args.mklittlefs, '-u', verify, data, NEW[2][4])
        unpacked = records(verify)
        if unpacked.keys() != keep.keys() or any(p.read_bytes() != keep[n].read_bytes() for n,p in unpacked.items()):
            raise ValueError('Migrated user data did not verify')
        args.output.mkdir(mode=0o700)
        images = {'firmware.bin': app, 'littlefs.bin': web, 'userdata.bin': data.read_bytes(),
                  'partitions.bin': args.table.read_bytes(),
                  # Covers both old APP slots and the shared Web/user FS, but never NVS.
                  'rollback-apps-fs.bin': saved[0x10000:0x3F0000],
                  'rollback-partitions.bin': saved[TABLE:TABLE+SECTOR],
                  'rollback-otadata.bin': saved[0xE000:0x10000]}
        for name, raw in images.items():
            (args.output / name).write_bytes(raw)
        manifest = {
            'mode': 'offline only; no port opened; do not write NVS or run erase_flash',
            'migratedFiles': len(keep),
            'sha256': {name: hashlib.sha256(raw).hexdigest() for name,raw in images.items()},
            'migrationTableLast': [['0x10000','firmware.bin'], ['0x2E0000','userdata.bin'],
                                   ['0x3B0000','littlefs.bin'], ['0x8000','partitions.bin']],
            'rollbackTableLast': [['0x10000','rollback-apps-fs.bin'], ['0xe000','rollback-otadata.bin'],
                                  ['0x8000','rollback-partitions.bin']],
        }
        (args.output / 'manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
        print(f'Offline migration verified: {len(keep)} persistent files; no device accessed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='cmd', required=True)
    check = sub.add_parser('check')
    check.add_argument('table',type=Path)
    p = sub.add_parser('usb')
    for name in ('esptool','port'):
        p.add_argument('--'+name,required=True)
    p.add_argument('--image',type=Path,required=True)
    p = sub.add_parser('migrate')
    for name in ('backup','table','app','web','output'):
        p.add_argument('--'+name,type=Path,required=True)
    p.add_argument('--mklittlefs',required=True)
    args = parser.parse_args()
    try:
        if args.cmd == 'usb':
            usb(args)
        elif args.cmd == 'migrate':
            migrate(args)
        else:
            expect_layout(args.table.read_bytes(), NEW)
            print('Validated exact single-slot layout, including web and userdata boundaries')
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f'LinkHub: {exc}\n')


if __name__ == '__main__':
    main()
