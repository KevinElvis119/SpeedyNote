#include "SyncEngine.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QSet>

namespace Sync {

namespace {

bool remoteEntryChanged(const SyncTypes::RemoteEntry& remote,
                        const SyncTypes::BaselineEntry& baseline)
{
    if (!remote.etag.isEmpty() && !baseline.etag.isEmpty()) {
        return remote.etag != baseline.etag;
    }
    // Servers are allowed to omit ETags. Size is a weaker but still useful
    // fingerprint; when neither is available we must assume "changed", because
    // assuming "unchanged" would silently keep a stale file forever.
    if (remote.size >= 0 && baseline.size > 0) {
        return remote.size != baseline.size;
    }
    return true;
}

QString joinRemote(const QString& dir, const QString& relative)
{
    if (dir.isEmpty()) {
        return relative;
    }
    return dir + QLatin1Char('/') + relative;
}

/// Parent directory of a remote path, "" when the path is at the sync root.
///
/// QFileInfo(...).path() is not usable here: for "Note.snb" it returns ".",
/// which would upload conflict copies to "./Note (conflict ...).snb" -- a path
/// some servers normalise and others reject.
QString remoteParentDir(const QString& remotePath)
{
    const int slash = remotePath.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? remotePath.left(slash) : QString();
}

} // namespace

SyncEngine::SyncEngine(SyncBackend* backend, SyncStateStore* state,
                       const SyncOptions& options)
    : m_backend(backend), m_state(state), m_options(options)
{
}

QHash<QString, SyncTypes::RemoteEntry> SyncEngine::scanRemoteBundle(
    const QString& remoteBundlePath, bool* exists, QString* error) const
{
    QHash<QString, SyncTypes::RemoteEntry> out;
    if (exists) *exists = false;

    QVector<SyncTypes::RemoteEntry> entries;
    QString listError;
    if (!m_backend->listDirectory(remoteBundlePath, exists, &entries, &listError)) {
        if (error) *error = listError;
        return out;
    }
    if (exists && !*exists) {
        return out;
    }

    const QString prefix = remoteBundlePath + QLatin1Char('/');
    for (SyncTypes::RemoteEntry entry : entries) {
        QString relative = entry.relativePath;
        if (relative.startsWith(prefix)) {
            relative = relative.mid(prefix.size());
        } else if (relative == remoteBundlePath) {
            continue;
        } else {
            // Backend listed the directory itself or an unexpected path.
            while (relative.startsWith(QLatin1Char('/'))) {
                relative.remove(0, 1);
            }
        }
        if (relative.isEmpty() || SyncTypes::isExcludedPath(relative, m_options.skipPdfs)) {
            continue;
        }
        entry.relativePath = relative;
        out.insert(relative, entry);
    }
    return out;
}

QString SyncEngine::conflictCopyName(const QString& bundleName) const
{
    QString base = bundleName;
    if (base.endsWith(QLatin1String(".snb"), Qt::CaseInsensitive)) {
        base.chop(4);
    }
    const QString stamp = QDateTime::currentDateTime()
                              .toString(QStringLiteral("yyyy-MM-dd HHmm"));
    return QStringLiteral("%1 (conflict %2 %3).snb")
        .arg(base, m_state->deviceId(), stamp);
}

bool SyncEngine::uploadBundle(const QString& localBundleDir,
                              const QString& remoteBundlePath,
                              SyncStats* stats, QString* error)
{
    QHash<QString, SyncTypes::LocalEntry> local;
    if (!SyncTypes::scanBundle(localBundleDir, m_options.skipPdfs, &local)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localBundleDir);
        return false;
    }
    if (local.isEmpty()) {
        if (error) *error = QStringLiteral("Notebook %1 has no files to upload")
                                .arg(localBundleDir);
        return false;
    }

    if (!m_options.dryRun
        && !m_backend->makeDirectory(remoteBundlePath, error)) {
        return false;
    }

    QStringList names = local.keys();
    names.sort();
    // Manifest last, mirroring downloadBundle: a notebook with pages but no
    // manifest is obviously incomplete, while a manifest with missing pages
    // would look loadable and then lose those pages on the next merge.
    if (names.removeAll(QStringLiteral("document.json")) > 0) {
        names.append(QStringLiteral("document.json"));
    }
    for (const QString& relative : names) {
        if (m_options.dryRun) {
            stats->filesUploaded++;
            stats->bytesUploaded += local.value(relative).size;
            stats->addMessage(QStringLiteral("[dry run] upload %1").arg(relative));
            continue;
        }
        const QString localAbs = localBundleDir + QLatin1Char('/') + relative;
        QString etag;
        QString uploadError;
        if (!m_backend->uploadFile(localAbs, joinRemote(remoteBundlePath, relative),
                                   &etag, &uploadError)) {
            if (error) *error = uploadError;
            return false;
        }
        stats->filesUploaded++;
        stats->bytesUploaded += local.value(relative).size;
    }
    return true;
}

