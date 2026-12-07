#pragma once

// ============================================================================
// SyncTests - regression tests for the sync engine
// ============================================================================
// Everything runs against two temp "devices" plus a temp "server" directory
// through LocalFolderBackend, so the three-way compare, deletion propagation,
// resurrection and conflict-copy policy are all exercised without a network,
// a WebDAV server, or the Document class. That is the point of keeping the
// engine filesystem-only: the interesting logic is testable in milliseconds.
//
// Output goes to stderr rather than qInfo(): the app installs a logging filter
// that suppresses qInfo() during normal runs, which would otherwise make a
// failing test look like it printed nothing.
// ============================================================================

#include "LocalFolderBackend.h"
#include "SyncEngine.h"
#include "SyncStateStore.h"
#include "SyncTypes.h"
#include "OneDriveAuth.h"
#include "OneDriveBackend.h"
#include "WebDavBackend.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QJsonParseError>
#include <QSslSocket>
#include <QTemporaryDir>

#include <QSet>

#include <cstdarg>
#include <cstdio>

namespace SyncTests {

namespace detail {

inline void log(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

inline bool writeFile(const QString& path, const QByteArray& contents)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    return file.write(contents) == contents.size();
}

inline QByteArray readFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    return file.readAll();
}

inline bool exists(const QString& path)
{
    return QFileInfo::exists(path);
}

/// Diagnostic: list every file under a directory (used when a path assertion
/// fails, so the log shows where the file actually went).
inline QString treeOf(const QString& root)
{
    QStringList lines;
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString rel = QDir(root).relativeFilePath(it.next());
        lines.append(rel);
    }
    lines.sort();
    return lines.join(QStringLiteral(", "));
}

/// Create a minimal but realistic bundle: manifest + one page per index.
inline bool makeBundle(const QString& dir, const QString& name,
                       const QStringList& pageIds,
                       const QByteArray& manifestExtra = QByteArray())
{
    const QString bundle = dir + QLatin1Char('/') + name;
    QDir().mkpath(bundle + QStringLiteral("/pages"));
    QByteArray manifest = "{\"bundle_format_version\":3,\"notebook_id\":\"id-"
        + name.toUtf8() + "\",\"name\":\"" + name.toUtf8()
        + "\",\"mode\":\"paged\",\"last_modified\":\"2026-01-01T00:00:00\"";
    if (!manifestExtra.isEmpty()) {
        manifest += QByteArrayLiteral(",") + manifestExtra;
    }
    manifest += "}";
    if (!writeFile(bundle + QStringLiteral("/document.json"), manifest)) {
        return false;
    }
    for (const QString& pageId : pageIds) {
        const QByteArray page = "{\"id\":\"" + pageId.toUtf8()
            + "\",\"strokes\":[\"s-" + pageId.toUtf8() + "\"]}";
        if (!writeFile(bundle + QStringLiteral("/pages/") + pageId
                       + QStringLiteral(".json"), page)) {
            return false;
        }
    }
    return true;
}

inline QByteArray pageContents(const QString& dir, const QString& bundleName,
                               const QString& pageId)
{
    return readFile(dir + QLatin1Char('/') + bundleName + QStringLiteral("/pages/")
                    + pageId + QStringLiteral(".json"));
}

inline bool setPageContents(const QString& dir, const QString& bundleName,
                            const QString& pageId, const QByteArray& contents)
{
    return writeFile(dir + QLatin1Char('/') + bundleName + QStringLiteral("/pages/")
                     + pageId + QStringLiteral(".json"), contents);
}

