#include "generation/review_store.h"

#include "generation/generation_service.h"
#include "generation/incremental_generation.h"
#include "generation/workspace_io.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include "generation/review_lock.h"
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <optional>
#include <utility>

using namespace WorkspaceIo;

namespace {

// Summaries share the UTF-8 byte budget of their enclosing JSON: the response
// at generation time and the complete review metadata on both write and read.
constexpr qint64 kMaxMetadataBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxFileBytes = 256 * 1024;
constexpr qint64 kMaxTotalSnapshotBytes = 1024 * 1024;
constexpr int kMaxFilesPerVersion = 32;
constexpr int kMaxVersionsPerLineage = 64;
constexpr int kMaxLineages = 16;
constexpr int kMaxComments = 512;
constexpr qint64 kMaxCommentBytes = 64 * 1024;
constexpr qint64 kMaxSourceIdentityBytes = 512;

const QRegularExpression kSha256("\\A[a-f0-9]{64}\\z");

bool isSha256(const QString &value)
{
    return kSha256.match(value).hasMatch();
}

bool validToken(const QString &value)
{
    return value.isEmpty() || safeId(value);
}

bool wholeNumber(const QJsonValue &value, qint64 &out)
{
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (number < 0 || number != static_cast<double>(static_cast<qint64>(number))) return false;
    out = static_cast<qint64>(number);
    return true;
}

QString metadataRelative(const QString &nodeId)
{
    return "reviews/" + nodeId + ".json";
}

struct FileData
{
    QString relativePath;
    QString candidateSha256;
    QString baselineSha256;
    std::optional<QByteArray> baselineContent;
};

struct VersionData
{
    QString generationId;
    QString parentGenerationId;
    QString summary;
    QVector<FileData> files;
    QString submissionId;
};

struct LineageData
{
    QString id;
    QVector<VersionData> versions;
};

struct CommentData
{
    QString id;
    QString generationId;
    QString relativePath;
    QString candidateSha256;
    int firstLine = 0;
    int lastLine = 0;
    QString text;
    QString submissionId;
};

struct Store
{
    QString nodeId;
    QString blueprintSha256;
    QString sourceIdentity;
    qint64 revision = 0;
    QVector<LineageData> lineages;
    QVector<CommentData> comments;
};

int lineCount(const QByteArray &utf8)
{
    int lines = 1;
    for (const char c : utf8)
        if (c == '\n') ++lines;
    return lines;
}

bool readRaw(const QString &workspace, const QString &nodeId, std::optional<QByteArray> &bytes,
             QString *error)
{
    if (!safeId(nodeId)) return fail(error, QStringLiteral("Invalid node ID"));
    const QFileInfo info(QDir(workspace).filePath(metadataRelative(nodeId)));
    if (info.exists() && info.isFile() && info.size() > kMaxMetadataBytes)
        return fail(error, QStringLiteral("Review metadata exceeds size limit"));
    return read(workspace, metadataRelative(nodeId), bytes, error);
}

QByteArray serializeStore(const Store &store)
{
    QJsonArray lineages;
    for (const LineageData &lineage : store.lineages) {
        QJsonArray versions;
        for (const VersionData &version : lineage.versions) {
            QJsonArray files;
            for (const FileData &file : version.files) {
                QJsonObject record{{"relativePath", file.relativePath},
                                   {"candidateSha256", file.candidateSha256},
                                   {"baselineSha256", file.baselineSha256}};
                if (file.baselineContent)
                    record["baselineContent"] = QString::fromLatin1(file.baselineContent->toBase64());
                files.append(record);
            }
            versions.append(QJsonObject{{"generationId", version.generationId},
                                        {"parentGenerationId", version.parentGenerationId},
                                        {"summary", version.summary},
                                        {"files", files},
                                        {"submissionId", version.submissionId}});
        }
        lineages.append(QJsonObject{{"id", lineage.id}, {"versions", versions}});
    }
    QJsonArray comments;
    for (const CommentData &comment : store.comments) {
        comments.append(QJsonObject{{"id", comment.id},
                                    {"generationId", comment.generationId},
                                    {"relativePath", comment.relativePath},
                                    {"candidateSha256", comment.candidateSha256},
                                    {"firstLine", comment.firstLine},
                                    {"lastLine", comment.lastLine},
                                    {"text", comment.text},
                                    {"submissionId", comment.submissionId}});
    }
    const QJsonObject root{{"schemaVersion", 1},
                           {"nodeId", store.nodeId},
                           {"blueprintSha256", store.blueprintSha256},
                           {"sourceIdentity", store.sourceIdentity},
                           {"revision", store.revision},
                           {"lineages", lineages},
                           {"comments", comments}};
    return json(root);
}

bool writeStore(const QString &workspace, const Store &store, QString *error)
{
    const QByteArray bytes = serializeStore(store);
    if (bytes.size() > kMaxMetadataBytes) return fail(error, QStringLiteral("Review metadata exceeds size limit"));
    return transaction(workspace, {{metadataRelative(store.nodeId), bytes}}, error);
}

std::optional<Store> parseStore(const QString &nodeId, const QByteArray &bytes, QString *error)
{
    if (bytes.size() > kMaxMetadataBytes) { fail(error, QStringLiteral("Review metadata exceeds size limit")); return std::nullopt; }
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        fail(error, QStringLiteral("Malformed review metadata")); return std::nullopt;
    }
    const QJsonObject root = document.object();
    qint64 revision = 0;
    if (!root.value("schemaVersion").isDouble() || root.value("schemaVersion").toInt() != 1
        || root.value("nodeId").toString() != nodeId || !safeId(root.value("nodeId").toString())
        || !isSha256(root.value("blueprintSha256").toString())
        || !root.value("sourceIdentity").isString() || root.value("sourceIdentity").toString().size() > kMaxSourceIdentityBytes
        || !wholeNumber(root.value("revision"), revision)
        || !root.value("lineages").isArray() || !root.value("comments").isArray()) {
        fail(error, QStringLiteral("Malformed review metadata header")); return std::nullopt;
    }