bool SyncEngine::downloadBundle(const QString& remoteBundlePath,
                                const QString& localBundleDir,
                                SyncStats* stats, QString* error)
{
    bool remoteExists = false;
    QString scanError;
    const auto remote = scanRemoteBundle(remoteBundlePath, &remoteExists, &scanError);
    if (!remoteExists) {
        if (error) *error = scanError.isEmpty()
            ? QStringLiteral("Remote notebook %1 disappeared").arg(remoteBundlePath)
            : scanError;
        return false;
    }
    if (remote.isEmpty()) {
        if (error) *error = QStringLiteral("Remote notebook %1 is empty").arg(remoteBundlePath);
        return false;
    }

    if (!m_options.dryRun && !QDir().mkpath(localBundleDir)) {
        if (error) *error = QStringLiteral("Cannot create %1").arg(localBundleDir);
        return false;
    }

    QStringList names = remote.keys();
    names.sort();
    // document.json last: the bundle is not loadable until its manifest is
    // there, so a partial download can never look like a complete notebook.
    if (names.removeAll(QStringLiteral("document.json")) > 0) {
        names.append(QStringLiteral("document.json"));
    }

    for (const QString& relative : names) {
        if (m_options.dryRun) {
            stats->filesDownloaded++;
            stats->bytesDownloaded += qMax<qint64>(0, remote.value(relative).size);
            stats->addMessage(QStringLiteral("[dry run] download %1").arg(relative));
            continue;
        }
        const QString localAbs = localBundleDir + QLatin1Char('/') + relative;
        QString downloadError;
        if (!m_backend->downloadFile(joinRemote(remoteBundlePath, relative),
                                     localAbs, &downloadError)) {
            if (error) *error = downloadError;
            return false;
        }
        stats->filesDownloaded++;
        stats->bytesDownloaded += qMax<qint64>(0, remote.value(relative).size);
    }
    return true;
}

bool SyncEngine::resolveConflict(const QString& localBundleDir,
                                 const QString& remoteBundlePath,
                                 SyncStats* stats, QString* error)
{
    // The policy in one sentence: keep both versions, let the remote win the
    // primary name so every device converges, and push the preserved copy so
    // the other device receives it on its next sync.
    const QString bundleName = QFileInfo(localBundleDir).fileName();
    const QString parentDir = QFileInfo(localBundleDir).absolutePath();
    const QString conflictName = SyncTypes::uniqueBundleName(
        parentDir, conflictCopyName(bundleName));
    const QString conflictDir = parentDir + QLatin1Char('/') + conflictName;

    if (m_options.dryRun) {
        stats->conflicts++;
        stats->addMessage(QStringLiteral("[dry run] conflict in %1: would keep local as %2")
                              .arg(bundleName, conflictName));
        return true;
    }

    // 1. Move the local version aside. A rename is atomic and free compared to
    //    copying a multi-megabyte bundle.
    if (!QDir().rename(localBundleDir, conflictDir)) {
        if (error) *error = QStringLiteral("Cannot preserve the local copy of %1")
                                .arg(bundleName);
        return false;
    }

    // 2. Replace the primary with the remote version.
    QString downloadError;
    if (!downloadBundle(remoteBundlePath, localBundleDir, stats, &downloadError)) {
        // Roll back rather than leave the user with no notebook at all.
        QDir(localBundleDir).removeRecursively();
        QDir().rename(conflictDir, localBundleDir);
        if (error) *error = downloadError;
        return false;
    }

    // 3. Record the new common ancestor for the primary. Without this the next
    //    run would see the same two "changes" again and produce a conflict copy
    //    on every sync.
    if (!recordBaseline(bundleName, localBundleDir, remoteBundlePath, stats, error)) {
        return false;
    }

    // 4. Publish the preserved copy so other devices see it too. A failure here
    //    is reported but does not undo the resolution: the notebook is safe
    //    locally and the copy will be uploaded by a later sync because the
    //    remote is missing it while the local file exists.
    QString uploadError;
    const QString remoteConflictPath = joinRemote(
        remoteParentDir(remoteBundlePath), conflictName);
    if (!uploadBundle(conflictDir, remoteConflictPath, stats, &uploadError)) {
        stats->addMessage(QStringLiteral("Conflict copy will be uploaded next time: %1")
                              .arg(uploadError));
    } else {
        QString conflictBaselineError;
        if (!recordBaseline(conflictName, conflictDir, remoteConflictPath,
                            stats, &conflictBaselineError)) {
            stats->addMessage(conflictBaselineError);
        }
    }

    stats->conflicts++;
    stats->addedLocalBundles.append(conflictDir);
    stats->addMessage(QStringLiteral("Conflicting edits in %1: kept the other device's "
                                     "version and preserved this one as %2")
                          .arg(bundleName, conflictName));
    return true;
}

