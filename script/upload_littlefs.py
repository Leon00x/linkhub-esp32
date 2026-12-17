"""PlatformIO upload targets use guarded USB; no post-upload or OTA action."""
Import("env")  # SCons injects the build environment

from SCons.Script import COMMAND_LINE_TARGETS

if "erase" in COMMAND_LINE_TARGETS:
    raise RuntimeError("Full erase is disabled: it would destroy LinkHub settings and records")
if "uploadfsota" in COMMAND_LINE_TARGETS:
    raise RuntimeError("LinkHub does not support wireless filesystem uploads")
if {"upload", "uploadfs"}.issubset(COMMAND_LINE_TARGETS):
    raise RuntimeError("Run upload and uploadfs separately")
if set(COMMAND_LINE_TARGETS) & {"upload", "uploadfs"}:
    package = env.PioPlatform().get_package_dir("tool-esptoolpy")
    env.Replace(UPLOADCMD=(
        '"$PYTHONEXE" "$PROJECT_DIR/script/flash_layout.py" usb'
        f' --esptool "{package}/esptool.py"'
        ' --port "$UPLOAD_PORT" --image "$SOURCE"'
    ))
