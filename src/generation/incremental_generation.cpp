#include "generation/incremental_generation.h"

#include "blueprint/blueprint_serializer.h"
#include "generation/ir_compiler.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QCoreApplication>
#include <QDir>
#include <QRegularExpression>
#include <algorithm>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

namespace IncrementalGeneration {
namespace {
using namespace WorkspaceIo;
const auto receiptPath = QStringLiteral("incremental/module-baselines.json");
const auto formal = QStringLiteral("generated-project/");
const auto sourcePath = QStringLiteral("src/contracts/source-blueprint.json");
const auto manifestPath = QStringLiteral("generation-manifest.json");
constexpr qint64 maxContractBytes = 32LL * 1024 * 1024;

QString digest(const QJsonValue &value)
{
    return sha256(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact));
}

QString staleMessage()
{
    return QCoreApplication::translate("IncrementalGeneration",
        "The workspace changed. Reopen the generation plan to review the current files.");
}

bool boundedRead(const QString &workspace, const QString &path,
                 std::optional<QByteArray> &data, QString *error)
{
    return read(workspace, path, data, error, maxContractBytes);
}

bool currentHash(const QString &workspace, const QString &path, QString &hash, QString *error)
{
    std::optional<QByteArray> content;
    if (!boundedRead(workspace, path, content, error)) return false;
    hash = content ? sha256(*content) : QString();
    return true;
}

bool settled(const QJsonObject &batch)
{
    const auto files = batch.value("files").toObject();
    if (files.isEmpty()) return false;
    for (const auto &record : files) {
        const auto value = record.toObject().value("state");
        if (value != "accepted" && value != "rejected") return false;
    }
    return true;
}

bool validRecord(const QString &nodeId, const QJsonObject &record, const QJsonObject &manifest)
{
    static const QRegularExpression hash(QStringLiteral("\\A[a-f0-9]{64}\\z"));
    const auto generation = record.value("generation").toString();
    const auto batch = manifest.value("batches").toObject().value(generation).toObject();
    const auto fields = record.value("fields").toObject();
    if (record.size() != 3 || fields.size() != 9 || batch.value("nodeId") != nodeId
        || !settled(batch) || !hash.match(record.value("blueprint").toString()).hasMatch()) return false;
    for (const auto *key : {"namespace", "type", "name", "description", "constraints",
                            "acceptanceCriteria", "inputs", "outputs", "upstream"})
        if (!hash.match(fields.value(key).toString()).hasMatch()) return false;
    return true;
}

QJsonObject receipt(const QString &workspace)
{
    std::optional<QByteArray> bytes;
    if (!boundedRead(workspace, receiptPath, bytes, nullptr) || !bytes) return {};
    return QJsonDocument::fromJson(*bytes).object();
}
}

Fingerprints fingerprints(const BlueprintDocument &document)
{
    // Use the same public interfaces and namespace as the prompt and compiler.
    // Never put the body of a neighbouring module into a change fingerprint:
    // changing its implementation alone should not trigger another request.
    const auto ir = IrCompiler::compile(document);
    const auto ns = digest(ir.value("project").toObject().value("namespace"));
    Fingerprints result;
    for (const auto &entry : ir.value("modules").toArray()) {
        const auto module = entry.toObject();
        QJsonObject fields{{"namespace", ns}};
        for (const auto *key : {"type", "name", "description", "constraints",
                                "acceptanceCriteria", "inputs", "outputs"})
            fields[key] = digest(module.value(key));
        QJsonArray inputs;
        for (const auto &upstream : module.value("upstream").toArray()) {
            const auto predecessor = upstream.toObject();
            inputs.append(QJsonArray{predecessor.value("id"), predecessor.value("type"),
                                     predecessor.value("label"), predecessor.value("outputs")});
        }
        fields["upstream"] = digest(inputs);
        result.insert(module.value("id").toString(), fields);
    }
    return result;
}

QMap<QString, Impact> compare(const BlueprintDocument &document, const Fingerprints &baseline)
{
    const auto current = fingerprints(document);
    QHash<QString, QStringList> outgoing;
    for (const auto &edge : document.edges)
        outgoing[edge.source].append(edge.target);
    QMap<QString, Impact> result;
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        Impact &impact = result[it.key()];
        const auto prior = baseline.value(it.key());
        if (prior.isEmpty()) {
            impact.fields.append("new");
        } else {
            for (auto field = it->begin(); field != it->end(); ++field)
                if (prior.value(field.key()) != field.value()) impact.fields.append(field.key());
        }
        if (!impact.fields.contains("outputs") && !impact.fields.contains("type")
            && !impact.fields.contains("new")) continue;
        // Show the dependency chain, but only schedule direct interface changes.
        // Later consumers see the same inputs if an intermediate contract is stable.
        QSet<QString> visited{it.key()};
        QStringList queue{it.key()};
        for (qsizetype i = 0; i < queue.size(); ++i) {
            for (const auto &next : outgoing.value(queue[i])) {
                if (visited.contains(next)) continue;
                visited.insert(next);
                queue.append(next);
                if (current.contains(next)) impact.consumers.append(next);
            }
        }
    }
    return result;
}

