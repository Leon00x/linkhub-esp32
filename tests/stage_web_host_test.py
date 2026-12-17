#!/usr/bin/env python3
import hashlib
import json
import os
from pathlib import Path
import tempfile
import unittest
import zipfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "script"))
import stage_web_host as host


class StaticSite(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.site = self.root / "site"
        self.site.mkdir()
        self.output = self.root / "output"
        for path in host.STATIC_FILES:
            (self.site / path).write_text("fixture", encoding="utf-8")
        for name in host.IMAGES:
            p = self.root / "docs" / "images" / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b"\x89PNG\r\n\x1a\nsynthetic")
        firmware = self.site / "firmware"
        (firmware / "parts").mkdir(parents=True)
        parts = []
        for i, (offset, (low, _)) in enumerate(host.SEGMENTS.items()):
            name = f"parts/{i}.bin"
            (firmware / name).write_bytes(b"x" * low)
            parts.append({"path": name, "offset": offset})
        self.manifest = {"version": "1.0.0-abc1234", "builds": [{"chipFamily": "ESP32-C3", "parts": parts}]}
        self.write_manifest()

    def tearDown(self):
        self.tmp.cleanup()

    def write_manifest(self):
        (self.site / "firmware/manifest.json").write_text(json.dumps(self.manifest), encoding="utf-8")

    def test_stable_and_versioned_paths_checksums_and_no_local_backups(self):
        (self.site / "private-dump.bin").write_bytes(b"placeholder")
        archive = self.site / "firmware" / host.ARCHIVE_NAME
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("release/README.txt", "synthetic reviewed sample")
        v = host.stage(self.site, self.output)
        self.assertFalse((self.output / "private-dump.bin").exists())
        self.assertTrue((self.output / ".nojekyll").is_file())
        self.assertTrue((self.output / "images/overview.png").is_file())
        f = self.output / "firmware"
        stable = json.loads((f / "manifest.json").read_text())
        fixed = json.loads((f / v / "manifest.json").read_text())
        self.assertEqual(stable["version"], fixed["version"])
        for a, b in zip(stable["builds"][0]["parts"], fixed["builds"][0]["parts"]):
            self.assertEqual(a["path"], f'{v}/{b["path"]}')
            self.assertEqual((f / a["path"]).read_bytes(), (f / v / b["path"]).read_bytes())
        for line in (f / v / "SHA256SUMS").read_text().splitlines():
            digest, name = line.split("  ", 1)
            self.assertEqual(digest, hashlib.sha256((f / v / name).read_bytes()).hexdigest())
        self.assertEqual((f / host.ARCHIVE_NAME).read_bytes(), (f / v / host.ARCHIVE_NAME).read_bytes())

    def test_refuse_unexpected_segment_and_cross_origin(self):
        part = self.manifest["builds"][0]["parts"][0]
        part["offset"] = 0x9000
        self.write_manifest()
        with self.assertRaisesRegex(ValueError, "Unexpected"):
            host.stage(self.site, self.output)
        part.update(offset=0, path="https://fixture.invalid/blob.bin")
        self.write_manifest()
        with self.assertRaisesRegex(ValueError, "relative"):
            host.stage(self.site, self.output)
        self.assertFalse(self.output.exists())

    def test_refuse_archive_private_file_names(self):
        archive = self.site / "firmware" / host.ARCHIVE_NAME
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("backups/raw-flash.bin", "synthetic must not ship")
        with self.assertRaisesRegex(ValueError, "unsafe or private"):
            host.stage(self.site, self.output)
        self.assertFalse(self.output.exists())

    def test_refuse_symlink_input(self):
        source = self.site / "firmware/parts/0.bin"
        source.unlink()
        outside = self.root / "outside"
        outside.write_bytes(b"synthetic")
        os.symlink(outside, source)
        with self.assertRaisesRegex(ValueError, "unsafe input"):
            host.stage(self.site, self.output)


if __name__ == "__main__":
    unittest.main()
