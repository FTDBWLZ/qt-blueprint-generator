#include "app/project_history.h"

#include "app/project_paths.h"
#include "app/project_snapshot_p.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>

namespace ProjectHistory {
namespace {
using WorkspaceIo::fail;
using WorkspaceIo::sha256;

QString storageBase()
{
    // Portable installations and tests can relocate all user data by choosing
    // an INI settings directory. Native installations use local app data.
    if (QSettings::defaultFormat() == QSettings::IniFormat)
        return QFileInfo(QSettings().fileName()).absolutePath();
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
}

bool inside(const QString &child, const QString &root)
{
    if (child.isEmpty() || root.isEmpty()) return false;
    const auto relative = QDir(root).relativeFilePath(child);
    return !QDir::isAbsolutePath(relative) && relative != ".." && !relative.startsWith("../");
}

bool changed(QString *error)
{
    return fail(error, QCoreApplication::translate("ProjectHistory",
        "The project or version changed. Refresh the preview and confirm again."));
}

bool invalid(QString *error)
{
    return fail(error, QCoreApplication::translate("ProjectHistory",
        "History is unreadable, unsafe or damaged. Check the local history folder and permissions."));
}

bool metadataOK(const Version &version)
{
    return !version.name.trimmed().isEmpty() && version.name.size() <= 80 && version.notes.size() <= 500
        && Snapshot::safeText(version.name) && Snapshot::safeText(version.notes);
}

struct Record {
    Version version;
    Files files;
    // Each digest is checked on load or computed when the version is created.
    // Retention changes never rehash every previous copy of the same file.
    QJsonObject digests;
};

class Archive {
public:
    bool open(const QString &key, const QString &blueprint, const QString &workspace,
              bool writing, QString *error)
    {
        const auto base = storageBase();
        if (key.isEmpty() || ProjectPaths::directoryKey(blueprint) != key) return changed(error);
        if (!QDir::isAbsolutePath(base)) return invalid(error);
        project = key.section('/', -1);
        directory = QDir(base).filePath("project-history");
        if (inside(blueprint, directory) || inside(directory, blueprint)
            || inside(workspace, directory) || inside(directory, workspace)) return invalid(error);
        const auto filename = project + ".json";
        path = QDir(directory).filePath(filename);
        if (!QFileInfo::exists(directory)) {
            if (!writing) return true;
            auto ancestor = directory;
            while (!QFileInfo::exists(ancestor)) {
                const auto parent = QFileInfo(ancestor).absolutePath();
                if (parent == ancestor || QFileInfo(ancestor).isSymbolicLink()) return invalid(error);
                ancestor = parent;
            }
            if (!WorkspaceIo::checkPath(ancestor, "project-history", nullptr)
                || !QDir().mkpath(directory)) return invalid(error);
        }
        if (!WorkspaceIo::checkPath(directory, filename, nullptr)
            || (QFileInfo::exists(path) && !Snapshot::safeFile(path))) return invalid(error);
        if (writing) {
            const auto lockPath = path + ".lock";
            if (!WorkspaceIo::checkPath(directory, filename + ".lock", nullptr)
                || (QFileInfo::exists(lockPath) && !Snapshot::safeFile(lockPath))) return invalid(error);
            lock = std::make_unique<QLockFile>(lockPath);
            lock->setStaleLockTime(0);
            if (!lock->tryLock(0))
                return fail(error, QCoreApplication::translate("ProjectHistory",
                    "History is busy or read-only. Check permissions and try again."));
        }
        if (!QFileInfo::exists(path)) return true;
        QFile file(path);
        if (file.size() > MaxArchiveBytes || !file.open(QIODevice::ReadOnly)) return invalid(error);
        const auto data = file.read(MaxArchiveBytes + 1);
        bytes = data.size();
        if (bytes > MaxArchiveBytes || file.error() != QFileDevice::NoError
            || !decode(QJsonDocument::fromJson(data).object())) return invalid(error);
        return true;
    }