    Store store;
    store.nodeId = root.value("nodeId").toString();
    store.blueprintSha256 = root.value("blueprintSha256").toString();
    store.sourceIdentity = root.value("sourceIdentity").toString();
    store.revision = revision;

    QSet<QString> allGenerationIds;
    const QJsonArray lineages = root.value("lineages").toArray();
    if (lineages.isEmpty() || lineages.size() > kMaxLineages) { fail(error, QStringLiteral("Malformed review lineages")); return std::nullopt; }
    for (const QJsonValue &lineageValue : lineages) {
        if (!lineageValue.isObject()) { fail(error, QStringLiteral("Malformed review lineage")); return std::nullopt; }
        const QJsonObject lineageObject = lineageValue.toObject();
        LineageData lineage;
        lineage.id = lineageObject.value("id").toString();
        if (!safeId(lineage.id) || !lineageObject.value("versions").isArray()) {
            fail(error, QStringLiteral("Malformed review lineage")); return std::nullopt;
        }
        for (const LineageData &existing : store.lineages)
            if (existing.id.compare(lineage.id, Qt::CaseInsensitive) == 0) {
                fail(error, QStringLiteral("Duplicate review lineage")); return std::nullopt;
            }

        QSet<QString> lineageGenerationIds;
        const QJsonArray versions = lineageObject.value("versions").toArray();
        if (versions.isEmpty() || versions.size() > kMaxVersionsPerLineage) {
            fail(error, QStringLiteral("Malformed review versions")); return std::nullopt;
        }
        for (const QJsonValue &versionValue : versions) {
            if (!versionValue.isObject()) { fail(error, QStringLiteral("Malformed review version")); return std::nullopt; }
            const QJsonObject versionObject = versionValue.toObject();
            VersionData version;
            version.generationId = versionObject.value("generationId").toString();
            version.parentGenerationId = versionObject.value("parentGenerationId").toString();
            version.summary = versionObject.value("summary").toString();
            version.submissionId = versionObject.value("submissionId").toString();
            if (!safeId(version.generationId) || !versionObject.value("summary").isString()
                || !versionObject.value("submissionId").isString() || !validToken(version.submissionId)) {
                fail(error, QStringLiteral("Malformed review version")); return std::nullopt;
            }
            const QString generationKey = version.generationId.toCaseFolded();
            if (allGenerationIds.contains(generationKey)) { fail(error, QStringLiteral("Duplicate review generation")); return std::nullopt; }
            allGenerationIds.insert(generationKey);
            if (lineage.versions.isEmpty()) {
                if (!version.parentGenerationId.isEmpty()) { fail(error, QStringLiteral("First review version must have no parent")); return std::nullopt; }
            } else if (!lineageGenerationIds.contains(version.parentGenerationId)) {
                fail(error, QStringLiteral("Review version parent is missing")); return std::nullopt;
            }
            lineageGenerationIds.insert(version.generationId);

            if (!versionObject.value("files").isArray()) { fail(error, QStringLiteral("Malformed review files")); return std::nullopt; }
            const QJsonArray files = versionObject.value("files").toArray();
            if (files.isEmpty() || files.size() > kMaxFilesPerVersion) { fail(error, QStringLiteral("Malformed review files")); return std::nullopt; }
            QSet<QString> fileKeys;
            qint64 snapshotTotal = 0;
            for (const QJsonValue &fileValue : files) {
                if (!fileValue.isObject()) { fail(error, QStringLiteral("Malformed review file")); return std::nullopt; }
                const QJsonObject fileObject = fileValue.toObject();
                FileData file;
                file.relativePath = fileObject.value("relativePath").toString();
                file.candidateSha256 = fileObject.value("candidateSha256").toString();
                file.baselineSha256 = fileObject.value("baselineSha256").toString();
                if (!safeRelative(file.relativePath) || !ownedPath(nodeId, file.relativePath)
                    || !isSha256(file.candidateSha256) || !fileObject.value("baselineSha256").isString()
                    || (!file.baselineSha256.isEmpty() && !isSha256(file.baselineSha256))) {
                    fail(error, QStringLiteral("Malformed review file")); return std::nullopt;
                }
                const QString fileKey = file.relativePath.toCaseFolded();
                for (const QString &previous : fileKeys)
                    if (previous == fileKey || previous.startsWith(fileKey + '/') || fileKey.startsWith(previous + '/')) {
                        fail(error, QStringLiteral("Review file paths collide")); return std::nullopt;
                    }
                fileKeys.insert(fileKey);
                if (fileObject.contains("baselineContent")) {
                    if (!fileObject.value("baselineContent").isString()) { fail(error, QStringLiteral("Malformed review snapshot")); return std::nullopt; }
                    const QByteArray encoded = fileObject.value("baselineContent").toString().toLatin1();
                    const QByteArray decoded = QByteArray::fromBase64(encoded);
                    if (decoded.toBase64() != encoded || decoded.size() > kMaxFileBytes || file.baselineSha256.isEmpty()
                        || sha256(decoded) != file.baselineSha256) {
                        fail(error, QStringLiteral("Malformed review snapshot")); return std::nullopt;
                    }
                    file.baselineContent = decoded;
                    snapshotTotal += decoded.size();
                }
                version.files.append(file);
            }
            if (snapshotTotal > kMaxTotalSnapshotBytes) { fail(error, QStringLiteral("Review snapshots exceed size limit")); return std::nullopt; }
            lineage.versions.append(version);
        }
        store.lineages.append(lineage);
    }

