#include "OneDriveAuth.h"

#include "SyncHttp.h"

#include "../platform/SystemNotification.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QDesktopServices>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QRandomGenerator>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUrlQuery>

namespace Sync {

namespace {

constexpr int kDeviceCodePollCeilingSeconds = 900;   // 15 min, matches Microsoft

QString settingsTokenKey(const QString& profileKey)
{
    // One token set per sync target: pointing at another tenant must not reuse
    // (or revoke) the previous account's token.
    return QStringLiteral("sync/onedrive/tokens/") + profileKey;
}

QByteArray formEncode(const QList<QPair<QString, QString>>& fields)
{
    QByteArray out;
    for (const auto& field : fields) {
        if (!out.isEmpty()) {
            out.append('&');
        }
        out.append(QUrl::toPercentEncoding(field.first));
        out.append('=');
        out.append(QUrl::toPercentEncoding(field.second));
    }
    return out;
}

} // namespace

// ===========================================================================
// Tokens
// ===========================================================================

bool OneDriveAuth::Tokens::needsRefresh(int skewSeconds) const
{
    if (accessToken.isEmpty()) {
        return true;
    }
    if (!expiresAt.isValid()) {
        return false;   // server did not say; let the request find out
    }
    return QDateTime::currentDateTimeUtc().addSecs(skewSeconds) >= expiresAt;
}

QString OneDriveAuth::Tokens::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("access_token"), accessToken);
    obj.insert(QStringLiteral("refresh_token"), refreshToken);
    if (expiresAt.isValid()) {
        obj.insert(QStringLiteral("expires_at"),
                   expiresAt.toUTC().toString(Qt::ISODate));
    }
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

OneDriveAuth::Tokens OneDriveAuth::Tokens::fromJson(const QByteArray& json)
{
    Tokens tokens;
    const QJsonObject obj = QJsonDocument::fromJson(json).object();
    tokens.accessToken = obj.value(QStringLiteral("access_token")).toString();
    tokens.refreshToken = obj.value(QStringLiteral("refresh_token")).toString();
    tokens.expiresAt = QDateTime::fromString(
        obj.value(QStringLiteral("expires_at")).toString(), Qt::ISODate);
    return tokens;
}

// ===========================================================================
// Construction / configuration
// ===========================================================================

OneDriveAuth::OneDriveAuth(QObject* parent)
    : QObject(parent)
{
}

OneDriveAuth::~OneDriveAuth() = default;

void OneDriveAuth::setClientId(const QString& clientId)
{
    m_clientId = clientId.trimmed();
}

void OneDriveAuth::setTenant(const QString& tenant)
{
    m_tenant = tenant.trimmed().isEmpty() ? QStringLiteral("common") : tenant.trimmed();
}

void OneDriveAuth::setAuthorityBase(const QString& base)
{
    m_authorityBase = base.trimmed();
    while (m_authorityBase.endsWith(QLatin1Char('/'))) {
        m_authorityBase.chop(1);
    }
}

void OneDriveAuth::setGraphBase(const QString& base)
{
    m_graphBase = base.trimmed();
    while (m_graphBase.endsWith(QLatin1Char('/'))) {
        m_graphBase.chop(1);
    }
}

void OneDriveAuth::setHttpTimeoutMs(int ms)
{
    m_timeoutMs = ms > 0 ? ms : 60000;
}

QStringList OneDriveAuth::scopes()
{
    // App-folder scope: the app can only touch its own folder, never the rest of
    // the user's drive. offline_access yields the refresh token.
    return {QStringLiteral("Files.ReadWrite.AppFolder"),
            QStringLiteral("offline_access")};
}

QUrl OneDriveAuth::authorizeUrl() const
{
    return QUrl(QStringLiteral("%1/%2/oauth2/v2.0/authorize")
                    .arg(m_authorityBase, m_tenant));
}

QUrl OneDriveAuth::tokenUrl() const
{
    return QUrl(QStringLiteral("%1/%2/oauth2/v2.0/token")
                    .arg(m_authorityBase, m_tenant));
}

QUrl OneDriveAuth::deviceCodeUrl() const
{
    return QUrl(QStringLiteral("%1/%2/oauth2/v2.0/devicecode")
                    .arg(m_authorityBase, m_tenant));
}

// ===========================================================================
// Token storage
// ===========================================================================

bool OneDriveAuth::loadTokens(const QString& profileKey)
{
    QSettings settings("SpeedyNote", "App");
    const QString stored = settings.value(settingsTokenKey(profileKey)).toString();
    if (stored.isEmpty()) {
        return false;
    }
    m_tokens = Tokens::fromJson(stored.toUtf8());
    return !m_tokens.isEmpty();
}