    const Record *find(const QString &id) const
    {
        for (const auto &record : records)
            if (record.version.id == id) return &record;
        return nullptr;
    }

    bool add(const QString &name, const QString &notes, bool manual, const Files &files,
             QString *error, const QString &keep = {})
    {
        const Version version{QUuid::createUuid().toString(QUuid::WithoutBraces), name.trimmed(),
                              notes, QDateTime::currentDateTimeUtc(), manual};
        if (!metadataOK(version))
            return fail(error, QCoreApplication::translate("ProjectHistory",
                "Give the version a name. Do not put credentials in the name or notes."));
        // A retry against identical inputs must not evict meaningful versions.
        if (!manual && !records.isEmpty() && !records.first().version.manual
            && records.first().version.name == version.name && records.first().files == files)
            return true;
        QJsonObject digests;
        for (auto it = files.cbegin(); it != files.cend(); ++it)
            digests[it.key()] = sha256(it.value());
        records.prepend({version, files, digests});
        // Pinned versions are only removed by an explicit user action.
        // Reserve two slots and enough space for a normal automatic version
        // plus the recovery checkpoint made before publishing a restored copy.
        if (manual) {
            const auto pinned = std::count_if(records.cbegin(), records.cend(),
                                              [](const Record &r) { return r.version.manual; });
            if (pinned > MaxVersions - 2 || encode(true).size() > 30 * 1024 * 1024)
                return full(error);
        }
        for (;;) {
            if (records.size() <= MaxVersions) {
                const auto data = encode();
                if (data.size() <= MaxArchiveBytes) return commit(data, error);
            }
            int index = records.size() - 1;
            while (index > 0 && (records[index].version.manual || records[index].version.id == keep))
                --index;
            if (!index) return full(error);
            records.removeAt(index);
        }
    }

    bool remove(const QString &id, QString *error)
    {
        if (!find(id)) return changed(error);
        records.removeIf([&](const Record &record) { return record.version.id == id; });
        return commit(encode(), error);
    }

    QString directory;
    QList<Record> records;
    qint64 bytes = 0;
private:
    QString path, project;
    std::unique_ptr<QLockFile> lock;

    static bool full(QString *error)
    {
        return fail(error, QCoreApplication::translate("ProjectHistory",
            "Not enough history space. Delete older named versions and try again."));
    }

    bool commit(const QByteArray &data, QString *error)
    {
        if (!lock || !lock->isLocked()
            || !WorkspaceIo::checkPath(directory, project + ".json", nullptr)
            || (QFileInfo::exists(path) && !Snapshot::safeFile(path))) return invalid(error);
        QSaveFile output(path);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly)
            || !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
            || output.write(data) != data.size() || !output.commit())
            return fail(error, QCoreApplication::translate("ProjectHistory",
                "Could not write history. Check free disk space and permissions."));
        return true;
    }

    // Store identical source and review bytes only once. No decompression or
    // extraction of paths supplied by an archive reader.
    QByteArray encode(bool pinnedOnly = false) const
    {
        QJsonObject blobs;
        QJsonArray versions;
        for (const auto &record : records) {
            const auto &v = record.version;
            if (pinnedOnly && !v.manual) continue;
            for (auto it = record.files.begin(); it != record.files.end(); ++it) {
                const auto hash = record.digests.value(it.key()).toString();
                if (!blobs.contains(hash)) blobs[hash] = QString::fromLatin1(it.value().toBase64());
            }
            versions.append(QJsonObject{{"id", v.id}, {"name", v.name}, {"notes", v.notes},
                                        {"time", v.created.toString(Qt::ISODateWithMs)},
                                        {"manual", v.manual}, {"files", record.digests}});
        }
        return QJsonDocument(QJsonObject{{"format", 1}, {"project", project},
                                         {"versions", versions}, {"blobs", blobs}})
            .toJson(QJsonDocument::Compact);
    }

