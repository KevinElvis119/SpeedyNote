#pragma once

// ============================================================================
// SyncStateStore - the "what did both sides agree on last time" record
// ============================================================================
// A three-way merge needs a common ancestor. This file is it: for every synced
// notebook we remember, per file, the content hash and remote ETag observed at
// the end of the last successful sync, plus the same for document.json, which
// arbitrates whole-bundle conflicts.
//
// It lives in app data (never inside the bundle: the bundle is what gets
// uploaded, and a per-device file in it would conflict with itself). The record
// is keyed by a profile key (backend + remote root + account) so pointing the
// app at a different server never reuses stale baselines.
//
// Everything is written through QSaveFile so a crash mid-save cannot leave a
// half-parsed baseline behind -- a corrupt baseline would make the next sync
// treat every file as both-changed and spray conflict copies.
// ============================================================================

#include "SyncTypes.h"

#include <QHash>
#include <QString>
#include <QStringList>

namespace Sync {

class SyncStateStore
{
public:
    struct BundleState {
        QString notebookId;
        QString manifestHash;      ///< local document.json hash at last agreement
        QString manifestEtag;      ///< remote document.json ETag at last agreement
        QHash<QString, SyncTypes::BaselineEntry> files;   ///< bundle-relative path -> entry
        bool isEmpty() const { return files.isEmpty() && manifestHash.isEmpty(); }
    };

    /// @param profileKey  stable identifier of the sync target; hashed into the
    ///                    state file name so switching servers is non-destructive.
    /// @param filePathOverride  explicit state file, used by tests so they never
    ///                    touch the user's real baseline.
    explicit SyncStateStore(const QString& profileKey,
                            const QString& filePathOverride = QString());

    /// Path of the backing JSON file (for diagnostics).
    QString filePath() const { return m_filePath; }

    bool load(QString* error);
    bool save(QString* error);

    BundleState bundle(const QString& bundleName) const;
    void setBundle(const QString& bundleName, const BundleState& state);
    void removeBundle(const QString& bundleName);
    QStringList bundleNames() const;

    /// Stable per-installation id used in conflict-copy names, generated on
    /// first use and persisted with the rest of the state.
    QString deviceId() const;

private:
    QString m_filePath;
    QString m_profileKey;
    mutable QString m_deviceId;   ///< lazily generated cache of the persisted id
    QHash<QString, BundleState> m_bundles;
};

} // namespace Sync
