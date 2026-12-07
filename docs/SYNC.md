# Notebook synchronisation

SpeedyNote can keep notebooks in sync across devices through a **WebDAV** server
(Nextcloud, ownCloud, Synology DSM, Jianguoyun 坚果云, Mailbox.org, rclone serve
webdav, ...) or through a **folder** that another application already syncs
(OneDrive, Dropbox, Nextcloud desktop, Syncthing, an SMB/NAS mount).

This document explains how it works, why it behaves the way it does when two
devices edit the same notebook, and how to test it.

---

## Enabling it

**Settings → Sync**

1. Tick **Enable sync**.
2. Choose the type:
   * **WebDAV server** — the *Address* is the full collection URL, e.g.
     `https://cloud.example.com/remote.php/dav/files/alice/SpeedyNote`
     (Nextcloud), `https://jianguoyun.com/dav/SpeedyNote` (Jianguoyun).
     Use an **app password**, not your account password, when 2FA is enabled.
     *Server folder* is the sub-folder created inside that collection
     (default `SpeedyNote`).
   * **Synced folder** — pick the folder a desktop client already syncs, and the
     sub-folder inside it.
3. **Test Connection**, then **Sync Now**.

Notebooks currently open in the editor are skipped for that run and listed in
the status line; close them and sync again.

---

## How it works

### Sync unit

A notebook on disk is a *directory* (`.snb`) of independent JSON files:

```
MyNotebook.snb/
  document.json                 manifest: identity, page order, layer properties
  pages/<uuid>.json             one file per page (strokes, objects)
  tiles/<x>,<y>.json            one file per tile (edgeless notebooks)
  assets/images/<hash>.<ext>    inserted images, content-addressed
  pdfs/…, embedded/…            source PDFs (skipped by default)
```

Every file is written atomically on its own (`QSaveFile`: temp file + rename),
and only dirty pages/tiles are rewritten on save. The engine therefore works at
the filesystem level and **never loads a `Document`**: syncing a huge,
lazily-loaded notebook costs no RAM.

### Three-way compare

For each file the engine keeps, in `sync_state_<hash>.json` under the app data
directory, the content hash and remote ETag that both sides agreed on last time:

* local file hash ≠ recorded hash → **changed locally**
* remote ETag ≠ recorded ETag → **changed remotely**
* only one side changed → transfer that file
* neither changed → nothing to do

Changes are detected by **content hash, never by mtime** — syncing rewrites
mtimes and device clocks disagree.

Deletions propagate: a file present in the baseline but missing on one side is
deleted on the other, *unless* the other side also modified it (then it is
resurrected rather than lost).

Inserted images are content-addressed, so an image that already exists remotely
is never re-uploaded and can never conflict.

### Why conflicts produce a copy instead of a merge

SpeedyNote stores strokes as plain point lists and has **no operation log**, so
two devices' edits to the same page cannot be merged after the fact. Page files
are also meaningless without the manifest that orders them and carries layer
properties — a per-file "last writer wins" would produce a bundle whose
manifest came from one device and whose pages came from another, which is worse
than either version alone.

So `document.json` is the **arbitration unit**. When both sides changed it since
the last agreement, the engine:

1. renames the local bundle to
   `MyNotebook (conflict <device> <date>).snb`,
2. replaces the primary with the server's version,
3. uploads the preserved copy so the other device receives it too.

Both versions survive, every device converges on the same primary, and the
conflict copy appears in the launcher like any other notebook. This is the same
policy Dropbox uses, and it is the only one that cannot silently destroy
strokes.

### Deletions of whole notebooks

Deleting a notebook on one device propagates as a directory delete, but only if
that notebook was synced before. A notebook that was never synced is uploaded,
never deleted.

---

## Security and privacy notes

