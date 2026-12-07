#include "SyncService.h"

#include "LocalFolderBackend.h"
#include "OneDriveAuth.h"
#include "OneDriveBackend.h"
#include "SyncEngine.h"
#include "SyncStateStore.h"
#include "WebDavBackend.h"

#include "../MainWindow.h"
#include "../core/NotebookLibrary.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QMetaType>
#include <QSettings>
#include <QThread>

#include <atomic>
#include <memory>

namespace Sync {

namespace {

const char* kSettingsPrefix = "sync/";

QString settingsKey(const char* name)
{
    return QString::fromLatin1(kSettingsPrefix) + QString::fromLatin1(name);
}

QString backendToString(SyncService::Backend backend)
{
    switch (backend) {
    case SyncService::Backend::WebDav:   return QStringLiteral("webdav");
    case SyncService::Backend::Folder:   return QStringLiteral("folder");
    case SyncService::Backend::OneDrive: return QStringLiteral("onedrive");
    }
    return QStringLiteral("webdav");
}

SyncService::Backend backendFromString(const QString& value)
{
    if (value == QLatin1String("folder")) {
        return SyncService::Backend::Folder;
    }
    if (value == QLatin1String("onedrive")) {
        return SyncService::Backend::OneDrive;
    }
    return SyncService::Backend::WebDav;
}

/// Which OAuth flow this platform should default to.
///
/// Authorization code + PKCE with a loopback redirect gives the best desktop
/// experience. On mobile the browser may be in another app and the loopback
/// socket is not guaranteed to stay reachable while the app is paused, so the
/// device-code flow is the safe default there -- it needs nothing but an
/// outbound HTTPS call.
bool defaultDeviceCodeFlow()
{
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
    return true;
#else
    return false;
#endif
}

/// Trim slashes so "SpeedyNote", "/SpeedyNote/" and "SpeedyNote" agree.
QString normalizeRelative(const QString& value)
{
    QString out = value.trimmed();
    while (out.startsWith(QLatin1Char('/'))) out.remove(0, 1);
    while (out.endsWith(QLatin1Char('/'))) out.chop(1);
    return out;
}

} // namespace

// ===========================================================================
// One sync run: owns the thread, the backend and the engine for its lifetime
// ===========================================================================
class SyncRun : public QObject
{
    Q_OBJECT

public:
    SyncRun(const SyncService::Config& config, const QStringList& busyPaths)
        : m_config(config), m_busyPaths(busyPaths)
    {
    }

    ~SyncRun() override
    {
        // m_oneDriveBackend aliases m_backend; delete it once through m_backend.
        delete m_auth;
        delete m_backend;
        delete m_state;
    }

