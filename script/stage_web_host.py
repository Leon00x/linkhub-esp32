#!/usr/bin/env python3
"""Assemble a reviewed static LinkHub installer file tree. Never uploads."""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import tempfile
import zipfile

VERSION_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}\Z")
PART_RE = re.compile(r"parts/[A-Za-z0-9][A-Za-z0-9._-]{0,95}\.bin\Z")
STATIC_FILES = ("index.html", "style.css", "install.js")
IMAGES = ("overview.png", "sms.png")
ARCHIVE_NAME = "LinkHub-ESP32C3-ML307C-review.zip"
ASSET_LIMIT = 25 * 1024 * 1024
# Allowed blank-board segments. No NVS, otadata, coredump or raw backup writes.
SEGMENTS = {
    0x0: (1, 0x8000),
    0x8000: (1, 0x1000),
    0x10000: (1, 0x2D0000),
    0x2E0000: (0xD0000, 0xD0000),
    0x3B0000: (0x40000, 0x40000),
}
BLOCKED_ARCHIVE = re.compile(
    r"(^|/)(?:\.git|\.env(?:\.|$)|backups?|preflash|captures?|logs?|snapshots?)(?:/|$)"
    r"|(?:^|/)(?:legacy-full|verified|raw-flash|full-flash|coredump)(?:[_.-]|$)",
    re.IGNORECASE,
)


def safe_file(root: Path, rel: str) -> Path:
    path = root / rel
    if (not path.is_file() or path.is_symlink() or root not in path.resolve().parents
            or any(p.is_symlink() for p in path.parents if p != root and root in p.parents)):
        raise ValueError(f"Missing or unsafe input: {rel}")
    if not 0 < path.stat().st_size <= ASSET_LIMIT:
        raise ValueError(f"Static asset is empty or above 25 MiB: {rel}")
    return path


def copy_file(source: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def read_manifest(root: Path):
    source = safe_file(root, "firmware/manifest.json")
    obj = json.loads(source.read_text(encoding="utf-8"))
    if not isinstance(obj, dict):
        raise ValueError("Installer manifest must be a JSON object")
    version = obj.get("version")
    if not isinstance(version, str) or not VERSION_RE.fullmatch(version) or ".." in version:
        raise ValueError("Installer manifest must use a safe immutable version identifier")
    if obj.get("new_install_prompt_erase") is True or obj.get("new_install_skip_erase") is True:
        raise ValueError("Installer manifest may not offer automatic erase choices")
    builds = obj.get("builds")
    if (not isinstance(builds, list) or len(builds) != 1 or not isinstance(builds[0], dict)
            or builds[0].get("chipFamily") != "ESP32-C3"):
        raise ValueError("Only the intended ESP32-C3 installer manifest is permitted")
    parts = builds[0].get("parts")
    if not isinstance(parts, list) or len(parts) != len(SEGMENTS):
        raise ValueError("Installer manifest must contain exactly the approved blank-board segments")
    seen_offsets, seen_paths, files = set(), set(), {}
    for part in parts:
        if not isinstance(part, dict):
            raise ValueError("Manifest segment is not a JSON object")
        offset, path = part.get("offset"), part.get("path")
        if type(offset) is not int or offset not in SEGMENTS or offset in seen_offsets:
            raise ValueError("Unexpected or duplicate flash offset in installer manifest")
        if not isinstance(path, str) or not PART_RE.fullmatch(path) or path in seen_paths:
            raise ValueError("Firmware part is not a unique relative parts/*.bin path")
        data = safe_file(root, "firmware/" + path)
        low, high = SEGMENTS[offset]
        if not low <= data.stat().st_size <= high:
            raise ValueError(f"Firmware segment size is outside permitted region at {offset:#x}")
        seen_offsets.add(offset)
        seen_paths.add(path)
        files[path] = data
    return obj, version, files


def write_json(path: Path, obj: dict) -> None:
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def check_archive(archive: Path):
    with zipfile.ZipFile(archive) as packaged:
        for member in packaged.infolist():
            name = member.filename
            posix = PurePosixPath(name)
            mode_file_type = (member.external_attr >> 16) & 0o170000
            if (not name or "\\" in name or posix.is_absolute() or ".." in posix.parts
                    or BLOCKED_ARCHIVE.search(name) or mode_file_type == 0o120000):
                raise ValueError("Review ZIP contains an unsafe or private-data-shaped path")


def stage(source: Path, output: Path) -> str:
    source, output = source.resolve(strict=True), output.resolve()
    if source == output or source in output.parents or output in source.parents or output.exists():
        raise ValueError("Choose a new staging directory outside the source tree")
    if not output.parent.is_dir():
        raise ValueError("Staging directory parent does not exist")
    manifest, version, files = read_manifest(source)
    archive_path = source / "firmware" / ARCHIVE_NAME
    archive = None
    if archive_path.exists() or archive_path.is_symlink():
        archive = safe_file(source, "firmware/" + ARCHIVE_NAME)
        check_archive(archive)

    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".linkhub-stage-") as tmp:
        staged = Path(tmp)
        for rel in STATIC_FILES:
            copy_file(safe_file(source, rel), staged / rel)
        for name in IMAGES:
            rel = "images/" + name
            # Keep only one tracked copy of the reviewed synthetic screenshots.
            from_site = source / rel
            image = (safe_file(source, rel) if from_site.exists() or from_site.is_symlink()
                     else safe_file(source.parent, "docs/" + rel))
            if image.read_bytes()[:8] != b"\x89PNG\r\n\x1a\n":
                raise ValueError(f"Expected a reviewed PNG screenshot: {name}")
            copy_file(image, staged / rel)
        firmware_root = staged / "firmware"
        firmware = firmware_root / version
        firmware.mkdir(parents=True)
        for rel, path in files.items():
            copy_file(path, firmware / rel)
        write_json(firmware / "manifest.json", manifest)

        # Stable entry point is compatible with the installer UI, while every
        # actual download is scoped to the manifest's immutable version.
        pointer = copy.deepcopy(manifest)
        for part in pointer["builds"][0]["parts"]:
            part["path"] = version + "/" + part["path"]
        write_json(firmware_root / "manifest.json", pointer)
        notice_rel = "firmware/REVIEW-NOTICE.txt"
        if (source / notice_rel).exists() or (source / notice_rel).is_symlink():
            notice = safe_file(source, notice_rel)
            if notice.stat().st_size > 32768:
                raise ValueError("Review notice is too large")
            copy_file(notice, firmware / "REVIEW-NOTICE.txt")
        if archive:
            copy_file(archive, firmware / ARCHIVE_NAME)
            copy_file(archive, firmware_root / ARCHIVE_NAME)

        checksums = []
        for path in sorted(p for p in firmware.rglob("*") if p.is_file()):
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            checksums.append(f"{digest}  {path.relative_to(firmware).as_posix()}")
        (firmware / "SHA256SUMS").write_text("\n".join(checksums) + "\n", encoding="utf-8")
        (staged / ".nojekyll").touch()
        if output.exists():
            raise ValueError("Refusing to overwrite an existing staging directory")
        staged.rename(output)
    return version


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, default=Path("site"), help="Prepared input site and review firmware files")
    parser.add_argument("--output", type=Path, required=True, help="New static directory to stage outside the source")
    args = parser.parse_args()
    try:
        version = stage(args.site, args.output)
    except (OSError, ValueError, zipfile.BadZipFile) as exc:
        parser.exit(2, f"Not staged: {exc}\n")
    print(f"Staged version {version} in {args.output.absolute()}; nothing uploaded.")


if __name__ == "__main__":
    main()