* The WebDAV password is stored **in plain text** in `QSettings`
  (`~/.config/SpeedyNote/App.conf`, or the Android app's private settings).
  `QSettings` has no secret storage and Qt has no portable keychain binding; a
  future version can add platform keystores without changing this design. Use an
  **app password** with a limited scope.
* TLS certificates are verified by default. *Accept self-signed certificates* is
  an explicit opt-in for home servers; it disables verification for sync
  requests only.
* Source PDFs (`pdfs/`, `embedded/`) are **not** synced by default: they are
  frequently hundreds of megabytes and each device may hold its own copy.
  Notebook annotations still sync, so a notebook opened on a device without the
  PDF shows its pages with annotation-only backgrounds.
* Only notebook bundles are touched. Settings, the library index, thumbnail
  caches and OCR model downloads stay device-local.

---

## Platform notes

| Platform | Notes |
|---|---|
| Linux / macOS / Windows | uses the platform TLS stack; nothing extra to install |
| Android | Qt ships **no** OpenSSL: `android/openssl/` must be populated (it is `.gitignore`d; `android/setup-route-c.sh` downloads it) and is packaged into the APK via `QT_ANDROID_EXTRA_LIBS`. Without it every `https://` request fails. Plain `http://` works regardless. |
| iOS / HarmonyOS | compiled but not yet exercised; both need a TLS reachability check before being promised |

Android keeps notebooks in app-private storage, so the folder backend is mainly
a desktop feature there. WebDAV is the practical mobile path.

---

## Testing

### Unit tests (no network)

```
./build-debug/speedynote --test-sync
```

Runs nine scenarios against two temp "devices" and a temp "server" directory
through the folder backend: first upload, download, incremental edit, page
deletion, whole-notebook deletion, simultaneous-edit conflict and convergence,
delete-vs-edit resurrection, PDF skipping, dry run, and the open-in-editor skip.

### End-to-end WebDAV tests

```
python3 tools/test-webdav-server.py --root /tmp/dav --port 8765 &
SPEEDYNOTE_TEST_WEBDAV_URL=http://127.0.0.1:8765 \
  ./build-debug/speedynote --test-sync-webdav
```

Exercises the real HTTP path: PROPFIND parsing, ETags, PUT/GET/DELETE, MKCOL
parent creation, conflict copies over HTTP and idempotence.

For the HTTPS path use a self-signed certificate:

```
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=127.0.0.1" \
    -addext "subjectAltName=IP:127.0.0.1" \
    -keyout /tmp/key.pem -out /tmp/cert.pem
python3 tools/test-webdav-server.py --root /tmp/dav --port 8766 \
    --tls-cert /tmp/cert.pem --tls-key /tmp/key.pem &
SPEEDYNOTE_TEST_WEBDAV_URL=https://127.0.0.1:8766 \
SPEEDYNOTE_TEST_WEBDAV_INSECURE=1 \
  ./build-debug/speedynote --test-sync-webdav
```

Without `SPEEDYNOTE_TEST_WEBDAV_INSECURE=1` the same run must fail at the
connection test — that is the certificate verification working.

Optional auth: `--user alice --pass secret` on the server, then
`SPEEDYNOTE_TEST_WEBDAV_USER` / `SPEEDYNOTE_TEST_WEBDAV_PASSWORD`.

---

## Known limitations

* **No merge.** Concurrency is handled by preserving copies, not by merging
  strokes. Editing one notebook on two devices at once always yields a conflict
  copy.
* **Whole-file transfers.** A page is one JSON file, so an edit transfers the
  whole page (typically a few hundred KB to a few MB). The first sync of a large
  library is therefore the heavy one; later runs are proportional to what was
  edited.
* **Manual or dialog-triggered sync.** There is no background daemon or
  filesystem watcher yet: nothing syncs while the app is closed, and an open
  notebook is skipped rather than reloaded.
* **No resumable uploads.** A dropped connection restarts that one file.
* **Single remote folder per profile.** Sync targets are configured globally,
  not per notebook.
* **Baseline resets are manual.** *Forget Sync History* re-compares everything
  (useful after restoring a backup) and may create conflict copies.

---

## Code map

| File | Responsibility |
|---|---|
| `source/sync/SyncTypes.{h,cpp}` | shared structs, bundle scanning, hashing, notebook roots |
| `source/sync/SyncBackend.h` | transport interface (blocking calls, worker-thread oriented) |
| `source/sync/WebDavBackend.{h,cpp}` | RFC 4918 subset: PROPFIND depth 1, GET/PUT/DELETE/MKCOL, Basic auth, retries, optional TLS override |
| `source/sync/LocalFolderBackend.{h,cpp}` | same interface over a local directory: test harness and the folder backend |
| `source/sync/SyncStateStore.{h,cpp}` | the three-way baseline (per target), atomic writes |
| `source/sync/SyncEngine.{h,cpp}` | discovery, three-way merge, deletions, conflict copies |
| `source/sync/SyncService.{h,cpp}` | QSettings config, worker thread, signals, open-notebook skip list |
| `source/sync/SyncTests.h` | the two test suites above |
| `tools/test-webdav-server.py` | minimal WebDAV server (incl. optional TLS) for the tests |