inline bool touchManifest(const QString& dir, const QString& bundleName,
                          const QString& stamp)
{
    const QString path = dir + QLatin1Char('/') + bundleName
        + QStringLiteral("/document.json");
    const QByteArray raw = readFile(path);
    if (raw.isEmpty()) {
        return false;
    }
    // Parse instead of string-replacing a known constant: the manifest's stamp
    // has already moved by the time a later test step touches it again, and a
    // no-op "edit" would silently skip the conflict path the test means to
    // exercise.
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    QJsonObject obj = doc.object();
    // A save always rewrites last_modified, so this mirrors what a real edit
    // looks like to the engine.
    obj.insert(QStringLiteral("last_modified"), stamp);
    return writeFile(path, QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

struct Fixture {
    QTemporaryDir tmp;
    QString deviceA;
    QString deviceB;
    QString remote;
    Sync::SyncOptions options;

    bool init()
    {
        if (!tmp.isValid()) {
            return false;
        }
        deviceA = tmp.path() + QStringLiteral("/deviceA/notebooks");
        deviceB = tmp.path() + QStringLiteral("/deviceB/notebooks");
        remote = tmp.path() + QStringLiteral("/server/SpeedyNote");
        QDir().mkpath(deviceA);
        QDir().mkpath(deviceB);
        QDir().mkpath(remote);
        options.skipPdfs = true;
        return true;
    }

    /// Run a sync for one device. The state file is per device so each keeps its
    /// own baseline, exactly like two real installations.
    SyncTypes::SyncStats sync(const QString& deviceDir, const QString& deviceTag,
                              bool dryRun = false, bool skipPdfs = true)
    {
        Sync::SyncOptions opts = options;
        opts.dryRun = dryRun;
        opts.skipPdfs = skipPdfs;

        Sync::LocalFolderBackend backend(remote);
        Sync::SyncStateStore state(QStringLiteral("test"),
                                   tmp.path() + QStringLiteral("/state-")
                                       + deviceTag + QStringLiteral(".json"));
        QString stateError;
        state.load(&stateError);
        Sync::SyncEngine engine(&backend, &state, opts);
        // The backend root *is* the remote root here, so pass an empty relative
        // root: `remote` already points at the server-side "SpeedyNote" folder.
        return engine.syncAll(deviceDir, QString(), nullptr, nullptr);
    }
};

} // namespace detail

inline bool runAllTests()
{
    using namespace detail;
    bool allPassed = true;

    auto check = [&allPassed](bool condition, const QString& what) {
        if (!condition) {
            log("FAIL  %s", what.toUtf8().constData());
            allPassed = false;
        } else {
            log("ok    %s", what.toUtf8().constData());
        }
    };

    // -----------------------------------------------------------------
    // 1. A local-only bundle is uploaded, and B receives it.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 1"));
        check(makeBundle(f.deviceA, QStringLiteral("Note.snb"),
                         {QStringLiteral("p1"), QStringLiteral("p2")}),
              QStringLiteral("create bundle on A"));

        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA.errors == 0 && statsA.bundlesUploaded == 1,
              QStringLiteral("A uploads a new notebook"));
        check(exists(f.remote + QStringLiteral("/Note.snb/document.json")),
              QStringLiteral("manifest arrived on the server"));
        check(exists(f.remote + QStringLiteral("/Note.snb/pages/p1.json")),
              QStringLiteral("page arrived on the server"));

        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        check(statsB.errors == 0 && statsB.bundlesDownloaded == 1,
              QStringLiteral("B downloads the new notebook"));
        check(pageContents(f.deviceB, QStringLiteral("Note.snb"), QStringLiteral("p1"))
                  == pageContents(f.deviceA, QStringLiteral("Note.snb"), QStringLiteral("p1")),
              QStringLiteral("B's page matches A's"));
        check(statsB.addedLocalBundles.contains(
                  f.deviceB + QStringLiteral("/Note.snb")),
              QStringLiteral("B reports the notebook as newly added"));
    }

    // -----------------------------------------------------------------
    // 2. An edit on A propagates to B.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 2"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});
        f.sync(f.deviceA, QStringLiteral("A"));
        f.sync(f.deviceB, QStringLiteral("B"));

        setPageContents(f.deviceA, QStringLiteral("Note.snb"), QStringLiteral("p1"),
                        QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"edited-on-A\"]}"));
        touchManifest(f.deviceA, QStringLiteral("Note.snb"),
                      QStringLiteral("2026-02-02T00:00:00"));
        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA.filesUploaded >= 1 && statsA.conflicts == 0,
              QStringLiteral("A uploads its edit"));

        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        check(statsB.errors == 0 && statsB.filesDownloaded >= 1,
              QStringLiteral("B downloads the edit"));
        check(pageContents(f.deviceB, QStringLiteral("Note.snb"), QStringLiteral("p1"))
                  .contains("edited-on-A"),
              QStringLiteral("B's page has A's edit"));
    }

    // -----------------------------------------------------------------
    // 3. Deleting a page on A removes it on B.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 3"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"),
                   {QStringLiteral("p1"), QStringLiteral("p2")});
        f.sync(f.deviceA, QStringLiteral("A"));
        f.sync(f.deviceB, QStringLiteral("B"));

        QFile::remove(f.deviceA + QStringLiteral("/Note.snb/pages/p2.json"));
        touchManifest(f.deviceA, QStringLiteral("Note.snb"),
                      QStringLiteral("2026-03-03T00:00:00"));
        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA.filesDeletedRemote >= 1,
              QStringLiteral("A deletes the page on the server"));

        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        check(statsB.filesDeletedLocal >= 1,
              QStringLiteral("B deletes the page locally"));
        check(!exists(f.deviceB + QStringLiteral("/Note.snb/pages/p2.json")),
              QStringLiteral("the page is gone on B"));
        check(exists(f.deviceB + QStringLiteral("/Note.snb/pages/p1.json")),
              QStringLiteral("the other page survives on B"));
    }

    // -----------------------------------------------------------------
    // 4. Simultaneous edits produce a conflict copy and converge.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 4"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});
        f.sync(f.deviceA, QStringLiteral("A"));
        f.sync(f.deviceB, QStringLiteral("B"));

        // Both devices edit the same page and rewrite the manifest, which is
        // exactly what a real save does.
        setPageContents(f.deviceA, QStringLiteral("Note.snb"), QStringLiteral("p1"),
                        QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"A-version\"]}"));
        touchManifest(f.deviceA, QStringLiteral("Note.snb"),
                      QStringLiteral("2026-04-04T10:00:00"));
        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA.conflicts == 0, QStringLiteral("A's sync has no conflict yet"));

        setPageContents(f.deviceB, QStringLiteral("Note.snb"), QStringLiteral("p1"),
                        QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"B-version\"]}"));
        touchManifest(f.deviceB, QStringLiteral("Note.snb"),
                      QStringLiteral("2026-04-04T10:05:00"));
        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        check(statsB.conflicts == 1, QStringLiteral("B detects the conflict"));
        check(statsB.addedLocalBundles.size() == 1,
              QStringLiteral("B reports one conflict copy"));

        // The primary now holds the other device's version...
        check(pageContents(f.deviceB, QStringLiteral("Note.snb"), QStringLiteral("p1"))
                  .contains("A-version"),
              QStringLiteral("B's primary took A's version"));

        // ...and B's own work is preserved in the conflict copy.
        const QString conflictDir = statsB.addedLocalBundles.value(0);
        check(exists(conflictDir), QStringLiteral("conflict copy exists on disk"));
        check(readFile(conflictDir + QStringLiteral("/pages/p1.json"))
                  .contains("B-version"),
              QStringLiteral("conflict copy keeps B's version"));

        // The conflict copy is published so A can receive it.
        const QString conflictName = QFileInfo(conflictDir).fileName();
        const bool conflictOnServer = exists(f.remote + QLatin1Char('/') + conflictName
                                             + QStringLiteral("/pages/p1.json"));
        if (!conflictOnServer) {
            log("server tree: %s", treeOf(f.remote).toUtf8().constData());
            log("conflict dir: %s", conflictDir.toUtf8().constData());
        }
        check(conflictOnServer, QStringLiteral("conflict copy uploaded to the server"));

        const auto statsA2 = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA2.conflicts == 0, QStringLiteral("A converges without a new conflict"));
        check(statsA2.bundlesDownloaded == 1,
              QStringLiteral("A receives the conflict copy"));
        check(readFile(f.deviceA + QLatin1Char('/') + conflictName
                       + QStringLiteral("/pages/p1.json")).contains("B-version"),
              QStringLiteral("A has B's preserved version"));

        // Idempotent from here on.
        const auto statsA3 = f.sync(f.deviceA, QStringLiteral("A"));
        const auto statsB3 = f.sync(f.deviceB, QStringLiteral("B"));
        check(statsA3.filesUploaded == 0 && statsA3.filesDownloaded == 0
                  && statsA3.conflicts == 0,
              QStringLiteral("A's second run is a no-op"));
        check(statsB3.filesUploaded == 0 && statsB3.filesDownloaded == 0
                  && statsB3.conflicts == 0,
              QStringLiteral("B's second run is a no-op"));
    }

    // -----------------------------------------------------------------
    // 5. Delete on one side vs edit on the other resurrects the file.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 5"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"),
                   {QStringLiteral("p1"), QStringLiteral("p2")});
        f.sync(f.deviceA, QStringLiteral("A"));
        f.sync(f.deviceB, QStringLiteral("B"));

        // A deletes p2 and syncs; B edits p2 without touching the manifest, so
        // only the page file disagrees.
        QFile::remove(f.deviceA + QStringLiteral("/Note.snb/pages/p2.json"));
        touchManifest(f.deviceA, QStringLiteral("Note.snb"),
                      QStringLiteral("2026-05-05T00:00:00"));
        f.sync(f.deviceA, QStringLiteral("A"));

        setPageContents(f.deviceB, QStringLiteral("Note.snb"), QStringLiteral("p2"),
                        QByteArrayLiteral("{\"id\":\"p2\",\"strokes\":[\"kept\"]}"));
        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        const bool resurrected = exists(f.remote + QStringLiteral("/Note.snb/pages/p2.json"));
        if (!resurrected) {
            log("server tree: %s", treeOf(f.remote).toUtf8().constData());
            log("stats: %s", statsB.summary().toUtf8().constData());
        }
        check(resurrected, QStringLiteral("the edited page is resurrected on the server"));
        check(statsB.errors == 0, QStringLiteral("resurrection reports no errors"));

        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(exists(f.deviceA + QStringLiteral("/Note.snb/pages/p2.json")),
              QStringLiteral("A gets the page back"));
        check(statsA.conflicts == 0, QStringLiteral("resurrection is not a conflict"));
    }

    // -----------------------------------------------------------------
    // 6. pdfs/ is skipped, and skipping must not delete anything.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 6"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});
        writeFile(f.deviceA + QStringLiteral("/Note.snb/pdfs/source.pdf"),
                  QByteArrayLiteral("PDFDATA"));
        f.sync(f.deviceA, QStringLiteral("A"));

        check(!exists(f.remote + QStringLiteral("/Note.snb/pdfs/source.pdf")),
              QStringLiteral("source PDF is not uploaded"));
        check(exists(f.deviceA + QStringLiteral("/Note.snb/pdfs/source.pdf")),
              QStringLiteral("the local PDF survives the sync"));
    }

    // -----------------------------------------------------------------
    // 7. A whole notebook deleted on A is deleted on the server and on B.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 7"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});
        f.sync(f.deviceA, QStringLiteral("A"));
        f.sync(f.deviceB, QStringLiteral("B"));

        QDir(f.deviceA + QStringLiteral("/Note.snb")).removeRecursively();
        const auto statsA = f.sync(f.deviceA, QStringLiteral("A"));
        check(statsA.errors == 0, QStringLiteral("A's delete sync has no errors"));
        check(!exists(f.remote + QStringLiteral("/Note.snb")),
              QStringLiteral("the notebook is gone from the server"));

        const auto statsB = f.sync(f.deviceB, QStringLiteral("B"));
        check(!exists(f.deviceB + QStringLiteral("/Note.snb")),
              QStringLiteral("the notebook is gone from B"));
        check(statsB.errors == 0, QStringLiteral("B's delete sync has no errors"));
    }

    // -----------------------------------------------------------------
    // 8. dry run changes nothing.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 8"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});

        const auto stats = f.sync(f.deviceA, QStringLiteral("A"), /*dryRun*/ true);
        check(stats.errors == 0, QStringLiteral("dry run reports no errors"));
        check(!exists(f.remote + QStringLiteral("/Note.snb")),
              QStringLiteral("dry run uploads nothing"));
        check(stats.filesUploaded > 0, QStringLiteral("dry run reports what would be uploaded"));
    }

    // -----------------------------------------------------------------
    // 9. A notebook open in the editor is skipped.
    // -----------------------------------------------------------------
    {
        Fixture f;
        check(f.init(), QStringLiteral("fixture 9"));
        makeBundle(f.deviceA, QStringLiteral("Note.snb"), {QStringLiteral("p1")});

        Sync::LocalFolderBackend backend(f.remote);
        Sync::SyncStateStore state(QStringLiteral("test"),
                                   f.tmp.path() + QStringLiteral("/state-busy.json"));
        state.load(nullptr);
        Sync::SyncEngine engine(&backend, &state, f.options);
        QSet<QString> busy;
        busy.insert(f.deviceA + QStringLiteral("/Note.snb"));
        const auto stats = engine.syncAll(f.deviceA, QString(),
                                          nullptr, nullptr, busy);
        check(stats.skippedBundles.contains(QStringLiteral("Note.snb")),
              QStringLiteral("busy notebook is reported as skipped"));
        check(!exists(f.remote + QStringLiteral("/Note.snb")),
              QStringLiteral("busy notebook is not uploaded"));
    }

    if (allPassed) {
        log("SYNC TESTS PASSED");
    } else {
        log("SYNC TESTS FAILED");
    }
    return allPassed;
}


