#pragma once

#include <QDateTime>
#include <QMap>
#include <QStringList>

namespace ProjectHistory {
inline constexpr int MaxVersions = 24;
inline constexpr qint64 MaxArchiveBytes = 64 * 1024 * 1024;
using Files = QMap<QString, QByteArray>;

struct Version {
    QString id, name, notes;
    QDateTime created;
    bool manual = false;
};
struct Catalog {
    QList<Version> versions; // newest first
    qint64 bytes = 0;
};
struct Preview {
    QString id;
    Files current, saved;
    QStringList changed;
    QString structure;
};

// Local versions of the last saved project. No access to providers, secrets,
// build outputs, trust declarations or the editor's undo stack.
class Store final {
public:
    Store(QString blueprintDirectory, QString workspace, QString expectedBlueprintHash = {});
    bool list(Catalog &catalog, QString *error) const;
    bool save(const QString &name, const QString &notes, bool manual, QString *error) const;
    bool remove(const QString &id, QString *error) const;
    bool preview(const QString &id, Preview &result, QString *error) const;
    // Only publishes a new project, never writes into the original one.
    bool restore(const Preview &preview, const QString &parent, const QString &folder,
                 QString &restoredBlueprint, QString *error) const;
private:
    QString m_blueprint, m_workspace, m_expectedHash, m_key;
};
}