void OneDriveAuth::storeTokens(const QString& profileKey) const
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue(settingsTokenKey(profileKey), m_tokens.toJson());
}

void OneDriveAuth::clearStoredTokens(const QString& profileKey)
{
    QSettings settings("SpeedyNote", "App");
    settings.remove(settingsTokenKey(profileKey));
    m_tokens = Tokens();
}

// ===========================================================================
// Helpers
// ===========================================================================

QString OneDriveAuth::randomUrlSafe(int byteCount)
{
    QByteArray bytes(byteCount, Qt::Uninitialized);
    for (int i = 0; i < byteCount; ++i) {
        bytes[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    }
    return base64Url(bytes);
}

QString OneDriveAuth::base64Url(const QByteArray& data)
{
    QByteArray encoded = data.toBase64(QByteArray::Base64UrlEncoding
                                       | QByteArray::OmitTrailingEquals);
    return QString::fromLatin1(encoded);
}

bool OneDriveAuth::failFromResponse(const QByteArray& body, const QString& what,
                                    QString* error) const
{
    const QJsonObject obj = QJsonDocument::fromJson(body).object();
    const QString code = obj.value(QStringLiteral("error")).toString();
    QString description = obj.value(QStringLiteral("error_description")).toString();
    if (description.isEmpty()) {
        description = code;
    }
    // Microsoft returns long multi-line descriptions; the first sentence is the
    // useful part in a status label.
    const int newline = description.indexOf(QLatin1Char('\n'));
    if (newline > 0) {
        description = description.left(newline);
    }
    if (error) {
        *error = description.isEmpty()
            ? QStringLiteral("%1 failed").arg(what)
            : QStringLiteral("%1: %2").arg(what, description);
    }
    return false;
}

// ===========================================================================
// Token exchange / refresh
// ===========================================================================

bool OneDriveAuth::exchangeToken(const QByteArray& form, const QString& profileKey,
                                 const QString& what, QString* error)
{
    SyncHttp http(m_nam, m_timeoutMs);
    const HttpResult result = http.request(
        "POST", tokenUrl(),
        {{QByteArrayLiteral("Content-Type"),
          QByteArrayLiteral("application/x-www-form-urlencoded")}},
        form);

    if (result.status == 0) {
        if (error) *error = QStringLiteral("%1: %2").arg(what, result.error);
        return false;
    }
    if (!result.ok()) {
        return failFromResponse(result.body, what, error);
    }

    const QJsonObject obj = QJsonDocument::fromJson(result.body).object();
    const QString accessToken = obj.value(QStringLiteral("access_token")).toString();
    if (accessToken.isEmpty()) {
        if (error) *error = QStringLiteral("%1: the response carried no access token").arg(what);
        return false;
    }
    m_tokens.accessToken = accessToken;
    // A refresh response may omit refresh_token; keeping the previous one is the
    // documented behaviour (it would otherwise force a re-login every hour).
    const QString refreshToken = obj.value(QStringLiteral("refresh_token")).toString();
    if (!refreshToken.isEmpty()) {
        m_tokens.refreshToken = refreshToken;
    }
    const int expiresIn = obj.value(QStringLiteral("expires_in")).toInt(3600);
    m_tokens.expiresAt = QDateTime::currentDateTimeUtc().addSecs(expiresIn);

    storeTokens(profileKey);
    return true;
}

bool OneDriveAuth::refresh(const QString& profileKey, QString* error)
{
    if (m_tokens.refreshToken.isEmpty()) {
        if (error) *error = tr("OneDrive sign-in has expired; sign in again.");
        return false;
    }
    const QByteArray form = formEncode({
        {QStringLiteral("client_id"), m_clientId},
        {QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
        {QStringLiteral("refresh_token"), m_tokens.refreshToken},
        {QStringLiteral("scope"), scopes().join(QLatin1Char(' '))},
    });
    if (!exchangeToken(form, profileKey, tr("Refreshing the OneDrive session"), error)) {
        // A dead refresh token must not be retried forever: signing in is the
        // only way out, so drop it and let the UI say so.
        clearStoredTokens(profileKey);
        return false;
    }
    return true;
}

bool OneDriveAuth::ensureValidToken(const QString& profileKey, QString* error)
{
    if (m_clientId.isEmpty()) {
        if (error) {
            *error = tr("No OneDrive application (client) ID is configured. "
                        "See docs/SYNC.md for how to register one.");
        }
        return false;
    }
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    if (m_tokens.isEmpty()) {
        loadTokens(profileKey);
    }
    if (m_tokens.isEmpty()) {
        if (error) *error = tr("Not signed in to OneDrive.");
        return false;
    }
    if (!m_tokens.needsRefresh()) {
        return true;
    }
    return refresh(profileKey, error);
}

// ===========================================================================
// Authorization code + PKCE, loopback redirect
// ===========================================================================

bool OneDriveAuth::signInWithAuthorizationCode(const QString& profileKey, QString* error)
{
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }

    QTcpServer server;
    // Port 0 lets the OS pick; Microsoft allows any loopback port for native
    // apps registered on the "Mobile and desktop applications" platform.
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        if (error) {
            *error = tr("Cannot open a local port for the sign-in redirect "
                        "(%1). Use the device code sign-in instead.")
                         .arg(server.errorString());
        }
        return false;
    }
    const QString redirectUri = QStringLiteral("http://127.0.0.1:%1/callback")
                                    .arg(server.serverPort());

    const QString verifier = randomUrlSafe(64);
    const QString challenge = base64Url(
        QCryptographicHash::hash(verifier.toUtf8(), QCryptographicHash::Sha256));
    const QString state = randomUrlSafe(16);

    QUrl url = authorizeUrl();
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("client_id"), m_clientId);
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    query.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    query.addQueryItem(QStringLiteral("response_mode"), QStringLiteral("query"));
    query.addQueryItem(QStringLiteral("scope"), scopes().join(QLatin1Char(' ')));
    query.addQueryItem(QStringLiteral("state"), state);
    query.addQueryItem(QStringLiteral("code_challenge"), challenge);
    query.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    url.setQuery(query);

    if (!QDesktopServices::openUrl(url)) {
        if (error) {
            *error = tr("Could not open a browser for the sign-in. "
                        "Use the device code sign-in instead.");
        }
        return false;
    }

    // Wait for the redirect. This blocks the worker thread, never the UI.
    QString code;
    QString redirectError;
    if (!server.waitForNewConnection(5 * 60 * 1000)) {
        if (error) *error = tr("Timed out waiting for the browser sign-in.");
        return false;
    }
    QTcpSocket* socket = server.nextPendingConnection();
    if (!socket) {
        if (error) *error = tr("The sign-in redirect connection was lost.");
        return false;
    }
    QByteArray requestLine;
    if (socket->waitForReadyRead(10000)) {
        requestLine = socket->readLine(4096).trimmed();
    }

    // Parse "GET /callback?code=...&state=... HTTP/1.1"
    const QList<QByteArray> parts = requestLine.split(' ');
    if (parts.size() >= 2) {
        const QUrl callback = QUrl::fromEncoded(
            QByteArrayLiteral("http://127.0.0.1") + parts.at(1));
        const QUrlQuery params(callback);
        const QString returnedState = params.queryItemValue(QStringLiteral("state"));
        redirectError = params.queryItemValue(QStringLiteral("error_description"));
        if (redirectError.isEmpty()) {
            redirectError = params.queryItemValue(QStringLiteral("error"));
        }
        if (returnedState == state) {
            code = params.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
        } else if (!returnedState.isEmpty()) {
            redirectError = tr("The sign-in response did not match this request (state mismatch).");
        }
    }

    // Always answer the browser, even on failure: a blank page looks like a
    // broken app.
    const bool success = !code.isEmpty();
    const QByteArray page = success
        ? "<!doctype html><meta charset=\"utf-8\"><title>SpeedyNote</title>"
          "<body style=\"font-family:sans-serif;padding:3em;text-align:center\">"
          "<h2>Signed in to OneDrive</h2><p>You can close this window and "
          "return to SpeedyNote.</p></body>"
        : "<!doctype html><meta charset=\"utf-8\"><title>SpeedyNote</title>"
          "<body style=\"font-family:sans-serif;padding:3em;text-align:center\">"
          "<h2>Sign-in failed</h2><p>Return to SpeedyNote for the details.</p></body>";
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                  "Connection: close\r\nContent-Length: "
                  + QByteArray::number(page.size()) + "\r\n\r\n" + page);
    socket->flush();
    socket->waitForBytesWritten(2000);
    socket->disconnectFromHost();
    socket->deleteLater();

    if (!success) {
        if (error) {
            *error = redirectError.isEmpty()
                ? tr("The sign-in was cancelled.")
                : tr("Sign-in failed: %1").arg(redirectError);
        }
        return false;
    }

    const QByteArray form = formEncode({
        {QStringLiteral("client_id"), m_clientId},
        {QStringLiteral("grant_type"), QStringLiteral("authorization_code")},
        {QStringLiteral("code"), code},
        {QStringLiteral("redirect_uri"), redirectUri},
        {QStringLiteral("code_verifier"), verifier},
        {QStringLiteral("scope"), scopes().join(QLatin1Char(' '))},
    });
    return exchangeToken(form, profileKey, tr("Completing the OneDrive sign-in"), error);
}

