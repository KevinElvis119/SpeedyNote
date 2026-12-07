#!/bin/bash
# =============================================================================
# setup-route-c.sh - install the Android arm64-v8a toolchain WITHOUT containers
# =============================================================================
# Route C from the Android build assessment: everything is installed under the
# current user's home directory, so no root is needed (except for optional adb
# udev rules, which this script does not touch).
#
# Installs:
#   $HOME/opt/jdk-17                            Eclipse Temurin JDK 17
#   $HOME/Android/sdk                           Android SDK cmdline-tools + packages
#     - platform-tools, platforms;android-35, build-tools;35.0.0, ndk;27.2.12479018
#   $HOME/opt/qt/6.9.3/android_arm64_v8a        Qt 6.9.3 for Android arm64-v8a
#   $HOME/opt/qt/6.9.3/gcc_64                   Qt 6.9.3 host tools (moc/rcc/uic/
#                                               lrelease/androiddeployqt)
#   $HOME/opt/aqt-venv                          aqtinstall virtualenv
#   $HOME/opt/speedynote-android-env.sh         environment to source before builds
#   android/openssl/libs/<abi>/                   OpenSSL 3 for HTTPS sync (from
#                                                 KDAB's android_openssl package)
#
# Notes:
#   * Qt 6.9.3 is required by the project: 6.7.x crashes in the keyboard path and
#     6.10.x has an OpenGL threading deadlock (see android/Dockerfile).
#   * Fedora 45 ships Python 3.15, whose py7zr native deps (inflate64/pybcj/
#     pyppmd) have no wheels, so plain `pip install aqtinstall` fails. This script
#     installs aqtinstall with --no-deps, adds its pure-Python deps manually and
#     lets aqt use the system 7z via `-E /usr/bin/7z`.
#   * Everything is idempotent: re-run after a network failure and it resumes.
#
# Usage:
#   bash android/setup-route-c.sh              # install everything
#   bash android/setup-route-c.sh --verify-only  # only check what is present
# =============================================================================
set -euo pipefail

SOFTWARE_ROOT="${SOFTWARE_ROOT:-$HOME/opt}"
SDK_ROOT="${SDK_ROOT:-$HOME/Android/sdk}"
QT_ROOT="${QT_ROOT:-$SOFTWARE_ROOT/qt}"
JDK_DIR="${JDK_DIR:-$SOFTWARE_ROOT/jdk-17}"
AQT_VENV="${AQT_VENV:-$SOFTWARE_ROOT/aqt-venv}"
ENV_FILE="${ENV_FILE:-$SOFTWARE_ROOT/speedynote-android-env.sh}"

QT_VERSION="${QT_VERSION:-6.9.3}"
NDK_VERSION="${NDK_VERSION:-27.2.12479018}"
SDK_PLATFORM="${SDK_PLATFORM:-android-35}"
BUILD_TOOLS="${BUILD_TOOLS:-35.0.0}"

JDK_URL="https://api.adoptium.net/v3/binary/latest/17/ga/linux/x64/jdk/hotspot/normal/eclipse"
CMDLINE_TOOLS_URL="https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip"
SEVEN_ZIP="${SEVEN_ZIP:-/usr/bin/7z}"

VERIFY_ONLY=false
if [ "${1:-}" = "--verify-only" ]; then
    VERIFY_ONLY=true
fi

log()  { printf '\n=== %s ===\n' "$*"; }
warn() { printf 'WARNING: %s\n' "$*" >&2; }
die()  { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

need_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "missing host command '$1'"
}

# ---------------------------------------------------------------------------
# 0. Host prerequisites (already present on Fedora 45; verified, not installed)
# ---------------------------------------------------------------------------
log "Host prerequisites"
for c in curl unzip tar python3 make gcc g++ cmake ninja readelf; do
    need_cmd "$c"
