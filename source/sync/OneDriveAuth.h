#pragma once

// ============================================================================
// OneDriveAuth - OAuth 2.0 (authorization code + PKCE) for Microsoft identity
// ============================================================================
// Implements the two flows Microsoft documents for public clients:
//
//   * Authorization code + PKCE (RFC 6749 §4.1, RFC 7636) with a loopback
//     redirect (RFC 8252 §7.3). The browser is opened on
//     http://127.0.0.1:<ephemeral>/callback, which Microsoft allows for native
//     apps registered under "Mobile and desktop applications" -- no custom URL
//     scheme and no per-platform Java/Objective-C plumbing is needed.
//   * Device code flow, for platforms where a loopback socket is not reachable
//     from the browser (and for headless/dev setups). The user is shown a short
//     code to type at microsoft.com/devicelogin.
//
// Why this is not QOAuth2AuthorizationCodeFlow: Qt Network Auth is a separate
// module that neither the stock Android Qt install nor several of the desktop
// toolchains ship, so depending on it would make the OneDrive backend a
// build-time requirement for all five platforms. The contract here mirrors that
// class (blocking calls, same token semantics) and stays inside QtNetwork.
//
// Tokens are persisted per sync profile in QSettings. Like the WebDAV password
// that is plain text: Qt has no portable secret store. The refresh token is the
// sensitive one; docs/SYNC.md states this plainly.
// ============================================================================

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>

class QNetworkAccessManager;

namespace Sync {

class OneDriveAuth : public QObject
{
    Q_OBJECT

public:
    struct Tokens {
        QString accessToken;
        QString refreshToken;
        QDateTime expiresAt;        ///< UTC; invalid when the server did not say

        bool isEmpty() const { return accessToken.isEmpty(); }
        /// True when the token is missing or about to expire (60 s skew, so a
        /// token cannot expire between the check and the request).
        bool needsRefresh(int skewSeconds = 60) const;
        QString toJson() const;
        static Tokens fromJson(const QByteArray& json);
    };

    enum class Flow {
        AuthorizationCode,  ///< browser + loopback redirect (best UX)
        DeviceCode          ///< show a code, poll for approval (works anywhere)
    };

    explicit OneDriveAuth(QObject* parent = nullptr);
    ~OneDriveAuth() override;

    // --- Configuration ---------------------------------------------------
    /// Application (client) id of the Azure app registration. Public client:
    /// no secret is used, PKCE protects the code exchange.
    void setClientId(const QString& clientId);
    QString clientId() const { return m_clientId; }

    /// "common" for personal + work accounts, or a tenant id for a single org.
    void setTenant(const QString& tenant);
    QString tenant() const { return m_tenant; }

    /// Overridable so the tests can point at a local fake identity provider.
    void setAuthorityBase(const QString& base);   ///< https://login.microsoftonline.com
    void setGraphBase(const QString& base);       ///< https://graph.microsoft.com/v1.0
    QString graphBase() const { return m_graphBase; }

    void setHttpTimeoutMs(int ms);

    /// Files.ReadWrite.AppFolder confines the app to its own folder in the
    /// user's OneDrive; offline_access is required for a refresh token.
    static QStringList scopes();

    // --- Token state -----------------------------------------------------
    const Tokens& tokens() const { return m_tokens; }
    bool hasToken() const { return !m_tokens.isEmpty(); }
    /// Load from QSettings into this object (per sync profile key).
    bool loadTokens(const QString& profileKey);
    void storeTokens(const QString& profileKey) const;
    void clearStoredTokens(const QString& profileKey);
    void setTokens(const Tokens& tokens) { m_tokens = tokens; }
    void clearTokens() { m_tokens = Tokens(); }

    // --- Flows -----------------------------------------------------------
    /// Interactive sign-in. Blocks; call from the sync worker thread.
    /// Emits deviceCodeReceived() when Flow::DeviceCode needs the UI to show a
    /// code -- the call continues polling and returns once approved.
    bool signIn(Flow flow, const QString& profileKey, QString* error);

    /// Returns true when a usable access token is available, refreshing it when
    /// necessary. Call before every sync run.
    bool ensureValidToken(const QString& profileKey, QString* error);

signals:
    void deviceCodeReceived(const QString& userCode, const QString& verificationUrl,
                            const QString& message);

private:
    bool signInWithAuthorizationCode(const QString& profileKey, QString* error);
    bool signInWithDeviceCode(const QString& profileKey, QString* error);
    bool exchangeToken(const QByteArray& form, const QString& profileKey,
                       const QString& what, QString* error);
    bool refresh(const QString& profileKey, QString* error);
    bool failFromResponse(const QByteArray& body, const QString& what, QString* error) const;

    QUrl authorizeUrl() const;
    QUrl tokenUrl() const;
    QUrl deviceCodeUrl() const;

    static QString randomUrlSafe(int byteCount);
    static QString base64Url(const QByteArray& data);

    QNetworkAccessManager* m_nam = nullptr;
    QString m_clientId;
    QString m_tenant = QStringLiteral("common");
    QString m_authorityBase = QStringLiteral("https://login.microsoftonline.com");
    QString m_graphBase = QStringLiteral("https://graph.microsoft.com/v1.0");
    int m_timeoutMs = 60000;
    Tokens m_tokens;
};

} // namespace Sync