    const QJsonArray comments = root.value("comments").toArray();
    if (comments.size() > kMaxComments) { fail(error, QStringLiteral("Too many review comments")); return std::nullopt; }
    QSet<QString> commentIds;
    for (const QJsonValue &commentValue : comments) {
        if (!commentValue.isObject()) { fail(error, QStringLiteral("Malformed review comment")); return std::nullopt; }
        const QJsonObject commentObject = commentValue.toObject();
        CommentData comment;
        comment.id = commentObject.value("id").toString();
        comment.generationId = commentObject.value("generationId").toString();
        comment.relativePath = commentObject.value("relativePath").toString();
        comment.candidateSha256 = commentObject.value("candidateSha256").toString();
        qint64 firstLine = 0;
        qint64 lastLine = 0;
        if (!wholeNumber(commentObject.value("firstLine"), firstLine)
            || !wholeNumber(commentObject.value("lastLine"), lastLine)
            || firstLine < 1 || lastLine < firstLine || lastLine > 2147483647)
            { fail(error, QStringLiteral("Malformed review comment")); return std::nullopt; }
        comment.firstLine = static_cast<int>(firstLine);
        comment.lastLine = static_cast<int>(lastLine);
        comment.text = commentObject.value("text").toString();
        comment.submissionId = commentObject.value("submissionId").toString();
        if (!safeId(comment.id) || !safeRelative(comment.relativePath) || !ownedPath(nodeId, comment.relativePath)
            || !isSha256(comment.candidateSha256) || !allGenerationIds.contains(comment.generationId.toCaseFolded())
            || !commentObject.value("text").isString() || comment.text.isEmpty() || comment.text.toUtf8().size() > kMaxCommentBytes
            || !commentObject.value("submissionId").isString() || !validToken(comment.submissionId)) {
            fail(error, QStringLiteral("Malformed review comment")); return std::nullopt;
        }
        const QString commentKey = comment.id.toCaseFolded();
        if (commentIds.contains(commentKey)) { fail(error, QStringLiteral("Duplicate review comment")); return std::nullopt; }
        commentIds.insert(commentKey);
        store.comments.append(comment);
    }
    return store;
}

bool readStore(const QString &workspace, const QString &nodeId, std::optional<Store> &store, QString *error,
               QString *metadataSha256 = nullptr)
{
    if (error) error->clear();
    std::optional<QByteArray> bytes;
    if (!readRaw(workspace, nodeId, bytes, error)) return false;
    if (metadataSha256) *metadataSha256 = bytes ? sha256(*bytes) : QString();
    if (!bytes) { store.reset(); return true; }
    store = parseStore(nodeId, *bytes, error);
    return store.has_value();
}

std::optional<ReviewSession> sessionFromStore(const Store &store)
{
    if (store.lineages.isEmpty()) return std::nullopt;
    const LineageData &current = store.lineages.last();
    ReviewSession session;
    session.id = current.id;
    session.nodeId = store.nodeId;
    session.blueprintSha256 = store.blueprintSha256;
    session.sourceIdentity = store.sourceIdentity;
    session.revision = store.revision;
    for (const VersionData &version : current.versions) {
        ReviewVersion output;
        output.generationId = version.generationId;
        output.parentGenerationId = version.parentGenerationId;
        output.summary = version.summary;
        output.submissionId = version.submissionId;
        for (const FileData &file : version.files) {
            ReviewFile reviewFile;
            reviewFile.relativePath = file.relativePath;
            reviewFile.candidateSha256 = file.candidateSha256;
            reviewFile.baselineSha256 = file.baselineSha256;
            reviewFile.baselineContent = file.baselineContent;
            output.files.append(reviewFile);
        }
        session.versions.append(output);
    }
    QSet<QString> generationIds;
    for (const VersionData &version : current.versions) generationIds.insert(version.generationId);
    for (const CommentData &comment : store.comments) {
        if (!generationIds.contains(comment.generationId)) continue;
        ReviewComment output;
        output.id = comment.id;
        output.anchor.generationId = comment.generationId;
        output.anchor.relativePath = comment.relativePath;
        output.anchor.candidateSha256 = comment.candidateSha256;
        output.anchor.firstLine = comment.firstLine;
        output.anchor.lastLine = comment.lastLine;
        output.text = comment.text;
        output.submissionId = comment.submissionId;
        session.comments.append(output);
    }
    return session;
}

bool loadForMutation(const QString &workspace, const QString &nodeId, const ReviewSession &session,
                     Store &store, QString *error)
{
    std::optional<QByteArray> bytes;
    if (!readRaw(workspace, nodeId, bytes, error)) return false;
    if (!bytes) return fail(error, QStringLiteral("Review metadata is missing"));
    auto parsed = parseStore(nodeId, *bytes, error);
    if (!parsed) return false;
    if (parsed->lineages.isEmpty()) return fail(error, QStringLiteral("Review metadata has no lineage"));
    if (parsed->lineages.last().id != session.id || parsed->revision != session.revision)
        return fail(error, QStringLiteral("Review session is stale"));
    store = std::move(*parsed);
    return true;
}

struct BatchFiles
{
    QString blueprintSha256;
    QString summary;
    QVector<FileData> files;
};

struct StagedBatch
{
    const QJsonObject &manifest;
    const QMap<QString, QByteArray> &writes;
};

