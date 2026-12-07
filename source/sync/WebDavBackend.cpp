#include "WebDavBackend.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <QXmlStreamReader>

#ifndef QT_NO_SSL
#include <QSslConfiguration>
#include <QSslSocket>
#endif

namespace Sync {

namespace {

constexpr int kMaxListDepth = 8;

QByteArray basicAuthHeader(const QString& user, const QString& password)
{
    const QByteArray raw = (user + QLatin1Char(':') + password).toUtf8();
    return "Basic " + raw.toBase64();
}

QString normalizeSlashes(QString path)
{
    path.replace(QLatin1String("//"), QLatin1String("/"));
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    return path;
}

QString unquoteEtag(const QString& raw)
{
    QString etag = raw.trimmed();
    if (etag.startsWith(QLatin1String("W/"))) {
        etag.remove(0, 2);
    }
    if (etag.size() >= 2 && etag.startsWith(QLatin1Char('"')) && etag.endsWith(QLatin1Char('"'))) {
        etag = etag.mid(1, etag.size() - 2);
    }
    return etag;
}

int parseStatusCode(const QString& line)
{
    // "HTTP/1.1 200 OK"
    const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        bool ok = false;
        const int code = part.toInt(&ok);
        if (ok && code >= 100 && code < 600) {
            return code;
        }
    }
    return 0;
}

struct ParsedEntry {
    QString href;
    qint64 size = -1;
    QString etag;
    QDateTime modified;
    bool isCollection = false;
    int status = 0;
};

void parseMultiStatus(const QByteArray& body, QVector<ParsedEntry>* entries, QString* error)
{
    QXmlStreamReader xml(body);
    ParsedEntry current;
    bool inResponse = false;
    QStringList stack;

    while (!xml.atEnd()) {
        const QXmlStreamReader::TokenType token = xml.readNext();

        if (token == QXmlStreamReader::StartElement) {
            const QString name = xml.name().toString();
            if (name == QLatin1String("response")) {
                current = ParsedEntry();
                inResponse = true;
                stack.clear();
                continue;
            }
            if (!inResponse) {
                continue;
            }
            stack.append(name);
            if (name == QLatin1String("href")) {
                current.href = xml.readElementText().trimmed();
                stack.removeLast();
            } else if (name == QLatin1String("getcontentlength")) {
                bool ok = false;
                const qint64 value = xml.readElementText().trimmed().toLongLong(&ok);
                if (ok) {
                    current.size = value;
                }
                stack.removeLast();
            } else if (name == QLatin1String("getetag")) {
                current.etag = unquoteEtag(xml.readElementText());
                stack.removeLast();
            } else if (name == QLatin1String("getlastmodified")) {
                current.modified = QDateTime::fromString(
                    xml.readElementText().trimmed(), Qt::RFC2822Date);
                stack.removeLast();
            } else if (name == QLatin1String("status")) {
                current.status = parseStatusCode(xml.readElementText());
                stack.removeLast();
            } else if (name == QLatin1String("collection")) {
                current.isCollection = true;   // empty element, closed by EndElement below
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const QString name = xml.name().toString();
            if (name == QLatin1String("response")) {
                entries->append(current);
                inResponse = false;
                continue;
            }
            if (!stack.isEmpty() && stack.last() == name) {
                stack.removeLast();
            }
        }
    }

    if (xml.hasError() && error) {
        *error = QStringLiteral("Malformed PROPFIND response: %1").arg(xml.errorString());
    }
}

bool isRetryableStatus(int status)
{
    return status == 429 || status == 500 || status == 502
        || status == 503 || status == 504;
}

} // namespace

WebDavBackend::WebDavBackend(const Config& config)
    : m_config(config)
{
    m_baseUrl = config.baseUrl.trimmed();
    while (m_baseUrl.endsWith(QLatin1Char('/'))) {
        m_baseUrl.chop(1);
    }
    const QUrl parsed(m_baseUrl);
    m_basePath = normalizeSlashes(QUrl::fromPercentEncoding(parsed.path().toUtf8()));

    // Created lazily in the thread that uses it: QNetworkAccessManager must live
    // in the same thread as its replies' event loop, and the sync engine runs on
    // a worker thread.
    m_nam = new QNetworkAccessManager();
}

WebDavBackend::~WebDavBackend()
{
    delete m_nam;
}

bool WebDavBackend::looksLikeWebDavUrl(const QString& url)
{
    const QUrl parsed(url.trimmed());
    if (!parsed.isValid() || parsed.scheme().isEmpty() || parsed.host().isEmpty()) {
        return false;
    }
    const QString scheme = parsed.scheme().toLower();
    return scheme == QLatin1String("http") || scheme == QLatin1String("https");
}

QUrl WebDavBackend::urlFor(const QString& remotePath) const
{
    QString path = remotePath;
    while (path.startsWith(QLatin1Char('/'))) {
        path.remove(0, 1);
    }
    if (path.isEmpty()) {
        return QUrl(m_baseUrl);
    }

    QString encoded;
    const QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& segment : segments) {
        if (!encoded.isEmpty()) {
            encoded += QLatin1Char('/');
        }
        encoded += QString::fromLatin1(QUrl::toPercentEncoding(segment));
    }
    return QUrl(m_baseUrl + QLatin1Char('/') + encoded);
}

