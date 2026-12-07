#include "OneDriveBackend.h"

#include "OneDriveAuth.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace Sync {

namespace {

// Graph rejects a simple PUT /content above 4 MiB and requires upload sessions.
constexpr qint64 kSimpleUploadLimit = 4 * 1024 * 1024;
// Upload-session chunks must be a multiple of 320 KiB; 10 MiB = 32 * 320 KiB.
constexpr qint64 kUploadChunkSize = 10 * 1024 * 1024;

QString joinPath(const QString& dir, const QString& name)
{
    if (dir.isEmpty()) {
        return name;
    }
    if (name.isEmpty()) {
        return dir;
    }
    return dir + QLatin1Char('/') + name;
}

} // namespace

OneDriveBackend::OneDriveBackend(const Config& config)
    : m_config(config)
{
    // Created on the worker thread, like every other backend: the network
    // manager must live where its replies' event loop runs.
    m_nam = new QNetworkAccessManager();
    m_http = new SyncHttp(m_nam, config.timeoutMs);
    if (m_config.auth) {
        m_graphBase = m_config.auth->graphBase();
    } else {
        m_graphBase = QStringLiteral("https://graph.microsoft.com/v1.0");
    }
}

OneDriveBackend::~OneDriveBackend()
{
    delete m_http;
    delete m_nam;
}

// ===========================================================================
// URLs
// ===========================================================================

QString OneDriveBackend::encodePath(const QString& path)
{
    QString encoded;
    const QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& segment : segments) {
        if (!encoded.isEmpty()) {
            encoded += QLatin1Char('/');
        }
        encoded += QString::fromLatin1(QUrl::toPercentEncoding(segment));
    }
    return encoded;
}

QUrl OneDriveBackend::graphUrl(const QString& relative) const
{
    return QUrl(m_graphBase + QLatin1Char('/') + relative);
}

QUrl OneDriveBackend::childrenUrl(const QString& dirPath) const
{
    // Graph's path addressing needs the ":/<path>:" wrapper to reach a folder's
    // children; the app-folder root itself has a plain /children endpoint.
    if (dirPath.isEmpty()) {
        return graphUrl(QStringLiteral("me/drive/special/approot/children"));
    }
    return graphUrl(QStringLiteral("me/drive/special/approot:/%1:/children")
                        .arg(encodePath(dirPath)));
}

QUrl OneDriveBackend::itemUrl(const QString& path) const
{
    return graphUrl(QStringLiteral("me/drive/special/approot:/%1:")
                        .arg(encodePath(path)));
}

QUrl OneDriveBackend::contentUrl(const QString& path) const
{
    return graphUrl(QStringLiteral("me/drive/special/approot:/%1:/content")
                        .arg(encodePath(path)));
}

QUrl OneDriveBackend::uploadSessionUrl(const QString& path) const
{
    return graphUrl(QStringLiteral("me/drive/special/approot:/%1:/createUploadSession")
                        .arg(encodePath(path)));
}

// ===========================================================================
// Auth + transport
// ===========================================================================

bool OneDriveBackend::isRetryable(int status) const
{
    return status == 429 || status == 500 || status == 502
        || status == 503 || status == 504;
}

HttpResult OneDriveBackend::requestWithAuth(
    const QByteArray& verb, const QUrl& url,
    const QList<QPair<QByteArray, QByteArray>>& extraHeaders,
    const QByteArray& body, QIODevice* upload)
{
    HttpResult result;

    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!m_config.auth) {
            result.error = QStringLiteral("OneDrive authentication is not configured");
            return result;
        }
        QString authError;
        if (!m_config.auth->ensureValidToken(m_config.profileKey, &authError)) {
            result.error = authError;
            return result;
        }

        QList<QPair<QByteArray, QByteArray>> headers = extraHeaders;
        headers.append({QByteArrayLiteral("Authorization"),
                        "Bearer " + m_config.auth->tokens().accessToken.toUtf8()});
        if (!headers.contains({QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")})) {
            headers.append({QByteArrayLiteral("Accept"),
                            QByteArrayLiteral("application/json")});
        }

        result = m_http->request(verb, url, headers, body, upload);

        if (result.status == 401) {
            // Token rejected although it looked valid (revoked, or clock skew):
            // force a refresh once, then retry.
            OneDriveAuth::Tokens tokens = m_config.auth->tokens();
            tokens.expiresAt = QDateTime();   // marks it as needing a refresh
            m_config.auth->setTokens(tokens);
            continue;
        }
        if (isRetryable(result.status) && attempt < 3) {
            const int backoffMs = 500 * (attempt + 1);
            // Honour Retry-After when the service asked for a longer pause.
            const QString retryAfter = result.header("retry-after");
            const int waitMs = retryAfter.toInt() > 0
                ? qMin(retryAfter.toInt() * 1000, 30000) : backoffMs;
            QEventLoop pause;
            QTimer::singleShot(waitMs, &pause, &QEventLoop::quit);
            pause.exec();
            continue;
        }
        return result;
    }
    return result;
}