bool consumeBatch(const QString &workspace, const QString &nodeId, const QString &generationId,
                  const GenerationResult &result, BatchFiles &output, QString *error,
                  const StagedBatch *staged = nullptr)
{
    QJsonObject manifest;
    if (staged) manifest = staged->manifest;
    else if (!loadManifest(workspace, manifest, error)) return false;
    const QJsonObject batch = manifest.value("batches").toObject().value(generationId).toObject();
    if (batch.isEmpty() || batch.value("nodeId").toString() != nodeId || batch.value("state").toString() != "active")
        return fail(error, QStringLiteral("Candidate batch is missing or inactive"));
    if (batch.value("summary").toString() != result.summary)
        return fail(error, QStringLiteral("Candidate summary does not match the persisted batch"));
    const QJsonObject records = batch.value("files").toObject();
    if (records.isEmpty() || records.size() > kMaxFilesPerVersion)
        return fail(error, QStringLiteral("Candidate file set is empty or too large"));

    // Use the validated manifest and exact candidate bytes, either already
    // persisted or staged together with this review. The caller's result is
    // only cross-checked by path set.
    QSet<QString> resultKeys;
    for (const GeneratedFile &file : result.files) {
        if (!ownedPath(nodeId, file.relativePath)) return fail(error, QStringLiteral("Candidate path is outside node ownership"));
        const QString key = file.relativePath.toCaseFolded();
        if (resultKeys.contains(key)) return fail(error, QStringLiteral("Candidate paths collide"));
        resultKeys.insert(key);
    }
    if (resultKeys.size() != records.size())
        return fail(error, QStringLiteral("Candidate result does not match the persisted batch"));

    qint64 snapshotTotal = 0;
    for (auto it = records.begin(); it != records.end(); ++it) {
        const QString path = it.key();
        if (!ownedPath(nodeId, path) || !resultKeys.contains(path.toCaseFolded()))
            return fail(error, QStringLiteral("Candidate result does not match the persisted batch"));
        const QJsonObject record = it.value().toObject();
        if (record.value("state").toString() != "pending")
            return fail(error, QStringLiteral("Candidate file is missing or already resolved: ") + path);
        const QString digest = record.value("sha256").toString();
        if (!isSha256(digest)) return fail(error, QStringLiteral("Candidate digest is malformed"));
        std::optional<QByteArray> bytes;
        const auto candidate = "candidates/" + generationId + '/' + nodeId + '/' + path;
        if (staged) {
            const auto entry = staged->writes.constFind(candidate);
            if (entry != staged->writes.cend()) bytes = *entry;
        } else if (!read(workspace, candidate, bytes, error)) return false;
        if (!bytes || sha256(*bytes) != digest)
            return fail(error, QStringLiteral("Candidate file on disk is missing or changed: ") + path);
        const QString baseline = record.value("baselineSha256").toString();
        if (!baseline.isEmpty() && !isSha256(baseline)) return fail(error, QStringLiteral("Baseline digest is malformed"));
        FileData data;
        data.relativePath = path;
        data.candidateSha256 = digest;
        data.baselineSha256 = baseline;
        std::optional<QByteArray> current;
        if (!read(workspace, "generated-project/" + path, current, error)) return false;
        if ((current ? sha256(*current) : QString()) != baseline)
            return fail(error, QStringLiteral("Formal file changed since candidate persistence: ") + path);
        if (current && current->size() <= kMaxFileBytes) data.baselineContent = *current;
        if (data.baselineContent) snapshotTotal += data.baselineContent->size();
        output.files.append(data);
    }
    if (snapshotTotal > kMaxTotalSnapshotBytes)
        return fail(error, QStringLiteral("Review snapshots exceed size limit"));
    output.blueprintSha256 = manifest.value("blueprintSha256").toString();
    output.summary = batch.value("summary").toString();
    return true;
}

bool candidateBytesFor(const QString &workspace, const QString &nodeId, const QString &generationId,
                       const QString &relativePath, const QString &expected, QByteArray &bytes, QString *error)
{
    if (!safeId(generationId) || !safeId(nodeId) || !safeRelative(relativePath) || !ownedPath(nodeId, relativePath))
        return fail(error, QStringLiteral("Invalid candidate reference"));
    std::optional<QByteArray> content;
    if (!read(workspace, "candidates/" + generationId + '/' + nodeId + '/' + relativePath, content, error)) return false;
    if (!content || sha256(*content) != expected) return fail(error, QStringLiteral("Candidate file is missing or changed"));
    bytes = *content;
    return true;
}

bool alreadyHasGeneration(const Store &store, const QString &generationId)
{
    for (const LineageData &lineage : store.lineages)
        for (const VersionData &version : lineage.versions)
            if (version.generationId.compare(generationId, Qt::CaseInsensitive) == 0) return true;
    return false;
}

ReviewStore::InitialStatus classifyInitial(const QString &nodeId, const std::optional<Store> &store,
                                          const QJsonObject &manifest, bool archived = false)
{
    using Status = ReviewStore::InitialStatus;
    if (manifest.isEmpty() && !store) return Status::Ready; // Before the first scaffold.
    if (!manifest.value("modules").toArray().contains(nodeId)
        || (store && !archived && manifest.value("blueprintSha256") != store->blueprintSha256))
        return Status::Invalid;
    // Persistence precedes review creation. A pending file can belong to an older
    // version, so check all lineages before treating its batch as unlinked.
    const auto batches = manifest.value("batches").toObject();
    for (auto it = batches.begin(); it != batches.end(); ++it) {
        const auto batch = it.value().toObject();
        if (batch.value("nodeId") != nodeId || batch.value("state") != "active") continue;
        const auto files = batch.value("files").toObject();
        for (const auto &file : files) {
            if (file.toObject().value("state") != "pending") continue;
            if (!store || !alreadyHasGeneration(*store, it.key())) return Status::PendingBatch;
            break;
        }
    }
    return store && store->lineages.size() >= kMaxLineages ? Status::HistoryFull : Status::Ready;
}

QSet<QString> currentGenerationIds(const Store &store)
{
    QSet<QString> ids;
    for (const VersionData &version : store.lineages.last().versions) ids.insert(version.generationId);
    return ids;
}

bool validatePredecessorUnchanged(const QString &workspace, const QString &nodeId, const VersionData &tip,
                                  const QJsonObject &manifest, QString *error)
{
    const QJsonObject batch = manifest.value("batches").toObject().value(tip.generationId).toObject();
    if (batch.isEmpty() || batch.value("nodeId").toString() != nodeId || batch.value("state").toString() != "active")
        return fail(error, QStringLiteral("Predecessor candidate batch is missing or inactive"));
    const QJsonObject records = batch.value("files").toObject();
    for (const FileData &file : tip.files) {
        const QJsonObject record = records.value(file.relativePath).toObject();
        if (record.isEmpty() || record.value("state").toString() != "pending")
            return fail(error, QStringLiteral("Predecessor candidate file is missing or already resolved: ") + file.relativePath);
        const QString digest = record.value("sha256").toString();
        if (!isSha256(digest) || digest != file.candidateSha256)
            return fail(error, QStringLiteral("Predecessor candidate digest is stale: ") + file.relativePath);
        std::optional<QByteArray> bytes;
        if (!read(workspace, "candidates/" + tip.generationId + '/' + nodeId + '/' + file.relativePath, bytes, error)) return false;
        if (!bytes || sha256(*bytes) != digest)
            return fail(error, QStringLiteral("Predecessor candidate file changed on disk: ") + file.relativePath);
    }
    return true;
}

