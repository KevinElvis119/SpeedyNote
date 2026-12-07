#pragma once

// ============================================================================
// WebDavBackend - sync against any WebDAV collection
// ============================================================================
// Works with Nextcloud/ownCloud, Synology/DSM, Jianguoyun (坚果云), Mailbox.org,
// Apache mod_dav, nginx-dav, rclone serve webdav and anything else that speaks
// RFC 4918 well enough for PROPFIND depth 1 + GET/PUT/DELETE/MKCOL.
//
// Implementation notes:
//  - Every request is issued synchronously (nested event loop) because the sync
//    engine runs on its own worker thread. This keeps the engine's three-way
//    compare readable instead of turning it into a callback state machine.
//  - Authentication is HTTP Basic with an app password. Digest would add a
//    nonce round-trip and most WebDAV providers favour app passwords now.
//  - Recursive listing is implemented as repeated Depth:1 PROPFINDs. Depth:
//    infinity is widely disabled (it is expensive server-side), so relying on
//    it would fail on exactly the providers users have.
//  - ETags are used as the change fingerprint; when a server does not send one
//    the engine falls back to size (see SyncEngine).
// ============================================================================

#include "SyncBackend.h"

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QString>

class QNetworkReply;

namespace Sync {

class WebDavBackend : public SyncBackend
{
public:
    struct Config {
        QString baseUrl;        ///< e.g. https://cloud.example.com/remote.php/dav/files/alice/SpeedyNote
        QString username;
        QString password;
        bool allowInsecureTls = false;
        int timeoutMs = 60000;  ///< per-request timeout
    };

    explicit WebDavBackend(const Config& config);
    ~WebDavBackend() override;

    QString name() const override { return QStringLiteral("webdav"); }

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

    /// Normalised form of Config::baseUrl (no trailing slash), for logging.
    QString baseUrl() const { return m_baseUrl; }

    static bool looksLikeWebDavUrl(const QString& url);

private:
    struct Response {
        int status = 0;             ///< HTTP status, 0 when the request failed outright
        QByteArray body;
        QString error;              ///< transport-level error message
        QString etag;               ///< ETag response header, unquoted
    };

    /// Issue one request and wait for it. @p upload streams the file as the body.
    Response request(const QByteArray& verb, const QString& remotePath,
                     const QByteArray& body, const QByteArray& contentType,
                     QIODevice* upload = nullptr);

    /// Depth:1 PROPFIND on one directory.
    bool propfindDepth1(const QString& remotePath, bool* exists,
                        QVector<SyncTypes::RemoteEntry>* out, QString* error);

    void listRecursive(const QString& remotePath, bool* exists,
                       QVector<SyncTypes::RemoteEntry>* out,
                       QString* error, bool* ok, int depth);

    QUrl urlFor(const QString& remotePath) const;
    void applyCommon(QNetworkRequest& request) const;

    /// Strip the configured base path from a server-supplied href, turning it
    /// into a backend-relative path. Returns false when the href is outside.
    bool relativeFromHref(const QString& href, const QString& currentDir,
                          QString* relative) const;

    Config m_config;
    QString m_baseUrl;      ///< normalised base URL, no trailing slash
    QString m_basePath;     ///< path component of m_baseUrl, decoded, no trailing slash
    QNetworkAccessManager* m_nam = nullptr;
};

} // namespace Sync