    std::shared_ptr<std::atomic_bool> cancelFlag() const { return m_cancel; }

public slots:
    void start()
    {
        // Backends are created here, on the worker thread: QNetworkAccessManager
        // must live in the thread whose event loop services its replies.
        QString setupError;
        if (!setup(&setupError)) {
            emit failed(setupError);
            return;
        }

        // Delta fast path (OneDrive only): one paged call answers "did anything
        // change since last time?" without walking every notebook. A full
        // three-way compare still runs when changes are reported -- delta is a
        // skip gate, not a replacement for the merge.
        if (m_oneDriveBackend) {
            const QString storedLink = oneDriveDeltaLink();
            if (!storedLink.isEmpty()) {
                int changed = 0;
                QString newLink;
                QString deltaError;
                if (m_oneDriveBackend->deltaChanges(storedLink, &changed,
                                                    &newLink, &deltaError)) {
                    if (changed == 0) {
                        SyncStats stats;
                        stats.addMessage(QStringLiteral("OneDrive reports no changes since the last sync."));
                        storeOneDriveDeltaLink(newLink);
                        emit finished(stats);
                        return;
                    }
                } else {
                    // 410 resyncRequired / expired cursor: drop it and do a full
                    // run rather than failing the sync.
                    storeOneDriveDeltaLink(QString());
                    emit progressChanged(QStringLiteral("Re-reading OneDrive: %1").arg(deltaError));
                }
            }
        }

        SyncEngine engine(m_backend, m_state, m_options);
        const std::function<void(const QString&)> progress =
            [this](const QString& message) { emit progressChanged(message); };
        const std::function<bool()> isCancelled = [this]() {
            return m_cancel->load();
        };

        SyncStats stats = engine.syncAll(m_localRoot, m_remoteRoot,
                                        progress, isCancelled, m_busySet);

        // Establish the cursor for the next run. Draining the feed now means the
        // next delta call only reports what happens after this sync.
        if (m_oneDriveBackend && stats.errors == 0 && !stats.cancelled) {
            int changed = 0;
            QString newLink;
            QString deltaError;
            if (m_oneDriveBackend->deltaChanges(QString(), &changed, &newLink, &deltaError)) {
                storeOneDriveDeltaLink(newLink);
            } else {
                stats.addMessage(QStringLiteral("Could not record the OneDrive delta cursor: %1")
                                     .arg(deltaError));
            }
        }
        emit finished(stats);
    }

signals:
    void progressChanged(const QString& message);
    void finished(const Sync::SyncStats& stats);
    void failed(const QString& error);
    void deviceCodeSignal(const QString& userCode, const QString& verificationUrl,
                          const QString& message);

private:
    bool setup(QString* error)
    {
        const QStringList roots = SyncTypes::notebookRoots();
        if (roots.isEmpty()) {
            if (error) *error = QStringLiteral("No notebook folder to sync");
            return false;
        }
        m_localRoot = roots.first();

        m_options.skipPdfs = m_config.skipPdfs;
        m_options.dryRun = m_config.dryRun;
        m_options.allowInsecureTls = m_config.allowInsecureTls;

        if (m_config.backend == SyncService::Backend::WebDav) {
            WebDavBackend::Config webdav;
            webdav.baseUrl = m_config.webDavUrl.trimmed();
            webdav.username = m_config.webDavUsername;
            webdav.password = m_config.webDavPassword;
            webdav.allowInsecureTls = m_config.allowInsecureTls;
            m_backend = new WebDavBackend(webdav);
            m_remoteRoot = normalizeRelative(m_config.webDavRoot);
        } else if (m_config.backend == SyncService::Backend::OneDrive) {
            m_auth = new OneDriveAuth();
            m_auth->setClientId(m_config.oneDriveClientId.trimmed());
            m_auth->setTenant(m_config.oneDriveTenant.trimmed().isEmpty()
                                  ? QStringLiteral("common")
                                  : m_config.oneDriveTenant.trimmed());
            // Test harnesses point this at a local fake identity provider.
            const QString authorityOverride =
                qEnvironmentVariable("SPEEDYNOTE_GRAPH_AUTHORITY");
            if (!authorityOverride.isEmpty()) {
                m_auth->setAuthorityBase(authorityOverride);
            }
            const QString graphOverride = qEnvironmentVariable("SPEEDYNOTE_GRAPH_BASE");
            if (!graphOverride.isEmpty()) {
                m_auth->setGraphBase(graphOverride);
            }
            QObject::connect(m_auth, &OneDriveAuth::deviceCodeReceived,
                             this, &SyncRun::deviceCodeSignal);
            m_auth->loadTokens(SyncService::profileKey(m_config));

            OneDriveBackend::Config oneDrive;
            oneDrive.auth = m_auth;
            oneDrive.profileKey = SyncService::profileKey(m_config);
            m_oneDriveBackend = new OneDriveBackend(oneDrive);
            m_backend = m_oneDriveBackend;
            m_remoteRoot = QString();   // the app folder *is* the root
        } else {
            const QString folder = m_config.folderPath.trimmed();
            if (folder.isEmpty()) {
                if (error) *error = QStringLiteral("No sync folder selected");
                return false;
            }
            if (!QDir().mkpath(folder)) {
                if (error) *error = QStringLiteral("Cannot create the sync folder: %1").arg(folder);
                return false;
            }
            m_backend = new LocalFolderBackend(folder);
            m_remoteRoot = normalizeRelative(m_config.folderSubdir);
        }

        QString connectionError;
        if (!m_backend->testConnection(&connectionError)) {
            if (error) *error = connectionError;
            return false;
        }

        m_state = new SyncStateStore(SyncService::profileKey(m_config));
        QString stateError;
        const bool stateOk = m_state->load(&stateError);
        if (!stateOk && stateError.contains(QLatin1String("newer"))) {
            if (error) *error = stateError;
            return false;
        }
        // An unreadable (not newer) state is rebuilt by this run; the engine
        // reports what that meant in its statistics.
        if (!stateError.isEmpty()) {
            emit progressChanged(stateError);
        }

        for (const QString& path : m_busyPaths) {
            m_busySet.insert(path);
        }
        return true;
    }

