#pragma once

// ============================================================================
// OneDriveBackend - Microsoft Graph implementation of SyncBackend
// ============================================================================
// Speaks Graph v1.0 against the app's own folder ("App Folder"): with the
// Files.ReadWrite.AppFolder scope the app can only see /me/drive/special/approot
// and never the rest of the user's drive.
//
// Addressing is path-based rather than id-based, because a notebook's layout is
// a directory tree and maintaining an id cache would add a second source of
// truth next to the sync baseline:
//
//   children:   /me/drive/special/approot:/SpeedyNote/Note.snb:/children
//   item:       /me/drive/special/approot:/SpeedyNote/Note.snb/pages/p1.json:
//   content:    ...:/content
//   session:    ...:/createUploadSession
//
// Transfers: PUT /content is limited to 4 MiB, and a dense page JSON exceeds
// that, so anything larger goes through an upload session in 320 KiB-multiple
// chunks (10 MiB used here) as the Graph documentation requires.
//
// ETags come from the driveItem's `eTag`; the sync engine treats them as opaque
// change tokens, which is exactly what they are.
// ============================================================================

#include "SyncBackend.h"
#include "SyncHttp.h"

#include <QByteArray>
#include <QString>

class QNetworkAccessManager;

namespace Sync {

class OneDriveAuth;

class OneDriveBackend : public SyncBackend
{
public:
    struct Config {
        OneDriveAuth* auth = nullptr;   ///< not owned; provides access tokens
        QString profileKey;             ///< which stored token set to use
        int timeoutMs = 60000;
    };

    explicit OneDriveBackend(const Config& config);
    ~OneDriveBackend() override;

    QString name() const override { return QStringLiteral("onedrive"); }

    bool testConnection(QString* error) override;
    bool listSubdirectories(const QString& dirPath, bool* exists,
                            QStringList* names, QString* error) override;
    bool listDirectory(const QString& dirPath, bool* exists,
                       QVector<SyncTypes::RemoteEntry>* out,
                       QString* error) override;
    bool makeDirectory(const QString& dirPath, QString* error) override;
    bool uploadFile(const QString& localAbsolute, const QString& remotePath,
                    QString* etag, QString* error) override;
    bool downloadFile(const QString& remotePath, const QString& localAbsolute,
                      QString* error) override;
    bool removeFile(const QString& remotePath, QString* error) override;
    bool removeDirectory(const QString& remotePath, QString* error) override;

    /// Drain the delta feed for the app folder.
    ///
    /// Graph's delta query is the documented way to ask "what changed since last
    /// time" in one paged call instead of walking every notebook. The engine
    /// still does a full three-way compare when changes are reported (that is
    /// what keeps deletions and conflict detection correct); this is used as a
    /// cheap "nothing changed, skip the run" gate and to advance the stored
    /// cursor after a successful sync.
    ///
    /// @param deltaToken  previous deltaLink, or empty for a full enumeration
    /// @param changed     number of items reported changed/added/deleted
    /// @param newDeltaLink cursor to store for the next call
    bool deltaChanges(const QString& deltaToken, int* changed,
                      QString* newDeltaLink, QString* error);

    /// Read a driveItem's `eTag` without downloading it (cheap existence check).
    bool remoteEtag(const QString& remotePath, QString* etag, bool* exists,
                    QString* error);

private:
    struct DriveItem {
        QString name;
        QString path;
        bool isDir = false;
        qint64 size = -1;
        QString etag;
        QDateTime modified;
    };

    /// One authenticated request; refreshes the token and retries once on 401.
    HttpResult requestWithAuth(const QByteArray& verb, const QUrl& url,
                                     const QList<QPair<QByteArray, QByteArray>>& extraHeaders,
                                     const QByteArray& body, QIODevice* upload);

    bool listChildren(const QString& dirPath, bool* exists,
                      QVector<DriveItem>* items, QString* error);
    bool parseDriveItemList(const QByteArray& body, QVector<DriveItem>* out,
                            QString* nextLink, QString* error) const;

    QUrl childrenUrl(const QString& dirPath) const;
    QUrl itemUrl(const QString& path) const;
    QUrl contentUrl(const QString& path) const;
    QUrl uploadSessionUrl(const QString& path) const;
    QUrl graphUrl(const QString& relative) const;
    static QString encodePath(const QString& path);

    bool uploadSmall(const QString& localAbsolute, const QString& remotePath,
                     QString* etag, QString* error);
    bool uploadSession(const QString& localAbsolute, const QString& remotePath,
                       QString* etag, QString* error);

    bool isRetryable(int status) const;

    Config m_config;
    QNetworkAccessManager* m_nam = nullptr;
    class SyncHttp* m_http = nullptr;
    QString m_graphBase;
};

} // namespace Sync
