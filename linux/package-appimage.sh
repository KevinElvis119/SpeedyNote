#!/usr/bin/env bash
# Called by build-package.sh from the repository root.
set -euo pipefail
build=${1:?CMake build directory required}
out="SpeedyNote-${2:?version required}-x86_64.AppImage"
tmp=$(mktemp -d "$PWD/.appimage.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
app=$tmp/AppDir
u=$app/usr

# Reject changed continuous builds until their checksums are reviewed.
fetch() {
    local name=$1 url=$2 digest=$3
    if [[ -n ${APPIMAGE_TOOLS_DIR:-} ]]; then
        cp "$APPIMAGE_TOOLS_DIR/$name" "$tmp/$name"
    else
        curl -fLsS --retry 3 "$url" -o "$tmp/$name"
    fi
    echo "$digest  $tmp/$name" | sha256sum -c -
}
fetch appimagetool https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage \
    e8c1169c4af66c3184d7ee110713d4be04befe671fa358e2c1591ee840553b03
fetch runtime https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64 \
    617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46
(cd "$tmp" && chmod +x appimagetool && ./appimagetool --appimage-extract >/dev/null)

qtpaths=${QTPATHS:-$(command -v qtpaths6 || command -v qtpaths)}
plugins=$("$qtpaths" --query QT_INSTALL_PLUGINS)
qml=$("$qtpaths" --query QT_INSTALL_QML)
qtlib=$("$qtpaths" --query QT_INSTALL_LIBS)
cmake --install "$build" --prefix "$u"
id=org.speedynote.SpeedyNote
cp "$u/share/applications/$id.desktop" "$app/"
cp "$u/share/icons/hicolor/scalable/apps/$id.svg" "$app/"
cp resources/icons/mainicon-1024.png "$app/$id.png"
install -Dm644 LICENSE "$u/share/licenses/speedynote/LICENSE"
mkdir -p "$u"/{lib,plugins,qml}
cat >"$u/bin/qt.conf" <<'CONF'
[Paths]
Prefix=..
Plugins=plugins
QmlImports=qml
Translations=share/speedynote/translations
CONF
cat > "$app/AppRun" <<'RUN'
#!/bin/sh
root=$(dirname "$(readlink -f "$0")")/usr
export LD_LIBRARY_PATH="$root/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$root/plugins"
export QML_IMPORT_PATH="$root/qml"
export XDG_DATA_DIRS="$root/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec "$root/bin/speedynote" "$@"
RUN
chmod +x "$app/AppRun"

(
    cd "$plugins"
    cp --parents platforms/libq{xcb,offscreen}.so imageformats/libq{jpeg,svg}.so iconengines/libqsvgicon.so "$u/plugins"
    # Wayland plugin names differ between Qt 6.9 and 6.11.
    shopt -s nullglob
    for f in platforms/libqwayland*.so imageformats/libq{gif,ico,tiff,webp}.so \
        platforminputcontexts/lib{compose,ibus}*.so tls/*.so xcbglintegrations/*.so \
        wayland-{decoration-client,shell-integration}/*.so wayland-graphics-integration-client/*.so; do
        [[ -f "$f" ]] || continue
        cp --parents "$f" "$u/plugins"
    done
    cd "$qml"
    for m in QML QtQml QtQml/Models QtQml/WorkerScript QtQuick; do
        cp --parents "$m/qmldir" "$m"/*.so "$u/qml"
    done
)

# CMake removes the build RPATH on install. Include the selected Qt SDK and
# any vendored ONNX libraries while resolving the full dependency tree.
mapfile -d '' modules < <(find "$u/plugins" "$u/qml" -name '*.so' -print0)
LD_LIBRARY_PATH="$u/lib:$qtlib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    ldd "$u/bin/speedynote" "${modules[@]}" > "$tmp/ldd"
if grep 'not found' "$tmp/ldd"; then exit 1; fi
awk '$2=="=>" && $3~/^\// {sub(/^.*=> /,""); sub(/ \(0x.*$/,""); print}' "$tmp/ldd" |
    sort -u | while IFS= read -r lib; do
        # Host Mesa EGL must use its own Wayland ABI, not the build host’s older client.
        case ${lib##*/} in
            libc.so.*|libdl.so.*|libm.so.*|librt.so.*|libresolv.so.*|libpthread.so.*|libutil.so.*|\
            libGL*.so.*|libOpenGL.so.*|libEGL.so.*|libdrm*.so.*|libgbm.so.*|libvulkan.so.*|libwayland-*.so.*) continue ;;
        esac
        [[ "$lib" -ef "$u/lib/${lib##*/}" ]] || cp -L "$lib" "$u/lib/"
    done

chmod -R a+rX "$app"
ARCH=x86_64 "$tmp/squashfs-root/AppRun" --runtime-file "$tmp/runtime" "$app" "$tmp/$out"
mv "$tmp/$out" "$out"
sha256sum "$out" > "$out.sha256"