    QString oneDriveDeltaLink() const
    {
        QSettings settings("SpeedyNote", "App");
        return settings.value(QStringLiteral("sync/onedrive/delta/")
                              + SyncService::profileKey(m_config)).toString();
    }

    void storeOneDriveDeltaLink(const QString& link)
    {
        QSettings settings("SpeedyNote", "App");
        const QString key = QStringLiteral("sync/onedrive/delta/")
            + SyncService::profileKey(m_config);
        if (link.isEmpty()) {
            settings.remove(key);
        } else {
            settings.setValue(key, link);
        }
    }

    SyncService::Config m_config;
    QStringList m_busyPaths;
    QSet<QString> m_busySet;
    QString m_localRoot;
    QString m_remoteRoot;
    SyncOptions m_options;
    SyncBackend* m_backend = nullptr;
    OneDriveBackend* m_oneDriveBackend = nullptr;   ///< same object as m_backend when set
    OneDriveAuth* m_auth = nullptr;
    SyncStateStore* m_state = nullptr;
    std::shared_ptr<std::atomic_bool> m_cancel = std::make_shared<std::atomic_bool>(false);
};

// ===========================================================================
// OneDrive sign-in worker
// ===========================================================================
// The OAuth flow blocks (browser redirect wait, or device-code polling for up to
// 15 minutes), so it gets its own thread: the settings dialog stays responsive
// and the device code can be shown while polling continues.
class OneDriveSignInRun : public QObject
{
    Q_OBJECT

public:
    OneDriveSignInRun(const SyncService::Config& config, bool forceDeviceCode)
        : m_config(config), m_forceDeviceCode(forceDeviceCode)
    {
    }

public slots:
    void start()
    {
        Sync::OneDriveAuth auth;
        auth.setClientId(m_config.oneDriveClientId.trimmed());
        auth.setTenant(m_config.oneDriveTenant.trimmed().isEmpty()
                           ? QStringLiteral("common") : m_config.oneDriveTenant.trimmed());
        const QString authorityOverride =
            qEnvironmentVariable("SPEEDYNOTE_GRAPH_AUTHORITY");
        if (!authorityOverride.isEmpty()) {
            auth.setAuthorityBase(authorityOverride);
        }
        const QString graphOverride = qEnvironmentVariable("SPEEDYNOTE_GRAPH_BASE");
        if (!graphOverride.isEmpty()) {
            auth.setGraphBase(graphOverride);
        }

        QObject::connect(&auth, &Sync::OneDriveAuth::deviceCodeReceived,
                         this, &OneDriveSignInRun::deviceCodeSignal);

        const bool useDeviceCode = m_forceDeviceCode || m_config.oneDriveUseDeviceCode;
        QString error;
        const bool ok = auth.signIn(
            useDeviceCode ? Sync::OneDriveAuth::Flow::DeviceCode
                          : Sync::OneDriveAuth::Flow::AuthorizationCode,
            SyncService::profileKey(m_config), &error);
        emit finished(ok, error);
    }

signals:
    void deviceCodeSignal(const QString& userCode, const QString& verificationUrl,
                          const QString& message);
    void finished(bool ok, const QString& error);

private:
    SyncService::Config m_config;
    bool m_forceDeviceCode = false;
};

// ===========================================================================
// SyncService
// ===========================================================================

SyncService::SyncService(QObject* parent)
    : QObject(parent)
{
    qRegisterMetaType<Sync::SyncStats>("Sync::SyncStats");
}

SyncService* SyncService::instance()
{
    static SyncService* service = new SyncService();
    return service;
}

QString SyncService::Config::validationError() const
{
    if (backend == Backend::WebDav) {
        if (webDavUrl.trimmed().isEmpty()) {
            return tr("Enter the WebDAV address of your server.");
        }
        if (!WebDavBackend::looksLikeWebDavUrl(webDavUrl)) {
            return tr("The WebDAV address must start with http:// or https://");
        }
        if (webDavUsername.trimmed().isEmpty()) {
            return tr("Enter the WebDAV username.");
        }
    } else if (backend == Backend::Folder) {
        if (folderPath.trimmed().isEmpty()) {
            return tr("Choose a folder to sync with.");
        }
    } else {
        if (oneDriveClientId.trimmed().isEmpty()) {
            return tr("Enter the OneDrive application (client) ID. "
                      "See docs/SYNC.md for how to create one.");
        }
    }
    return QString();
}

QString SyncService::Config::targetDescription() const
{
    if (backend == Backend::WebDav) {
        const QString root = normalizeRelative(webDavRoot);
        return root.isEmpty()
            ? tr("WebDAV: %1").arg(webDavUrl)
            : tr("WebDAV: %1 (%2)").arg(webDavUrl, root);
    }
    if (backend == Backend::OneDrive) {
        return tr("OneDrive (app folder, tenant %1)").arg(oneDriveTenant);
    }
    const QString sub = normalizeRelative(folderSubdir);
    return sub.isEmpty() ? tr("Folder: %1").arg(folderPath)
                         : tr("Folder: %1/%2").arg(folderPath, sub);
}

QString SyncService::profileKey(const Config& config)
{
    if (config.backend == Backend::WebDav) {
        return QStringLiteral("webdav|%1|%2|%3")
            .arg(config.webDavUrl.trimmed(),
                 config.webDavUsername.trimmed(),
                 normalizeRelative(config.webDavRoot));
    }
    if (config.backend == Backend::OneDrive) {
        // Tenant matters: the same account is a different drive per tenant, and
        // the client id decides which app's app folder is used.
        return QStringLiteral("onedrive|%1|%2")
            .arg(config.oneDriveClientId.trimmed(), config.oneDriveTenant.trimmed());
    }
    return QStringLiteral("folder|%1|%2")
        .arg(QDir::cleanPath(config.folderPath.trimmed()),
             normalizeRelative(config.folderSubdir));
}

SyncService::Config SyncService::loadConfig()
{
    QSettings settings("SpeedyNote", "App");
    Config config;
    config.enabled = settings.value(settingsKey("enabled"), false).toBool();
    config.backend = backendFromString(settings.value(settingsKey("backend")).toString());
    config.webDavUrl = settings.value(settingsKey("webdavUrl")).toString();
    config.webDavUsername = settings.value(settingsKey("webdavUsername")).toString();
    config.webDavPassword = settings.value(settingsKey("webdavPassword")).toString();
    config.webDavRoot = settings.value(settingsKey("webdavRoot"),
                                       QStringLiteral("SpeedyNote")).toString();
    config.folderPath = settings.value(settingsKey("folderPath")).toString();
    config.folderSubdir = settings.value(settingsKey("folderSubdir"),
                                         QStringLiteral("SpeedyNote")).toString();
    config.skipPdfs = settings.value(settingsKey("skipPdfs"), true).toBool();
    config.allowInsecureTls = settings.value(settingsKey("allowInsecureTls"), false).toBool();
    config.dryRun = settings.value(settingsKey("dryRun"), false).toBool();
    config.oneDriveClientId = settings.value(settingsKey("onedriveClientId")).toString();
    config.oneDriveTenant = settings.value(settingsKey("onedriveTenant"),
                                           QStringLiteral("common")).toString();
    config.oneDriveUseDeviceCode = settings.value(settingsKey("onedriveDeviceCode"),
                                                  defaultDeviceCodeFlow()).toBool();
    return config;
}

void SyncService::saveConfig(const Config& config)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue(settingsKey("enabled"), config.enabled);
    settings.setValue(settingsKey("backend"), backendToString(config.backend));
    settings.setValue(settingsKey("webdavUrl"), config.webDavUrl.trimmed());
    settings.setValue(settingsKey("webdavUsername"), config.webDavUsername.trimmed());
    settings.setValue(settingsKey("webdavPassword"), config.webDavPassword);
    settings.setValue(settingsKey("webdavRoot"), normalizeRelative(config.webDavRoot));
    settings.setValue(settingsKey("folderPath"), config.folderPath.trimmed());
    settings.setValue(settingsKey("folderSubdir"), normalizeRelative(config.folderSubdir));
    settings.setValue(settingsKey("skipPdfs"), config.skipPdfs);
    settings.setValue(settingsKey("allowInsecureTls"), config.allowInsecureTls);
    settings.setValue(settingsKey("dryRun"), config.dryRun);
    settings.setValue(settingsKey("onedriveClientId"), config.oneDriveClientId.trimmed());
    settings.setValue(settingsKey("onedriveTenant"),
                      config.oneDriveTenant.trimmed().isEmpty()
                          ? QStringLiteral("common") : config.oneDriveTenant.trimmed());
    settings.setValue(settingsKey("onedriveDeviceCode"), config.oneDriveUseDeviceCode);
}