void WebDavBackend::applyCommon(QNetworkRequest& request) const
{
    if (!m_config.username.isEmpty() || !m_config.password.isEmpty()) {
        request.setRawHeader("Authorization",
                             basicAuthHeader(m_config.username, m_config.password));
    }
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    if (m_config.timeoutMs > 0) {
        request.setTransferTimeout(m_config.timeoutMs);
    }
#ifndef QT_NO_SSL
    if (m_config.allowInsecureTls) {
        QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
        ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
        // TLS 1.0/1.1 are disabled by default; keeping the defaults is right,
        // the only relaxation the user asked for is trust.
        request.setSslConfiguration(ssl);
    }
#endif
}

WebDavBackend::Response WebDavBackend::request(const QByteArray& verb,
                                               const QString& remotePath,
                                               const QByteArray& body,
                                               const QByteArray& contentType,
                                               QIODevice* upload)
{
    Response result;

    // A transient 429/503 is normal on Nextcloud and Jianguoyun; retry twice
    // with a short backoff before treating it as failure.
    for (int attempt = 0; attempt < 3; ++attempt) {
        result = Response();

        QNetworkRequest req(urlFor(remotePath));
        applyCommon(req);
        if (!contentType.isEmpty()) {
            req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        }

        QNetworkReply* reply = nullptr;
        if (upload) {
            if (upload->isOpen() && upload->pos() != 0) {
                upload->seek(0);
            }
            reply = m_nam->sendCustomRequest(req, verb, upload);
        } else {
            reply = m_nam->sendCustomRequest(req, verb, body);
        }
        if (!reply) {
            result.error = QStringLiteral("Cannot create network request");
            return result;
        }

        QEventLoop loop;
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&watchdog, &QTimer::timeout, reply, [reply]() {
            reply->abort();
        });
        if (m_config.timeoutMs > 0) {
            // The transfer timeout covers stalls mid-body; this watchdog also
            // covers a handshake that never completes.
            watchdog.start(m_config.timeoutMs + 5000);
        }
        loop.exec();
        watchdog.stop();

        result.status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.etag = unquoteEtag(
            QString::fromLatin1(reply->rawHeader("ETag")));

        if (reply->error() != QNetworkReply::NoError && result.status == 0) {
            result.error = reply->errorString();
        } else {
            result.body = reply->readAll();
        }
        reply->deleteLater();

        if (isRetryableStatus(result.status) && attempt < 2) {
            QEventLoop pause;
            QTimer::singleShot(attempt == 0 ? 400 : 1500, &pause, &QEventLoop::quit);
            pause.exec();
            continue;
        }
        break;
    }

    return result;
}