    bool decode(const QJsonObject &archive)
    {
        if (archive.value("format") != 1 || archive.value("project") != project
            || !archive.value("versions").isArray() || !archive.value("blobs").isObject()) return false;
        const auto versions = archive.value("versions").toArray();
        const auto blobs = archive.value("blobs").toObject();
        if (versions.size() > MaxVersions || blobs.size() > MaxVersions * Snapshot::MaxFiles) return false;
        QMap<QString, QByteArray> contents;
        for (auto it = blobs.begin(); it != blobs.end(); ++it) {
            const auto raw = QByteArray::fromBase64Encoding(it.value().toString().toLatin1(),
                                                            QByteArray::AbortOnBase64DecodingErrors);
            if (!it.value().isString() || !raw || raw.decoded.size() > Snapshot::MaxFileBytes
                || sha256(raw.decoded) != it.key()) return false;
            contents[it.key()] = raw.decoded;
        }
        QSet<QString> validated;
        for (const auto &item : versions) {
            const auto json = item.toObject();
            Record record;
            record.version = {json.value("id").toString(), json.value("name").toString(),
                              json.value("notes").toString(),
                              QDateTime::fromString(json.value("time").toString(), Qt::ISODateWithMs),
                              json.value("manual").toBool()};
            if (!metadataOK(record.version) || !json.value("manual").isBool()
                || !record.version.created.isValid() || QUuid(record.version.id).isNull()
                || find(record.version.id)) return false;
            const auto files = json.value("files").toObject();
            if (files.size() > Snapshot::MaxFiles || !files.contains("blueprint/blueprint.json")) return false;
            qint64 size = 0;
            QSet<QString> seen;
            for (auto it = files.begin(); it != files.end(); ++it) {
                const auto digest = it.value().toString();
                const auto key = it.key().toCaseFolded();
                if (!Snapshot::allowed(it.key()) || !Snapshot::safeText(it.key())
                    || !contents.contains(digest) || seen.contains(key)) return false;
                // An old or edited archive is untrusted. Apply the same checks
                // as capture before any restore writes, once per blob and
                // content type. A review's validation also depends on its node.
                const QString check = digest + (it.key().startsWith("workspace/reviews/") ? it.key()
                                                : it.key().endsWith(".json") ? "json" : "text");
                if (!validated.contains(check)) {
                    if (!Snapshot::validateContent(it.key(), contents.value(digest), nullptr)) return false;
                    validated.insert(check);
                }
                seen.insert(key);
                size += contents.value(digest).size();
                if (size > Snapshot::MaxBytes) return false;
                record.files.insert(it.key(), contents.value(digest));
            }
            record.digests = files;
            records.append(record);
        }
        return true;
    }
};

QString structureDiff(const Files &current, const Files &saved)
{
    const auto document = [](const Files &files) {
        return QJsonDocument::fromJson(files.value("blueprint/blueprint.json")).object();
    };
    const auto from = document(current), to = document(saved);
    QStringList summaries;
    const auto compare = [&](const QString &field, const QString &label) {
        const auto index = [&](const QJsonObject &doc) {
            QMap<QString, QJsonObject> rows;
            for (const auto &entry : doc.value(field).toArray()) {
                const auto item = entry.toObject();
                rows.insert(item.value("id").toString(), item);
            }
            return rows;
        };
        const auto a = index(from), b = index(to);
        QStringList added, removed, modified;
        for (auto it = a.begin(); it != a.end(); ++it) {
            if (!b.contains(it.key())) removed << it.key();
            else if (b.value(it.key()) != it.value()) modified << it.key();
        }
        for (const auto &id : b.keys())
            if (!a.contains(id)) added << id;
        QStringList changes;
        if (!added.isEmpty()) changes << QCoreApplication::translate("ProjectHistory", "Added %1").arg(added.join(", "));
        if (!removed.isEmpty()) changes << QCoreApplication::translate("ProjectHistory", "Removed %1").arg(removed.join(", "));
        if (!modified.isEmpty()) changes << QCoreApplication::translate("ProjectHistory", "Modified %1").arg(modified.join(", "));
        summaries << QStringLiteral("%1 %2 → %3  %4").arg(label).arg(a.size()).arg(b.size())
                         .arg(changes.join("   "));
    };
    compare("nodes", QCoreApplication::translate("ProjectHistory", "Nodes"));
    compare("edges", QCoreApplication::translate("ProjectHistory", "Connections"));
    compare("units", QCoreApplication::translate("ProjectHistory", "Units"));
    return summaries.join('\n');
}
}

