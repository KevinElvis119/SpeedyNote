#pragma once

// ============================================================================
// LocalFolderBackend - a sync target that is just a directory on this machine
// ============================================================================
// Two uses:
//
//  1. Tests. The whole sync engine (three-way compare, conflict copies,
//     deletions) can be exercised against two temp directories with no network
//     and no server, so the interesting logic is covered by ordinary unit
//     tests.
//
//  2. A real option for users: a folder kept in sync by something else
//     (OneDrive/Dropbox/Nextcloud desktop clients, Syncthing, a NAS mount).
//     SpeedyNote then supplies what those clients cannot: notebook-level
//     conflict copies, so two devices editing the same notebook never produce
//     a half-merged bundle.
//
// ETags are content hashes, which makes this backend's metadata as strong as a
// WebDAV server's and keeps the engine's logic identical for both.
// ============================================================================

#include "SyncBackend.h"

namespace Sync {

class LocalFolderBackend : public SyncBackend
{
public:
    explicit LocalFolderBackend(const QString& rootPath);

    QString name() const override { return QStringLiteral("folder"); }

    bool testConnection(QString* error) override;
    bool listDirectory(const QString& dirPath, bool* exists,
                       QVector<SyncTypes::RemoteEntry>* out,
                       QString* error) override;
    bool listSubdirectories(const QString& dirPath, bool* exists,
                            QStringList* names, QString* error) override;
    bool makeDirectory(const QString& dirPath, QString* error) override;
    bool uploadFile(const QString& localAbsolute, const QString& remotePath,
                    QString* etag, QString* error) override;
    bool downloadFile(const QString& remotePath, const QString& localAbsolute,
                      QString* error) override;
    bool removeFile(const QString& remotePath, QString* error) override;
    bool removeDirectory(const QString& remotePath, QString* error) override;

    QString rootPath() const { return m_root; }

private:
    QString absoluteFor(const QString& remotePath) const;

    QString m_root;
};

} // namespace Sync