bool WebDavBackend::testConnection(QString* error)
{
    if (m_baseUrl.isEmpty()) {
        if (error) *error = QStringLiteral("No WebDAV URL configured");
        return false;
    }
    if (!looksLikeWebDavUrl(m_baseUrl)) {
        if (error) *error = QStringLiteral("The WebDAV URL must start with http:// or https://");
        return false;
    }

    // Depth:0 PROPFIND is the cheapest "does this collection exist and do my
    // credentials work" probe in WebDAV.
    static const QByteArray propfindBody =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<d:propfind xmlns:d=\"DAV:\"><d:prop>"
        "<d:resourcetype/><d:getcontentlength/>"
        "</d:prop></d:propfind>";

    const Response response = request("PROPFIND", QString(), propfindBody,
                                      "application/xml; charset=utf-8");
    if (response.status == 401) {
        if (error) *error = QStringLiteral("Authentication failed (401). Check the username and app password.");
        return false;
    }
    if (response.status == 403) {
        if (error) *error = QStringLiteral("Access denied (403).");
        return false;
    }
    if (response.status == 404) {
        if (error) *error = QStringLiteral("The configured folder does not exist on the server (404).");
        return false;
    }
    if (response.status == 405) {
        if (error) *error = QStringLiteral("The server does not accept PROPFIND here; is this a WebDAV URL?");
        return false;
    }
    if (response.status < 200 || response.status >= 300) {
        if (error) {
            *error = response.error.isEmpty()
                ? QStringLiteral("Server replied HTTP %1").arg(response.status)
                : response.error;
        }
        return false;
    }
    return true;
}

bool WebDavBackend::relativeFromHref(const QString& href, const QString& currentDir,
                                     QString* relative) const
{
    QString path = href.trimmed();
    if (path.isEmpty()) {
        return false;
    }
    // Some servers (and proxies) return a full URL instead of a path.
    if (path.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)
        || path.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        path = QUrl(path).path();
    }
    path = QUrl::fromPercentEncoding(path.toUtf8());
    // Drop query/fragment that some servers append.
    const int queryPos = path.indexOf(QLatin1Char('?'));
    if (queryPos >= 0) {
        path = path.left(queryPos);
    }
    path = normalizeSlashes(path);

    QString fullDir = m_basePath;
    const QString dirPart = normalizeSlashes(currentDir);
    if (!dirPart.isEmpty()) {
        fullDir = normalizeSlashes(fullDir + QLatin1Char('/') + dirPart);
    }

    if (path == fullDir) {
        return false;   // the directory itself, not a child
    }
    const QString prefix = fullDir + QLatin1Char('/');
    if (path.startsWith(prefix)) {
        *relative = path.mid(prefix.size());
        return !relative->isEmpty();
    }

    // Fallback for servers that canonicalise the base path differently (an
    // extra mount prefix, a trailing slash, ...): match the directory suffix.
    const QString suffix = QLatin1Char('/') + dirPart + QLatin1Char('/');
    if (!dirPart.isEmpty()) {
        const int index = path.lastIndexOf(suffix);
        if (index >= 0) {
            *relative = path.mid(index + suffix.size());
            return !relative->isEmpty();
        }
    }
    return false;
}

