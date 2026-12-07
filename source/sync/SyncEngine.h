#pragma once

// ============================================================================
// SyncEngine - three-way file synchronisation of .snb bundles
// ============================================================================
// The engine is deliberately ignorant of QNetworkAccessManager, QSettings and
// the UI: it takes a SyncBackend and a SyncStateStore and does the compare /
// transfer / conflict work. That is what makes the interesting logic testable
// against two temp directories (LocalFolderBackend) without any server.
//
// Conflict policy (the part that is a product decision, not a technical one):
//
//   document.json is the arbitration unit. A notebook's page files are
//   meaningless without the manifest that orders them and carries layer
//   properties, and SpeedyNote has no operation log to merge strokes with. So
//   when both sides edited the same notebook since the last agreement, the
//   engine does NOT attempt a per-file merge. It:
//
//     1. moves the local bundle aside as
//        "<name> (conflict <device> <date>).snb",
//     2. replaces the local bundle with the remote version,
//     3. uploads the conflict copy so every other device receives it too.
//
//   Both versions therefore survive, every device converges on the same
//   primary, and no strokes are silently lost. This is the Dropbox model.
//
//   Everything else (a page edited on one side only, a deletion, a new file)
//   merges file-by-file, because those cases cannot disagree about the
//   manifest.
// ============================================================================

#include "SyncBackend.h"
#include "SyncStateStore.h"
#include "SyncTypes.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

namespace Sync {

class SyncEngine
{
public:
    SyncEngine(SyncBackend* backend, SyncStateStore* state, const SyncOptions& options);

    /// Sync every bundle found under @p localRoot with @p remoteRoot.
    ///
    /// @param busyPaths absolute bundle paths that must not be touched (a
    ///        notebook currently open in the editor); they are reported in
    ///        SyncStats::skippedBundles.
    SyncStats syncAll(const QString& localRoot, const QString& remoteRoot,
                      const std::function<void(const QString&)>& progress,
                      const std::function<bool()>& isCancelled,
                      const QSet<QString>& busyPaths = QSet<QString>());

    /// Sync one existing local bundle directory. Public for tests and for a
    /// future per-notebook sync button.
    bool syncBundle(const QString& localBundleDir, const QString& remoteBundlePath,
                    SyncStats* stats, QString* error);

private:
    bool uploadBundle(const QString& localBundleDir, const QString& remoteBundlePath,
                      SyncStats* stats, QString* error);
    bool downloadBundle(const QString& remoteBundlePath, const QString& localBundleDir,
                        SyncStats* stats, QString* error);
    bool mergeBundle(const QString& localBundleDir, const QString& remoteBundlePath,
                     SyncStats* stats, QString* error);
    bool resolveConflict(const QString& localBundleDir, const QString& remoteBundlePath,
                         SyncStats* stats, QString* error);

    /// Re-read both sides and record the new common ancestor.
    bool recordBaseline(const QString& bundleName, const QString& localBundleDir,
                        const QString& remoteBundlePath, SyncStats* stats, QString* error);

    QHash<QString, SyncTypes::RemoteEntry> scanRemoteBundle(
        const QString& remoteBundlePath, bool* exists, QString* error) const;

    QString conflictCopyName(const QString& bundleName) const;

    SyncBackend* m_backend = nullptr;
    SyncStateStore* m_state = nullptr;
    SyncOptions m_options;
};

} // namespace Sync