done
[ -x "$SEVEN_ZIP" ] || die "7z not found at $SEVEN_ZIP (needed by aqtinstall without py7zr)"
python3 -c 'import venv, ensurepip' >/dev/null 2>&1 || die "python3 venv/ensurepip missing"
printf 'ok: curl unzip tar python3 make gcc g++ cmake ninja readelf 7z\n'

if [ "$VERIFY_ONLY" = false ]; then
    mkdir -p "$SOFTWARE_ROOT" "$QT_ROOT" "$SDK_ROOT/cmdline-tools"
    avail_kb=$(df -Pk "$HOME" | awk 'NR==2 {print $4}')
    [ "$avail_kb" -ge 12000000 ] || warn "less than 12 GB free under $HOME (have $((avail_kb/1024/1024)) GB)"
fi

# ---------------------------------------------------------------------------
# 1. JDK 17
# ---------------------------------------------------------------------------
if [ ! -x "$JDK_DIR/bin/java" ]; then
    if [ "$VERIFY_ONLY" = false ]; then
        log "Installing JDK 17 (Temurin) -> $JDK_DIR"
        tmpdir=$(mktemp -d)
        trap 'rm -rf "$tmpdir"' EXIT
        curl -fL --retry 3 --retry-delay 2 -o "$tmpdir/jdk.tar.gz" "$JDK_URL"
        mkdir -p "$JDK_DIR"
        tar xzf "$tmpdir/jdk.tar.gz" -C "$JDK_DIR" --strip-components=1
        rm -rf "$tmpdir"
        trap - EXIT
    fi
fi
[ -x "$JDK_DIR/bin/java" ] || warn "JDK 17 not installed (expected $JDK_DIR/bin/java)"
export JAVA_HOME="$JDK_DIR"
export PATH="$JAVA_HOME/bin:$PATH"

# ---------------------------------------------------------------------------
# 2. Android SDK cmdline-tools + packages
# ---------------------------------------------------------------------------
if [ ! -x "$SDK_ROOT/cmdline-tools/latest/bin/sdkmanager" ]; then
    if [ "$VERIFY_ONLY" = false ]; then
        log "Installing Android cmdline-tools -> $SDK_ROOT/cmdline-tools/latest"
        tmpdir=$(mktemp -d)
        trap 'rm -rf "$tmpdir"' EXIT
        curl -fL --retry 3 --retry-delay 2 -o "$tmpdir/cmdline-tools.zip" "$CMDLINE_TOOLS_URL"
        rm -rf "$SDK_ROOT/cmdline-tools/cmdline-tools" "$SDK_ROOT/cmdline-tools/latest"
        unzip -q "$tmpdir/cmdline-tools.zip" -d "$SDK_ROOT/cmdline-tools"
        mv "$SDK_ROOT/cmdline-tools/cmdline-tools" "$SDK_ROOT/cmdline-tools/latest"
        rm -rf "$tmpdir"
        trap - EXIT
    fi
fi

export ANDROID_SDK_ROOT="$SDK_ROOT"
export ANDROID_HOME="$SDK_ROOT"
export PATH="$SDK_ROOT/cmdline-tools/latest/bin:$PATH"

if [ -x "$SDK_ROOT/cmdline-tools/latest/bin/sdkmanager" ] && [ "$VERIFY_ONLY" = false ]; then
    log "Accepting SDK licenses"
    ( yes 2>/dev/null | sdkmanager --sdk_root="$SDK_ROOT" --licenses >/tmp/sdkmanager-licenses.log 2>&1 ) || true

    log "Installing SDK packages (platform-tools, android-35, build-tools 35.0.0, NDK $NDK_VERSION)"
    if ! sdkmanager --sdk_root="$SDK_ROOT" --install \
            "platform-tools" \
            "platforms;$SDK_PLATFORM" \
            "build-tools;$BUILD_TOOLS" \
            "ndk;$NDK_VERSION" >/tmp/sdkmanager-install.log 2>&1; then
        tail -40 /tmp/sdkmanager-install.log >&2
        die "sdkmanager install failed (full log: /tmp/sdkmanager-install.log)"
    fi
    tail -5 /tmp/sdkmanager-install.log
fi