bool validateFeedbackTarget(const QString &workspace, const Store &store, QString *error)
{
    const auto &versions = store.lineages.last().versions;
    if (versions.size() >= kMaxVersionsPerLineage)
        return fail(error, QStringLiteral("Review version limit reached"));
    QJsonObject manifest;
    if (!loadManifest(workspace, manifest, error)) return false;
    // A new batch can be between persistence and review creation. Full lineage
    // history still permits further versions of an existing review.
    const auto initial = classifyInitial(store.nodeId, store, manifest);
    if (initial != ReviewStore::InitialStatus::Ready && initial != ReviewStore::InitialStatus::HistoryFull)
        return fail(error, QStringLiteral("Review no longer matches the active candidate"));
    return validatePredecessorUnchanged(workspace, store.nodeId, versions.last(), manifest, error);
}

bool verifyRegenerationGuards(const VersionData &tip, const QVector<FileData> &files, QString *error)
{
    for (const FileData &old : tip.files) {
        const FileData *replacement = nullptr;
        for (const FileData &file : files)
            if (file.relativePath == old.relativePath) { replacement = &file; break; }
        if (!replacement)
            return fail(error, QStringLiteral("Regenerated draft drops a predecessor candidate path: ") + old.relativePath);
        if (replacement->baselineSha256 != old.baselineSha256)
            return fail(error, QStringLiteral("Regenerated candidate would silently rebase an external change: ") + old.relativePath);
    }
    return true;
}

bool validateDraftForSubmit(const QString &workspace, const QString &nodeId, const Store &store, QString *error)
{
    const QVector<VersionData> &versions = store.lineages.last().versions;
    if (versions.isEmpty() || versions.last().files.isEmpty())
        return fail(error, QStringLiteral("Cannot submit an empty draft"));
    const VersionData &tip = versions.last();
    bool anyContent = false;
    for (const FileData &file : tip.files) {
        QByteArray bytes;
        if (!candidateBytesFor(workspace, nodeId, tip.generationId, file.relativePath, file.candidateSha256, bytes, error))
            return false;
        if (!bytes.isEmpty()) anyContent = true;
        std::optional<QByteArray> current;
        if (!read(workspace, "generated-project/" + file.relativePath, current, error)) return false;
        const QString currentHash = current ? sha256(*current) : QString();
        if (currentHash != file.baselineSha256)
            return fail(error, QStringLiteral("Formal baseline changed since the candidate was generated: ") + file.relativePath);
    }
    if (!anyContent) return fail(error, QStringLiteral("Cannot submit an empty draft"));
    const QSet<QString> generationIds = currentGenerationIds(store);
    for (const CommentData &comment : store.comments) {
        if (!generationIds.contains(comment.generationId)) continue;
        QByteArray bytes;
        if (!candidateBytesFor(workspace, nodeId, comment.generationId, comment.relativePath, comment.candidateSha256, bytes, error))
            return false;
        const QString decoded = QString::fromUtf8(bytes);
        if (decoded.toUtf8() != bytes) return fail(error, QStringLiteral("Candidate file is not valid UTF-8"));
        if (comment.firstLine < 1 || comment.lastLine < comment.firstLine || comment.lastLine > lineCount(bytes))
            return fail(error, QStringLiteral("Comment line range is no longer valid"));
    }
    return true;
}

bool sessionsEqual(const ReviewSession &left, const ReviewSession &right)
{
    if (left.id != right.id || left.nodeId != right.nodeId || left.blueprintSha256 != right.blueprintSha256
        || left.sourceIdentity != right.sourceIdentity || left.revision != right.revision)
        return false;
    if (left.versions.size() != right.versions.size() || left.comments.size() != right.comments.size())
        return false;
    for (int i = 0; i < left.versions.size(); ++i) {
        const ReviewVersion &x = left.versions.at(i);
        const ReviewVersion &y = right.versions.at(i);
        if (x.generationId != y.generationId || x.parentGenerationId != y.parentGenerationId
            || x.summary != y.summary || x.submissionId != y.submissionId || x.files.size() != y.files.size())
            return false;
        for (int j = 0; j < x.files.size(); ++j) {
            const ReviewFile &xf = x.files.at(j);
            const ReviewFile &yf = y.files.at(j);
            if (xf.relativePath != yf.relativePath || xf.candidateSha256 != yf.candidateSha256
                || xf.baselineSha256 != yf.baselineSha256 || xf.baselineContent != yf.baselineContent)
                return false;
        }
    }
    for (int i = 0; i < left.comments.size(); ++i) {
        const ReviewComment &x = left.comments.at(i);
        const ReviewComment &y = right.comments.at(i);
        if (x.id != y.id || x.text != y.text || x.submissionId != y.submissionId
            || x.anchor.generationId != y.anchor.generationId || x.anchor.relativePath != y.anchor.relativePath
            || x.anchor.candidateSha256 != y.anchor.candidateSha256
            || x.anchor.firstLine != y.anchor.firstLine || x.anchor.lastLine != y.anchor.lastLine)
            return false;
    }
    return true;
}

} // namespace

ReviewStore::InitialInspection ReviewStore::inspectInitial(const QString &workspace, const QString &nodeId,
                                                           const QJsonObject &manifest, QString *error)
{
    std::optional<Store> store;
    InitialInspection inspection;
    if (!readStore(workspace, nodeId, store, error, &inspection.metadataSha256)) return {};
    inspection.metadataPath = metadataRelative(nodeId);
    // A previous, closed generation may authorize a fresh lineage only after
    // an explicit workspace transition. Feedback and acceptance stay strict.
    const bool archived = store && manifest.value("blueprintSha256") != store->blueprintSha256
        && IncrementalGeneration::previousFields(workspace, manifest, nodeId, store->blueprintSha256,
                store->lineages.constLast().versions.constLast().generationId).has_value();
    inspection.status = classifyInitial(nodeId, store, manifest, archived);
    if (store) {
        inspection.session = sessionFromStore(*store);
        const auto &session = *inspection.session;
        const auto &generation = session.versions.constLast().generationId;
        inspection.revision = {session.id, generation, session.revision,
                               manifest.value("batches").toObject().value(generation).toObject()};
    }
    return inspection;
}