// ===========================================================================
// DriveItem parsing
// ===========================================================================

bool OneDriveBackend::parseDriveItemList(const QByteArray& body,
                                         QVector<DriveItem>* out,
                                         QString* nextLink, QString* error) const
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = QStringLiteral("Malformed Graph response: %1")
                         .arg(parseError.errorString());
        }
        return false;
    }
    const QJsonObject root = doc.object();
    if (nextLink) {
        *nextLink = root.value(QStringLiteral("@odata.nextLink")).toString();
    }
    const QJsonArray values = root.value(QStringLiteral("value")).toArray();
    for (const QJsonValue& value : values) {
        const QJsonObject obj = value.toObject();
        DriveItem item;
        item.name = obj.value(QStringLiteral("name")).toString();
        if (item.name.isEmpty()) {
            continue;
        }
        item.isDir = obj.contains(QStringLiteral("folder"));
        item.size = static_cast<qint64>(
            obj.value(QStringLiteral("size")).toDouble(-1));
        item.etag = obj.value(QStringLiteral("eTag")).toString();
        item.modified = QDateTime::fromString(
            obj.value(QStringLiteral("lastModifiedDateTime")).toString(),
            Qt::ISODate);
        if (out) {
            out->append(item);
        }
    }
    return true;
}

// ===========================================================================
// Listing
// ===========================================================================