SDKMANAGER="$SDK_ROOT/cmdline-tools/latest/bin/sdkmanager"
if [ -x "$SDKMANAGER" ]; then
    export PATH="$SDK_ROOT/platform-tools:$PATH"
fi

# ---------------------------------------------------------------------------
# 3. Qt 6.9.3 for Android arm64-v8a + host Qt
# ---------------------------------------------------------------------------
QT_ANDROID_DIR="$QT_ROOT/$QT_VERSION/android_arm64_v8a"
QT_HOST_DIR="$QT_ROOT/$QT_VERSION/gcc_64"

qt_android_ok() {
    [ -f "$QT_ANDROID_DIR/lib/cmake/Qt6/qt.toolchain.cmake" ] \
        && [ -f "$QT_ANDROID_DIR/lib/cmake/Qt6Svg/Qt6SvgConfig.cmake" ]
}
qt_host_ok() {
    # Qt 6 puts moc/rcc/uic under libexec/, not bin/.
    [ -x "$QT_HOST_DIR/bin/androiddeployqt" ] \
        && { [ -x "$QT_HOST_DIR/libexec/moc" ] || [ -x "$QT_HOST_DIR/bin/moc" ]; }
}

if ! qt_android_ok || ! qt_host_ok; then
    if [ "$VERIFY_ONLY" = false ]; then
        log "Installing aqtinstall (Python 3.15 workaround)"
        if [ ! -x "$AQT_VENV/bin/aqt" ]; then
            python3 -m venv "$AQT_VENV"
            "$AQT_VENV/bin/pip" install -q --upgrade pip
            # py7zr's native deps have no cp315 wheels: install the tool without
            # deps, add its pure-Python requirements, and use the system 7z.
            "$AQT_VENV/bin/pip" install -q --no-deps aqtinstall
            "$AQT_VENV/bin/pip" install -q \
                defusedxml requests tqdm patch-ng semantic-version \
                beautifulsoup4 humanize texttable
        fi

        if ! qt_android_ok; then
            log "Installing Qt $QT_VERSION for Android arm64-v8a -> $QT_ANDROID_DIR"
            "$AQT_VENV/bin/aqt" install-qt linux android "$QT_VERSION" android_arm64_v8a \
                -O "$QT_ROOT" -E "$SEVEN_ZIP" --modules qtimageformats || true
            qt_android_ok || die "Qt for Android install incomplete: $QT_ANDROID_DIR"
        fi

        if ! qt_host_ok; then
            log "Installing host Qt $QT_VERSION (linux_gcc_64) -> $QT_HOST_DIR"
            # aqt 3.3.0 on Python 3.15 can abort at the very end with a TypeError
            # while logging external-7z output (a bytes/str join bug), after every
            # archive has already been extracted. Accept the result when the tools
            # are present instead of failing the whole setup.
            "$AQT_VENV/bin/aqt" install-qt linux desktop "$QT_VERSION" linux_gcc_64 \
                -O "$QT_ROOT" -E "$SEVEN_ZIP" --modules qtimageformats || true
            qt_host_ok || die "host Qt install incomplete: $QT_HOST_DIR"
        fi
    fi
fi

# ---------------------------------------------------------------------------
# 3b. OpenSSL for HTTPS (WebDAV / OneDrive sync)
# ---------------------------------------------------------------------------
# Qt's Android binaries do not include OpenSSL; the TLS backend plugin dlopens
# libssl/libcrypto at runtime. Without them every https:// request fails, so
# sync needs these libraries packaged into the APK.
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OPENSSL_LIBS="$REPO_ROOT/android/openssl/libs"
OPENSSL_ABIS=(arm64-v8a armeabi-v7a)

openssl_ok() {
    local abi
    for abi in "${OPENSSL_ABIS[@]}"; do
        [ -f "$OPENSSL_LIBS/$abi/libssl_3.so" ] \
            && [ -f "$OPENSSL_LIBS/$abi/libcrypto_3.so" ] || return 1
    done
    return 0
}

