#include "workspace/build_repair.h"
#include "generation/generation_service.h"
#include "generation/review_lock.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringDecoder>

namespace BuildRepair {
namespace {
using namespace WorkspaceIo;
const auto Manifest = QStringLiteral("generation-manifest.json");

bool hasPendingFiles(const QJsonObject &manifest, const QString &node)
{
    const auto batches = manifest.value("batches").toObject();
    for (const auto &value : batches) {
        const auto batch = value.toObject();
        if (batch.value("nodeId") != node || batch.value("state") != "active") continue;
        const auto files = batch.value("files").toObject();
        for (const auto &file : files)
            if (file.toObject().value("state") == "pending") return true;
    }
    return false;
}

bool validText(const QByteArray &bytes)
{
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString text = decoder(bytes);
    text.replace("\r\n", "\n");
    return !decoder.hasError() && !text.trimmed().isEmpty() && Source::displayable(text)
        && text.count('\n') < 8000;
}
} // namespace

bool Source::displayable(const QString &text)
{
    // Qt imports paragraph and frame markers as document structure. Keep
    // unusual content read-only rather than showing a misleading diff.
    static const QRegularExpression unsafe(QStringLiteral(
        R"([\p{Cf}\p{Zl}\p{Zp}\x00-\x08\x0b-\x1f\x7f-\x9f\x{fdd0}\x{fdd1}\x{fffc}])"));
    return text.isValidUtf16() && !text.contains(unsafe);
}

std::optional<Source> Source::capture(const QString &workspace, const Issue &issue,
                                      const QJsonObject &manifest)
{
    using namespace WorkspaceFilePolicy;
    const auto file = manifest.value("files").toObject().value(issue.file).toObject();
    if (manifest.value("version") != 2 || file.value("nodeId") != issue.node
        || !manifest.value("modules").toArray().contains(issue.node)
        || !WorkspaceIo::ownedPath(issue.node, issue.file)
        || classify(issue.file, manifest) != Kind::OrdinaryFutureEditable
        || hasPendingFiles(manifest, issue.node)) return {};
    const QDir directory(workspace);
    const QString path = "generated-project/" + issue.file;
    const QString absolute = directory.filePath(path);
    if (!checkPath(workspace, path, nullptr) || !QFileInfo(absolute).isFile()
        || QFileInfo(absolute).size() > GenerationLimits{}.maxFileBytes) return {};

    Source source;
    source.m_workspace = workspace;
    source.m_node = issue.node;
    source.m_file = path;
    source.m_rootIdentity = entryIdentity(directory.filePath("generated-project"));
    source.m_fileIdentity = entryIdentity(absolute);
    source.m_manifestIdentity = entryIdentity(directory.filePath(Manifest));
    source.m_manifestHash = sha256(json(manifest));
    std::optional<QByteArray> bytes;
    if (source.m_rootIdentity.isEmpty() || source.m_fileIdentity.isEmpty()
        || source.m_manifestIdentity.isEmpty() || !read(workspace, path, bytes, nullptr)
        || !bytes || bytes->size() > GenerationLimits{}.maxFileBytes || !validText(*bytes))
        return {};
    source.m_bytes = *bytes;
    source.m_edited = sha256(*bytes) != file.value("sha256").toString();
    return source;
}

QString Source::text() const
{
    return QString::fromUtf8(m_bytes).replace("\r\n", "\n");
}

int Source::lineCount() const
{
    return int(m_bytes.count('\n')) + (m_bytes.endsWith('\n') ? 0 : 1);
}

QString Source::lineText(int line) const
{
    return text().section('\n', line - 1, line - 1);
}

QByteArray Source::patched(int line, const QString &replacement) const
{
    if (line <= 0 || line > lineCount() || replacement.size() > 8192
        || !displayable(replacement) || replacement == lineText(line)) return {};
    qsizetype start = m_bytes.startsWith("\xEF\xBB\xBF") ? 3 : 0;
    for (int n = 1; n < line; ++n) start = m_bytes.indexOf('\n', start) + 1;
    auto end = m_bytes.indexOf('\n', start);
    const bool crlf = end < 0 ? m_bytes.contains("\r\n") : end > start && m_bytes.at(end - 1) == '\r';
    if (end < 0) end = m_bytes.size();
    else if (crlf) --end;
    auto fragment = replacement.toUtf8();
    if (crlf) fragment.replace("\n", "\r\n");
    return m_bytes.left(start) + fragment + m_bytes.mid(end);
}

bool Source::matchesDisk() const
{
    using WorkspaceFilePolicy::entryIdentity;
    const QDir dir(m_workspace);
    const auto absolute = dir.filePath(m_file);
    std::optional<QByteArray> bytes;
    return checkPath(m_workspace, m_file, nullptr)
        && checkPath(m_workspace, Manifest, nullptr)
        && entryIdentity(dir.filePath("generated-project")) == m_rootIdentity
        && entryIdentity(absolute) == m_fileIdentity
        && entryIdentity(dir.filePath(Manifest)) == m_manifestIdentity
        && QFileInfo(absolute).size() == m_bytes.size()
        && read(m_workspace, m_file, bytes, nullptr) && bytes && *bytes == m_bytes;
}

bool Source::current() const
{
    QJsonObject manifest;
    return matchesDisk() && loadManifestSnapshot(m_workspace, manifest, nullptr)
        && sha256(json(manifest)) == m_manifestHash;
}

bool Source::apply(int line, const QString &replacement, const std::function<bool()> &contextCurrent,
                   const std::function<bool(QString *)> &beforeApply, QString *error) const
{
    const auto stale = tr("The project, review or file changed. No repair was applied. Build again to refresh the location.");
    const auto bytes = patched(line, replacement);
    if (bytes.isEmpty() || bytes.size() > GenerationLimits{}.maxFileBytes || !validText(bytes))
        return fail(error, tr("The change is empty, too large or contains unsupported characters."));
    if (!contextCurrent || !contextCurrent() || !current()) return fail(error, stale);
    // Snapshot hooks run before taking the locks. Check again after any dialog.
    if (beforeApply && !beforeApply(error)) return false;
    if (!contextCurrent() || !current()) return fail(error, stale);

    ReviewLock lock(m_workspace, m_node);
    if (!lock.acquire(error)) return false;
    const auto writer = lockManifest(m_workspace, error);
    if (!writer) return false;
    const auto unchanged = [this] {
        QJsonObject manifest;
        return matchesDisk() && loadManifest(m_workspace, manifest, nullptr)
            && sha256(json(manifest)) == m_manifestHash;
    };
    if (!unchanged()) return fail(error, stale);

    // A reviewed repair is a local edit. Leave the previous generation hash
    // untouched so a subsequent regeneration still flags this file for review.
    QSaveFile target(QDir(m_workspace).filePath(m_file));
    target.setDirectWriteFallback(false);
    if (!target.open(QIODevice::WriteOnly) || target.write(bytes) != bytes.size())
        return fail(error, tr("Could not stage the repair. Check free space and file permissions."));
    if (!contextCurrent() || !unchanged()) return fail(error, stale);
    if (!target.commit()) return fail(error, tr("Could not save the repair. Close other programs using the file and try again."));
    return true;
}
} // namespace BuildRepair