std::optional<QJsonObject> previousFields(const QString &workspace, const QJsonObject &manifest,
                                          const QString &nodeId, const QString &reviewDigest,
                                          const QString &generationId)
{
    const auto history = receipt(workspace);
    if (history.value("version") != 1 || manifest.value("version") != 2
        || history.value("target") != manifest.value("blueprintSha256")) return std::nullopt;
    const auto record = history.value("modules").toObject().value(nodeId).toObject();
    if (history.size() != 3 || record.value("blueprint") != reviewDigest
        || record.value("generation") != generationId || !validRecord(nodeId, record, manifest))
        return std::nullopt;
    return record.value("fields").toObject();
}

bool Update::verifyFiles(const QString &workspace, QString *error) const
{
    for (auto it = m_expected.cbegin(); it != m_expected.cend(); ++it) {
        QString hash;
        if (!currentHash(workspace, it.key(), hash, error)) return false;
        if (hash != it.value()) return fail(error, staleMessage() + " " + it.key());
    }
    return true;
}

bool Update::verify(const QString &workspace, QString *error) const
{
    QJsonObject manifest;
    if (QDir(workspace) != QDir(m_workspace) || !loadManifestSnapshot(workspace, manifest, error)
        || manifest != m_original) return fail(error, staleMessage());
    return verifyFiles(workspace, error);
}

bool Update::applyContracts(const QString &workspace, QString *error) const
{
    if (!m_contractsOnly) return fail(error, staleMessage());
    const auto writer = lockManifest(workspace, error);
    QJsonObject manifest;
    QMap<QString, QByteArray> writes;
    QMap<QString, QString> expected;
    if (!writer || !loadManifest(workspace, manifest, error)
        || !stage(workspace, manifest, writes, expected, error))
        return false;
    writes[manifestPath] = json(manifest);
    return transaction(workspace, writes, error, expected);
}

bool Update::stage(const QString &workspace, QJsonObject &manifest, QMap<QString, QByteArray> &writes,
                   QMap<QString, QString> &expected, QString *error) const
{
    if (QDir(workspace) != QDir(m_workspace) || manifest != m_original)
        return fail(error, staleMessage());
    if (!verifyFiles(workspace, error)) return false;
    manifest = m_target.manifest;
    manifest["batches"] = m_original.value("batches");
    manifest["files"] = m_original.value("files");
    for (auto it = m_delta.cbegin(); it != m_delta.cend(); ++it)
        writes[formal + it.key()] = it.value();
    writes[receiptPath] = m_receipt;
    expected = m_expected;
    return true;
}