bool SyncService::isOneDriveSignedIn() const
{
    const Config config = loadConfig();
    if (config.backend != Backend::OneDrive || config.oneDriveClientId.trimmed().isEmpty()) {
        return false;
    }
    OneDriveAuth auth;
    return auth.loadTokens(profileKey(config));
}

void SyncService::signInOneDrive()
{
    if (m_signingIn) {
        return;
    }
    const Config config = loadConfig();
    if (config.oneDriveClientId.trimmed().isEmpty()) {
        emit oneDriveSignInFailed(tr("Enter the OneDrive application (client) ID first."));
        return;
    }

    m_signingIn = true;
    auto* run = new OneDriveSignInRun(config, /*forceDeviceCode*/ false);
    QThread* thread = new QThread(this);
    run->moveToThread(thread);

    connect(thread, &QThread::started, run, &OneDriveSignInRun::start);
    connect(run, &OneDriveSignInRun::deviceCodeSignal,
            this, &SyncService::onDeviceCode);
    connect(run, &OneDriveSignInRun::finished,
            this, &SyncService::onSignInFinished);
    connect(run, &OneDriveSignInRun::finished, thread, &QThread::quit);
    connect(thread, &QThread::finished, run, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);

    thread->setObjectName(QStringLiteral("SpeedyNoteOneDriveAuth"));
    thread->start();
}

