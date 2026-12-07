#include "SyncStateStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

namespace Sync {

namespace {

constexpr int kStateVersion = 1;

QString safeProfileFileName(const QString& profileKey)
{
    const QByteArray digest = QCryptographicHash::hash(
        profileKey.toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    return QStringLiteral("sync_state_%1.json").arg(QString::fromLatin1(digest));
}

} // namespace

SyncStateStore::SyncStateStore(const QString& profileKey,
                               const QString& filePathOverride)
    : m_profileKey(profileKey)
{
    if (!filePathOverride.isEmpty()) {
        m_filePath = filePathOverride;
        QDir().mkpath(QFileInfo(m_filePath).absolutePath());
        return;
    }
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/sync");
    QDir().mkpath(dir);
    m_filePath = dir + QLatin1Char('/') + safeProfileFileName(profileKey);
}

bool SyncStateStore::load(QString* error)
{
    m_bundles.clear();

    QFile file(m_filePath);
    if (!file.exists()) {
        return true;    // first run for this profile
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read sync state %1").arg(m_filePath);
        return false;
    }
    const QByteArray raw = file.readAll();
    file.close();

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        // A corrupt baseline is recoverable -- treat it as "never synced" and
        // let the next sync rebuild it -- but say so, because the first sync
        // after that can produce conflict copies.
        if (error) {
            *error = QStringLiteral("Sync state was unreadable (%1); it will be rebuilt")
                         .arg(parseError.errorString());
        }
        return false;
    }

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("version")).toInt(0) > kStateVersion) {
        if (error) {
            *error = QStringLiteral("Sync state was written by a newer SpeedyNote");
        }
        return false;
    }
    m_deviceId = root.value(QStringLiteral("deviceId")).toString();

    const QJsonObject bundles = root.value(QStringLiteral("bundles")).toObject();
    for (auto it = bundles.begin(); it != bundles.end(); ++it) {
        const QJsonObject obj = it.value().toObject();
        BundleState state;
        state.notebookId = obj.value(QStringLiteral("notebookId")).toString();
        state.manifestHash = obj.value(QStringLiteral("manifestHash")).toString();
        state.manifestEtag = obj.value(QStringLiteral("manifestEtag")).toString();

        const QJsonObject files = obj.value(QStringLiteral("files")).toObject();
        for (auto f = files.begin(); f != files.end(); ++f) {
            const QJsonObject entry = f.value().toObject();
            SyncTypes::BaselineEntry baseline;
            baseline.size = static_cast<qint64>(
                entry.value(QStringLiteral("size")).toDouble(0));
            baseline.hash = entry.value(QStringLiteral("hash")).toString();
            baseline.etag = entry.value(QStringLiteral("etag")).toString();
            state.files.insert(f.key(), baseline);
        }
        m_bundles.insert(it.key(), state);
    }
    return true;
}

bool SyncStateStore::save(QString* error)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), kStateVersion);
    root.insert(QStringLiteral("profile"), m_profileKey);
    root.insert(QStringLiteral("deviceId"), deviceId());

    QJsonObject bundles;
    for (auto it = m_bundles.begin(); it != m_bundles.end(); ++it) {
        const BundleState& state = it.value();
        QJsonObject obj;
        obj.insert(QStringLiteral("notebookId"), state.notebookId);
        obj.insert(QStringLiteral("manifestHash"), state.manifestHash);
        obj.insert(QStringLiteral("manifestEtag"), state.manifestEtag);

        QJsonObject files;
        for (auto f = state.files.begin(); f != state.files.end(); ++f) {
            QJsonObject entry;
            entry.insert(QStringLiteral("size"), static_cast<double>(f.value().size));
            entry.insert(QStringLiteral("hash"), f.value().hash);
            entry.insert(QStringLiteral("etag"), f.value().etag);
            files.insert(f.key(), entry);
        }
        obj.insert(QStringLiteral("files"), files);
        bundles.insert(it.key(), obj);
    }
    root.insert(QStringLiteral("bundles"), bundles);

    QDir().mkpath(QFileInfo(m_filePath).absolutePath());
    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write sync state %1").arg(m_filePath);
        return false;
    }
    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (file.write(data) != data.size() || !file.commit()) {
        if (error) *error = QStringLiteral("Cannot finalise sync state %1").arg(m_filePath);
        return false;
    }
    return true;
}

SyncStateStore::BundleState SyncStateStore::bundle(const QString& bundleName) const
{
    return m_bundles.value(bundleName);
}

void SyncStateStore::setBundle(const QString& bundleName, const BundleState& state)
{
    m_bundles.insert(bundleName, state);
}

void SyncStateStore::removeBundle(const QString& bundleName)
{
    m_bundles.remove(bundleName);
}

QStringList SyncStateStore::bundleNames() const
{
    QStringList names = m_bundles.keys();
    names.sort();
    return names;
}

QString SyncStateStore::deviceId() const
{
    if (m_deviceId.isEmpty()) {
        // Short and readable: this string ends up in conflict-copy names the
        // user has to read.
        m_deviceId = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    }
    return m_deviceId;
}

} // namespace Sync
