#pragma once

// ============================================================================
// SyncBackend - the transport abstraction the sync engine talks to
// ============================================================================
// Everything here is deliberately synchronous and blocking: the engine runs on
// a worker thread, where a nested event loop around one network request is
// simpler to reason about (and to test) than a chain of callbacks that would
// have to encode the same compare/transfer state machine.
//
// Paths are always '/'-separated and *relative to the backend's configured
// root*, never absolute filesystem paths. The engine therefore does not care
// whether the far side is a WebDAV collection, a local folder mounted from a
// cloud client, or (later) Microsoft Graph.
// ============================================================================

#include "SyncTypes.h"

#include <QString>
#include <QVector>

namespace Sync {

class SyncBackend
{
public:
    virtual ~SyncBackend() = default;

    /// Short identifier used in status text and in the state file name.
    virtual QString name() const = 0;

    /// Verify credentials/reachability. Should be cheap (one PROPFIND/stat).
    virtual bool testConnection(QString* error) = 0;

    /// Recursively list @p dirPath.
    ///
    /// @param exists  set to false when the directory simply is not there yet
    ///                (an empty-but-existing directory must set it to true and
    ///                return an empty list), so callers can tell "not created"
    ///                apart from "transport failed".
    virtual bool listDirectory(const QString& dirPath, bool* exists,
                               QVector<SyncTypes::RemoteEntry>* out,
                               QString* error) = 0;

    /// List only the immediate children of @p dirPath (files and directories).
    /// Used to discover which notebooks exist on the remote without walking
    /// every notebook's page files.
    virtual bool listSubdirectories(const QString& dirPath, bool* exists,
                                    QStringList* names, QString* error) = 0;

    /// Create @p dirPath and any missing parents. Succeeds if it already exists.
    virtual bool makeDirectory(const QString& dirPath, QString* error) = 0;

    /// Upload a local file. @p etag receives the server's ETag when it returns
    /// one (may stay empty).
    virtual bool uploadFile(const QString& localAbsolute, const QString& remotePath,
                            QString* etag, QString* error) = 0;

    /// Download to @p localAbsolute, creating parent directories as needed.
    /// Implementations must write atomically so a failed transfer cannot
    /// replace an existing good file with a truncated one.
    virtual bool downloadFile(const QString& remotePath, const QString& localAbsolute,
                              QString* error) = 0;

    virtual bool removeFile(const QString& remotePath, QString* error) = 0;

    /// Remove a directory and everything in it. Succeeds if it is already gone.
    virtual bool removeDirectory(const QString& remotePath, QString* error) = 0;
};

} // namespace Sync
