#include "LocalFolderBackend.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace Sync {

LocalFolderBackend::LocalFolderBackend(const QString& rootPath)
    : m_root(QDir::cleanPath(rootPath))
{
}

QString LocalFolderBackend::absoluteFor(const QString& remotePath) const
{
    QString path = remotePath;
    while (path.startsWith(QLatin1Char('/'))) {
        path.remove(0, 1);
    }
    return m_root + QLatin1Char('/') + path;
}

bool LocalFolderBackend::testConnection(QString* error)
{
    if (m_root.isEmpty()) {
        if (error) *error = QStringLiteral("No sync folder configured");
        return false;
    }
    QDir dir(m_root);
    if (!dir.exists() && !QDir().mkpath(m_root)) {
        if (error) *error = QStringLiteral("Cannot create or open the sync folder: %1").arg(m_root);
        return false;
    }
    if (!QFileInfo(m_root).isWritable()) {
        if (error) *error = QStringLiteral("The sync folder is not writable: %1").arg(m_root);
        return false;
    }
    return true;
}

bool LocalFolderBackend::listDirectory(const QString& dirPath, bool* exists,
                                       QVector<SyncTypes::RemoteEntry>* out,
                                       QString* error)
{
    if (exists) *exists = false;

    const QString absoluteDir = absoluteFor(dirPath);
    QDir dir(absoluteDir);
    if (!dir.exists()) {
        return true;    // "not there yet" is not an error
    }
    if (exists) *exists = true;

    if (!dir.isReadable()) {
        if (error) *error = QStringLiteral("Cannot read the sync folder: %1").arg(absoluteDir);
        return false;
    }

    QDirIterator it(absoluteDir, QDir::Files | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString absolute = it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink()) {
            continue;
        }
        QString relative = dir.relativeFilePath(absolute);
        relative.replace(QLatin1Char('\\'), QLatin1Char('/'));

        SyncTypes::RemoteEntry entry;
        entry.relativePath = relative;
        entry.size = info.size();
        entry.modified = info.lastModified();
        entry.etag = SyncTypes::hashFile(absolute);
        if (entry.etag.isEmpty()) {
            continue;   // unreadable: report as absent rather than as changed
        }
        if (out) out->append(entry);
    }
    return true;
}

bool LocalFolderBackend::listSubdirectories(const QString& dirPath, bool* exists,
                                            QStringList* names, QString* error)
{
    if (exists) *exists = false;
    if (names) names->clear();

    QDir dir(absoluteFor(dirPath));
    if (!dir.exists()) {
        return true;   // not there yet
    }
    if (exists) *exists = true;
    if (!dir.isReadable()) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(dir.absolutePath());
        return false;
    }
    if (names) {
        const QFileInfoList entries = dir.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo& info : entries) {
            names->append(info.fileName());
        }
        names->sort();
    }
    return true;
}

bool LocalFolderBackend::makeDirectory(const QString& dirPath, QString* error)
{
    const QString absolute = absoluteFor(dirPath);
    if (QDir().mkpath(absolute)) {
        return true;
    }
    if (error) *error = QStringLiteral("Cannot create folder: %1").arg(absolute);
    return false;
}

bool LocalFolderBackend::uploadFile(const QString& localAbsolute,
                                    const QString& remotePath,
                                    QString* etag, QString* error)
{
    const QString target = absoluteFor(remotePath);
    const QString parent = QFileInfo(target).absolutePath();
    if (!QDir().mkpath(parent)) {
        if (error) *error = QStringLiteral("Cannot create folder: %1").arg(parent);
        return false;
    }

    QFile source(localAbsolute);
    if (!source.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localAbsolute);
        return false;
    }

    // Same atomic-swap discipline the bundle writer uses: a reader on the other
    // side never sees a half-copied file.
    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write %1").arg(target);
        return false;
    }
    if (!source.isSequential() && source.size() > 0) {
        out.resize(source.size());
    }
    while (!source.atEnd()) {
        const QByteArray chunk = source.read(1 << 20);
        if (chunk.isEmpty() && source.error() != QFile::NoError) {
            out.cancelWriting();
            if (error) *error = QStringLiteral("Read error on %1").arg(localAbsolute);
            return false;
        }
        if (out.write(chunk) != chunk.size()) {
            out.cancelWriting();
            if (error) *error = QStringLiteral("Write error on %1").arg(target);
            return false;
        }
    }
    if (!out.commit()) {
        if (error) *error = QStringLiteral("Cannot finalise %1").arg(target);
        return false;
    }
    if (etag) *etag = SyncTypes::hashFile(target);
    return true;
}

bool LocalFolderBackend::downloadFile(const QString& remotePath,
                                      const QString& localAbsolute,
                                      QString* error)
{
    const QString source = absoluteFor(remotePath);
    if (!QFileInfo::exists(source)) {
        if (error) *error = QStringLiteral("Remote file disappeared: %1").arg(remotePath);
        return false;
    }
    const QString parent = QFileInfo(localAbsolute).absolutePath();
    if (!QDir().mkpath(parent)) {
        if (error) *error = QStringLiteral("Cannot create folder: %1").arg(parent);
        return false;
    }

    QFile in(source);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(source);
        return false;
    }
    QSaveFile out(localAbsolute);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write %1").arg(localAbsolute);
        return false;
    }
    while (!in.atEnd()) {
        const QByteArray chunk = in.read(1 << 20);
        if (chunk.isEmpty() && in.error() != QFile::NoError) {
            out.cancelWriting();
            if (error) *error = QStringLiteral("Read error on %1").arg(source);
            return false;
        }
        if (out.write(chunk) != chunk.size()) {
            out.cancelWriting();
            if (error) *error = QStringLiteral("Write error on %1").arg(localAbsolute);
            return false;
        }
    }
    if (!out.commit()) {
        if (error) *error = QStringLiteral("Cannot finalise %1").arg(localAbsolute);
        return false;
    }
    return true;
}

bool LocalFolderBackend::removeFile(const QString& remotePath, QString* error)
{
    const QString target = absoluteFor(remotePath);
    if (!QFileInfo::exists(target)) {
        return true;
    }
    if (QFile::remove(target)) {
        return true;
    }
    if (error) *error = QStringLiteral("Cannot delete %1").arg(target);
    return false;
}

bool LocalFolderBackend::removeDirectory(const QString& remotePath, QString* error)
{
    QDir dir(absoluteFor(remotePath));
    if (!dir.exists()) {
        return true;
    }
    if (dir.removeRecursively()) {
        return true;
    }
    if (error) *error = QStringLiteral("Cannot delete folder %1").arg(dir.absolutePath());
    return false;
}

} // namespace Sync