void SyncService::signOutOneDrive()
{
    const Config config = loadConfig();
    OneDriveAuth auth;
    auth.clearStoredTokens(profileKey(config));
    // The delta cursor belongs to the signed-out account; keeping it would let a
    // different account "skip" a run it never performed.
    QSettings settings("SpeedyNote", "App");
    settings.remove(QStringLiteral("sync/onedrive/delta/") + profileKey(config));
    emit oneDriveSignedOut();
}

void SyncService::onDeviceCode(const QString& userCode, const QString& verificationUrl,
                               const QString& message)
{
    emit oneDriveDeviceCode(userCode, verificationUrl, message);
}

void SyncService::onSignInFinished(bool ok, const QString& error)
{
    m_signingIn = false;
    if (ok) {
        emit oneDriveSignedIn();
    } else {
        emit oneDriveSignInFailed(error);
    }
}

QStringList SyncService::collectBusyBundlePaths()
{
    QStringList busy;
    const QWidgetList widgets = QApplication::topLevelWidgets();
    for (QWidget* widget : widgets) {
        if (auto* window = qobject_cast<MainWindow*>(widget)) {
            busy.append(window->openDocumentPaths());
        }
    }
    busy.removeDuplicates();
    return busy;
}

void SyncService::syncNow(const QStringList& busyBundlePaths)
{
    if (m_running) {
        return;
    }

    const Config config = loadConfig();
    if (!config.enabled) {
        // The enable checkbox exists to make "Sync Now" explicit; a disabled
        // configuration is reported instead of silently doing nothing.
        emit syncFailed(tr("Sync is disabled. Enable it in Settings > Sync."));
        return;
    }
    const QString validation = config.validationError();
    if (!validation.isEmpty()) {
        emit syncFailed(validation);
        return;
    }
    if (config.backend == Backend::OneDrive
        && !OneDriveAuth().loadTokens(profileKey(config))) {
        emit syncFailed(tr("Not signed in to OneDrive. Use \"Sign In\" in Settings > Sync."));
        return;
    }

    m_running = true;
    m_lastError.clear();
    m_lastProgress.clear();

    auto* run = new SyncRun(config, busyBundlePaths.isEmpty()
                                ? collectBusyBundlePaths() : busyBundlePaths);
    m_run = run;

    QThread* thread = new QThread(this);
    run->moveToThread(thread);

    connect(thread, &QThread::started, run, &SyncRun::start);
    connect(run, &SyncRun::deviceCodeSignal, this, &SyncService::onDeviceCode);
    connect(run, &SyncRun::progressChanged, this, &SyncService::onWorkerProgress);
    connect(run, &SyncRun::finished, this, &SyncService::onWorkerFinished);
    connect(run, &SyncRun::failed, this, &SyncService::onWorkerFailed);
    connect(run, &SyncRun::finished, thread, &QThread::quit);
    connect(run, &SyncRun::failed, thread, &QThread::quit);
    connect(thread, &QThread::finished, run, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);

    thread->setObjectName(QStringLiteral("SpeedyNoteSync"));
    thread->start();
    emit syncStarted();
}

