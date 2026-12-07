#include "SyncService.h"

#include "LocalFolderBackend.h"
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
    return backend == SyncService::Backend::WebDav
        ? QStringLiteral("webdav") : QStringLiteral("folder");
}

SyncService::Backend backendFromString(const QString& value)
{
    return value == QLatin1String("folder")
        ? SyncService::Backend::Folder : SyncService::Backend::WebDav;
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

        SyncEngine engine(m_backend, m_state, m_options);
        const std::function<void(const QString&)> progress =
            [this](const QString& message) { emit progressChanged(message); };
        const std::function<bool()> isCancelled = [this]() {
            return m_cancel->load();
        };

        const SyncStats stats = engine.syncAll(m_localRoot, m_remoteRoot,
                                               progress, isCancelled, m_busySet);
        emit finished(stats);
    }

signals:
    void progressChanged(const QString& message);
    void finished(const Sync::SyncStats& stats);
    void failed(const QString& error);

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

    SyncService::Config m_config;
    QStringList m_busyPaths;
    QSet<QString> m_busySet;
    QString m_localRoot;
    QString m_remoteRoot;
    SyncOptions m_options;
    SyncBackend* m_backend = nullptr;
    SyncStateStore* m_state = nullptr;
    std::shared_ptr<std::atomic_bool> m_cancel = std::make_shared<std::atomic_bool>(false);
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
    } else {
        if (folderPath.trimmed().isEmpty()) {
            return tr("Choose a folder to sync with.");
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

    m_running = true;
    m_lastError.clear();
    m_lastProgress.clear();

    auto* run = new SyncRun(config, busyBundlePaths.isEmpty()
                                ? collectBusyBundlePaths() : busyBundlePaths);
    m_run = run;

    QThread* thread = new QThread(this);
    run->moveToThread(thread);

    connect(thread, &QThread::started, run, &SyncRun::start);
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
