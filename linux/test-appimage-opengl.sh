#!/usr/bin/env bash
# Exercise the Qt Quick OpenGL path on an existing Wayland display.
set -euo pipefail
image=${1:-"./SpeedyNote-$(./tools/version.sh appimage)-x86_64.AppImage"}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
export HOME="$tmp" TMPDIR="$tmp" XDG_CONFIG_HOME="$tmp/config"
export XDG_CACHE_HOME="$tmp/cache" XDG_DATA_HOME="$tmp/data"
unset LD_LIBRARY_PATH QML_IMPORT_PATH QML2_IMPORT_PATH QT_PLUGIN_PATH QT_QUICK_BACKEND DISPLAY DBUS_SESSION_BUS_ADDRESS
export QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl QSG_INFO=1
export QT_LOGGING_RULES='qt.rhi.general=true;qt.scenegraph.general=true'
status=0
timeout -k 3 12 "$image" --appimage-extract-and-run >"$tmp/gui.log" 2>&1 || status=$?
cat "$tmp/gui.log"
# An error dialog also survives until timeout. Require an actual graphics context.
[[ $status == 124 ]] || { echo "Unexpected GUI exit: $status" >&2; exit 1; }
if grep -Ei 'EGL not available|Failed to initialize graphics backend|Failed to create (RHI|context)' "$tmp/gui.log"; then
    exit 1
fi
grep -q 'OpenGL VENDOR:' "$tmp/gui.log"
grep -q 'Created QRhi' "$tmp/gui.log"
echo "Wayland OpenGL startup passed"
