#!/usr/bin/env bash
# Smoke test the distributable, without FUSE, a display, or the Qt SDK environment.
set -euo pipefail
image="SpeedyNote-$(./tools/version.sh appimage)-x86_64.AppImage"
sha256sum -c "$image.sha256"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
# Same-distro rendering alone cannot catch an older bundled Wayland ABI.
(cd "$tmp" && "$OLDPWD/$image" --appimage-extract 'usr/lib/libwayland-*.so.*' >/dev/null)
if compgen -G "$tmp/squashfs-root/usr/lib/libwayland-*.so.*" >/dev/null; then
    echo "Bundled Wayland libraries may shadow host EGL dependencies" >&2
    exit 1
fi
cp -R tests/notebooks/v3 "$tmp/sample"
export HOME="$tmp" XDG_RUNTIME_DIR="$tmp" XDG_CONFIG_HOME="$tmp/config"
export XDG_CACHE_HOME="$tmp/cache" XDG_DATA_HOME="$tmp/data"
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
unset LD_LIBRARY_PATH QML_IMPORT_PATH QML2_IMPORT_PATH QT_PLUGIN_PATH DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
run=("./$image" --appimage-extract-and-run)
timeout 60 "${run[@]}" --help
timeout 60 "${run[@]}" export-pdf "$tmp/sample/pages.snb" -o "$tmp/output.pdf"
LC_ALL=C pdfinfo "$tmp/output.pdf" | grep -E '^Pages:[[:space:]]+8$'
status=0
timeout 10 "${run[@]}" > "$tmp/gui.log" 2>&1 || status=$?
cat "$tmp/gui.log"
# A running event loop should only exit when timeout stops it.
[[ $status == 124 ]] || { echo "Unexpected GUI exit: $status" >&2; exit 1; }
if grep -Ei 'failed to load|is not installed|is not a type|cannot load|not found' "$tmp/gui.log"; then
    exit 1
fi
echo "AppImage smoke test passed"