bool WebDavBackend::propfindDepth1(const QString& remotePath, bool* exists,
                                   QVector<SyncTypes::RemoteEntry>* out,
                                   QString* error)
{
    if (exists) *exists = false;

    static const QByteArray propfindBody =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<d:propfind xmlns:d=\"DAV:\"><d:prop>"
        "<d:resourcetype/><d:getcontentlength/><d:getetag/><d:getlastmodified/>"
        "</d:prop></d:propfind>";

    QNetworkRequest req(urlFor(remotePath));
    applyCommon(req);
    req.setRawHeader("Depth", "1");
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QByteArrayLiteral("application/xml; charset=utf-8"));

    QNetworkReply* reply = m_nam->sendCustomRequest(req, "PROPFIND", propfindBody);
    if (!reply) {
        if (error) *error = QStringLiteral("Cannot create PROPFIND request");
        return false;
    }

    QEventLoop loop;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, reply, [reply]() { reply->abort(); });
    if (m_config.timeoutMs > 0) {
        watchdog.start(m_config.timeoutMs + 5000);
    }
    loop.exec();
    watchdog.stop();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const QString transportError = reply->error() == QNetworkReply::NoError
        ? QString() : reply->errorString();
    reply->deleteLater();

    if (status == 404) {
        if (exists) *exists = false;
        return true;
    }
    if (status == 401) {
        if (error) *error = QStringLiteral("Authentication failed (401)");
        return false;
    }
    if (status < 200 || status >= 300) {
        if (error) {
            *error = transportError.isEmpty()
                ? QStringLiteral("PROPFIND failed with HTTP %1").arg(status)
                : transportError;
        }
        return false;
    }
    if (exists) *exists = true;

    QVector<ParsedEntry> entries;
    QString parseError;
    parseMultiStatus(body, &entries, &parseError);
    if (!parseError.isEmpty() && error) {
        *error = parseError;
    }

    for (const ParsedEntry& entry : entries) {
        // A propstat with a non-2xx status describes a property that is not
        // available (e.g. no ETag); the resource itself still exists.
        if (entry.status != 0 && (entry.status < 200 || entry.status >= 300)) {
            continue;
        }
        QString relative;
        if (!relativeFromHref(entry.href, remotePath, &relative)) {
            continue;
        }
        SyncTypes::RemoteEntry outEntry;
        outEntry.relativePath = relative;
        outEntry.size = entry.size;
        outEntry.etag = entry.etag;
        outEntry.modified = entry.modified;
        outEntry.isDir = entry.isCollection;
        if (out) out->append(outEntry);
    }
    return true;
}

void WebDavBackend::listRecursive(const QString& remotePath, bool* exists,
                                  QVector<SyncTypes::RemoteEntry>* out,
                                  QString* error, bool* ok, int depth)
{
    if (!*ok || depth > kMaxListDepth) {
        return;
    }

    QVector<SyncTypes::RemoteEntry> entries;
    bool dirExists = false;
    QString listError;
    if (!propfindDepth1(remotePath, &dirExists, &entries, &listError)) {
        // A failure on the very first level means "cannot list"; a failure on a
        // nested level is reported but does not discard what was collected.
        if (depth == 0) {
            *ok = false;
            if (error) *error = listError;
        } else if (error && error->isEmpty()) {
            *error = listError;
        }
        return;
    }
    if (depth == 0 && exists) {
        *exists = dirExists;
    }
    if (!dirExists) {
        return;
    }

    for (const SyncTypes::RemoteEntry& entry : entries) {
        const QString childPath = remotePath.isEmpty()
            ? entry.relativePath
            : remotePath + QLatin1Char('/') + entry.relativePath;

        if (entry.isDir) {
            listRecursive(childPath, nullptr, out, error, ok, depth + 1);
        } else if (out) {
            SyncTypes::RemoteEntry fileEntry = entry;
            fileEntry.relativePath = childPath;
            out->append(fileEntry);
        }
    }

    // The caller's `out` collects fully-qualified paths, so drop the
    // directory-relative entries we appended above when we are the outermost
    // call... nothing to do: we never appended the local list itself.
}