bool OneDriveBackend::listChildren(const QString& dirPath, bool* exists,
                                   QVector<DriveItem>* items, QString* error)
{
    if (exists) *exists = false;

    QUrl url = childrenUrl(dirPath);
    {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("$select"),
                           QStringLiteral("name,size,eTag,lastModifiedDateTime,folder,file"));
        query.addQueryItem(QStringLiteral("$top"), QStringLiteral("200"));
        url.setQuery(query);
    }

    while (url.isValid()) {
        const HttpResult result = requestWithAuth(
            "GET", url, {{QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")}},
            QByteArray(), nullptr);

        if (result.status == 404) {
            return true;   // folder does not exist yet, not an error
        }
        if (result.status == 401 || result.status == 403) {
            if (error) {
                *error = result.status == 401
                    ? QStringLiteral("OneDrive rejected the access token (401). Sign in again.")
                    : QStringLiteral("OneDrive denied access to the app folder (403). "
                                     "Check the Files.ReadWrite.AppFolder permission.");
            }
            return false;
        }
        if (!result.ok()) {
            if (error) {
                *error = result.error.isEmpty()
                    ? QStringLiteral("Listing OneDrive failed (HTTP %1)").arg(result.status)
                    : result.error;
            }
            return false;
        }
        if (exists) *exists = true;

        QString nextLink;
        QString parseError;
        if (!parseDriveItemList(result.body, items, &nextLink, &parseError)) {
            if (error) *error = parseError;
            return false;
        }
        url = nextLink.isEmpty() ? QUrl() : QUrl(nextLink);
    }
    return true;
}

bool OneDriveBackend::listSubdirectories(const QString& dirPath, bool* exists,
                                        QStringList* names, QString* error)
{
    if (exists) *exists = false;
    if (names) names->clear();

    QVector<DriveItem> items;
    if (!listChildren(dirPath, exists, &items, error)) {
        return false;
    }
    if (names) {
        for (const DriveItem& item : items) {
            if (item.isDir) {
                names->append(item.name);
            }
        }
        names->sort();
    }
    return true;
}

bool OneDriveBackend::listDirectory(const QString& dirPath, bool* exists,
                                    QVector<SyncTypes::RemoteEntry>* out,
                                    QString* error)
{
    if (exists) *exists = false;
    if (out) out->clear();

    // Graph's delta query would be faster over a whole tree, but the engine
    // needs a complete per-bundle listing for its three-way compare. Recursing
    // with $top=200 paging mirrors what WebDavBackend does.
    QStringList dirsToVisit{dirPath};
    bool rootExists = false;

    for (int index = 0; index < dirsToVisit.size(); ++index) {
        const QString current = dirsToVisit.at(index);
        bool currentExists = false;
        QVector<DriveItem> items;
        if (!listChildren(current, &currentExists, &items, error)) {
            return false;
        }
        if (current == dirPath) {
            rootExists = currentExists;
            if (exists) *exists = currentExists;
            if (!currentExists) {
                return true;
            }
        }
        for (const DriveItem& item : items) {
            if (item.isDir) {
                dirsToVisit.append(joinPath(current, item.name));
                continue;
            }
            SyncTypes::RemoteEntry entry;
            entry.relativePath = joinPath(current, item.name);
            entry.size = item.size;
            entry.etag = item.etag;
            entry.modified = item.modified;
            if (out) out->append(entry);
        }
    }
    return true;
}

// ===========================================================================
// Mutation
// ===========================================================================

bool OneDriveBackend::makeDirectory(const QString& dirPath, QString* error)
{
    QString cleaned = dirPath;
    while (cleaned.startsWith(QLatin1Char('/'))) cleaned.remove(0, 1);
    while (cleaned.endsWith(QLatin1Char('/'))) cleaned.chop(1);
    if (cleaned.isEmpty()) {
        return true;   // the app folder root always exists
    }

    // Create parents first: Graph returns 404 when the parent is missing.
    QString current;
    const QStringList segments = cleaned.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& segment : segments) {
        QJsonObject body;
        body.insert(QStringLiteral("name"), segment);
        body.insert(QStringLiteral("folder"), QJsonObject());
        // "fail" makes an existing folder a 409 we translate into success,
        // instead of silently replacing its metadata.
        body.insert(QStringLiteral("@microsoft.graph.conflictBehavior"),
                    QStringLiteral("fail"));

        const HttpResult result = requestWithAuth(
            "POST", childrenUrl(current),
            {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}},
            QJsonDocument(body).toJson(QJsonDocument::Compact), nullptr);

        if (result.status == 409 || result.status == 400) {
            // 409 conflict: already exists, which is what callers want.
            // 400 with "nameAlreadyExists" is what Graph actually returns for a
            // duplicate folder when conflictBehavior is fail.
            const QJsonObject err = QJsonDocument::fromJson(result.body).object()
                                        .value(QStringLiteral("error")).toObject();
            const QString code = err.value(QStringLiteral("code")).toString();
            if (result.status == 409 || code.contains(QLatin1String("nameAlreadyExists"))) {
                current = joinPath(current, segment);
                continue;
            }
        }
        if (!result.ok()) {
            if (error) {
                *error = result.error.isEmpty()
                    ? QStringLiteral("Cannot create the OneDrive folder %1 (HTTP %2)")
                          .arg(joinPath(current, segment)).arg(result.status)
                    : result.error;
            }
            return false;
        }
        current = joinPath(current, segment);
    }
    return true;
}

bool OneDriveBackend::uploadSmall(const QString& localAbsolute,
                                  const QString& remotePath,
                                  QString* etag, QString* error)
{
    QFile file(localAbsolute);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localAbsolute);
        return false;
    }

    // Parent folders are the caller's job (uploadFile does it), Graph does not
    // create them for a PUT.
    const HttpResult result = requestWithAuth(
        "PUT", contentUrl(remotePath),
        {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/octet-stream")}},
        QByteArray(), &file);

    if (!result.ok()) {
        if (error) {
            *error = result.error.isEmpty()
                ? QStringLiteral("Upload of %1 failed (HTTP %2)").arg(remotePath).arg(result.status)
                : result.error;
        }
        return false;
    }
    const QJsonObject obj = QJsonDocument::fromJson(result.body).object();
    if (etag) *etag = obj.value(QStringLiteral("eTag")).toString();
    return true;
}

