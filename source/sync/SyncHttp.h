#pragma once

// ============================================================================
// SyncHttp - small blocking HTTP client shared by the sync backends
// ============================================================================
// The sync engine runs on a worker thread, so one request at a time with a
// nested event loop is the readable shape here (see SyncBackend.h). This wraps
// the parts both OneDrive (Graph) and OAuth need: arbitrary verbs, headers,
// uploads from a file, redirect-following, a timeout that also covers a stalled
// body, and the response headers we actually consume (ETag / Location).
//
// It deliberately does not follow redirects that change the verb (Graph's
// download redirect hands back a pre-authenticated URL, so a plain GET is
// already enough).
// ============================================================================

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

class QIODevice;
class QNetworkAccessManager;

namespace Sync {

struct HttpResult {
    int status = 0;             ///< 0 when the request never got a response
    QByteArray body;
    QString error;              ///< transport-level message when status == 0
    QHash<QString, QByteArray> headers;   ///< lower-cased header names
    QUrl finalUrl;

    bool ok() const { return status >= 200 && status < 300; }
    QString header(const char* name) const
    {
        return QString::fromLatin1(headers.value(QString::fromLatin1(name)));
    }
};

class SyncHttp
{
public:
    explicit SyncHttp(QNetworkAccessManager* nam, int timeoutMs = 60000);

    /// @param upload streams this device as the request body (used for PUT).
    /// @param body   used when @p upload is null.
    HttpResult request(const QByteArray& verb, const QUrl& url,
                       const QList<QPair<QByteArray, QByteArray>>& headers,
                       const QByteArray& body = QByteArray(),
                       QIODevice* upload = nullptr);

    /// Convenience: JSON body with Content-Type: application/json.
    HttpResult json(const QByteArray& verb, const QUrl& url,
                    const QList<QPair<QByteArray, QByteArray>>& headers,
                    const QByteArray& jsonBody = QByteArray());

    int timeoutMs() const { return m_timeoutMs; }
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }

private:
    QNetworkAccessManager* m_nam = nullptr;
    int m_timeoutMs = 60000;
};

} // namespace Sync