bool SyncEngine::mergeBundle(const QString& localBundleDir,
                             const QString& remoteBundlePath,
                             SyncStats* stats, QString* error)
{
    const QString bundleName = QFileInfo(localBundleDir).fileName();

    QHash<QString, SyncTypes::LocalEntry> local;
    if (!SyncTypes::scanBundle(localBundleDir, m_options.skipPdfs, &local)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localBundleDir);
        return false;
    }

    bool remoteExists = false;
    QString scanError;
    const QHash<QString, SyncTypes::RemoteEntry> remote =
        scanRemoteBundle(remoteBundlePath, &remoteExists, &scanError);
    if (!remoteExists) {
        // Listed as a directory a moment ago but now gone: treat as remote
        // deletion rather than merging against nothing.
        if (!local.isEmpty()) {
            return uploadBundle(localBundleDir, remoteBundlePath, stats, error);
        }
        if (error) *error = scanError;
        return false;
    }

    const SyncStateStore::BundleState baseline = m_state->bundle(bundleName);
    const bool haveBaseline = !baseline.isEmpty();

    // ---- Manifest-level arbitration -------------------------------------
    if (haveBaseline) {
        const QString localManifestHash = local.value(QStringLiteral("document.json")).hash;
        const QString remoteManifestEtag = remote.value(QStringLiteral("document.json")).etag;
        const bool localManifestChanged = !localManifestHash.isEmpty()
            && localManifestHash != baseline.manifestHash;
        const bool remoteManifestChanged = !remoteManifestEtag.isEmpty()
            && remoteManifestEtag != baseline.manifestEtag;

        if (localManifestChanged && remoteManifestChanged) {
            return resolveConflict(localBundleDir, remoteBundlePath, stats, error);
        }
    } else if (!local.isEmpty() && !remote.isEmpty()) {
        // First sync of this notebook on both sides at once. Identical content
        // can only be proven when the backend's ETag is a content hash
        // (LocalFolderBackend); otherwise assume they differ.
        const QString localManifestHash = local.value(QStringLiteral("document.json")).hash;
        const QString remoteManifestEtag = remote.value(QStringLiteral("document.json")).etag;
        const bool identical = !localManifestHash.isEmpty()
            && !remoteManifestEtag.isEmpty()
            && localManifestHash == remoteManifestEtag;
        if (!identical) {
            return resolveConflict(localBundleDir, remoteBundlePath, stats, error);
        }
    }

    // ---- Per-file three-way merge ---------------------------------------
    QSet<QString> allPaths;
    for (auto it = local.constBegin(); it != local.constEnd(); ++it) allPaths.insert(it.key());
    for (auto it = remote.constBegin(); it != remote.constEnd(); ++it) allPaths.insert(it.key());
    for (auto it = baseline.files.constBegin(); it != baseline.files.constEnd(); ++it) {
        allPaths.insert(it.key());
    }

    QStringList sorted = allPaths.values();
    sorted.sort();

    for (const QString& relative : sorted) {
        const auto localIt = local.constFind(relative);
        const auto remoteIt = remote.constFind(relative);
        const auto baseIt = baseline.files.constFind(relative);

        const bool hasLocal = localIt != local.constEnd();
        const bool hasRemote = remoteIt != remote.constEnd();
        const bool hasBase = baseIt != baseline.files.constEnd();

        const QString localAbs = localBundleDir + QLatin1Char('/') + relative;
        const QString remoteAbs = joinRemote(remoteBundlePath, relative);

        auto upload = [&](const QString& reason) -> bool {
            if (m_options.dryRun) {
                stats->filesUploaded++;
                stats->bytesUploaded += localIt->size;
                stats->addMessage(QStringLiteral("[dry run] upload %1 (%2)")
                                      .arg(relative, reason));
                return true;
            }
            QString etag;
            QString uploadError;
            if (!m_backend->uploadFile(localAbs, remoteAbs, &etag, &uploadError)) {
                if (error) *error = uploadError;
                return false;
            }
            stats->filesUploaded++;
            stats->bytesUploaded += localIt->size;
            return true;
        };
        auto download = [&](const QString& reason) -> bool {
            if (m_options.dryRun) {
                stats->filesDownloaded++;
                stats->bytesDownloaded += qMax<qint64>(0, remoteIt->size);
                stats->addMessage(QStringLiteral("[dry run] download %1 (%2)")
                                      .arg(relative, reason));
                return true;
            }
            QString downloadError;
            if (!m_backend->downloadFile(remoteAbs, localAbs, &downloadError)) {
                if (error) *error = downloadError;
                return false;
            }
            stats->filesDownloaded++;
            stats->bytesDownloaded += qMax<qint64>(0, remoteIt->size);
            return true;
        };

        bool localChanged = false;
        bool remoteChanged = false;
        if (hasBase) {
            localChanged = hasLocal ? (localIt->hash != baseIt->hash) : true;
            remoteChanged = hasRemote
                ? remoteEntryChanged(*remoteIt, *baseIt)
                : true;
        }

        if (hasLocal && hasRemote) {
            if (!hasBase) {
                // Both sides created this path independently.
                if (!localIt->hash.isEmpty() && localIt->hash == remoteIt->etag) {
                    continue;   // same bytes, no work
                }
                stats->conflicts++;
                stats->addMessage(QStringLiteral("Both sides added %1; keeping the local copy")
                                      .arg(relative));
                if (!upload(QStringLiteral("both added"))) return false;
            } else if (!localChanged && !remoteChanged) {
                continue;
            } else if (localChanged && !remoteChanged) {
                if (!upload(QStringLiteral("local edit"))) return false;
            } else if (!localChanged && remoteChanged) {
                if (!download(QStringLiteral("remote edit"))) return false;
            } else {
                // Manifest arbitration already caught the bundle-level
                // conflict; reaching here means a page changed while the
                // manifest did not (unusual). Keep local, report it.
                stats->conflicts++;
                stats->addMessage(QStringLiteral("Both sides edited %1; keeping the local copy")
                                      .arg(relative));
                if (!upload(QStringLiteral("both edited"))) return false;
            }
        } else if (hasLocal && !hasRemote) {
            if (hasBase && !localChanged) {
                if (m_options.dryRun) {
                    stats->filesDeletedLocal++;
                    stats->addMessage(QStringLiteral("[dry run] delete local %1").arg(relative));
                } else if (!QFile::remove(localAbs)) {
                    if (error) *error = QStringLiteral("Cannot delete %1").arg(localAbs);
                    return false;
                } else {
                    stats->filesDeletedLocal++;
                }
            } else {
                if (!upload(hasBase ? QStringLiteral("resurrect after remote delete")
                                    : QStringLiteral("new local file"))) {
                    return false;
                }
            }
        } else if (!hasLocal && hasRemote) {
            if (hasBase && !remoteChanged) {
                if (m_options.dryRun) {
                    stats->filesDeletedRemote++;
                    stats->addMessage(QStringLiteral("[dry run] delete remote %1").arg(relative));
                } else {
                    QString deleteError;
                    if (!m_backend->removeFile(remoteAbs, &deleteError)) {
                        if (error) *error = deleteError;
                        return false;
                    }
                    stats->filesDeletedRemote++;
                }
            } else {
                if (!download(hasBase ? QStringLiteral("resurrect after local delete")
                                      : QStringLiteral("new remote file"))) {
                    return false;
                }
            }
        }
        // Neither side has it: nothing to do; recordBaseline() drops the entry.
    }

    return recordBaseline(bundleName, localBundleDir, remoteBundlePath, stats, error);
}

