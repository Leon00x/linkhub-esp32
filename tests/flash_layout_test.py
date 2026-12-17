"""Offline integration test: real mklittlefs plus a fake serial uploader."""
import hashlib
import json
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path('script').resolve()))
import flash_layout as f

PIO = pathlib.Path('.pio/build/makergo_esp32c3_supermini').resolve()
MK = os.environ.get('MKLITTLEFS', str(pathlib.Path.home()/'.platformio/packages/tool-mklittlefs/mklittlefs'))


def encoded(rows):
    raw = b''.join(struct.pack('<HBBII16sI', 0x50AA, typ, sub, offset, size, label.encode(), 0)
                   for label, typ, sub, offset, size in rows)
    return (raw+b'\xeb\xeb'+b'\xff'*14+hashlib.md5(raw).digest()).ljust(0x1000,b'\xff')


def execute(*args, **kwargs):
    return subprocess.run([sys.executable, 'script/flash_layout.py', *map(str,args)],
                          capture_output=True,text=True,**kwargs)


class LayoutTests(unittest.TestCase):
    def test_layout_and_mount_routes(self):
        self.assertEqual(f.partition_rows((PIO/'partitions.bin').read_bytes()),f.NEW)
        self.assertEqual(f.NEW[0],f.LEGACY[0])
        self.assertEqual(f.NEW[-1],f.LEGACY[-1])
        self.assertEqual((PIO/'littlefs.bin').stat().st_size,0x40000)
        mounts=pathlib.Path('src/storage/filesystems.cpp').read_text()
        self.assertIn('LittleFS.begin(false, "/linkweb", 10, "web")', mounts)
        self.assertIn('UserFiles.begin(false, "/linkdata", 10, "userdata")', mounts)
        for module in ('src/logger/logger.cpp','src/sms/sms_store.cpp'):
            code=pathlib.Path(module).read_text()
            self.assertIn('UserFiles.open',code); self.assertNotIn('LittleFS.open',code)

    def test_usb_never_crosses_partitions(self):
        with tempfile.TemporaryDirectory() as td:
            d=pathlib.Path(td); tool=d/'fake.py'; tr=d/'trace.jsonl'; tbl=d/'table'
            tool.write_text('''import os, sys, json, pathlib
args=sys.argv[1:]
with open(os.environ["TRACE"],"a") as out: out.write(json.dumps(args)+"\\n")
if "read_flash" in args:
 pathlib.Path(args[-1]).write_bytes(pathlib.Path(os.environ["TABLE"]).read_bytes())
''')
            env=os.environ|{'TRACE':str(tr),'TABLE':str(tbl)}
            for rows, expected in ((f.LEGACY,False),(f.NEW,True)):
                tbl.write_bytes(encoded(rows))
                for name, address in (('firmware.bin','0x10000'),('littlefs.bin','0x3b0000')):
                    tr.write_text('')
                    r=execute('usb','--esptool',tool,'--port','mock','--image',PIO/name,env=env)
                    self.assertEqual(r.returncode==0,expected,r.stderr)
                    args=[json.loads(s) for s in tr.read_text().splitlines()]
                    self.assertIn('read_flash',args[0])
                    writes=[aa for aa in args if 'write_flash' in aa]
                    self.assertEqual(len(writes),int(expected))
                    if expected: self.assertEqual(writes[0][-2:], [address,str(PIO/name)])
            tbl.write_bytes(b'\x00'*4096)
            tr.write_text('')
            self.assertNotEqual(execute('usb','--esptool',tool,'--port','mock',
                                       '--image',PIO/'littlefs.bin',env=env).returncode,0)
            self.assertNotIn('write_flash',tr.read_text())

    def test_legacy_migration_and_rollback(self):
        with tempfile.TemporaryDirectory() as td:
            d=pathlib.Path(td); old=d/'old'; old.mkdir(); legacy_fs=d/'legacy-fs.bin'
            items={'sms_00000001.bin':b'SYNTHETIC-SMS\x00\x01','log.txt':b'line 1\n',
                   'history/unknown.dat':b'\x01\x02','wifi.html.gz':b'discarded old web'}
            for name, content in items.items():
                p=old/name; p.parent.mkdir(parents=True,exist_ok=True); p.write_bytes(content)
            f.mkfs(MK,'-c',old,legacy_fs,0x40000)
            backup=bytearray(b'\xff'*f.FLASH_SIZE)
            backup[0x8000:0x9000]=encoded(f.LEGACY)
            backup[0x9000:0x9007]=b'PRIVATE'
            backup[0xE000:0xE004]=b'OTAT'
            backup[0x10000:0x10004]=b'APP0'
            backup[0x1E0000:0x1E0004]=b'APP1'
            backup[0x3B0000:0x3F0000]=legacy_fs.read_bytes()
            dump=d/'full.bin'; dump.write_bytes(backup); dest=d/'bundle'
            original_sha=hashlib.sha256(backup).digest()
            r=execute('migrate','--backup',dump,'--table',PIO/'partitions.bin',
                      '--app',PIO/'firmware.bin','--web',PIO/'littlefs.bin',
                      '--mklittlefs',MK,'--output',dest)
            self.assertEqual(r.returncode,0,r.stderr)
            self.assertEqual(original_sha,hashlib.sha256(dump.read_bytes()).digest())
            report=json.loads((dest/'manifest.json').read_text())
            self.assertEqual(report['migratedFiles'],3)
            self.assertEqual((dest/'rollback-apps-fs.bin').read_bytes(),backup[0x10000:0x3F0000])
            for key in ('migrationTableLast','rollbackTableLast'):
                self.assertEqual(report[key][-1][0],'0x8000')
                self.assertFalse(any(0x9000<=int(x,0)<0xE000 for x,_ in report[key]))
            unpacked=d/'unpacked'; unpacked.mkdir()
            f.mkfs(MK,'-u',unpacked,dest/'userdata.bin',0xD0000)
            self.assertEqual({k:v.read_bytes() for k,v in f.records(unpacked).items()},
                             {k:v for k,v in items.items() if k!='wifi.html.gz'})


if __name__=='__main__':
    unittest.main()