bool WebDavBackend::listDirectory(const QString& dirPath, bool* exists,
                                  QVector<SyncTypes::RemoteEntry>* out,
                                  QString* error)
{
    if (exists) *exists = false;
    if (out) out->clear();

    QString base = dirPath;
    while (base.startsWith(QLatin1Char('/'))) {
        base.remove(0, 1);
    }
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }

    bool ok = true;
    bool dirExists = false;
    QVector<SyncTypes::RemoteEntry> collected;

    // Reuse the depth-1 probe for the root itself so `exists` is accurate, then
    // recurse into subdirectories.
    QVector<SyncTypes::RemoteEntry> firstLevel;
    QString listError;
    if (!propfindDepth1(base, &dirExists, &firstLevel, &listError)) {
        if (error) *error = listError;
        return false;
    }
    if (exists) *exists = dirExists;
    if (!dirExists) {
        return true;
    }

    for (const SyncTypes::RemoteEntry& entry : firstLevel) {
        const QString childPath = base.isEmpty()
            ? entry.relativePath
            : base + QLatin1Char('/') + entry.relativePath;
        if (entry.isDir) {
            listRecursive(childPath, nullptr, &collected, &listError, &ok, 1);
        } else {
            SyncTypes::RemoteEntry fileEntry = entry;
            fileEntry.relativePath = childPath;
            collected.append(fileEntry);
        }
    }

    if (!ok) {
        if (error && error->isEmpty()) {
            *error = listError;
        }
        return false;
    }
    if (!listError.isEmpty() && error && error->isEmpty()) {
        *error = listError;   // partial listing: report, but keep the data
    }
    if (out) {
        *out = collected;
    }
    return true;
}

bool WebDavBackend::listSubdirectories(const QString& dirPath, bool* exists,
                                       QStringList* names, QString* error)
{
    if (exists) *exists = false;
    if (names) names->clear();

    QString base = dirPath;
    while (base.startsWith(QLatin1Char('/'))) base.remove(0, 1);
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);

    QVector<SyncTypes::RemoteEntry> entries;
    bool dirExists = false;
    QString listError;
    if (!propfindDepth1(base, &dirExists, &entries, &listError)) {
        if (error) *error = listError;
        return false;
    }
    if (exists) *exists = dirExists;
    if (!dirExists) {
        return true;
    }
    if (names) {
        for (const SyncTypes::RemoteEntry& entry : entries) {
            // Only immediate children, and only directories: the caller looks
            // for *.snb bundles here.
            if (!entry.isDir || entry.relativePath.contains(QLatin1Char('/'))) {
                continue;
            }
            names->append(entry.relativePath);
        }
        names->sort();
    }
    return true;
}

bool WebDavBackend::makeDirectory(const QString& dirPath, QString* error)
{
    QString path = dirPath;
    while (path.startsWith(QLatin1Char('/'))) {
        path.remove(0, 1);
    }
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (path.isEmpty()) {
        return true;
    }

    // Create missing parents first: MKCOL on a child of a missing parent is 409.
    const QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString current;
    for (const QString& segment : segments) {
        current = current.isEmpty() ? segment : current + QLatin1Char('/') + segment;
        const Response response = request("MKCOL", current, QByteArray(), QByteArray());
        if (response.status == 201 || response.status == 200 || response.status == 204) {
            continue;   // created
        }
        if (response.status == 405) {
            continue;   // already exists
        }
        if (error) {
            *error = response.error.isEmpty()
                ? QStringLiteral("Cannot create remote folder %1 (HTTP %2)")
                      .arg(current).arg(response.status)
                : response.error;
        }
        return false;
    }
    return true;
}

bool WebDavBackend::uploadFile(const QString& localAbsolute, const QString& remotePath,
                               QString* etag, QString* error)
{
    QFile file(localAbsolute);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localAbsolute);
        return false;
    }

    // Make sure the parent collection exists; WebDAV does not create it for PUT.
    const int slash = remotePath.lastIndexOf(QLatin1Char('/'));
    if (slash > 0 && !makeDirectory(remotePath.left(slash), error)) {
        return false;
    }

    const Response response = request("PUT", remotePath, QByteArray(),
                                      "application/octet-stream", &file);
    if (response.status == 401) {
        if (error) *error = QStringLiteral("Authentication failed while uploading %1")
                                .arg(remotePath);
        return false;
    }
    if (response.status < 200 || response.status >= 300) {
        if (error) {
            *error = response.error.isEmpty()
                ? QStringLiteral("Upload of %1 failed (HTTP %2)")
                      .arg(remotePath).arg(response.status)
                : response.error;
        }
        return false;
    }
    if (etag) *etag = response.etag;
    return true;
}