bool SyncEngine::recordBaseline(const QString& bundleName,
                                const QString& localBundleDir,
                                const QString& remoteBundlePath,
                                SyncStats* stats, QString* error)
{
    Q_UNUSED(stats)

    // A dry run reports what it would do and must leave the recorded baseline
    // alone; otherwise the next real run would think everything already agreed.
    if (m_options.dryRun) {
        return true;
    }

    QHash<QString, SyncTypes::LocalEntry> local;
    if (!SyncTypes::scanBundle(localBundleDir, m_options.skipPdfs, &local)) {
        if (error) *error = QStringLiteral("Cannot read %1").arg(localBundleDir);
        return false;
    }

    bool remoteExists = false;
    QString scanError;
    const QHash<QString, SyncTypes::RemoteEntry> remote =
        scanRemoteBundle(remoteBundlePath, &remoteExists, &scanError);

    SyncStateStore::BundleState state;
    state.notebookId = SyncTypes::peekNotebookId(localBundleDir);
    state.manifestHash = local.value(QStringLiteral("document.json")).hash;
    state.manifestEtag = remote.value(QStringLiteral("document.json")).etag;

    const SyncStateStore::BundleState previous = m_state->bundle(bundleName);

    for (auto it = local.constBegin(); it != local.constEnd(); ++it) {
        const auto remoteIt = remote.constFind(it.key());
        if (remoteIt == remote.constEnd()) {
            // Unresolved (one side only, e.g. this sync errored on it): keep the
            // previous baseline so the next run still sees it as changed.
            const auto previousIt = previous.files.constFind(it.key());
            if (previousIt != previous.files.constEnd()) {
                state.files.insert(it.key(), previousIt.value());
            }
            continue;
        }
        SyncTypes::BaselineEntry entry;
        entry.size = it->size;
        entry.hash = it->hash;
        entry.etag = remoteIt->etag;
        state.files.insert(it.key(), entry);
    }

    // Remote-only leftovers (download failed) also keep their old baseline.
    for (auto it = remote.constBegin(); it != remote.constEnd(); ++it) {
        if (local.contains(it.key())) {
            continue;
        }
        const auto previousIt = previous.files.constFind(it.key());
        if (previousIt != previous.files.constEnd()) {
            state.files.insert(it.key(), previousIt.value());
        }
    }

    m_state->setBundle(bundleName, state);
    if (!m_state->save(error)) {
        return false;
    }
    return true;
}