ReviewStore::InitialStatus ReviewStore::initialStatus(const QString &workspace, const QString &nodeId,
                                                      QString *error, InitialRevision *revision)
{
    if (revision) *revision = {};
    QJsonObject manifest;
    if (!QDir(workspace).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
        && !loadManifest(workspace, manifest, error)) return InitialStatus::Invalid;
    const auto inspection = inspectInitial(workspace, nodeId, manifest, error);
    if (revision) *revision = inspection.revision;
    const auto status = inspection.status;
    if (status == InitialStatus::HistoryFull) fail(error, QStringLiteral("Review history is full"));
    if (status == InitialStatus::PendingBatch) fail(error, QStringLiteral("A pending batch has no review"));
    if (status == InitialStatus::Invalid && error && error->isEmpty())
        fail(error, QStringLiteral("Review history does not match the workspace"));
    return status;
}

std::optional<ReviewSession> ReviewStore::loadLatest(const QString &workspace, const QString &nodeId,
                                                     QString *error)
{
    std::optional<Store> store;
    if (!readStore(workspace, nodeId, store, error) || !store) return std::nullopt;
    return sessionFromStore(*store);
}

std::optional<ReviewSession> ReviewStore::openInitial(const QString &workspace, const QString &generationId,
                                                      const GenerationResult &result, const QString &sourceIdentity,
                                                      QString *error)
{
    if (error) error->clear();
    ReviewLock lock(workspace, result.nodeId);
    if (!lock.acquire(error)) return std::nullopt;
    QMap<QString, QByteArray> writes;
    QMap<QString, QString> expected;
    auto session = stageInitial(workspace, generationId, result, sourceIdentity, writes, expected, nullptr, error);
    if (!session || !transaction(workspace, writes, error, expected)) return std::nullopt;
    return session;
}

std::optional<ReviewSession> ReviewStore::stageInitial(
    const QString &workspace, const QString &generationId, const GenerationResult &result,
    const QString &sourceIdentity, QMap<QString, QByteArray> &writes, QMap<QString, QString> &expected,
    const QJsonObject *stagedManifest, QString *error)
{
    if (!safeId(generationId) || !safeId(result.nodeId)) { fail(error, QStringLiteral("Invalid generation or node ID")); return std::nullopt; }
    if (sourceIdentity.size() > kMaxSourceIdentityBytes) { fail(error, QStringLiteral("Source identity is too large")); return std::nullopt; }
    Store store;
    std::optional<QByteArray> existing;
    if (!readRaw(workspace, result.nodeId, existing, error)) return std::nullopt;
    if (existing) {
        auto parsed = parseStore(result.nodeId, *existing, error);
        if (!parsed) return std::nullopt;
        store = std::move(*parsed);
        if (alreadyHasGeneration(store, generationId)) {
            fail(error, QStringLiteral("Generation already has review history")); return std::nullopt;
        }
        if (store.lineages.size() >= kMaxLineages) { fail(error, QStringLiteral("Too many review lineages")); return std::nullopt; }
    }

    BatchFiles batch;
    std::optional<StagedBatch> staged;
    if (stagedManifest) staged.emplace(StagedBatch{*stagedManifest, writes});
    if (!consumeBatch(workspace, result.nodeId, generationId, result, batch, error,
                      staged ? &*staged : nullptr)) return std::nullopt;
    // A new lineage starts from its own persisted batch, including any accepted edits.
    store.nodeId = result.nodeId;
    store.blueprintSha256 = batch.blueprintSha256;
    store.sourceIdentity = sourceIdentity;

    VersionData version;
    version.generationId = generationId;
    version.summary = batch.summary;
    version.files = batch.files;
    LineageData lineage;
    lineage.id = generationId;
    lineage.versions.append(version);
    store.lineages.append(lineage);
    store.revision += 1;
    const auto bytes = serializeStore(store);
    if (bytes.size() > kMaxMetadataBytes) {
        fail(error, QStringLiteral("Review metadata exceeds size limit"));
        return std::nullopt;
    }
    const auto path = metadataRelative(store.nodeId);
    const auto previous = existing ? sha256(*existing) : QString();
    if (expected.contains(path) && expected.value(path) != previous) {
        fail(error, QStringLiteral("Review session is stale"));
        return std::nullopt;
    }
    expected[path] = previous;
    writes[path] = bytes;
    return sessionFromStore(store);
}

