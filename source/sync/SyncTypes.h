#pragma once

// ============================================================================
// Sync primitives shared by the sync engine, its backends and the settings UI
// ============================================================================
// Design notes (see docs/SYNC_DESIGN.md for the long version):
//
//  - A notebook on disk is a *directory* (.snb) of independent JSON files:
//    document.json, pages/<uuid>.json, tiles/<x>,<y>.json, assets/images/*.
//    Because every file is written atomically on its own (QSaveFile), a sync
//    engine can work purely at the filesystem level: it never has to load a
//    Document into memory, so syncing a huge lazy-loaded notebook costs no RAM.
//
//  - There is no merge model for strokes. Two devices editing the same
//    notebook therefore cannot be reconciled file-by-file: the manifest
//    (document.json) carries page order and layer properties that the page
//    files assume. So document.json is the arbitration unit; when both sides
//    changed it, the losing side's whole bundle is preserved as a conflict copy
//    instead of being merged. That is the Dropbox model, and it is the only
//    model that cannot silently destroy strokes.
//
//  - Change detection uses content hashes, never mtimes: syncing rewrites
//    mtimes, and clocks differ between devices.
// ============================================================================

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace SyncTypes {

/// How a file looked on the remote side, as reported by a backend listing.
struct RemoteEntry {
    QString relativePath;   ///< '/'-separated path relative to the listed directory
    qint64 size = -1;       ///< -1 when the server did not report it
    QString etag;           ///< server ETag, unquoted; empty when unsupported
    QDateTime modified;     ///< server-reported mtime; invalid when unsupported
    bool isDir = false;
};

/// How a file looks locally.
struct LocalEntry {
    QString relativePath;
    qint64 size = 0;
    QString hash;           ///< hex SHA-1 of the file contents
    QDateTime modified;
};

/// Baseline entry recorded at the end of the last successful sync.
///
/// `hash` is the local content hash and `etag` the remote ETag as they were
/// when both sides agreed. Either may be empty when that metadata was
/// unavailable at the time.
struct BaselineEntry {
    qint64 size = 0;
    QString hash;
    QString etag;
};

struct SyncOptions {
    /// Report what would happen without touching either side.
    bool dryRun = false;

    /// Skip pdfs/ and embedded/ (source PDFs can be hundreds of megabytes).
    /// Skipped files are excluded from both sides, so they are never deleted.
    bool skipPdfs = false;

    /// Accept self-signed / invalid TLS certificates (WebDAV only).
    bool allowInsecureTls = false;

    /// Query the remote tree recursively. Needed for conflict copies and
    /// deletions; can be turned off for backends that cannot recurse.
    bool recursiveRemoteScan = true;
};

struct SyncStats {
    int bundlesConsidered = 0;
    int bundlesUploaded = 0;       ///< local-only bundle pushed to the remote
    int bundlesDownloaded = 0;     ///< remote-only bundle pulled to this device
    int filesUploaded = 0;
    int filesDownloaded = 0;
    int filesDeletedLocal = 0;
    int filesDeletedRemote = 0;
    int conflicts = 0;             ///< bundle copies preserved because both sides changed
    int errors = 0;
    qint64 bytesUploaded = 0;
    qint64 bytesDownloaded = 0;
    bool cancelled = false;
    QStringList addedLocalBundles; ///< bundles created locally (new download or conflict copy)
    QStringList skippedBundles;    ///< bundles left alone (open in the editor, ...)
    QStringList messages;          ///< human-readable log, capped at 200 lines

    void addMessage(const QString& line);
    bool hasChanges() const;
    QString summary() const;
};

// ---------------------------------------------------------------------------
// Filesystem helpers
// ---------------------------------------------------------------------------

/// Hex SHA-1 of a file's contents. Empty when the file cannot be read.
QString hashFile(const QString& absolutePath);

/// Recursively enumerate the data files of a notebook bundle.
///
/// @param bundlePath   absolute path to the .snb directory
/// @param skipPdfs     exclude pdfs/ and embedded/ (large, device-specific)
/// @param out          receives entries with bundle-relative paths
/// @return false when the directory cannot be read at all.
bool scanBundle(const QString& bundlePath, bool skipPdfs,
                QHash<QString, LocalEntry>* out);

/// True when a bundle-relative path should never be synced.
bool isExcludedPath(const QString& relativePath, bool skipPdfs);

/// Read `notebook_id` from a bundle's document.json without loading the rest.
QString peekNotebookId(const QString& bundlePath);

/// Make a filesystem-safe unique directory name inside @p parentDir.
QString uniqueBundleName(const QString& parentDir, const QString& baseName);

/// Candidate roots that hold .snb bundles on this platform.
QStringList notebookRoots();

/// Bundle directory names (with the .snb suffix) directly under @p root.
QStringList bundlesUnder(const QString& root);

} // namespace SyncTypes

// The engine, backends and service all live in namespace Sync and refer to
// these unqualified; the definitions stay in SyncTypes so that a translation
// unit can include the data types without dragging in the engine.
namespace Sync {

using SyncTypes::BaselineEntry;
using SyncTypes::LocalEntry;
using SyncTypes::RemoteEntry;
using SyncTypes::SyncOptions;
using SyncTypes::SyncStats;

} // namespace Sync