PlannedUpdate plan(const QString &workspace, const BlueprintDocument &document, QString *error,
                   QStringList *removedIds)
{
    if (error) error->clear();
    if (removedIds) removedIds->clear();
    auto update = std::shared_ptr<Update>(new Update);
    update->m_workspace = workspace;
    auto &manifest = update->m_original;
    if (!loadManifestSnapshot(workspace, manifest, error) || manifest.value("version") != 2) return {};
    std::optional<QByteArray> source;
    if (!boundedRead(workspace, formal + sourcePath, source, error) || !source) return {};
    const auto oldDocument = BlueprintSerializer::fromJson(*source, error);
    if (!oldDocument || oldDocument->projectId != document.projectId
        || oldDocument->target != document.target) {
        fail(error, QCoreApplication::translate("IncrementalGeneration",
            "This workspace belongs to a different project or target."));
        return {};
    }
    // Do not trust the manifest to define which old files we can overwrite.
    // Reproduce the old contracts locally before authorizing a transition.
    const auto old = ProjectScaffolder::renderRuntime(*oldDocument, error);
    if (!old) return {};
    for (const auto *key : {"blueprintSha256", "protectedFiles", "modules"}) {
        if (old->manifest.value(key) != manifest.value(key)) {
            fail(error, QCoreApplication::translate("IncrementalGeneration",
                "The old scaffold does not match its manifest. Check the workspace."));
            return {};
        }
    }
    auto next = ProjectScaffolder::renderRuntime(document, error);
    if (!next || next->manifest.value("blueprintSha256") == manifest.value("blueprintSha256")) return {};
    update->m_target = std::move(*next);
    const auto &target = update->m_target;
    const auto targetModules = target.manifest.value("modules").toArray();
    const auto oldModules = manifest.value("modules").toArray();
    QStringList removed, added;
    for (const auto &id : oldModules)
        if (!targetModules.contains(id)) removed.append(id.toString());
    if (!removed.isEmpty()) {
        // CMake discovers sources recursively and review history still refers
        // to these IDs. Never delete, move or silently reassign a user's code.
        for (const auto &id : targetModules)
            if (!oldModules.contains(id)) added.append(id.toString());
        if (removedIds) *removedIds = removed;
        fail(error, QCoreApplication::translate("IncrementalGeneration",
            "Removed or renamed module IDs: %1. New IDs: %2. Restore the original IDs or use a new workspace "
            "to keep the previous source files and reviews.").arg(removed.join(", "),
                added.isEmpty() ? QStringLiteral("—") : added.join(", ")));
        return {};
    }
    update->m_preview = manifest;
    update->m_preview["modules"] = targetModules; // New IDs may start with no previous review.

    const auto originalFields = fingerprints(*oldDocument);
    QJsonObject records;
    const auto batches = manifest.value("batches").toObject();
    QSet<QString> existing;
    for (const auto &value : batches) existing.insert(value.toObject().value("nodeId").toString());
    for (const auto &value : oldModules) {
        const auto id = value.toString();
        const auto inspection = ReviewStore::inspectInitial(workspace, id, manifest, error);
        if ((inspection.status != ReviewStore::InitialStatus::Ready
             && inspection.status != ReviewStore::InitialStatus::HistoryFull)
            || (existing.contains(id) && !inspection.session)
            || (inspection.session && !settled(inspection.revision.batch))) {
            fail(error, QCoreApplication::translate("IncrementalGeneration",
                "Resolve the previous review for %1 in the original blueprint before updating this workspace.").arg(id));
            return {};
        }
        // Every baseline depends on the exact review we inspected, even for
        // modules that won't be regenerated on this pass.
        update->m_expected.insert(inspection.metadataPath, inspection.metadataSha256);
        if (!inspection.session) continue;
        const auto reviewDigest = inspection.session->blueprintSha256;
        const auto generation = inspection.revision.generationId;
        auto fields = originalFields.value(id);
        if (reviewDigest != manifest.value("blueprintSha256")) {
            auto earlier = previousFields(workspace, manifest, id, reviewDigest, generation);
            if (!earlier) { fail(error, staleMessage()); return {}; }
            fields = *earlier;
        }
        update->m_baseline.insert(id, fields);
        records[id] = QJsonObject{{"generation", generation}, {"blueprint", reviewDigest}, {"fields", fields}};
    }

    const auto impacts = compare(document, update->m_baseline);
    update->m_contractsOnly = std::none_of(impacts.cbegin(), impacts.cend(),
                                          [](const auto &impact) { return impact.affected(); });
    for (const auto &node : oldDocument->nodes)
        if (update->m_baseline.contains(node.id))
            update->m_ports.insert(node.id, {node.inputs, node.outputs});

    // A receipt carries only field fingerprints and provenance. Do not clone
    // prompts, code, credentials, build caches or the user's entire workspace.
    std::optional<QByteArray> prior;
    if (!boundedRead(workspace, receiptPath, prior, error)) return {};
    if (prior) {
        const auto history = QJsonDocument::fromJson(*prior).object();
        // Check the entire old receipt before replacing it, including entries
        // superseded by newer reviews and thus no longer used for comparison.
        const auto modules = history.value("modules").toObject();
        bool valid = history.size() == 3 && history.value("version") == 1
            && history.value("target") == manifest.value("blueprintSha256") && history.value("modules").isObject();
        for (auto it = modules.begin(); valid && it != modules.end(); ++it)
            valid = validRecord(it.key(), it.value().toObject(), manifest);
        if (!valid) {
            fail(error, QCoreApplication::translate("IncrementalGeneration",
                "Cannot verify the incremental baseline. Keep this workspace and use a new one."));
            return {};
        }
    }
    update->m_expected[receiptPath] = prior ? sha256(*prior) : QString();
    update->m_receipt = json({{"version", 1}, {"target", target.manifest.value("blueprintSha256")},
                              {"modules", records}});
    for (auto it = target.files.cbegin(); it != target.files.cend(); ++it) {
        const auto original = old->files.constFind(it.key());
        update->m_expected[formal + it.key()] = original == old->files.cend() ? QString() : sha256(*original);
        if (original == old->files.cend() || *original != it.value())
            update->m_delta.insert(it.key(), it.value());
    }
    const auto files = manifest.value("files").toObject();
    for (auto it = files.begin(); it != files.end(); ++it) {
        const auto path = formal + it.key();
        if (update->m_expected.contains(path)) { fail(error, staleMessage()); return {}; }
        if (!currentHash(workspace, path, update->m_expected[path], error)) return {};
    }
    if (!currentHash(workspace, manifestPath, update->m_expected[manifestPath], error)
        || !update->verify(workspace, error)) return {};
    return update;
}
}