bool SyncEngine::syncBundle(const QString& localBundleDir,
                            const QString& remoteBundlePath,
                            SyncStats* stats, QString* error)
{
    const QString bundleName = QFileInfo(localBundleDir).fileName();
    const bool remoteExistsByBaseline = !m_state->bundle(bundleName).isEmpty();
    Q_UNUSED(remoteExistsByBaseline)

    bool remoteExists = false;
    QString scanError;
    scanRemoteBundle(remoteBundlePath, &remoteExists, &scanError);

    if (!remoteExists) {
        if (!uploadBundle(localBundleDir, remoteBundlePath, stats, error)) {
            return false;
        }
        return recordBaseline(bundleName, localBundleDir, remoteBundlePath, stats, error);
    }
    return mergeBundle(localBundleDir, remoteBundlePath, stats, error);
}

SyncStats SyncEngine::syncAll(const QString& localRoot, const QString& remoteRoot,
                              const std::function<void(const QString&)>& progress,
                              const std::function<bool()>& isCancelled,
                              const QSet<QString>& busyPaths)
{
    SyncStats stats;

    if (!QDir(localRoot).exists()) {
        stats.errors++;
        stats.addMessage(QStringLiteral("Local notebook folder does not exist: %1").arg(localRoot));
        return stats;
    }

    // --- Discover both sides ------------------------------------------------
    QMap<QString, QString> localBundles;   // bundle name -> absolute dir
    for (const QString& name : SyncTypes::bundlesUnder(localRoot)) {
        localBundles.insert(name, localRoot + QLatin1Char('/') + name);
    }

    bool remoteRootExists = false;
    QStringList remoteNames;
    QString listError;
    if (!m_backend->listSubdirectories(remoteRoot, &remoteRootExists, &remoteNames, &listError)) {
        stats.errors++;
        stats.addMessage(listError.isEmpty()
                             ? QStringLiteral("Cannot list the remote folder")
                             : listError);
        return stats;
    }
    QSet<QString> remoteBundles;
    for (const QString& name : remoteNames) {
        if (name.endsWith(QLatin1String(".snb"), Qt::CaseInsensitive)) {
            remoteBundles.insert(name);
        }
    }

    QSet<QString> allNames;
    for (auto it = localBundles.constBegin(); it != localBundles.constEnd(); ++it) {
        allNames.insert(it.key());
    }
    for (const QString& name : remoteBundles) {
        allNames.insert(name);
    }
    for (const QString& name : m_state->bundleNames()) {
        allNames.insert(name);
    }

    QStringList names = allNames.values();
    names.sort();

    int index = 0;
    for (const QString& name : names) {
        if (isCancelled && isCancelled()) {
            stats.cancelled = true;
            stats.addMessage(QStringLiteral("Sync cancelled"));
            break;
        }
        ++index;
        stats.bundlesConsidered++;

        const QString localDir = localBundles.value(name);
        const bool localExists = !localDir.isEmpty();
        const bool remoteExists = remoteBundles.contains(name);
        const QString remoteDir = joinRemote(remoteRoot, name);
        const bool hadBaseline = !m_state->bundle(name).isEmpty();

        if (progress) {
            progress(QStringLiteral("Syncing %1 (%2/%3)").arg(name).arg(index).arg(names.size()));
        }

        if (localExists) {
            const QString canonical = QFileInfo(localDir).canonicalFilePath();
            if (busyPaths.contains(localDir)
                || (!canonical.isEmpty() && busyPaths.contains(canonical))) {
                stats.skippedBundles.append(name);
                stats.addMessage(QStringLiteral("%1 is open in the editor; skipped this run")
                                     .arg(name));
                continue;
            }
        }

        if (localExists && remoteExists) {
            QString mergeError;
            if (!mergeBundle(localDir, remoteDir, &stats, &mergeError)) {
                stats.errors++;
                stats.addMessage(QStringLiteral("%1: %2").arg(name, mergeError));
            }
        } else if (localExists) {
            if (hadBaseline) {
                // The other device deleted this notebook.
                if (m_options.dryRun) {
                    stats.filesDeletedLocal++;
                    stats.addMessage(QStringLiteral("[dry run] delete local notebook %1").arg(name));
                    continue;
                }
                if (QDir(localDir).removeRecursively()) {
                    stats.filesDeletedLocal++;
                    m_state->removeBundle(name);
                    stats.addMessage(QStringLiteral("Deleted %1 locally (removed on another device)")
                                         .arg(name));
                } else {
                    stats.errors++;
                    stats.addMessage(QStringLiteral("Cannot delete %1").arg(localDir));
                }
            } else {
                QString uploadError;
                if (!uploadBundle(localDir, remoteDir, &stats, &uploadError)) {
                    stats.errors++;
                    stats.addMessage(QStringLiteral("%1: %2").arg(name, uploadError));
                } else {
                    stats.bundlesUploaded++;
                    QString baselineError;
                    if (!recordBaseline(name, localDir, remoteDir, &stats, &baselineError)) {
                        stats.errors++;
                        stats.addMessage(QStringLiteral("%1: %2").arg(name, baselineError));
                    }
                }
            }
        } else if (remoteExists) {
            if (hadBaseline) {
                // This device deleted the notebook.
                if (m_options.dryRun) {
                    stats.filesDeletedRemote++;
                    stats.addMessage(QStringLiteral("[dry run] delete remote notebook %1").arg(name));
                    continue;
                }
                QString deleteError;
                if (m_backend->removeDirectory(remoteDir, &deleteError)) {
                    stats.filesDeletedRemote++;
                    m_state->removeBundle(name);
                    stats.addMessage(QStringLiteral("Deleted %1 on the server (removed here)")
                                         .arg(name));
                } else {
                    stats.errors++;
                    stats.addMessage(QStringLiteral("%1: %2").arg(name, deleteError));
                }
            } else {
                const QString newLocalDir = localRoot + QLatin1Char('/') + name;
                QString downloadError;
                if (!downloadBundle(remoteDir, newLocalDir, &stats, &downloadError)) {
                    stats.errors++;
                    stats.addMessage(QStringLiteral("%1: %2").arg(name, downloadError));
                    QDir(newLocalDir).removeRecursively();   // do not leave a partial notebook
                } else {
                    stats.bundlesDownloaded++;
                    stats.addedLocalBundles.append(newLocalDir);
                    QString baselineError;
                    if (!recordBaseline(name, newLocalDir, remoteDir, &stats, &baselineError)) {
                        stats.errors++;
                        stats.addMessage(QStringLiteral("%1: %2").arg(name, baselineError));
                    }
                }
            }
        } else {
            // Gone from both sides: forget the baseline instead of resurrecting.
            m_state->removeBundle(name);
        }
    }

    QString saveError;
    if (!m_state->save(&saveError)) {
        stats.errors++;
        stats.addMessage(saveError);
    }
    return stats;
}

} // namespace Sync
