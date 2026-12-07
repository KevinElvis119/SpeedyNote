#pragma once

// ============================================================================
// SyncService - app-level facade: configuration, worker thread, notifications
// ============================================================================
// The engine is blocking by design, so it runs on a worker thread and the UI
// only ever sees three signals: started, progress, finished/failed.
//
// Configuration lives in QSettings under `sync/`. The password is stored there
// in plain text: QSettings has no secret storage and Qt offers no portable
// keychain binding. This is stated in the settings UI rather than hidden,
// because pretending otherwise would be worse. A future version can add
// platform keychain storage without changing this API.
//
// The sync "profile key" (backend + target + account) decides which state file
// the baselines live in, so switching servers never inherits stale history.
// ============================================================================

#include "SyncTypes.h"

#include <QObject>
#include <QString>
#include <QStringList>

namespace Sync {

class SyncService : public QObject
{
    Q_OBJECT

public:
    enum class Backend {
        WebDav,     ///< any WebDAV collection (Nextcloud, Synology, Jianguoyun, ...)
        Folder,     ///< a folder kept in sync by another client (OneDrive/Dropbox/
                    ///< Nextcloud desktop, Syncthing, a NAS mount)
        OneDrive    ///< Microsoft Graph app folder, OAuth 2.0
    };

    struct Config {
        bool enabled = false;
        Backend backend = Backend::WebDav;

        // WebDAV
        QString webDavUrl;              ///< full collection URL
        QString webDavUsername;
        QString webDavPassword;
        QString webDavRoot = QStringLiteral("SpeedyNote");  ///< subfolder in that collection

        // Folder
        QString folderPath;             ///< root folder (e.g. a Drive/Dropbox folder)
        QString folderSubdir = QStringLiteral("SpeedyNote");

        // OneDrive
        /// Application (client) id of an Azure app registration with the
        /// Files.ReadWrite.AppFolder permission. Public client (no secret).
        QString oneDriveClientId;
        QString oneDriveTenant = QStringLiteral("common");
        /// Force the device-code flow instead of the browser + loopback one.
        bool oneDriveUseDeviceCode = false;

        // Behaviour
        bool skipPdfs = true;           ///< do not transfer source PDFs (huge, device-local)
        bool allowInsecureTls = false;  ///< accept self-signed certificates
        bool dryRun = false;            ///< report only, change nothing

        /// Empty string when valid, otherwise a user-facing reason.
        QString validationError() const;
        QString targetDescription() const;
    };

    static SyncService* instance();

    static Config loadConfig();
    static void saveConfig(const Config& config);

    /// Stable key for the state file of this target.
    static QString profileKey(const Config& config);

    bool isRunning() const { return m_running; }
    SyncStats lastStats() const { return m_lastStats; }
    QString lastError() const { return m_lastError; }
    QString lastProgress() const { return m_lastProgress; }

    /// Start a sync. Ignored when already running or when the config is invalid
    /// (the reason is reported through syncFailed()).
    void syncNow(const QStringList& busyBundlePaths = QStringList());

    /// Ask the running sync to stop after the current file.
    void cancel();

    // --- OneDrive sign-in ------------------------------------------------
    bool isOneDriveSignedIn() const;
    /// Start the interactive OAuth sign-in on a worker thread. Progress and the
    /// device code (when that flow is used) arrive as signals.
    void signInOneDrive();
    void signOutOneDrive();

    /// Forget the recorded baselines for the current target. The next sync
    /// treats the two sides as unrelated, which is the intended way out of a
    /// baseline that has gone wrong (e.g. after restoring a backup).
    bool resetSyncHistory(QString* error = nullptr);

    /// Absolute paths of every notebook currently open in any editor window.
    /// The engine refuses to touch these; replacing files under an open
    /// Document would desynchronise its in-memory state.
    static QStringList collectBusyBundlePaths();

signals:
    void syncStarted();
    void syncProgress(const QString& message);
    void syncFinished(const Sync::SyncStats& stats);
    void syncFailed(const QString& error);

    /// Device-code flow needs the UI to show this code; the sign-in continues in
    /// the background and polling is already running.
    void oneDriveDeviceCode(const QString& userCode, const QString& verificationUrl,
                            const QString& message);
    void oneDriveSignedIn();
    void oneDriveSignInFailed(const QString& error);
    void oneDriveSignedOut();

    /// Emitted on the main thread after a run that added or changed notebooks,
    /// so the launcher can reload its timeline.
    void libraryChanged();

private slots:
    void onWorkerProgress(const QString& message);
    void onDeviceCode(const QString& userCode, const QString& verificationUrl,
                      const QString& message);
    void onSignInFinished(bool ok, const QString& error);
    void onWorkerFinished(const Sync::SyncStats& stats);
    void onWorkerFailed(const QString& error);

private:
    explicit SyncService(QObject* parent = nullptr);

    void finishRun();

    bool m_running = false;
    bool m_signingIn = false;
    SyncStats m_lastStats;
    QString m_lastError;
    QString m_lastProgress;
    class SyncRun* m_run = nullptr;
};

} // namespace Sync

Q_DECLARE_METATYPE(Sync::SyncStats)