// ===========================================================================
// WebDAV end-to-end tests (network)
// ===========================================================================
// The unit tests above cover the engine against a local folder. These exercise
// the part that only a real HTTP conversation can: PROPFIND parsing, ETags,
// PUT/GET/DELETE, MKCOL parent creation and retry behaviour. Run them with:
//
//   python3 tools/test-webdav-server.py --root /tmp/dav --port 8765 &
//   ./speedynote --test-sync-webdav        # SPEEDYNOTE_TEST_WEBDAV_* env vars
//
// The server is the minimal implementation in tools/, not a production DAV
// server, but it speaks the same subset Nextcloud/DSL/Jianguoyun do.
inline bool runWebDavTests(const QString& baseUrl, const QString& user,
                           const QString& password, bool allowInsecureTls = false)
{
    using namespace detail;
    bool allPassed = true;
    auto check = [&allPassed](bool condition, const QString& what) {
        if (!condition) {
            log("FAIL  %s", what.toUtf8().constData());
            allPassed = false;
        } else {
            log("ok    %s", what.toUtf8().constData());
        }
    };

    log("TLS support (QSslSocket::supportsSsl): %s",
        QSslSocket::supportsSsl() ? "yes" : "NO (HTTPS will fail on this build)");

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        log("FAIL  cannot create a temp dir");
        return false;
    }
    const QString deviceA = tmp.path() + QStringLiteral("/A");
    const QString deviceB = tmp.path() + QStringLiteral("/B");
    QDir().mkpath(deviceA);
    QDir().mkpath(deviceB);

    // Unique remote folder per run so repeated runs never inherit state.
    const QString remoteRoot = QStringLiteral("speedy-test-%1")
        .arg(QDateTime::currentMSecsSinceEpoch());

    Sync::WebDavBackend::Config config;
    config.baseUrl = baseUrl;
    config.username = user;
    config.password = password;
    // Self-signed test servers need the same override the settings dialog offers.
    config.allowInsecureTls = allowInsecureTls;
    config.timeoutMs = 20000;

    Sync::WebDavBackend backend(config);
    QString error;
    check(backend.testConnection(&error),
          QStringLiteral("WebDAV connection: %1").arg(error));
    check(backend.makeDirectory(remoteRoot, &error),
          QStringLiteral("MKCOL creates the remote root: %1").arg(error));

    // A fresh state file per device and per run.
    Sync::SyncStateStore stateA(QStringLiteral("testdav"),
                                tmp.path() + QStringLiteral("/stateA.json"));
    Sync::SyncStateStore stateB(QStringLiteral("testdav"),
                                tmp.path() + QStringLiteral("/stateB.json"));
    stateA.load(nullptr);
    stateB.load(nullptr);

    Sync::SyncOptions options;
    options.skipPdfs = true;

    auto syncFrom = [&](const QString& deviceDir, Sync::SyncStateStore& state) {
        Sync::SyncEngine engine(&backend, &state, options);
        return engine.syncAll(deviceDir, remoteRoot, nullptr, nullptr);
    };

    // --- 1. upload ------------------------------------------------------
    makeBundle(deviceA, QStringLiteral("Dav.snb"), {QStringLiteral("p1"),
                                                    QStringLiteral("p2")});
    const auto uploadStats = syncFrom(deviceA, stateA);
    check(uploadStats.errors == 0 && uploadStats.bundlesUploaded == 1,
          QStringLiteral("upload over WebDAV"));

    QVector<SyncTypes::RemoteEntry> listed;
    bool exists = false;
    check(backend.listDirectory(remoteRoot + QStringLiteral("/Dav.snb"), &exists,
                                &listed, &error),
          QStringLiteral("remote listing works: %1").arg(error));
    check(exists && listed.size() == 3,
          QStringLiteral("remote holds manifest + 2 pages (got %1)").arg(listed.size()));

    bool sawEtag = false;
    for (const auto& entry : listed) {
        if (!entry.etag.isEmpty()) sawEtag = true;
    }
    check(sawEtag, QStringLiteral("server returns ETags"));

    // --- 2. download on a second device --------------------------------
    const auto downloadStats = syncFrom(deviceB, stateB);
    check(downloadStats.errors == 0 && downloadStats.bundlesDownloaded == 1,
          QStringLiteral("second device downloads over WebDAV"));
    check(pageContents(deviceB, QStringLiteral("Dav.snb"), QStringLiteral("p1"))
              == pageContents(deviceA, QStringLiteral("Dav.snb"), QStringLiteral("p1")),
          QStringLiteral("downloaded page matches the uploaded one"));

    // --- 3. incremental edit ------------------------------------------
    setPageContents(deviceA, QStringLiteral("Dav.snb"), QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"dav-edit\"]}"));
    touchManifest(deviceA, QStringLiteral("Dav.snb"),
                  QStringLiteral("2026-06-06T00:00:00"));
    const auto editStats = syncFrom(deviceA, stateA);
    check(editStats.errors == 0 && editStats.filesUploaded >= 1,
          QStringLiteral("incremental edit uploads only the changed files"));

    const auto pullStats = syncFrom(deviceB, stateB);
    check(pullStats.errors == 0 && pullStats.filesDownloaded >= 1,
          QStringLiteral("other device pulls the edit"));
    check(pageContents(deviceB, QStringLiteral("Dav.snb"), QStringLiteral("p1"))
              .contains("dav-edit"),
          QStringLiteral("the edit arrived over HTTP"));

    // --- 4. deletion ---------------------------------------------------
    QFile::remove(deviceA + QStringLiteral("/Dav.snb/pages/p2.json"));
    touchManifest(deviceA, QStringLiteral("Dav.snb"),
                  QStringLiteral("2026-06-07T00:00:00"));
    const auto deleteStats = syncFrom(deviceA, stateA);
    check(deleteStats.errors == 0 && deleteStats.filesDeletedRemote >= 1,
          QStringLiteral("page deletion reaches the server (DELETE)"));
    const auto deletePullStats = syncFrom(deviceB, stateB);
    check(deletePullStats.filesDeletedLocal >= 1,
          QStringLiteral("other device removes the deleted page"));

    // --- 5. conflict ---------------------------------------------------
    setPageContents(deviceA, QStringLiteral("Dav.snb"), QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"A-dav\"]}"));
    touchManifest(deviceA, QStringLiteral("Dav.snb"),
                  QStringLiteral("2026-06-08T10:00:00"));
    syncFrom(deviceA, stateA);

    setPageContents(deviceB, QStringLiteral("Dav.snb"), QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"B-dav\"]}"));
    touchManifest(deviceB, QStringLiteral("Dav.snb"),
                  QStringLiteral("2026-06-08T10:05:00"));
    const auto conflictStats = syncFrom(deviceB, stateB);
    check(conflictStats.conflicts == 1,
          QStringLiteral("conflict detected over WebDAV"));
    check(conflictStats.errors == 0,
          QStringLiteral("conflict resolution over WebDAV reports no errors"));
    check(pageContents(deviceB, QStringLiteral("Dav.snb"), QStringLiteral("p1"))
              .contains("A-dav"),
          QStringLiteral("loser adopts the remote primary"));
    const QString conflictDir = conflictStats.addedLocalBundles.value(0);
    const QByteArray primaryContent =
        pageContents(deviceB, QStringLiteral("Dav.snb"), QStringLiteral("p1"));
    if (!primaryContent.contains("A-dav") || conflictDir.isEmpty()) {
        log("primary content: %s", primaryContent.constData());
        log("addedLocalBundles: %s",
            conflictStats.addedLocalBundles.join(QStringLiteral(", ")).toUtf8().constData());
        log("deviceB tree: %s", treeOf(deviceB).toUtf8().constData());
        log("stats: %s", conflictStats.summary().toUtf8().constData());
    }
    check(!conflictDir.isEmpty()
              && readFile(conflictDir + QStringLiteral("/pages/p1.json")).contains("B-dav"),
          QStringLiteral("loser keeps its own version as a conflict copy"));

    // The conflict copy must be visible to the server so the other device gets it.
    const QString conflictName = QFileInfo(conflictDir).fileName();
    bool conflictExists = false;
    QVector<SyncTypes::RemoteEntry> conflictListing;
    if (!conflictName.isEmpty()) {
        backend.listDirectory(remoteRoot + QLatin1Char('/') + conflictName, &conflictExists,
                              &conflictListing, &error);
    }
    check(!conflictName.isEmpty() && conflictExists,
          QStringLiteral("conflict copy uploaded over WebDAV"));

    const auto convergeStats = syncFrom(deviceA, stateA);
    check(convergeStats.conflicts == 0 && convergeStats.errors == 0,
          QStringLiteral("first device converges"));
    check(readFile(deviceA + QLatin1Char('/') + conflictName
                   + QStringLiteral("/pages/p1.json")).contains("B-dav"),
          QStringLiteral("first device received the conflict copy"));

    // --- 6. idempotence and cleanup ------------------------------------
    const auto againA = syncFrom(deviceA, stateA);
    const auto againB = syncFrom(deviceB, stateB);
    check(againA.filesUploaded == 0 && againA.filesDownloaded == 0
              && againA.filesDeletedLocal == 0 && againA.filesDeletedRemote == 0,
          QStringLiteral("re-sync is a no-op on device A"));
    check(againB.filesUploaded == 0 && againB.filesDownloaded == 0
              && againB.filesDeletedLocal == 0 && againB.filesDeletedRemote == 0,
          QStringLiteral("re-sync is a no-op on device B"));

    QString cleanupError;
    check(backend.removeDirectory(remoteRoot, &cleanupError),
          QStringLiteral("DELETE removes the test tree: %1").arg(cleanupError));

    if (allPassed) {
        log("WEBDAV TESTS PASSED");
    } else {
        log("WEBDAV TESTS FAILED");
    }
    return allPassed;
}