// ===========================================================================
// Device code flow
// ===========================================================================

bool OneDriveAuth::signInWithDeviceCode(const QString& profileKey, QString* error)
{
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    SyncHttp http(m_nam, m_timeoutMs);

    const QByteArray startForm = formEncode({
        {QStringLiteral("client_id"), m_clientId},
        {QStringLiteral("scope"), scopes().join(QLatin1Char(' '))},
    });
    const HttpResult start = http.request(
        "POST", deviceCodeUrl(),
        {{QByteArrayLiteral("Content-Type"),
          QByteArrayLiteral("application/x-www-form-urlencoded")}},
        startForm);

    if (start.status == 0) {
        if (error) *error = tr("Cannot reach the Microsoft sign-in service: %1").arg(start.error);
        return false;
    }
    if (!start.ok()) {
        return failFromResponse(start.body, tr("Starting the device sign-in"), error);
    }

    const QJsonObject startObj = QJsonDocument::fromJson(start.body).object();
    const QString deviceCode = startObj.value(QStringLiteral("device_code")).toString();
    const QString userCode = startObj.value(QStringLiteral("user_code")).toString();
    QString verificationUrl = startObj.value(QStringLiteral("verification_uri")).toString();
    if (verificationUrl.isEmpty()) {
        verificationUrl = startObj.value(QStringLiteral("verification_url")).toString();
    }
    const int interval = qMax(1, startObj.value(QStringLiteral("interval")).toInt(5));
    const int expiresIn = startObj.value(QStringLiteral("expires_in"))
                              .toInt(kDeviceCodePollCeilingSeconds);
    const QString message = startObj.value(QStringLiteral("message")).toString();

    if (deviceCode.isEmpty() || userCode.isEmpty()) {
        if (error) *error = tr("The sign-in service returned an incomplete device code response.");
        return false;
    }

    emit deviceCodeReceived(userCode, verificationUrl, message);

    // Poll until approved. Microsoft's guidance: honour `interval`, add 5 s on
    // slow_down, and stop at the advertised expiry.
    int pollInterval = interval;
    int waited = 0;
    while (waited < qMin(expiresIn, kDeviceCodePollCeilingSeconds)) {
        QThread::sleep(static_cast<unsigned long>(pollInterval));
        waited += pollInterval;

        const QByteArray pollForm = formEncode({
            {QStringLiteral("client_id"), m_clientId},
            {QStringLiteral("grant_type"),
             QStringLiteral("urn:ietf:params:oauth:grant-type:device_code")},
            {QStringLiteral("device_code"), deviceCode},
        });
        const HttpResult poll = http.request(
            "POST", tokenUrl(),
            {{QByteArrayLiteral("Content-Type"),
              QByteArrayLiteral("application/x-www-form-urlencoded")}},
            pollForm);

        if (poll.status == 0) {
            if (error) *error = tr("Lost contact with the sign-in service: %1").arg(poll.error);
            return false;
        }
        if (poll.ok()) {
            return exchangeToken(pollForm, profileKey, tr("Completing the OneDrive sign-in"), error);
        }

        const QJsonObject pollObj = QJsonDocument::fromJson(poll.body).object();
        const QString code = pollObj.value(QStringLiteral("error")).toString();
        if (code == QLatin1String("authorization_pending")) {
            continue;
        }
        if (code == QLatin1String("slow_down")) {
            pollInterval += 5;
            continue;
        }
        // expired_token / authorization_declined / bad_verification_code: no
        // point retrying, the code is dead.
        return failFromResponse(poll.body, tr("Device sign-in"), error);
    }

    if (error) *error = tr("The device sign-in code expired. Try again.");
    return false;
}

bool OneDriveAuth::signIn(Flow flow, const QString& profileKey, QString* error)
{
    if (m_clientId.isEmpty()) {
        if (error) {
            *error = tr("No OneDrive application (client) ID is configured. "
                        "See docs/SYNC.md for how to register one.");
        }
        return false;
    }
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    // Always start from a clean slate: a stale refresh token would otherwise be
    // kept when the new sign-in fails.
    m_tokens = Tokens();

    const bool ok = flow == Flow::AuthorizationCode
        ? signInWithAuthorizationCode(profileKey, error)
        : signInWithDeviceCode(profileKey, error);
    if (!ok) {
        m_tokens = Tokens();
    }
    return ok;
}

} // namespace Sync
