# Notebook synchronisation

SpeedyNote can keep notebooks in sync across devices through a **WebDAV** server
(Nextcloud, ownCloud, Synology DSM, Jianguoyun 坚果云, Mailbox.org, rclone serve
webdav, ...), a **folder** that another application already syncs (Dropbox,
Nextcloud desktop, Syncthing, an SMB/NAS mount), or **OneDrive** natively through
Microsoft Graph (OAuth 2.0, app folder).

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
   * **OneDrive** — needs an Azure app registration once (next section); after
     that, paste the *Client ID*, press **Sign In**, and the app works inside its
     own folder in the user's OneDrive.
3. **Test Connection**, then **Sync Now**.

Notebooks currently open in the editor are skipped for that run and listed in
the status line; close them and sync again.

---

## OneDrive setup (one-time, for the person building the app)

Microsoft requires every app to have its own registration; there is no
"just works" client id to reuse. Registering takes about five minutes:

1. Open <https://entra.microsoft.com> → **App registrations** → **New registration**.
2. **Supported account types**: *Accounts in any organizational directory and
   personal Microsoft accounts* (so both work and personal OneDrive work).
3. **Redirect URI**: platform **Mobile and desktop applications**, value
   `http://localhost`. Microsoft permits any loopback port for native clients,
   so the app can bind an ephemeral one (RFC 8252 §7.3).
4. **Certificates & secrets**: create **nothing**. This is a public client; PKCE
   protects the code exchange and no secret ships in the binary.
5. **API permissions** → **Add a permission** → **Microsoft Graph** →
   **Delegated permissions** → `Files.ReadWrite.AppFolder` and `offline_access`.
   `Files.ReadWrite.AppFolder` confines the app to its own folder and never
   exposes the rest of the user's drive.
6. Optional for the device-code flow (mobile, or when a loopback redirect cannot
   reach the browser): **Authentication** → **Allow public client flows** → Yes.
7. Copy the **Application (client) ID** into Settings → Sync → OneDrive.

The client id is stored per installation in `QSettings`; it is not compiled in,
so a fork or a self-hosted build can use its own registration.

### Sign-in flows

| Flow | Where | What happens |
|---|---|---|
| Authorization code + PKCE | desktop (default) | A browser opens, the app listens on `127.0.0.1:<ephemeral>` for the redirect, and exchanges the code with the PKCE verifier. No client secret, no custom URL scheme. |
| Device code | Android/iOS/HarmonyOS default, or the checkbox in Settings | The app shows a short code, opens `microsoft.com/devicelogin`, and polls the token endpoint until approved (surviving `authorization_pending` and `slow_down`). |

Qt Network Auth (`QOAuth2AuthorizationCodeFlow`) is **not** used: it is a separate
module that neither the stock Android Qt install nor several desktop toolchains
ship, and depending on it would make OneDrive a build requirement for all five
platforms. The implementation follows the same RFCs and the same contract.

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

### OneDrive specifics

* **App Folder addressing.** Graph is reached through
  `/me/drive/special/approot:/<path>:/...`, so the app only ever sees its own
  folder and never the rest of the drive.
* **Upload sessions.** `PUT /content` stops at 4 MiB and a dense page JSON is
  routinely larger, so anything bigger goes through `createUploadSession` and is
  uploaded in 320 KiB-multiple chunks (10 MiB used here), resuming from
  `nextExpectedRanges` if the session loses its offset.
* **Delta query.** `GET /me/drive/special/approot/delta` is used as a cheap
  "did anything change at all?" gate: an unchanged cursor means the whole run is
  skipped instead of walking every notebook. It is deliberately *not* used as a
  replacement for the three-way compare -- delta cannot tell the engine which
  page changed relative to its own baseline, and the merge needs that.
* **ETags** come from the driveItem's `eTag` and are treated as opaque change
  tokens, exactly like WebDAV ETags.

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
* The OneDrive **refresh token** is stored in the same plain-text `QSettings`
  file. It grants access to the app folder until revoked; **Sign Out** removes
  it, and revoking the app at <https://account.microsoft.com/consent> kills it
  server-side.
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

### End-to-end OneDrive tests (no Microsoft account needed)

```
python3 tools/test-graph-server.py --port 8770 &
SPEEDYNOTE_GRAPH_AUTHORITY=http://127.0.0.1:8770 \
SPEEDYNOTE_GRAPH_BASE=http://127.0.0.1:8770/v1.0 \
  ./build-debug/speedynote --test-sync-onedrive
```

`tools/test-graph-server.py` serves the OAuth 2.0 v2.0 endpoints and the Graph
subset the backend uses. The suite covers the device-code handshake (including
`authorization_pending`), refresh-token rotation, folder creation, a 5 MiB upload
that must go through an upload session, ETag change detection, deletion, a
conflict copy whose name contains spaces and parentheses, and the delta cursor.

What it cannot cover: real token issuance and consent. A smoke test against a
real account is required before release.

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
* **No resumable uploads across runs.** OneDrive upload sessions resume within a
  run; a dropped connection restarts that one file next time.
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
| `source/sync/SyncHttp.{h,cpp}` | blocking HTTP client shared by the Graph and OAuth layers |
| `source/sync/OneDriveAuth.{h,cpp}` | OAuth 2.0 authorization code + PKCE (loopback) and device-code flow, refresh, token storage |
| `source/sync/OneDriveBackend.{h,cpp}` | Graph app folder: path addressing, upload sessions, delta, ETags |
| `source/sync/SyncStateStore.{h,cpp}` | the three-way baseline (per target), atomic writes |
| `source/sync/SyncEngine.{h,cpp}` | discovery, three-way merge, deletions, conflict copies |
| `source/sync/SyncService.{h,cpp}` | QSettings config, worker thread, signals, open-notebook skip list |
| `source/sync/SyncTests.h` | the two test suites above |
| `tools/test-webdav-server.py` | minimal WebDAV server (incl. optional TLS) for the tests |
| `tools/test-graph-server.py` | minimal Graph + OAuth mock for the OneDrive tests |
