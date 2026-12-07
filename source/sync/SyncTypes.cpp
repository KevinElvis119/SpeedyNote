#include "SyncTypes.h"

#include "../platform/DocumentsDirectory.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace SyncTypes {

void SyncStats::addMessage(const QString& line)
{
    // Keep the log bounded: a first sync of a large library can touch thousands
    // of files, and the UI only ever shows the tail.
    if (messages.size() < 200) {
        messages.append(line);
    }
}

bool SyncStats::hasChanges() const
{
    return filesUploaded > 0 || filesDownloaded > 0
        || filesDeletedLocal > 0 || filesDeletedRemote > 0
        || bundlesUploaded > 0 || bundlesDownloaded > 0;
}

QString SyncStats::summary() const
{
    return QStringLiteral(
        "files up %1 / down %2, deleted %3 local / %4 remote, "
        "bundles up %5 / down %6, conflicts %7, errors %8")
        .arg(filesUploaded).arg(filesDownloaded)
        .arg(filesDeletedLocal).arg(filesDeletedRemote)
        .arg(bundlesUploaded).arg(bundlesDownloaded)
        .arg(conflicts).arg(errors);
}

QString hashFile(const QString& absolutePath)
{
    QFile file(absolutePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QCryptographicHash hasher(QCryptographicHash::Sha1);
    if (!hasher.addData(&file)) {
        return QString();
    }
    return QString::fromLatin1(hasher.result().toHex());
}

bool isExcludedPath(const QString& relativePath, bool skipPdfs)
{
    // Scratch artifacts a crashed save can leave behind (QSaveFile temporaries).
    if (relativePath.endsWith(QLatin1String(".tmp"), Qt::CaseInsensitive)) {
        return true;
    }
    // OS bookkeeping files that some filesystems drop into directories.
    const QString fileName = relativePath.section(QLatin1Char('/'), -1);
    if (fileName == QLatin1String(".DS_Store")
        || fileName.startsWith(QLatin1String(".~"))
        || fileName.compare(QLatin1String("Thumbs.db"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (skipPdfs) {
        if (relativePath.startsWith(QLatin1String("pdfs/"))
            || relativePath.startsWith(QLatin1String("embedded/"))) {
            return true;
        }
    }
    return false;
}

bool scanBundle(const QString& bundlePath, bool skipPdfs,
                QHash<QString, LocalEntry>* out)
{
    if (!out) {
        return false;
    }
    QDir root(bundlePath);
    if (!root.exists()) {
        return false;
    }

    QDirIterator it(bundlePath, QDir::Files | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString absolute = it.next();
        const QFileInfo info = it.fileInfo();
        // Symlinks are not part of the bundle format and would make the remote
        // (which has no symlinks) disagree forever.
        if (info.isSymLink()) {
            continue;
        }
        QString relative = root.relativeFilePath(absolute);
        relative.replace(QLatin1Char('\\'), QLatin1Char('/'));
        if (isExcludedPath(relative, skipPdfs)) {
            continue;
        }
        LocalEntry entry;
        entry.relativePath = relative;
        entry.size = info.size();
        entry.modified = info.lastModified();
        entry.hash = hashFile(absolute);
        if (entry.hash.isEmpty()) {
            // Unreadable right now (locked, permissions): treat as absent so a
            // transient failure cannot look like a deletion and erase the
            // remote copy.
            continue;
        }
        out->insert(relative, entry);
    }
    return true;
}

QString peekNotebookId(const QString& bundlePath)
{
    QFile file(QDir(bundlePath).absoluteFilePath(QStringLiteral("document.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return QString();
    }
    return doc.object().value(QStringLiteral("notebook_id")).toString();
}

QString uniqueBundleName(const QString& parentDir, const QString& baseName)
{
    QDir dir(parentDir);
    QString name = baseName;
    int counter = 1;
    while (dir.exists(name) && counter <= 1000) {
        name = QStringLiteral("%1 (%2)").arg(baseName).arg(counter++);
    }
    return name;
}

QStringList notebookRoots()
{
    QStringList roots;
    auto add = [&roots](const QString& path) {
        if (path.isEmpty()) {
            return;
        }
        const QString clean = QDir::cleanPath(path);
        if (!roots.contains(clean)) {
            roots.append(clean);
        }
    };

    // Android/iOS keep notebooks in app-private storage (the user cannot reach
    // Documents there, and SAF paths cannot be used as a sync root).
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    add(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/notebooks"));
#else
    add(PlatformPaths::notebooksDirectory());
#endif

    // The import path on mobile, and a fallback everywhere else. Harmless when
    // the directory does not exist.
    add(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/notebooks"));

    return roots;
}

QStringList bundlesUnder(const QString& root)
{
    QStringList names;
    QDir dir(root);
    if (!dir.exists()) {
        return names;
    }
    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.snb")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo& info : entries) {
        names.append(info.fileName());
    }
    names.sort();
    return names;
}

} // namespace SyncTypes