bool ReviewStore::saveComment(const QString &workspace, ReviewSession &session, const ReviewAnchor &anchor,
                              const QString &text, const QString &commentId, QString *error)
{
    if (error) error->clear();
    ReviewLock lock(workspace, session.nodeId);
    if (!lock.acquire(error)) return false;
    Store store;
    if (!loadForMutation(workspace, session.nodeId, session, store, error)) return false;
    if (!validateFeedbackTarget(workspace, store, error)) return false;
    VersionData &tip = store.lineages.last().versions.last();
    if (!tip.submissionId.isEmpty()) { fail(error, QStringLiteral("Submission already committed")); return false; }
    if (anchor.generationId != tip.generationId) { fail(error, QStringLiteral("Comment targets a superseded generation")); return false; }
    const FileData *file = nullptr;
    for (const FileData &candidate : tip.files)
        if (candidate.relativePath == anchor.relativePath) { file = &candidate; break; }
    if (!file) { fail(error, QStringLiteral("Comment path is not part of the generation")); return false; }
    if (file->candidateSha256 != anchor.candidateSha256) { fail(error, QStringLiteral("Comment digest is stale")); return false; }

    if (text.trimmed().isEmpty() || text.toUtf8().size() > kMaxCommentBytes) {
        fail(error, QStringLiteral("Comment text is empty or too large")); return false;
    }
    QString id = commentId;
    if (id.isEmpty()) id = QStringLiteral("comment_") + QUuid::createUuid().toString(QUuid::Id128);
    if (!safeId(id)) { fail(error, QStringLiteral("Invalid comment ID")); return false; }
    qsizetype draftIndex = -1;
    for (qsizetype index = 0; index < store.comments.size(); ++index) {
        const CommentData &existing = store.comments.at(index);
        if (existing.id.compare(id, Qt::CaseInsensitive) != 0) continue;
        if (existing.id != id || existing.generationId != tip.generationId || !existing.submissionId.isEmpty()) {
            fail(error, QStringLiteral("Comment is not an editable draft of the current generation"));
            return false;
        }
        draftIndex = index;
        break;
    }

    QByteArray candidate;
    if (!candidateBytesFor(workspace, session.nodeId, anchor.generationId, anchor.relativePath,
                           anchor.candidateSha256, candidate, error)) return false;
    const QString decoded = QString::fromUtf8(candidate);
    if (decoded.toUtf8() != candidate) { fail(error, QStringLiteral("Candidate file is not valid UTF-8")); return false; }
    const int lines = lineCount(candidate);
    if (anchor.firstLine < 1 || anchor.lastLine < anchor.firstLine || anchor.lastLine > lines) {
        fail(error, QStringLiteral("Comment line range is out of bounds")); return false;
    }

    CommentData comment;
    comment.id = id;
    comment.generationId = anchor.generationId;
    comment.relativePath = anchor.relativePath;
    comment.candidateSha256 = anchor.candidateSha256;
    comment.firstLine = anchor.firstLine;
    comment.lastLine = anchor.lastLine;
    comment.text = text;
    if (draftIndex >= 0) {
        store.comments[draftIndex] = comment;
    } else {
        if (store.comments.size() >= kMaxComments) { fail(error, QStringLiteral("Too many review comments")); return false; }
        store.comments.append(comment);
    }
    store.revision += 1;
    if (!writeStore(workspace, store, error)) return false;
    auto refreshed = sessionFromStore(store);
    if (!refreshed) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
    session = *refreshed;
    return true;
}

bool ReviewStore::deleteComment(const QString &workspace, ReviewSession &session, const QString &commentId,
                                QString *error)
{
    if (error) error->clear();
    ReviewLock lock(workspace, session.nodeId);
    if (!lock.acquire(error)) return false;
    Store store;
    if (!loadForMutation(workspace, session.nodeId, session, store, error)) return false;
    if (!store.lineages.last().versions.last().submissionId.isEmpty()) { fail(error, QStringLiteral("Submission already committed")); return false; }
    const QSet<QString> generationIds = currentGenerationIds(store);
    for (int index = 0; index < store.comments.size(); ++index) {
        const CommentData &comment = store.comments.at(index);
        if (comment.id != commentId) continue;
        if (!generationIds.contains(comment.generationId)) { fail(error, QStringLiteral("Comment is not part of the current review")); return false; }
        if (!comment.submissionId.isEmpty()) { fail(error, QStringLiteral("Submitted comments are immutable")); return false; }
        store.comments.remove(index);
        store.revision += 1;
        if (!writeStore(workspace, store, error)) return false;
        auto refreshed = sessionFromStore(store);
        if (!refreshed) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
        session = *refreshed;
        return true;
    }
    fail(error, QStringLiteral("Comment not found"));
    return false;
}

bool ReviewStore::atVersionLimit(const ReviewSession &session)
{
    return session.versions.size() >= kMaxVersionsPerLineage;
}

bool ReviewStore::submit(const QString &workspace, ReviewSession &session, QString *error)
{
    if (error) error->clear();
    ReviewLock lock(workspace, session.nodeId);
    if (!lock.acquire(error)) return false;
    Store store;
    if (!loadForMutation(workspace, session.nodeId, session, store, error)) return false;
    // Committing feedback disables acceptance until a new version is linked.
    if (!validateFeedbackTarget(workspace, store, error)) return false;
    VersionData &tip = store.lineages.last().versions.last();
    if (!tip.submissionId.isEmpty()) {
        // A committed submission can be retried after a provider failure; state is unchanged.
        auto refreshed = sessionFromStore(store);
        if (!refreshed) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
        session = *refreshed;
        return true;
    }
    if (!validateDraftForSubmit(workspace, store.nodeId, store, error)) return false;
    const QString submissionId = QStringLiteral("submission_") + QUuid::createUuid().toString(QUuid::Id128);
    tip.submissionId = submissionId;
    const QSet<QString> generationIds = currentGenerationIds(store);
    for (CommentData &comment : store.comments)
        if (generationIds.contains(comment.generationId) && comment.submissionId.isEmpty())
            comment.submissionId = submissionId;
    store.revision += 1;
    if (!writeStore(workspace, store, error)) return false;
    auto refreshed = sessionFromStore(store);
    if (!refreshed) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
    session = *refreshed;
    return true;
}

namespace {
bool loadSubmission(const QString &workspace, const ReviewSession &session, Store &store, QString *error)
{
    if (!loadForMutation(workspace, session.nodeId, session, store, error)) return false;
    if (store.lineages.last().versions.last().submissionId.isEmpty()) { fail(error, QStringLiteral("Submission is not committed")); return false; }
    const QSet<QString> generationIds = currentGenerationIds(store);
    for (const CommentData &comment : store.comments)
        if (generationIds.contains(comment.generationId) && comment.submissionId.isEmpty()) {
            fail(error, QStringLiteral("Submission is incomplete")); return false;
        }
    auto expected = sessionFromStore(store);
    if (!expected) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
    if (!sessionsEqual(session, *expected)) { fail(error, QStringLiteral("Submission snapshot does not match persisted metadata")); return false; }
    return true;
}
} // namespace

bool ReviewStore::verifySubmission(const QString &workspace, const ReviewSession &session, QString *error)
{
    if (error) error->clear();
    ReviewLock lock(workspace, session.nodeId);
    Store store;
    return lock.acquire(error) && loadSubmission(workspace, session, store, error);
}

bool ReviewStore::canRegenerate(const QString &workspace, const ReviewSession &session, QString *error)
{
    if (error) error->clear();
    Store store;
    return loadSubmission(workspace, session, store, error) && validateFeedbackTarget(workspace, store, error);
}