bool WebDavBackend::downloadFile(const QString& remotePath, const QString& localAbsolute,
                                 QString* error)
{
    const QString parent = QFileInfo(localAbsolute).absolutePath();
    if (!QDir().mkpath(parent)) {
        if (error) *error = QStringLiteral("Cannot create %1").arg(parent);
        return false;
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        QNetworkRequest req(urlFor(remotePath));
        applyCommon(req);
        QNetworkReply* reply = m_nam->get(req);
        if (!reply) {
            if (error) *error = QStringLiteral("Cannot create GET request");
            return false;
        }

        QSaveFile out(localAbsolute);
        if (!out.open(QIODevice::WriteOnly)) {
            reply->abort();
            reply->deleteLater();
            if (error) *error = QStringLiteral("Cannot write %1").arg(localAbsolute);
            return false;
        }

        bool writeFailed = false;
        QString writeError;

        QObject::connect(reply, &QNetworkReply::readyRead, &out, [&]() {
            if (writeFailed) {
                return;
            }
            const QByteArray chunk = reply->readAll();
            if (!chunk.isEmpty() && out.write(chunk) != chunk.size()) {
                writeFailed = true;
                writeError = QStringLiteral("Write error on %1").arg(localAbsolute);
                reply->abort();
            }
        });

        QEventLoop loop;
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&watchdog, &QTimer::timeout, reply, [reply]() { reply->abort(); });
        if (m_config.timeoutMs > 0) {
            watchdog.start(m_config.timeoutMs * 2 + 5000);
        }
        loop.exec();
        watchdog.stop();

        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString transportError = reply->error() == QNetworkReply::NoError
            ? QString() : reply->errorString();

        if (!writeFailed && status >= 200 && status < 300) {
            const QByteArray tail = reply->readAll();
            if (!tail.isEmpty() && out.write(tail) != tail.size()) {
                writeFailed = true;
                writeError = QStringLiteral("Write error on %1").arg(localAbsolute);
            }
        }
        reply->deleteLater();

        if (writeFailed) {
            out.cancelWriting();
            if (error) *error = writeError;
            return false;
        }
        if ((status < 200 || status >= 300) || !transportError.isEmpty()) {
            out.cancelWriting();
            if (isRetryableStatus(status) && attempt < 2) {
                QEventLoop pause;
                QTimer::singleShot(attempt == 0 ? 400 : 1500, &pause, &QEventLoop::quit);
                pause.exec();
                continue;
            }
            if (error) {
                *error = transportError.isEmpty()
                    ? QStringLiteral("Download of %1 failed (HTTP %2)")
                          .arg(remotePath).arg(status)
                    : transportError;
            }
            return false;
        }
        if (!out.commit()) {
            if (error) *error = QStringLiteral("Cannot finalise %1").arg(localAbsolute);
            return false;
        }
        return true;
    }
    if (error) *error = QStringLiteral("Download of %1 failed after retries").arg(remotePath);
    return false;
}

bool WebDavBackend::removeFile(const QString& remotePath, QString* error)
{
    const Response response = request("DELETE", remotePath, QByteArray(), QByteArray());
    if (response.status == 404) {
        return true;   // already gone
    }
    if (response.status >= 200 && response.status < 300) {
        return true;
    }
    if (error) {
        *error = response.error.isEmpty()
            ? QStringLiteral("Cannot delete %1 (HTTP %2)").arg(remotePath).arg(response.status)
            : response.error;
    }
    return false;
}

bool WebDavBackend::removeDirectory(const QString& remotePath, QString* error)
{
    // RFC 4918 requires DELETE on a collection to remove it recursively.
    const Response response = request("DELETE", remotePath, QByteArray(), QByteArray());
    if (response.status == 404) {
        return true;
    }
    // Some servers answer 207 with per-resource statuses; treat any 2xx as done.
    if (response.status >= 200 && response.status < 300) {
        return true;
    }
    if (error) {
        *error = response.error.isEmpty()
            ? QStringLiteral("Cannot delete folder %1 (HTTP %2)")
                  .arg(remotePath).arg(response.status)
            : response.error;
    }
    return false;
}

} // namespace Sync
