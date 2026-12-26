#include "app/project_snapshot_p.h"

#include "app/project_paths.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <optional>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace ProjectHistory::Snapshot {
using WorkspaceIo::fail;
using WorkspaceIo::sha256;

namespace {
using EntryId = std::pair<quint64, quint64>;

std::optional<EntryId> identity(const QString &absolute, bool directory)
{
#ifdef Q_OS_WIN
    const QString path = QDir::toNativeSeparators(absolute);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT
                                    | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION entry{};
    const bool ok = GetFileInformationByHandle(handle, &entry);
    CloseHandle(handle);
    if (!ok || (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || directory != bool(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        || (!directory && entry.nNumberOfLinks != 1)) return {};
    return EntryId{entry.dwVolumeSerialNumber, (quint64(entry.nFileIndexHigh) << 32) | entry.nFileIndexLow};
#else
    struct stat entry{};
    if (::lstat(QFile::encodeName(absolute), &entry) != 0) return {};
    if (directory && !S_ISDIR(entry.st_mode)) return {};
    if (!directory && (!S_ISREG(entry.st_mode) || entry.st_nlink != 1)) return {};
    return EntryId{entry.st_dev, entry.st_ino};
#endif
}

// Recheck the physical identity of every ancestor, including the workspace
// and its parents. Do not follow a junction even if it points to the same ID.
struct SourceDirectory {
    QVector<std::pair<QString, EntryId>> ancestors;

    bool capture(QString cursor)
    {
        for (;;) {
            const auto id = identity(cursor, true);
            if (!id) return false;
            ancestors.append({cursor, *id});
            const auto parent = QFileInfo(cursor).absolutePath();
            if (cursor == parent) return true;
            cursor = parent;
        }
    }

    bool unchanged() const
    {
        for (const auto &[path, id] : ancestors)
            if (identity(path, true) != id) return false;
        return true;
    }
};
}

bool safeFile(const QString &absolute)
{
    const QFileInfo info(absolute);
    return info.isFile() && !info.isSymbolicLink() && identity(absolute, false).has_value();
}

bool safeText(const QString &text)
{
    // Credential storage and settings are outside the allowlist. Also refuse
    // credential-looking literals pasted into code, comments or metadata.
    static const QRegularExpression secret(
        R"rx((?:\bsk-(?:proj-|ant-)?[a-z0-9_-]{6,}|gh[pousr]_[a-z0-9]{10,}|github_pat_|AKIA[A-Z0-9]{16}|AIza[0-9A-Za-z_-]{20,}|-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----|\bbearer\s+[a-z0-9._+/=-]{6,}|\beyJ[a-z0-9_-]{8,}\.[a-z0-9_-]{8,}\.[a-z0-9_-]{8,}|://[^\s/:]+:[^\s@/]+@|(?:api[ _-]?key|access[ _-]?(?:key|token)|auth(?:orization)?[ _-]?token|client[ _-]?secret|authorization|password|passwd|passphrase|secret|token|密码|密钥)["'\s\\]*[:=]))rx",
        QRegularExpression::CaseInsensitiveOption);
    const auto environmentKey = qEnvironmentVariable("BLUEPRINT_AI_API_KEY");
    return (environmentKey.isEmpty() || !text.contains(environmentKey))
        && !text.contains(QChar::Null) && !secret.match(text).hasMatch();
}

namespace {
const QString blueprintFile = QStringLiteral("blueprint/blueprint.json");
const QString manifest = QStringLiteral("generation-manifest.json");
const QString formal = QStringLiteral("generated-project/");
const QString workspacePrefix = QStringLiteral("workspace/");
const QString receipt = QStringLiteral("incremental/module-baselines.json");

bool ignored(const QString &part)
{
    return part.startsWith('.') || part.compare("CMakeFiles", Qt::CaseInsensitive) == 0
        || part.compare("build", Qt::CaseInsensitive) == 0
        || part.startsWith("cmake-build-", Qt::CaseInsensitive)
        || part.compare("external", Qt::CaseInsensitive) == 0;
}

bool sourceFile(const QString &relative)
{
    const auto parts = relative.split('/');
    if (parts.first() != "src" && parts.first() != "tests") return false;
    // A module ID can itself be "build" or "external". Only treat those
    // names as caches outside a module slot. The collector still checks
    // actual membership before descending into an otherwise excluded tree.
    const int module = parts.first() == "tests" ? 1 : parts.value(1) == "modules" ? 2 : -1;
    if (module >= 0 && WorkspaceIo::ownedPath(parts.value(module), relative)) return true;
    for (int i = 0; i < parts.size(); ++i)
        if (ignored(parts[i]) && (i != module || !WorkspaceIo::safeId(parts[i]))) return false;
    static const QStringList suffixes{"cpp", "cc", "cxx", "c", "h", "hh", "hpp", "hxx", "ui", "qrc"};
    return suffixes.contains(QFileInfo(relative).suffix().toLower());
}

// Authored source files use the editor's path rules (including non-ASCII
// names and spaces). Generated identifiers and review paths stay restricted.
bool safeInput(const QString &workspace, const QString &path)
{
    if (WorkspaceIo::safeRelative(path)) return WorkspaceIo::checkPath(workspace, path, nullptr);
    QString root, absolute;
    return path.startsWith(formal) && WorkspaceFilePolicy::rootPath(workspace, root)
        && WorkspaceFilePolicy::resolve(workspace, root, path.mid(formal.size()), absolute);
}

bool prepareDestination(const QString &staging, const QString &key)
{
    if (!allowed(key)) return false;
    if (WorkspaceIo::safeRelative(key))
        return WorkspaceIo::checkPath(staging, key, nullptr)
            && QDir().mkpath(QFileInfo(QDir(staging).filePath(key)).absolutePath())
            && WorkspaceIo::checkPath(staging, key, nullptr);

    // The editor's resolver checks each existing component for reparse
    // points. Create one missing directory at a time before resolving it.
    const auto prefix = workspacePrefix + formal;
    const auto workspace = QDir(staging).filePath("workspace");
    QString root;
    if (!key.startsWith(prefix) || !WorkspaceIo::checkPath(staging, "workspace/generated-project", nullptr)
        || !QDir(staging).mkpath(prefix) || !WorkspaceFilePolicy::rootPath(workspace, root))
        return false;
    QString cursor = root, relative;
    const auto parts = key.mid(prefix.size()).split('/');
    for (int i = 0; i + 1 < parts.size(); ++i) {
        if (!relative.isEmpty()) relative += '/';
        relative += parts[i];
        if (!QFileInfo::exists(QDir(cursor).filePath(parts[i])) && !QDir(cursor).mkdir(parts[i]))
            return false;
        if (!WorkspaceFilePolicy::resolve(workspace, root, relative, cursor)) return false;
    }
    return true;
}

bool unsafe(QString *error)
{
    return fail(error, QCoreApplication::translate("ProjectHistory",
        "Cannot capture this project. Check the workspace, file permissions, links and generation records."));
}

bool tooLarge(QString *error)
{
    return fail(error, QCoreApplication::translate("ProjectHistory",
        "A version can contain up to 2,048 files, 4 MiB per file and 12 MiB in total."));
}

bool sensitive(QString *error)
{
    return fail(error, QCoreApplication::translate("ProjectHistory",
        "Possible credentials or non-text content detected. Remove sensitive data before saving a version."));
}

struct Collector {
    Files &files;
    QString *error;
    qint64 bytes = 0;
    int entries = 0;
    QSet<QString> seen, moduleRoots;

    bool add(const QString &root, const QString &path, const QString &key, bool optional = false,
             const SourceDirectory *directory = nullptr)
    {
        if (!allowed(key) || (directory ? !directory->unchanged() : !safeInput(root, path)))
            return unsafe(error);
        const auto absolute = QDir(root).filePath(path);
        if (optional && !QFileInfo::exists(absolute)) return true;
        const QString folded = key.toCaseFolded();
        QFile input(absolute);
        if (seen.contains(folded) || !safeFile(absolute) || !input.open(QIODevice::ReadOnly)
            || (directory && !directory->unchanged()))
            return unsafe(error);
        if (files.size() >= MaxFiles || input.size() > MaxFileBytes) return tooLarge(error);
        const auto body = input.read(MaxFileBytes + 1);
        bytes += body.size();
        if (bytes > MaxBytes || body.size() > MaxFileBytes) return tooLarge(error);
        if (input.error() != QFileDevice::NoError || body.size() != input.size() || !input.atEnd())
            return unsafe(error);
        if (!safeText(key)) return sensitive(error);
        if (!validateContent(key, body, error)) return false;
        seen.insert(folded);
        files.insert(key, body);
        return true;
    }

    bool sources(const QString &workspace, const QString &path, int depth = 0)
    {
        if (depth > 32 || !safeInput(workspace, path)) return unsafe(error);
        const QString dir = QDir(workspace).filePath(path);
        // The iterator gives exact on-disk names. Check each ancestor's
        // identity around file opens instead of listing all siblings again.
        SourceDirectory directory;
        if (!directory.capture(dir) || !QDir(dir).isReadable()) return unsafe(error);
        QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        while (it.hasNext()) {
            const auto info = it.nextFileInfo();
            if (++entries > MaxFiles * 4) return tooLarge(error);
            const auto relative = path + '/' + info.fileName();
            if (ignored(info.fileName()) && !moduleRoots.contains(relative)) continue;
            if (info.isSymbolicLink()) return unsafe(error);
            if (info.isDir()) {
                if (!sources(workspace, relative, depth + 1)) return false;
            } else if (sourceFile(relative.mid(formal.size()))
                       || relative == "generated-project/src/contracts/blueprint.json"
                       || relative == "generated-project/src/contracts/source-blueprint.json") {
                if (!add(workspace, relative, workspacePrefix + relative, false, &directory)) return false;
            }
        }
        if (!directory.unchanged() || !safeInput(workspace, path)) return unsafe(error);
        return true;
    }

    bool workspaceFiles(const QString &workspace, const QString &projectId)
    {
        const auto addFile = [&](const QString &relative, bool optional = false) {
            return add(workspace, relative, workspacePrefix + relative, optional);
        };
        if (!addFile(manifest)) return false;
        QJsonObject metadata;
        if (!WorkspaceIo::loadManifestSnapshot(workspace, metadata, nullptr)
            || metadata != QJsonDocument::fromJson(files.value(workspacePrefix + manifest)).object()
            || metadata.value("version") != 2) return unsafe(error);
        for (const auto &node : metadata.value("modules").toArray()) {
            moduleRoots.insert(formal + "src/modules/" + node.toString());
            moduleRoots.insert(formal + "tests/" + node.toString());
        }
        if (!addFile(formal + "CMakeLists.txt") || !addFile(formal + "README.md")
            || !sources(workspace, formal + "src") || !sources(workspace, formal + "tests")
            || !addFile(receipt, true)) return false;
        const auto contract = files.value(workspacePrefix + formal + "src/contracts/source-blueprint.json");
        if (QJsonDocument::fromJson(contract).object().value("projectId") != projectId
            || sha256(contract) != metadata.value("blueprintSha256")) return unsafe(error);
        const auto protectedFiles = metadata.value("protectedFiles").toObject();
        for (auto it = protectedFiles.begin(); it != protectedFiles.end(); ++it) {
            const auto key = workspacePrefix + formal + it.key();
            // Users may have edited a source file outside the editor. Preserve
            // those exact bytes AND the old manifest, so existing protection
            // checks still detect the edit after opening a restored copy.
            if (!files.contains(key)
                || (!sourceFile(it.key()) && sha256(files.value(key)) != it.value())) return unsafe(error);
        }

        // Keep the exact files needed to continue a review. The manifest never
        // grants permission to read an arbitrary path, even inside a workspace.
        const auto batches = metadata.value("batches").toObject();
        for (auto it = batches.begin(); it != batches.end(); ++it) {
            const auto batch = it.value().toObject();
            const auto base = "candidates/" + it.key() + '/' + batch.value("nodeId").toString() + '/';
            const auto candidates = batch.value("files").toObject();
            for (auto c = candidates.begin(); c != candidates.end(); ++c) {
                // An approved source may be in a folder that would normally
                // be skipped (e.g. implementation/build). Follow the exact
                // validated review path only, never the rest of that folder.
                const auto record = c.value().toObject();
                if ((record.value("state") == "accepted" || !record.value("baselineSha256").toString().isEmpty())
                    && !files.contains(workspacePrefix + formal + c.key())
                    && !addFile(formal + c.key(), true)) return false;
                const auto path = base + c.key();
                if (!addFile(path)) return false;
                if (sha256(files.value(workspacePrefix + path)) != record.value("sha256"))
                    return unsafe(error);
            }
        }
        for (const auto &node : metadata.value("modules").toArray())
            if (!addFile("reviews/" + node.toString() + ".json", true)) return false;

        QJsonObject now;
        if (!WorkspaceIo::loadManifestSnapshot(workspace, now, nullptr) || metadata != now)
            return unsafe(error);
        return true;
    }
};
}

bool validateContent(const QString &key, const QByteArray &body, QString *error)
{
    if (!body.isValidUtf8() || !safeText(QString::fromUtf8(body))) return sensitive(error);
    if (!key.endsWith(".json")) return true;
    const auto parsed = QJsonDocument::fromJson(body);
    if (!parsed.isObject()) return unsafe(error);
    // Decode JSON escapes before checking e.g. a pasted API key.
    if (!safeText(QString::fromUtf8(parsed.toJson(QJsonDocument::Compact)))) return sensitive(error);
    if (key.startsWith("workspace/reviews/")) {
        // Reviews can still embed a Base64 copy of a file after an edit
        // removed its credentials. Never silently rewrite review metadata.
        const auto baselines = ReviewStore::reviewBaselines(QFileInfo(key).completeBaseName(), body);
        if (!baselines) return unsafe(error);
        for (const auto &bytes : *baselines)
            if (!bytes.isValidUtf8() || !safeText(QString::fromUtf8(bytes))) return sensitive(error);
    }
    return true;
}

bool allowed(const QString &relative)
{
    if (relative.size() > 1024) return false;
    if (!WorkspaceIo::safeRelative(relative)) {
        const auto prefix = workspacePrefix + formal;
        return relative.startsWith(prefix) && WorkspaceFilePolicy::safeRelative(relative)
            && sourceFile(relative.mid(prefix.size()));
    }
    if (relative == blueprintFile) return true;
    if (!relative.startsWith(workspacePrefix)) return false;
    const auto path = relative.mid(workspacePrefix.size());
    if (path == manifest || path == receipt) return true;
    if (path.startsWith(formal)) {
        const auto file = path.mid(formal.size());
        return file == "CMakeLists.txt" || file == "README.md" || sourceFile(file)
            || file == "src/contracts/blueprint.json" || file == "src/contracts/source-blueprint.json";
    }
    if (path.startsWith("reviews/") && path.endsWith(".json"))
        return WorkspaceIo::safeId(path.mid(8, path.size() - 13));
    if (!path.startsWith("candidates/")) return false;
    const auto generation = path.section('/', 1, 1);
    const auto node = path.section('/', 2, 2);
    return WorkspaceIo::safeId(generation) && WorkspaceIo::ownedPath(node, path.section('/', 3));
}

bool collect(const QString &blueprint, const QString &workspace, const QString &expectedHash,
             Files &files, QString *error)
{
    files.clear();
    Collector collector{files, error};
    if (!collector.add(blueprint, "blueprint.json", blueprintFile)) return false;
    const auto raw = files.value(blueprintFile);
    const auto doc = QJsonDocument::fromJson(raw).object();
    const auto projectId = doc.value("projectId").toString();
    if (doc.value("schemaVersion") != 2 || projectId.isEmpty() || !doc.value("nodes").isArray()
        || !doc.value("edges").isArray() || (!expectedHash.isEmpty() && sha256(raw) != expectedHash))
        return fail(error, QCoreApplication::translate("ProjectHistory",
            "The blueprint changed on disk. Reopen it before using project history."));
    if (workspace.isEmpty() || !QFileInfo::exists(workspace)) return true;
    if (!WorkspaceFilePolicy::validatePathSpelling(workspace)
        || !WorkspaceIo::checkPath(workspace, manifest, nullptr)) return unsafe(error);
    if (!QFileInfo::exists(QDir(workspace).filePath(manifest))) {
        if (QFileInfo::exists(QDir(workspace).filePath(formal))) return unsafe(error);
        return true; // The first generation has no workspace files yet.
    }
    return collector.workspaceFiles(workspace, projectId);
}

bool publish(const Files &files, const QString &parent, const QString &folder,
             QString &restoredBlueprint, QString *error)
{
    const auto failed = [error] {
        return fail(error, QCoreApplication::translate("ProjectHistory",
            "Could not restore into a new folder. The original project is unchanged."));
    };
    QTemporaryDir staging(QDir(parent).filePath(".blueprint-restore-XXXXXX"));
    if (!staging.isValid()) return failed();
    for (auto it = files.begin(); it != files.end(); ++it) {
        if (!prepareDestination(staging.path(), it.key())) return failed();
        QFile out(staging.filePath(it.key()));
        if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)
            || out.write(it.value()) != it.value().size() || !out.flush()) return failed();
    }
    Files verified;
    if (!collect(staging.filePath("blueprint"), staging.filePath("workspace"), {}, verified, error))
        return false;
    if (verified != files) return failed();

    // Publish only after the complete tree was read back. No copy fallback
    // across volumes: the temporary directory is a sibling of the target.
    const auto id = WorkspaceFilePolicy::entryIdentity(staging.filePath("blueprint"));
    const auto target = QDir(parent).filePath(folder);
    if (id.isEmpty() || !ProjectPaths::check(parent, folder).isEmpty()
        || !QDir().rename(staging.path(), target)) return failed();
    staging.setAutoRemove(false);
    const auto blueprint = QDir(target).filePath("blueprint");
    const auto key = ProjectPaths::directoryKey(blueprint);
    if (key.isEmpty() || WorkspaceFilePolicy::entryIdentity(blueprint) != id) return failed();
    QSettings settings;
    settings.setValue(key, true);
    settings.sync();
    if (settings.status() != QSettings::NoError) return failed();
    restoredBlueprint = blueprint;
    return true;
}
}