if ! openssl_ok && [ "$VERIFY_ONLY" = false ]; then
    log "Fetching OpenSSL 3 for Android -> $OPENSSL_LIBS"
    tmp_dir="$(mktemp -d)"
    # shellcheck disable=SC2064
    trap "rm -rf '$tmp_dir'" EXIT
    if curl -fsSL -o "$tmp_dir/android_openssl.zip" \
        https://github.com/KDAB/android_openssl/archive/refs/heads/master.zip; then
        unzip -q "$tmp_dir/android_openssl.zip" -d "$tmp_dir"
        for abi in "${OPENSSL_ABIS[@]}"; do
            mkdir -p "$OPENSSL_LIBS/$abi"
            src="$tmp_dir/android_openssl-master/ssl_3/$abi"
            if [ -f "$src/libssl_3.so" ]; then
                cp -f "$src/libssl_3.so" "$src/libcrypto_3.so" "$OPENSSL_LIBS/$abi/"
            fi
        done
        cp -f "$tmp_dir/android_openssl-master/LICENSE" \
            "$REPO_ROOT/android/openssl/LICENSE" 2>/dev/null || true
    else
        warn "Could not download OpenSSL; HTTPS sync will be unavailable in the APK"
    fi
fi

# ---------------------------------------------------------------------------
# 4. Environment file
# ---------------------------------------------------------------------------
mkdir -p "$SOFTWARE_ROOT"
cat > "$ENV_FILE" <<EOF
# Generated by android/setup-route-c.sh - source before building for Android.
export JAVA_HOME="$JDK_DIR"
export ANDROID_SDK_ROOT="$SDK_ROOT"
export ANDROID_HOME="$SDK_ROOT"
export ANDROID_NDK_ROOT="$SDK_ROOT/ndk/$NDK_VERSION"
export ANDROID_MIN_SDK=26
export QT_ANDROID="$QT_ANDROID_DIR"
export QT_HOST="$QT_HOST_DIR"
export PATH="\$JAVA_HOME/bin:\$QT_HOST/bin:\$ANDROID_SDK_ROOT/cmdline-tools/latest/bin:\$ANDROID_SDK_ROOT/platform-tools:\$PATH"
EOF
chmod +x "$ENV_FILE"

# ---------------------------------------------------------------------------
# 5. Verify
# ---------------------------------------------------------------------------
log "Verification"
status=0
check() {
    local label="$1"; shift
    if "$@" >/dev/null 2>&1; then
        printf 'ok:   %s\n' "$label"
    else
        printf 'FAIL: %s\n' "$label"
        status=1
    fi
}

check "JDK 17"        "$JDK_DIR/bin/java" -version
check "sdkmanager"    "$SDKMANAGER" --version
check "adb"           "$SDK_ROOT/platform-tools/adb" version
check "platform 35"   test -f "$SDK_ROOT/platforms/android-35/android.jar"
check "build-tools 35" test -x "$SDK_ROOT/build-tools/$BUILD_TOOLS/aapt2"
check "NDK compiler"  test -x "$SDK_ROOT/ndk/$NDK_VERSION/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang"
check "Qt android toolchain" test -f "$QT_ANDROID_DIR/lib/cmake/Qt6/qt.toolchain.cmake"
check "Qt android Svg"       test -f "$QT_ANDROID_DIR/lib/cmake/Qt6Svg/Qt6SvgConfig.cmake"
check "Qt host androiddeployqt" test -x "$QT_HOST_DIR/bin/androiddeployqt"
check "Qt host moc"             test -x "$QT_HOST_DIR/libexec/moc"
check "env file"      test -f "$ENV_FILE"
check "Android OpenSSL" test -f "$OPENSSL_LIBS/arm64-v8a/libssl_3.so"

if [ "$status" -eq 0 ]; then
    log "Route C toolchain ready"
    printf 'Source the environment before building:\n\n  source %s\n\n' "$ENV_FILE"
else
    die "toolchain incomplete; re-run the script after fixing the failing item above"
fi
