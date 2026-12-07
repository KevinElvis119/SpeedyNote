# OpenSSL for Android (HTTPS sync)

Qt's stock Android binaries ship **no** OpenSSL libraries. `libQt6Network` is
configured with `OpenSSL ... yes / Qt directly linked to OpenSSL ... no`, and
its TLS backend plugin (`libplugins_tls_qopensslbackend_arm64-v8a.so`) calls
`dlopen("libssl.*")` at runtime. When those libraries are absent every
`https://` request fails with *"Failed to load libssl/libcrypto."* and sync
cannot reach a WebDAV server or OneDrive.

This directory holds the prebuilt OpenSSL 3 libraries that are packaged into the
APK via `QT_ANDROID_EXTRA_LIBS` (see the ANDROID branch in `CMakeLists.txt`).

## Layout

```
android/openssl/
  LICENSE
  libs/
    arm64-v8a/libssl_3.so      libcrypto_3.so
    armeabi-v7a/libssl_3.so    libcrypto_3.so
```

`libs/` is `.gitignore`d: the binaries are build inputs, not source. Fetch them
with:

```
android/setup-route-c.sh          # downloads and copies them
```

or manually:

```
curl -L -o /tmp/android_openssl.zip \
    https://github.com/KDAB/android_openssl/archive/refs/heads/master.zip
unzip -q /tmp/android_openssl.zip -d /tmp
mkdir -p android/openssl/libs/arm64-v8a android/openssl/libs/armeabi-v7a
cp /tmp/android_openssl-master/ssl_3/arm64-v8a/lib{ssl,crypto}_3.so \
   android/openssl/libs/arm64-v8a/
cp /tmp/android_openssl-master/ssl_3/armeabi-v7a/lib{ssl,crypto}_3.so \
   android/openssl/libs/armeabi-v7a/
cp /tmp/android_openssl-master/LICENSE android/openssl/LICENSE
```

## Verifying

`./speedynote --test-sync-webdav` prints `QSslSocket::supportsSsl()`. On a
device, `adb logcat | grep -i openssl` shows whether the backend loaded.
The libraries must match the Qt build's OpenSSL ABI: Qt 6.5+ loads
`libssl_3.so`/`libcrypto_3.so` (OpenSSL 3), which is what this directory holds.

## Licence

OpenSSL 3 is Apache-2.0 licensed (see `LICENSE`), which is compatible with this
project's GPL-3.0 distribution as long as the licence text ships alongside; it
is packaged into the APK assets by the standard Qt deploy step.