bool OneDriveBackend::uploadSession(const QString& localAbsolute,
                                    const QString& remotePath,
                                    QString* etag, QString* error)
{
    QFile file(localAbsolute);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localAbsolute);
        return false;
    }
    const qint64 totalSize = file.size();
    if (totalSize <= 0) {
        if (error) *error = QStringLiteral("%1 is empty").arg(localAbsolute);
        return false;
    }

    QJsonObject sessionBody;
    QJsonObject item;
    item.insert(QStringLiteral("@microsoft.graph.conflictBehavior"),
                QStringLiteral("replace"));
    sessionBody.insert(QStringLiteral("item"), item);

    const HttpResult created = requestWithAuth(
        "POST", uploadSessionUrl(remotePath),
        {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}},
        QJsonDocument(sessionBody).toJson(QJsonDocument::Compact), nullptr);
    if (!created.ok()) {
        if (error) {
            *error = created.error.isEmpty()
                ? QStringLiteral("Cannot start an upload session for %1 (HTTP %2)")
                      .arg(remotePath).arg(created.status)
                : created.error;
        }
        return false;
    }
    const QString uploadUrl = QJsonDocument::fromJson(created.body).object()
                                  .value(QStringLiteral("uploadUrl")).toString();
    if (uploadUrl.isEmpty()) {
        if (error) *error = QStringLiteral("OneDrive returned no upload URL for %1").arg(remotePath);
        return false;
    }

    QByteArray lastBody;
    qint64 offset = 0;
    while (offset < totalSize) {
        const qint64 chunkSize = qMin(kUploadChunkSize, totalSize - offset);
        QByteArray chunk(static_cast<int>(chunkSize), Qt::Uninitialized);
        if (file.seek(offset) == false) {
            if (error) *error = QStringLiteral("Cannot seek in %1").arg(localAbsolute);
            return false;
        }
        const qint64 read = file.read(chunk.data(), chunkSize);
        if (read != chunkSize) {
            if (error) *error = QStringLiteral("Short read from %1").arg(localAbsolute);
            return false;
        }

        const QByteArray range = "bytes " + QByteArray::number(offset) + '-'
            + QByteArray::number(offset + chunkSize - 1) + '/'
            + QByteArray::number(totalSize);

        // The upload URL is pre-authenticated; sending Authorization as well is
        // explicitly not required and can be rejected by the storage host.
        const HttpResult chunkResult = m_http->request(
            "PUT", QUrl(uploadUrl),
            {{QByteArrayLiteral("Content-Length"), QByteArray::number(chunkSize)},
             {QByteArrayLiteral("Content-Range"), range}},
            chunk, nullptr);

        if (chunkResult.status == 416) {
            // The session lost track of our offset; ask for the next expected
            // range and continue from there rather than restarting blindly.
            const QJsonObject status = QJsonDocument::fromJson(chunkResult.body).object();
            const QJsonArray ranges = status.value(QStringLiteral("nextExpectedRanges")).toArray();
            if (ranges.isEmpty()) {
                if (error) *error = QStringLiteral("Upload session for %1 is unusable").arg(remotePath);
                return false;
            }
            const QString next = ranges.first().toString();   // "12345-"
            const qint64 resumeAt = next.section(QLatin1Char('-'), 0, 0).toLongLong();
            if (resumeAt <= offset) {
                if (error) *error = QStringLiteral("Upload session for %1 stalled").arg(remotePath);
                return false;
            }
            offset = resumeAt;
            continue;
        }
        if (!chunkResult.ok() && chunkResult.status != 202) {
            if (error) {
                *error = chunkResult.error.isEmpty()
                    ? QStringLiteral("Chunk upload of %1 failed (HTTP %2)")
                          .arg(remotePath).arg(chunkResult.status)
                    : chunkResult.error;
            }
            return false;
        }
        offset += chunkSize;
        if (!chunkResult.body.isEmpty()) {
            lastBody = chunkResult.body;
        }
    }

    if (etag) {
        const QJsonObject obj = QJsonDocument::fromJson(lastBody).object();
        *etag = obj.value(QStringLiteral("eTag")).toString();
    }
    return true;
}

