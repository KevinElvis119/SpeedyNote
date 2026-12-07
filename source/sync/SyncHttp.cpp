#include "SyncHttp.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace Sync {

SyncHttp::SyncHttp(QNetworkAccessManager* nam, int timeoutMs)
    : m_nam(nam), m_timeoutMs(timeoutMs)
{
}

HttpResult SyncHttp::request(const QByteArray& verb, const QUrl& url,
                             const QList<QPair<QByteArray, QByteArray>>& headers,
                             const QByteArray& body, QIODevice* upload)
{
    HttpResult result;
    if (!m_nam) {
        result.error = QStringLiteral("No network access manager");
        return result;
    }
    if (!url.isValid()) {
        result.error = QStringLiteral("Invalid URL: %1").arg(url.toString());
        return result;
    }

    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    if (m_timeoutMs > 0) {
        req.setTransferTimeout(m_timeoutMs);
    }
    for (const auto& header : headers) {
        req.setRawHeader(header.first, header.second);
    }

    QNetworkReply* reply = nullptr;
    if (upload) {
        if (upload->isOpen() && upload->pos() != 0) {
            upload->seek(0);
        }
        reply = m_nam->sendCustomRequest(req, verb, upload);
    } else if (body.isEmpty() && verb != QByteArrayLiteral("POST")
               && verb != QByteArrayLiteral("PUT")) {
        // A verb without a body (GET/DELETE) still needs the raw path.
        reply = m_nam->sendCustomRequest(req, verb);
    } else {
        reply = m_nam->sendCustomRequest(req, verb, body);
    }

    if (!reply) {
        result.error = QStringLiteral("Cannot create the network request");
        return result;
    }

    QEventLoop loop;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, reply, [reply]() { reply->abort(); });
    if (m_timeoutMs > 0) {
        // The transfer timeout covers a stalled body; this also covers a stalled
        // handshake that never produces a response at all.
        watchdog.start(m_timeoutMs + 5000);
    }
    loop.exec();
    watchdog.stop();

    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.body = reply->readAll();
    result.finalUrl = reply->url();

    const QList<QNetworkReply::RawHeaderPair> rawHeaders = reply->rawHeaderPairs();
    for (const auto& pair : rawHeaders) {
        result.headers.insert(QString::fromLatin1(pair.first).toLower(),
                              pair.second);
    }

    if (reply->error() != QNetworkReply::NoError && result.status == 0) {
        result.error = reply->errorString();
    }
    reply->deleteLater();
    return result;
}

HttpResult SyncHttp::json(const QByteArray& verb, const QUrl& url,
                          const QList<QPair<QByteArray, QByteArray>>& headers,
                          const QByteArray& jsonBody)
{
    QList<QPair<QByteArray, QByteArray>> all = headers;
    all.append({QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")});
    return request(verb, url, all, jsonBody);
}

} // namespace Sync
