"""Provide PlatformIO a compressed data tree without modifying editable sources."""

Import("env")  # noqa: F821 - SCons injects this

import atexit
import gzip
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from SCons.Script import COMMAND_LINE_TARGETS


def stage_filesystem():
    project = Path(env.subst("$PROJECT_DIR"))
    source = Path(env.subst("$PROJECT_DATA_DIR"))
    if (project / ".pio" / "littlefs-originals.json").exists():
        raise RuntimeError("[littlefs] An old build left data recovery pending")
    if not source.is_dir():
        raise RuntimeError("[littlefs] Project data directory is missing")

    subprocess.run([sys.executable, str(project / "script" / "admin_shell.py"), "--check"], check=True)

    temp = TemporaryDirectory(prefix="linkhub-littlefs-")
    atexit.register(temp.cleanup)
    staged = Path(temp.name) / "data"
    ignore = shutil.ignore_patterns(".DS_Store", "__pycache__", "*.pyc")
    shutil.copytree(source, staged, ignore=ignore)
    skills = project / "skills"
    if skills.is_dir():
        shutil.copytree(skills, staged / "skills", dirs_exist_ok=True, ignore=ignore)
    sys.path.insert(0, str(project / "script"))
    from admin_i18n import stage_admin_i18n
    stage_admin_i18n(source, staged)
    count = 0
    for asset in staged.iterdir():
        if asset.is_file() and asset.suffix in {".html", ".css", ".js"}:
            asset.with_name(asset.name + ".gz").write_bytes(
                gzip.compress(asset.read_bytes(), mtime=0)
            )
            asset.unlink()
            count += 1

    # PlatformIO's DataToBin reads this path and writes its normal image once.
    env.Replace(PROJECT_DATA_DIR=str(staged))
    print(f"[littlefs] staged {count} compressed web assets for PlatformIO")


targets = set(COMMAND_LINE_TARGETS)
if targets & {"buildfs", "uploadfs"} and "nobuild" not in targets:
    stage_filesystem()