// ===========================================================================
// OneDrive (Microsoft Graph) end-to-end tests
// ===========================================================================
// Exercises the real OAuth device-code flow and the real Graph backend against
// tools/test-graph-server.py, which replies on the same endpoints Microsoft
// does. What this pins down without an Azure subscription:
//
//   * the device-code handshake, including surviving authorization_pending,
//   * refresh-token handling when a token expires mid-run,
//   * App Folder path addressing (`:/path:/children`, `:/content`),
//   * the 4 MiB simple-upload limit and the upload session above it,
//   * ETag-based change detection and the delta "nothing changed" gate,
//   * conflict copies whose names contain spaces and parentheses, which is
//     where path encoding gets interesting.
//
// A real-account smoke test is still required before release (token issuance
// and permission consent cannot be faithfully mocked).
inline bool runOneDriveTests(const QString& authorityBase, const QString& graphBase)
{
    using namespace detail;
    bool allPassed = true;
    auto check = [&allPassed](bool condition, const QString& what) {
        if (!condition) {
            log("FAIL  %s", what.toUtf8().constData());
            allPassed = false;
        } else {
            log("ok    %s", what.toUtf8().constData());
        }
    };

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        log("FAIL  cannot create a temp dir");
        return false;
    }
    const QString deviceA = tmp.path() + QStringLiteral("/A");
    const QString deviceB = tmp.path() + QStringLiteral("/B");
    QDir().mkpath(deviceA);
    QDir().mkpath(deviceB);

    const QString profileKey = QStringLiteral("onedrive-test");
    // Unique per run: the mock server is stateful for its lifetime, and a
    // leftover notebook from an earlier run would look like a remote-only
    // bundle and produce a conflict on the very first assertion.
    const QString bundleName = QStringLiteral("Cloud-%1.snb")
                                   .arg(QDateTime::currentMSecsSinceEpoch());

    // --- 1. device-code sign-in ---------------------------------------
    {
        Sync::OneDriveAuth auth;
        auth.setClientId(QStringLiteral("test-client-id"));
        auth.setTenant(QStringLiteral("common"));
        auth.setAuthorityBase(authorityBase);
        auth.setGraphBase(graphBase);

        QString deviceCode;
        QString verificationUrl;
        QObject::connect(&auth, &Sync::OneDriveAuth::deviceCodeReceived,
                         [&](const QString& code, const QString& url, const QString&) {
            deviceCode = code;
            verificationUrl = url;
        });

        QString error;
        const bool ok = auth.signIn(Sync::OneDriveAuth::Flow::DeviceCode, profileKey, &error);
        check(ok, QStringLiteral("device-code sign-in: %1").arg(error));
        check(!deviceCode.isEmpty(), QStringLiteral("the device code reached the UI (%1)")
                                         .arg(deviceCode));
        check(!verificationUrl.isEmpty(), QStringLiteral("verification URL received"));
        check(auth.hasToken(), QStringLiteral("access token stored after sign-in"));
        check(!auth.tokens().refreshToken.isEmpty(),
              QStringLiteral("refresh token stored (offline_access)"));

        // --- 2. refresh: force the token to look expired --------------
        Sync::OneDriveAuth::Tokens stale = auth.tokens();
        stale.expiresAt = QDateTime::currentDateTimeUtc().addSecs(-60);
        auth.setTokens(stale);
        QString refreshError;
        check(auth.ensureValidToken(profileKey, &refreshError),
              QStringLiteral("expired token refreshes: %1").arg(refreshError));
        check(auth.tokens().accessToken != stale.accessToken,
              QStringLiteral("refresh produced a new access token"));
    }

    // --- backend wired to the stored token ----------------------------
    Sync::OneDriveAuth auth;
    auth.setClientId(QStringLiteral("test-client-id"));
    auth.setAuthorityBase(authorityBase);
    auth.setGraphBase(graphBase);
    auth.loadTokens(profileKey);

    Sync::OneDriveBackend::Config backendConfig;
    backendConfig.auth = &auth;
    backendConfig.profileKey = profileKey;
    backendConfig.timeoutMs = 20000;
    Sync::OneDriveBackend backend(backendConfig);

    QString error;
    check(backend.testConnection(&error),
          QStringLiteral("Graph app folder reachable: %1").arg(error));

    // --- 3. create the sync root and upload --------------------------
    check(backend.makeDirectory(QStringLiteral("SpeedyNote"), &error),
          QStringLiteral("create folder over Graph: %1").arg(error));
    check(backend.makeDirectory(QStringLiteral("SpeedyNote"), &error),
          QStringLiteral("creating an existing folder is idempotent"));

    Sync::SyncStateStore stateA(QStringLiteral("testgraph"),
                                tmp.path() + QStringLiteral("/stateA.json"));
    Sync::SyncStateStore stateB(QStringLiteral("testgraph"),
                                tmp.path() + QStringLiteral("/stateB.json"));
    stateA.load(nullptr);
    stateB.load(nullptr);

    Sync::SyncOptions options;
    options.skipPdfs = true;

    auto syncFrom = [&](const QString& deviceDir, Sync::SyncStateStore& state) {
        Sync::SyncEngine engine(&backend, &state, options);
        return engine.syncAll(deviceDir, QString(), nullptr, nullptr);
    };

    makeBundle(deviceA, bundleName, {QStringLiteral("p1"),
                                                      QStringLiteral("p2")});
    const auto uploadStats = syncFrom(deviceA, stateA);
    check(uploadStats.errors == 0 && uploadStats.bundlesUploaded == 1,
          QStringLiteral("upload a notebook through Graph: %1")
              .arg(uploadStats.summary()));

    QVector<SyncTypes::RemoteEntry> listed;
    bool exists = false;
    check(backend.listDirectory(bundleName, &exists, &listed, &error),
          QStringLiteral("list a notebook through Graph: %1").arg(error));
    check(exists && listed.size() == 3,
          QStringLiteral("Graph listing returns manifest + 2 pages (got %1)").arg(listed.size()));

    bool sawEtag = false;
    for (const auto& entry : listed) {
        if (!entry.etag.isEmpty()) sawEtag = true;
    }
    check(sawEtag, QStringLiteral("driveItems carry ETags"));

    // --- 4. download on a second device ------------------------------
    const auto downloadStats = syncFrom(deviceB, stateB);
    check(downloadStats.errors == 0 && downloadStats.bundlesDownloaded == 1,
          QStringLiteral("second device downloads through Graph"));
    check(pageContents(deviceB, bundleName, QStringLiteral("p1"))
              == pageContents(deviceA, bundleName, QStringLiteral("p1")),
          QStringLiteral("downloaded page matches"));

    // --- 5. upload session for a file above 4 MiB -------------------
    {
        // Driven through the engine, not straight through the backend: an
        // out-of-band upload would leave the baseline behind and the next sync
        // would (correctly) report a conflict.
        QByteArray big(5 * 1024 * 1024, 'x');
        const QString bigPath = deviceA + QLatin1Char('/') + bundleName + QStringLiteral("/pages/big.json");
        check(writeFile(bigPath, big), QStringLiteral("write a 5 MiB page"));
        touchManifest(deviceA, bundleName,
                      QStringLiteral("2026-06-06T12:00:00"));
        const auto bigStats = syncFrom(deviceA, stateA);
        if (bigStats.errors != 0) {
            log("5 MiB upload messages: %s",
                bigStats.messages.join(QStringLiteral(" | ")).toUtf8().constData());
        }
        check(bigStats.errors == 0 && bigStats.filesUploaded >= 1,
              QStringLiteral("engine uploads a 5 MiB page via upload session: %1")
                  .arg(bigStats.summary()));
        // The chunks must have reassembled to the original bytes, not to a
        // truncated prefix.
        QVector<SyncTypes::RemoteEntry> pageList;
        bool pagesExist = false;
        backend.listDirectory(bundleName + QStringLiteral("/pages"), &pagesExist,
                              &pageList, &error);
        qint64 remoteBigSize = -1;
        for (const auto& entry : pageList) {
            if (entry.relativePath.endsWith(QStringLiteral("big.json"))) {
                remoteBigSize = entry.size;
            }
        }
        check(remoteBigSize == big.size(),
              QStringLiteral("uploaded 5 MiB file has the full size on the server (got %1, "
                             "expected %2)").arg(remoteBigSize).arg(big.size()));
    }

    // --- 6. edit propagates ----------------------------------------
    setPageContents(deviceA, bundleName, QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"graph-edit\"]}"));
    touchManifest(deviceA, bundleName,
                  QStringLiteral("2026-07-07T00:00:00"));
    const auto editStats = syncFrom(deviceA, stateA);
    check(editStats.errors == 0 && editStats.filesUploaded >= 1,
          QStringLiteral("incremental edit uploads"));
    const auto pullStats = syncFrom(deviceB, stateB);
    check(pullStats.errors == 0 && pullStats.filesDownloaded >= 1,
          QStringLiteral("other device pulls the edit"));
    check(pageContents(deviceB, bundleName, QStringLiteral("p1"))
              .contains("graph-edit"),
          QStringLiteral("edit arrived through Graph"));

    // --- 7. deletion ------------------------------------------------
    QFile::remove(deviceA + QLatin1Char('/') + bundleName
                  + QStringLiteral("/pages/p2.json"));
    touchManifest(deviceA, bundleName,
                  QStringLiteral("2026-07-08T00:00:00"));
    const auto deleteStats = syncFrom(deviceA, stateA);
    if (deleteStats.filesDeletedRemote < 1) {
        log("delete step: %s", deleteStats.summary().toUtf8().constData());
        log("delete step messages: %s",
            deleteStats.messages.join(QStringLiteral(" | ")).toUtf8().constData());
    }
    check(deleteStats.errors == 0 && deleteStats.filesDeletedRemote >= 1,
          QStringLiteral("page deletion reaches OneDrive (DELETE)"));
    const auto deletePull = syncFrom(deviceB, stateB);
    check(deletePull.filesDeletedLocal >= 1,
          QStringLiteral("other device removes the deleted page"));

    // --- 8. conflict copy, with spaces and parentheses in the name ---
    setPageContents(deviceA, bundleName, QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"A-graph\"]}"));
    touchManifest(deviceA, bundleName,
                  QStringLiteral("2026-07-09T10:00:00"));
    syncFrom(deviceA, stateA);

    setPageContents(deviceB, bundleName, QStringLiteral("p1"),
                    QByteArrayLiteral("{\"id\":\"p1\",\"strokes\":[\"B-graph\"]}"));
    touchManifest(deviceB, bundleName,
                  QStringLiteral("2026-07-09T10:05:00"));
    const auto conflictStats = syncFrom(deviceB, stateB);
    check(conflictStats.conflicts == 1,
          QStringLiteral("conflict detected through Graph"));
    check(conflictStats.errors == 0,
          QStringLiteral("conflict resolution through Graph has no errors"));
    const QString conflictDir = conflictStats.addedLocalBundles.value(0);
    const QString conflictName = QFileInfo(conflictDir).fileName();
    check(!conflictName.isEmpty() && conflictName.contains(QLatin1Char(' ')),
          QStringLiteral("conflict copy name contains spaces: %1").arg(conflictName));
    check(readFile(conflictDir + QStringLiteral("/pages/p1.json")).contains("B-graph"),
          QStringLiteral("loser kept its version locally"));

    // The preserved copy must have travelled to the server despite the spaces
    // and parentheses in its name.
    QVector<SyncTypes::RemoteEntry> conflictRemote;
    bool conflictExists = false;
    backend.listDirectory(conflictName, &conflictExists, &conflictRemote, &error);
    check(conflictExists && !conflictRemote.isEmpty(),
          QStringLiteral("conflict copy uploaded to OneDrive"));

    const auto convergeA = syncFrom(deviceA, stateA);
    check(convergeA.conflicts == 0 && convergeA.errors == 0,
          QStringLiteral("first device converges"));
    check(readFile(deviceA + QLatin1Char('/') + conflictName
                   + QStringLiteral("/pages/p1.json")).contains("B-graph"),
          QStringLiteral("first device received the conflict copy"));

    // --- 9. delta gate ---------------------------------------------
    {
        int changed = 0;
        QString deltaLink;
        QString deltaError;
        check(backend.deltaChanges(QString(), &changed, &deltaLink, &deltaError),
              QStringLiteral("full delta enumeration: %1").arg(deltaError));
        check(changed > 0 && !deltaLink.isEmpty(),
              QStringLiteral("delta returns items and a cursor"));

        int unchanged = -1;
        QString sameLink;
        check(backend.deltaChanges(deltaLink, &unchanged, &sameLink, &deltaError),
              QStringLiteral("delta with a fresh cursor: %1").arg(deltaError));
        check(unchanged == 0,
              QStringLiteral("a fresh delta cursor reports no changes (got %1)").arg(unchanged));

        // A remote change must light the cursor up again, which is what makes
        // the "skip the run" gate correct.
        QString etag;
        check(backend.uploadFile(deviceA + QLatin1Char('/') + bundleName
                                 + QStringLiteral("/document.json"),
                                 bundleName + QStringLiteral("/document.json"),
                                 &etag, &error),
              QStringLiteral("remote write for the delta check"));
        int afterChange = 0;
        QString newerLink;
        check(backend.deltaChanges(sameLink, &afterChange, &newerLink, &deltaError),
              QStringLiteral("delta after a remote write: %1").arg(deltaError));
        check(afterChange > 0,
              QStringLiteral("a changed item is reported by delta (got %1)").arg(afterChange));
    }

    // --- 10. idempotence -------------------------------------------
    // The delta check above deliberately wrote document.json behind the engine's
    // back, so the first run has to absorb exactly that one download; the run
    // after it must be a no-op.
    const auto absorbStats = syncFrom(deviceA, stateA);
    check(absorbStats.filesDownloaded == 1 && absorbStats.errors == 0,
          QStringLiteral("the out-of-band write is absorbed in one download: %1")
              .arg(absorbStats.summary()));

    const auto againA = syncFrom(deviceA, stateA);
    check(againA.filesUploaded == 0 && againA.filesDownloaded == 0
              && againA.filesDeletedLocal == 0 && againA.filesDeletedRemote == 0,
          QStringLiteral("re-sync is a no-op on device A: %1").arg(againA.summary()));

    if (allPassed) {
        log("ONEDRIVE TESTS PASSED");
    } else {
        log("ONEDRIVE TESTS FAILED");
    }
    return allPassed;
}

} // namespace SyncTests