bool ReviewStore::appendVersion(const QString &workspace, ReviewSession &session, const QString &generationId,
                                const GenerationResult &result, QString *error)
{
    if (error) error->clear();
    if (!safeId(generationId)) { fail(error, QStringLiteral("Invalid generation ID")); return false; }
    ReviewLock lock(workspace, session.nodeId);
    if (!lock.acquire(error)) return false;
    Store store;
    if (!loadForMutation(workspace, session.nodeId, session, store, error)) return false;
    if (alreadyHasGeneration(store, generationId)) { fail(error, QStringLiteral("Generation already has review history")); return false; }
    if (store.lineages.last().versions.size() >= kMaxVersionsPerLineage) { fail(error, QStringLiteral("Too many versions in lineage")); return false; }
    const VersionData &tip = store.lineages.last().versions.last();
    if (tip.submissionId.isEmpty()) { fail(error, QStringLiteral("Latest review must be submitted before regenerating")); return false; }
    QJsonObject manifest;
    if (!loadManifest(workspace, manifest, error)
        || !validatePredecessorUnchanged(workspace, store.nodeId, tip, manifest, error)) return false;

    BatchFiles batch;
    if (!consumeBatch(workspace, store.nodeId, generationId, result, batch, error)) return false;
    if (batch.blueprintSha256 != store.blueprintSha256) { fail(error, QStringLiteral("Blueprint changed since the review started")); return false; }
    if (!verifyRegenerationGuards(tip, batch.files, error)) return false;

    VersionData version;
    version.generationId = generationId;
    version.parentGenerationId = tip.generationId;
    version.summary = batch.summary;
    version.files = batch.files;
    store.lineages.last().versions.append(version);
    store.revision += 1;
    if (!writeStore(workspace, store, error)) return false;
    auto refreshed = sessionFromStore(store);
    if (!refreshed) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
    session = *refreshed;
    return true;
}

std::optional<QByteArray> ReviewStore::readCandidate(const QString &workspace, const QString &nodeId,
                                                     const QString &generationId, const ReviewFile &file,
                                                     QString *error)
{
    if (error) error->clear();
    if (!safeId(generationId) || !safeId(nodeId) || !safeRelative(file.relativePath) || !ownedPath(nodeId, file.relativePath)) {
        fail(error, QStringLiteral("Invalid candidate reference")); return std::nullopt;
    }
    if (!isSha256(file.candidateSha256)) { fail(error, QStringLiteral("Invalid candidate digest")); return std::nullopt; }
    QJsonObject manifest;
    if (!loadManifest(workspace, manifest, error)) return std::nullopt;
    const QJsonObject batch = manifest.value("batches").toObject().value(generationId).toObject();
    if (batch.isEmpty() || batch.value("nodeId").toString() != nodeId) { fail(error, QStringLiteral("Candidate generation is missing")); return std::nullopt; }
    const QJsonObject record = batch.value("files").toObject().value(file.relativePath).toObject();
    if (record.isEmpty()) { fail(error, QStringLiteral("Candidate file is not part of the generation")); return std::nullopt; }
    const QString digest = record.value("sha256").toString();
    if (!isSha256(digest) || digest != file.candidateSha256) { fail(error, QStringLiteral("Candidate digest does not match the persisted batch")); return std::nullopt; }
    std::optional<QByteArray> bytes;
    if (!read(workspace, "candidates/" + generationId + '/' + nodeId + '/' + file.relativePath, bytes, error)) return std::nullopt;
    if (!bytes || sha256(*bytes) != digest) { fail(error, QStringLiteral("Candidate file is missing or changed")); return std::nullopt; }
    return bytes;
}

bool ReviewStore::canApply(const QString &workspace, const QString &nodeId, const QString &generationId,
                           QString *error, const ReviewSession *expectedReview)
{
    if (error) error->clear();
    if (!safeId(nodeId) || !safeId(generationId)) { fail(error, QStringLiteral("Invalid generation or node ID")); return false; }
    std::optional<QByteArray> bytes;
    if (!readRaw(workspace, nodeId, bytes, error)) return false;
    if (!bytes) {
        if (expectedReview) return fail(error, QStringLiteral("Review metadata is missing"));
        return true; // No review state: preserve pre-P2C behavior.
    }
    auto store = parseStore(nodeId, *bytes, error);
    if (!store) return false;
    if (store->lineages.isEmpty()) { fail(error, QStringLiteral("Review metadata has no lineage")); return false; }
    const auto &tip = store->lineages.last().versions.last();
    if (tip.generationId != generationId) {
        fail(error, QStringLiteral("This generation was superseded or archived")); return false;
    }
    if (!tip.submissionId.isEmpty())
        return fail(error, QStringLiteral("Submitted review feedback is pending regeneration."));
    if (expectedReview) {
        if (expectedReview->nodeId != nodeId || expectedReview->id != store->lineages.last().id
            || expectedReview->revision != store->revision || expectedReview->versions.isEmpty()
            || expectedReview->versions.constLast().generationId != generationId)
            return fail(error, QStringLiteral("Review session is stale"));
        for (const auto &comment : store->comments)
            if (comment.generationId == generationId && comment.submissionId.isEmpty())
                return fail(error, QStringLiteral("The current candidate has draft review comments"));
    }
    return true;
}

bool ReviewStore::isCurrentAnchor(const QString &workspace, const ReviewSession &session,
                                  const ReviewAnchor &anchor)
{
    if (session.versions.isEmpty()) return false;
    const ReviewVersion &tip = session.versions.last();
    if (anchor.generationId != tip.generationId) return false;
    const ReviewFile *file = nullptr;
    for (const ReviewFile &candidate : tip.files)
        if (candidate.relativePath == anchor.relativePath) { file = &candidate; break; }
    if (!file || file->candidateSha256 != anchor.candidateSha256) return false;
    QString error;
    if (!readCandidate(workspace, session.nodeId, anchor.generationId, *file, &error)) return false;
    std::optional<QByteArray> current;
    if (!WorkspaceIo::read(workspace, "generated-project/" + anchor.relativePath, current, nullptr)) return false;
    const QString currentHash = current ? sha256(*current) : QString();
    return currentHash == file->baselineSha256;
}