Store::Store(QString blueprintDirectory, QString workspace, QString expectedBlueprintHash)
    : m_blueprint(std::move(blueprintDirectory)), m_workspace(std::move(workspace)),
      m_expectedHash(std::move(expectedBlueprintHash)), m_key(ProjectPaths::directoryKey(m_blueprint))
{
}

bool Store::list(Catalog &catalog, QString *error) const
{
    catalog = {};
    Archive archive;
    if (!archive.open(m_key, m_blueprint, m_workspace, false, error)) return false;
    for (const auto &record : archive.records) catalog.versions.append(record.version);
    catalog.bytes = archive.bytes;
    return true;
}

bool Store::save(const QString &name, const QString &notes, bool manual, QString *error) const
{
    Archive archive;
    Files files;
    return archive.open(m_key, m_blueprint, m_workspace, true, error)
        && Snapshot::collect(m_blueprint, m_workspace, m_expectedHash, files, error)
        && archive.add(name, notes, manual, files, error);
}

bool Store::remove(const QString &id, QString *error) const
{
    Archive archive;
    return archive.open(m_key, m_blueprint, m_workspace, true, error) && archive.remove(id, error);
}

bool Store::preview(const QString &id, Preview &result, QString *error) const
{
    result = {};
    Archive archive;
    if (!archive.open(m_key, m_blueprint, m_workspace, false, error)) return false;
    const auto *version = archive.find(id);
    if (!version) return changed(error);
    if (!Snapshot::collect(m_blueprint, m_workspace, m_expectedHash, result.current, error)) return false;
    result.id = id;
    result.saved = version->files;
    result.structure = structureDiff(result.current, result.saved);
    for (auto it = result.current.cbegin(); it != result.current.cend(); ++it)
        if (!result.saved.contains(it.key()) || result.saved.value(it.key()) != it.value())
            result.changed << it.key();
    for (const auto &path : result.saved.keys())
        if (!result.current.contains(path)) result.changed << path;
    return true;
}

bool Store::restore(const Preview &preview, const QString &parent, const QString &folder,
                    QString &restoredBlueprint, QString *error) const
{
    restoredBlueprint.clear();
    Archive archive;
    if (!archive.open(m_key, m_blueprint, m_workspace, true, error)) return false;
    const auto issue = ProjectPaths::check(parent, folder);
    if (!issue.isEmpty()) return fail(error, issue);
    if (inside(parent, m_workspace) || inside(parent, m_blueprint) || inside(parent, archive.directory))
        return fail(error, QCoreApplication::translate("ProjectHistory",
            "Choose a destination outside the current project, workspace and history folder."));
    const auto *target = archive.find(preview.id);
    if (!target || target->files != preview.saved) return changed(error);
    const Files saved = target->files;
    Files current;
    if (!Snapshot::collect(m_blueprint, m_workspace, m_expectedHash, current, error)) return false;
    if (current != preview.current) return changed(error);
    if (!archive.add(QCoreApplication::translate("ProjectHistory", "Before restore"), {}, false,
                     current, error, preview.id)) return false;
    return Snapshot::publish(saved, parent, folder, restoredBlueprint, error);
}
}
