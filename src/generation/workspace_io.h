#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QLockFile>
#include <QMap>
#include <QString>
#include <memory>
#include <optional>

// Trusted local workspace. Path-based Qt operations cannot defend
// against a hostile process replacing directories concurrently with these checks.
namespace WorkspaceIo {
bool fail(QString *error, const QString &message);
QString sha256(const QByteArray &bytes);
bool safeId(const QString &id);
bool safeRelative(const QString &path);
bool checkPath(const QString &workspace, const QString &relative, QString *error);
bool read(const QString &workspace, const QString &relative, std::optional<QByteArray> &bytes,
          QString *error, qint64 maximumBytes = -1);
// All nodes share one manifest. Hold this lock from the first read through the
// transaction. If a node review lock is needed, always take it first.
[[nodiscard]] std::unique_ptr<QLockFile> lockManifest(const QString &workspace, QString *error);
// An empty expected digest means absence. Guarded writes recheck input bytes
// after staging too, keeping a late user edit out of the transaction.
bool transaction(const QString &workspace, const QMap<QString, QByteArray> &writes, QString *error,
                 const QMap<QString, QString> &expected = {});
bool loadManifest(const QString &workspace, QJsonObject &manifest, QString *error);
// Read-only planning: compare snapshots taken before and after collecting files.
// A snapshot alone does not prevent another writer from starting.
bool loadManifestSnapshot(const QString &workspace, QJsonObject &manifest, QString *error);
bool ownedPath(const QString &nodeId, const QString &path);
QByteArray json(const QJsonObject &object);
}