void SyncService::cancel()
{
    if (m_run) {
        m_run->cancelFlag()->store(true);
    }
}

void SyncService::onWorkerProgress(const QString& message)
{
    m_lastProgress = message;
    emit syncProgress(message);
}

void SyncService::onWorkerFinished(const SyncStats& stats)
{
    m_lastStats = stats;

    // Register notebooks that appeared locally (new downloads and conflict
    // copies) with the library so they show up in the launcher. This has to
    // happen on the main thread: NotebookLibrary owns timers and is queried by
    // the UI.
    bool addedAny = false;
    NotebookLibrary* library = NotebookLibrary::instance();
    for (const QString& bundlePath : stats.addedLocalBundles) {
        if (bundlePath.isEmpty() || !QDir(bundlePath).exists()) {
            continue;
        }
        library->addToRecent(bundlePath);
        addedAny = true;
    }
    if (addedAny) {
        emit libraryChanged();
    }

    finishRun();
    emit syncFinished(m_lastStats);
}

void SyncService::onWorkerFailed(const QString& error)
{
    m_lastError = error;
    finishRun();
    emit syncFailed(error);
}

void SyncService::finishRun()
{
    m_running = false;
    m_run = nullptr;   // the thread deletes it
}

bool SyncService::resetSyncHistory(QString* error)
{
    if (m_running) {
        if (error) *error = tr("Cannot reset while a sync is running.");
        return false;
    }
    const Config config = loadConfig();
    SyncStateStore store(profileKey(config));
    if (!QFile::exists(store.filePath())) {
        return true;   // nothing recorded
    }
    if (!QFile::remove(store.filePath())) {
        if (error) *error = tr("Cannot delete %1").arg(store.filePath());
        return false;
    }
    return true;
}

} // namespace Sync

#include "SyncService.moc"