bool OneDriveBackend::uploadFile(const QString& localAbsolute, const QString& remotePath,
                                 QString* etag, QString* error)
{
    const int slash = remotePath.lastIndexOf(QLatin1Char('/'));
    if (slash > 0 && !makeDirectory(remotePath.left(slash), error)) {
        return false;
    }

    const qint64 size = QFileInfo(localAbsolute).size();
    // A dense page JSON is routinely larger than Graph's 4 MiB simple-upload
    // limit, so this is a normal path, not an edge case.
    if (size > kSimpleUploadLimit) {
        return uploadSession(localAbsolute, remotePath, etag, error);
    }
    return uploadSmall(localAbsolute, remotePath, etag, error);
}

bool OneDriveBackend::downloadFile(const QString& remotePath,
                                   const QString& localAbsolute, QString* error)
{
    const QString parent = QFileInfo(localAbsolute).absolutePath();
    if (!QDir().mkpath(parent)) {
        if (error) *error = QStringLiteral("Cannot create %1").arg(parent);
        return false;
    }

    QSaveFile out(localAbsolute);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write %1").arg(localAbsolute);
        return false;
    }

    QString authError;
    if (!m_config.auth || !m_config.auth->ensureValidToken(m_config.profileKey, &authError)) {
        out.cancelWriting();
        if (error) *error = authError;
        return false;
    }

    // Stream straight into the QSaveFile so a multi-megabyte page or a PDF-sized
    // asset never sits in RAM as one QByteArray.
    QNetworkRequest request(contentUrl(remotePath));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("Authorization",
                         "Bearer " + m_config.auth->tokens().accessToken.toUtf8());
    if (m_config.timeoutMs > 0) {
        request.setTransferTimeout(m_config.timeoutMs * 2);
    }

    QNetworkReply* reply = m_nam->get(request);
    if (!reply) {
        out.cancelWriting();
        if (error) *error = QStringLiteral("Cannot create the download request");
        return false;
    }

    bool writeFailed = false;
    QString writeError;
    QObject::connect(reply, &QNetworkReply::readyRead, &out, [&]() {
        if (writeFailed) return;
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
    watchdog.start(m_config.timeoutMs * 2 + 5000);
    loop.exec();
    watchdog.stop();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString transportError = reply->error() == QNetworkReply::NoError
        ? QString() : reply->errorString();
    const QByteArray tail = reply->readAll();
    if (!writeFailed && !tail.isEmpty() && out.write(tail) != tail.size()) {
        writeFailed = true;
        writeError = QStringLiteral("Write error on %1").arg(localAbsolute);
    }
    reply->deleteLater();

    if (writeFailed) {
        out.cancelWriting();
        if (error) *error = writeError;
        return false;
    }
    if (status < 200 || status >= 300 || !transportError.isEmpty()) {
        out.cancelWriting();
        if (error) {
            *error = transportError.isEmpty()
                ? QStringLiteral("Download of %1 failed (HTTP %2)").arg(remotePath).arg(status)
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

bool OneDriveBackend::removeFile(const QString& remotePath, QString* error)
{
    const HttpResult result = requestWithAuth("DELETE", itemUrl(remotePath), {}, QByteArray(), nullptr);
    if (result.status == 404) {
        return true;
    }
    if (result.ok() || result.status == 204) {
        return true;
    }
    if (error) {
        *error = result.error.isEmpty()
            ? QStringLiteral("Cannot delete %1 on OneDrive (HTTP %2)")
                  .arg(remotePath).arg(result.status)
            : result.error;
    }
    return false;
}

bool OneDriveBackend::removeDirectory(const QString& remotePath, QString* error)
{
    // Graph deletes a folder and its children in one call.
    const HttpResult result = requestWithAuth("DELETE", itemUrl(remotePath), {}, QByteArray(), nullptr);
    if (result.status == 404) {
        return true;
    }
    if (result.ok() || result.status == 204) {
        return true;
    }
    if (error) {
        *error = result.error.isEmpty()
            ? QStringLiteral("Cannot delete the OneDrive folder %1 (HTTP %2)")
                  .arg(remotePath).arg(result.status)
            : result.error;
    }
    return false;
}

// ===========================================================================
// Existence / delta
// ===========================================================================

bool OneDriveBackend::remoteEtag(const QString& remotePath, QString* etag,
                                 bool* exists, QString* error)
{
    if (exists) *exists = false;
    const HttpResult result = requestWithAuth(
        "GET", itemUrl(remotePath),
        {{QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")}},
        QByteArray(), nullptr);
    if (result.status == 404) {
        return true;
    }
    if (!result.ok()) {
        if (error) {
            *error = result.error.isEmpty()
                ? QStringLiteral("Cannot query %1 on OneDrive (HTTP %2)")
                      .arg(remotePath).arg(result.status)
                : result.error;
        }
        return false;
    }
    if (exists) *exists = true;
    if (etag) {
        *etag = QJsonDocument::fromJson(result.body).object()
                    .value(QStringLiteral("eTag")).toString();
    }
    return true;
}

bool OneDriveBackend::deltaChanges(const QString& deltaToken, int* changed,
                                   QString* newDeltaLink, QString* error)
{
    if (changed) *changed = 0;
    if (newDeltaLink) newDeltaLink->clear();

    QUrl url = deltaToken.isEmpty()
        ? graphUrl(QStringLiteral("me/drive/special/approot/delta"))
        : QUrl(deltaToken);
    if (deltaToken.isEmpty()) {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("$select"),
                           QStringLiteral("name,eTag,size,deleted,folder,file,parentReference"));
        query.addQueryItem(QStringLiteral("$top"), QStringLiteral("200"));
        url.setQuery(query);
    }

    int total = 0;
    QString finalDeltaLink;
    while (url.isValid()) {
        const HttpResult result = requestWithAuth(
            "GET", url,
            {{QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")}},
            QByteArray(), nullptr);
        if (!result.ok()) {
            if (error) {
                *error = result.error.isEmpty()
                    ? QStringLiteral("OneDrive delta query failed (HTTP %1)").arg(result.status)
                    : result.error;
            }
            return false;
        }
        const QJsonObject root = QJsonDocument::fromJson(result.body).object();
        const QJsonArray values = root.value(QStringLiteral("value")).toArray();
        total += values.size();

        const QString next = root.value(QStringLiteral("@odata.nextLink")).toString();
        if (!next.isEmpty()) {
            url = QUrl(next);
            continue;
        }
        finalDeltaLink = root.value(QStringLiteral("@odata.deltaLink")).toString();
        url = QUrl();
    }

    if (changed) *changed = total;
    if (newDeltaLink) *newDeltaLink = finalDeltaLink;
    return true;
}

// ===========================================================================
// Connection test
// ===========================================================================

bool OneDriveBackend::testConnection(QString* error)
{
    if (!m_config.auth) {
        if (error) *error = QStringLiteral("OneDrive authentication is not configured");
        return false;
    }
    QString authError;
    if (!m_config.auth->ensureValidToken(m_config.profileKey, &authError)) {
        if (error) *error = authError;
        return false;
    }

    // Fetching the app folder item is the cheapest call that proves both the
    // token and the App Folder permission.
    const HttpResult result = requestWithAuth(
        "GET", graphUrl(QStringLiteral("me/drive/special/approot")),
        {{QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")}},
        QByteArray(), nullptr);

    if (result.ok()) {
        return true;
    }
    if (result.status == 401) {
        if (error) *error = QStringLiteral("OneDrive rejected the sign-in (401). Sign in again.");
        return false;
    }
    if (result.status == 403) {
        if (error) {
            *error = QStringLiteral("Access denied (403). The app registration needs the "
                                    "Files.ReadWrite.AppFolder permission and admin consent.");
        }
        return false;
    }
    if (result.status == 404) {
        if (error) {
            *error = QStringLiteral("The OneDrive app folder was not found (404). "
                                    "It is created on the first upload.");
        }
        return false;
    }
    if (error) {
        *error = result.error.isEmpty()
            ? QStringLiteral("OneDrive replied HTTP %1").arg(result.status)
            : result.error;
    }
    return false;
}

} // namespace Sync
