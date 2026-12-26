#include "app/generation_plan_dialog.h"

#include "ai/ai_provider_settings.h"
#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/workspace_io.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace {
enum class Decision { New, Pending, Accepted, Rejected, Invalid };
enum ItemRole { NodeId = Qt::UserRole, AwaitingReview, PlannedRequest, Details, Recommended, CanSelect };

struct ModuleState {
    GenerationPlanDialog::Request request;
    Decision decision = Decision::Invalid;
    ReviewStore::InitialStatus initial = ReviewStore::InitialStatus::Invalid;
    QStringList modified;
    QStringList edited;
    QStringList local;
    QString reviewDigest;
    bool current = false;
};

// Inspect only this module's two source folders. A hand-written extension may
// not appear in the manifest yet. Keep it local and require explicit selection.
bool inspectExtensions(const QString &workspace, const QJsonObject &manifest, ModuleState &state)
{
    const auto &id = state.request.nodeId;
    const auto protectedFiles = manifest.value("protectedFiles").toObject();
    const auto tracked = manifest.value("files").toObject();
    QStringList folders{"src/modules/" + id + "/implementation", "tests/" + id};
    const QDir project(QDir(workspace).filePath("generated-project"));
    for (qsizetype i = 0; i < folders.size(); ++i) {
        const auto folder = folders.at(i);
        const QDir dir(project.filePath(folder));
        if (!dir.exists()) continue;
        if (!WorkspaceIo::checkPath(workspace, "generated-project/" + folder, nullptr)
            || !dir.isReadable()) return false;
        const auto entries = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto &file : entries) {
            const auto path = folder + '/' + file.fileName();
            if (file.isDir()) {
                folders.append(path);
                continue;
            }
            if (tracked.contains(path) || protectedFiles.contains(path) || !WorkspaceIo::ownedPath(id, path)) continue;
            std::optional<QByteArray> content;
            if (!file.isFile() || !WorkspaceIo::read(workspace, "generated-project/" + path, content, nullptr,
                                                       GenerationLimits{}.maxFileBytes) || !content)
                return false;
            state.local.append(path);
            state.request.files.insert(path, WorkspaceIo::sha256(*content));
        }
    }
    return true;
}

Decision decision(const QString &workspace, const QString &identity, const QJsonObject &manifest,
                  const std::optional<ReviewSession> &review, ModuleState &state)
{
    const auto &nodeId = state.request.nodeId;
    if (manifest.isEmpty()) {
        // Only a genuinely empty workspace can start without a valid manifest.
        const QDir directory(workspace);
        return !review && directory.isReadable()
            && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
            ? Decision::New : Decision::Invalid;
    }
    if (!manifest.value("modules").toArray().contains(nodeId)) return Decision::Invalid;
    const auto batches = manifest.value("batches").toObject();
    const auto acceptedFiles = manifest.value("files").toObject();
    if (!inspectExtensions(workspace, manifest, state)) return Decision::Invalid;
    if (!review) {
        // Older clients could persist a candidate before opening its review.
        // Missing metadata must not quietly schedule a second paid request.
        for (const auto &value : batches)
            if (value.toObject().value("nodeId") == nodeId) return Decision::Invalid;
        for (const auto &value : acceptedFiles)
            if (value.toObject().value("nodeId") == nodeId) return Decision::Invalid;
        return Decision::New;
    }
    if (review->versions.isEmpty() || state.initial == ReviewStore::InitialStatus::Invalid) return Decision::Invalid;
    state.reviewDigest = review->blueprintSha256;
    state.current = manifest.value("blueprintSha256") == review->blueprintSha256
        && review->sourceIdentity == identity;
    const auto &version = review->versions.last();
    const auto batch = batches.value(version.generationId).toObject();
    const auto files = batch.value("files").toObject();
    const bool cancelled = batch.value("state") == "cancelled";
    if (batch.value("nodeId") != nodeId || (!cancelled && batch.value("state") != "active")
        || files.isEmpty() || files.size() != version.files.size())
        return Decision::Invalid;
    bool rejected = false;
    for (const auto &file : version.files) {
        const auto record = files.value(file.relativePath).toObject();
        if (record.value("sha256") != file.candidateSha256) return Decision::Invalid;
        const auto fileState = record.value("state").toString();
        if (fileState == "pending") return !state.current || cancelled ? Decision::Invalid : Decision::Pending;
        if (fileState == "rejected") {
            rejected = true;
            continue;
        }
        const auto accepted = acceptedFiles.value(file.relativePath).toObject();
        if (fileState != "accepted" || accepted.value("nodeId") != nodeId
            || accepted.value("generationId") != version.generationId) return Decision::Invalid;
    }
    // Check all owned paths, including ones kept from an earlier partial response.
    // A manual edit is a conflict for the new review, never a new trusted baseline.
    for (auto it = acceptedFiles.begin(); it != acceptedFiles.end(); ++it) {
        const auto accepted = it.value().toObject();
        if (accepted.value("nodeId") != nodeId) continue;
        const QString path = "generated-project/" + it.key();
        std::optional<QByteArray> content;
        if (!WorkspaceIo::read(workspace, path, content, nullptr, GenerationLimits{}.maxFileBytes))
            return Decision::Invalid;
        const auto hash = content ? WorkspaceIo::sha256(*content) : QString();
        state.request.files.insert(it.key(), hash);
        if (hash != accepted.value("sha256")) state.modified.append(it.key());
        const auto original = batches.value(accepted.value("generationId").toString()).toObject()
            .value("files").toObject().value(it.key()).toObject();
        if (original.value("sha256") != accepted.value("sha256")) state.edited.append(it.key());
    }
    if (cancelled && !rejected) return Decision::Invalid;
    return rejected ? Decision::Rejected : Decision::Accepted;
}

ModuleState inspect(const QString &workspace, const QString &nodeId, const QString &identity,
                    const QJsonObject &manifest)
{
    ModuleState state;
    state.request.nodeId = nodeId;
    QString error;
    const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, &error);
    if (!error.isEmpty()) return state;
    state.initial = inspection.status;
    state.request.initialRevision = inspection.revision;
    state.decision = decision(workspace, identity, manifest, inspection.session, state);
    return state;
}

QString portSummary(const QVector<PortSpec> &ports)
{
    QStringList labels;
    for (const auto &port : ports) labels.append(port.name + " (" + port.type + ')');
    return labels.isEmpty() ? QStringLiteral("—") : labels.join(", ");
}

QStringList changeLabels(const IncrementalGeneration::Impact &impact)
{
    using Dialog = GenerationPlanDialog;
    const QMap<QString, QString> labels{
        {"name", Dialog::tr("name")}, {"description", Dialog::tr("requirements")},
        {"type", Dialog::tr("node type")}, {"inputs", Dialog::tr("input ports")},
        {"outputs", Dialog::tr("output ports")}, {"upstream", Dialog::tr("upstream interface")},
        {"constraints", Dialog::tr("constraints")}, {"acceptanceCriteria", Dialog::tr("acceptance criteria")},
        {"namespace", Dialog::tr("project namespace")}, {"new", Dialog::tr("New")}
    };
    QStringList result;
    for (const auto &key : impact.fields) result.append(labels.value(key));
    return result;
}
}

GenerationPlanDialog::GenerationPlanDialog(const BlueprintDocument &document, const QString &workspace,
                                           const QString &identity, const AiProviderSettings &provider,
                                           QWidget *parent, IncrementalGeneration::PlannedUpdate transition)
    : QDialog(parent), m_nodes(new QListWidget(this)), m_update(std::move(transition))
{
    setObjectName("generationPlanDialog");
    setWindowTitle(tr("Generation plan"));
    resize(720, 540);
    auto *layout = new QVBoxLayout(this);
    const auto label = [this, layout](const QString &message) {
        auto *text = new QLabel(message, this);
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        layout->addWidget(text);
        return text;
    };
    auto *heading = label(tr("Choose modules to generate or resume a review"));
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    label(tr("Model %1 on %2").arg(provider.model, provider.displayOrigin()));
    label(tr("Workspace: %1").arg(workspace));
    auto *notice = label({});
    notice->setVisible(bool(m_update));
    auto *selection = new QHBoxLayout;
    auto *affected = new QPushButton(tr("Select affected modules"), this);
    affected->setObjectName("generationSelectAffected");
    affected->setAutoDefault(false);
    affected->setToolTip(tr("Select new and affected modules. Local edits and rejected requests require a manual choice."));
    auto *only = new QPushButton(tr("Only this module"), this);
    only->setObjectName("generationOnlySelected");
    only->setAutoDefault(false);
    only->setToolTip(tr("Clear the other checks and select this module, including an already accepted one."));
    selection->addWidget(affected);
    selection->addWidget(only);
    selection->addStretch();
    layout->addLayout(selection);

    m_nodes->setObjectName("generationPlanNodes");
    m_nodes->setWordWrap(true);
    m_nodes->setSpacing(3);
    int pending = 0;
    layout->addWidget(m_nodes, 2);
    QJsonObject manifest;
    if (m_update) manifest = m_update->previewManifest();
    else if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)) manifest = {};
    auto baseline = m_update ? m_update->baseline() : IncrementalGeneration::fingerprints(document);
    QVector<ModuleState> modules;
    for (const auto &node : document.nodes) {
        if (node.type != NodeType::LogicModule && node.type != NodeType::UiPage) continue;
        auto module = inspect(workspace, node.id, identity, manifest);
        if (module.decision == Decision::New) baseline.remove(node.id);
        if (!m_update && !module.reviewDigest.isEmpty()
            && module.reviewDigest != manifest.value("blueprintSha256")) {
            auto earlier = IncrementalGeneration::previousFields(workspace, manifest, node.id, module.reviewDigest,
                                                                module.request.initialRevision.generationId);
            if (earlier) baseline.insert(node.id, *earlier);
            else module.decision = Decision::Invalid;
        }
        modules.append(std::move(module));
    }
    const auto impacts = IncrementalGeneration::compare(document, baseline);
    const bool local = m_update && m_update->contractsOnlyAvailable();
    notice->setText(local
        ? tr("No module requirements or interfaces changed. Update project files without an AI request.")
        : tr("The first valid response updates the listed contract files. Your source files still require review."));
    int index = 0;
    int firstAffected = -1;
    for (const auto &node : document.nodes) {
        if (node.type != NodeType::LogicModule && node.type != NodeType::UiPage) continue;
        const auto &module = modules.at(index++);
        const auto state = module.decision;
        const auto impact = impacts.value(node.id);
        const bool manual = !module.modified.isEmpty() || !module.edited.isEmpty() || !module.local.isEmpty();
        const bool eligible = state == Decision::New || state == Decision::Rejected || state == Decision::Accepted;
        const bool selectByDefault = !manual
            && (state == Decision::New || (state == Decision::Accepted && impact.affected()));
        QString status;
        switch (state) {
        case Decision::New: status = tr("New"); break;
        case Decision::Pending: ++pending; status = tr("Awaiting review"); break;
        case Decision::Accepted:
            status = impact.affected() ? tr("Changed: %1").arg(changeLabels(impact).join(", ")) : tr("Accepted");
            break;
        case Decision::Rejected: status = tr("Rejected. Select this row and press Space to toggle retry."); break;
        case Decision::Invalid: status = tr("Review unavailable or outdated"); break;
        }
        if (manual) status += tr(" · Local edits");
        const auto error = initialRequestError(module.initial);
        if ((eligible || state == Decision::Invalid) && !error.isEmpty()) status = error;
        auto *item = new QListWidgetItem(tr("%1  ·  %2  ·  %3").arg(node.name, node.id, status), m_nodes);
        item->setData(NodeId, node.id);
        item->setData(AwaitingReview, state == Decision::Pending);
        item->setData(CanSelect, eligible && error.isEmpty());
        item->setData(Recommended, selectByDefault && error.isEmpty());
        item->setData(PlannedRequest, QVariant::fromValue(module.request));
        QStringList details;
        if (impact.fields.contains("inputs") || impact.fields.contains("outputs")) {
            const auto old = m_update ? m_update->previousPorts(node.id) : IncrementalGeneration::Update::Ports{};
            const auto ports = [&](const QVector<PortSpec> &before, const QVector<PortSpec> &after) {
                const auto from = portSummary(before);
                const auto to = portSummary(after);
                return m_update && from != to ? tr("%1 → %2").arg(from, to) : to;
            };
            if (impact.fields.contains("inputs")) details << tr("Inputs: %1").arg(ports(old.inputs, node.inputs));
            if (impact.fields.contains("outputs")) details << tr("Outputs: %1").arg(ports(old.outputs, node.outputs));
        }
        if (!impact.consumers.isEmpty())
            details << tr("Check downstream: %1").arg(impact.consumers.join(", "));
        if (impact.fields.contains("inputs") || impact.fields.contains("outputs")
            || impact.fields.contains("upstream") || impact.fields.contains("type"))
            details << tr("The old source may not build with the new interface. Reopen the plan and select the module to retry.");
        if (!module.modified.isEmpty())
            details << tr("Edited or missing on disk: %1").arg(module.modified.join(", "));
        if (!module.local.isEmpty())
            details << tr("Other local files: %1").arg(module.local.join(", "));
        if (!module.edited.isEmpty())
            details << tr("Edited during review: %1").arg(module.edited.join(", "));
        if (manual)
            details << tr("Compare the current file and candidate before accepting. Skipping keeps the current file.");
        auto owned = module.request.files.keys();
        for (const auto &path : module.local) owned.removeAll(path);
        if (!owned.isEmpty())
            details << tr("Owned files: %1").arg(owned.join(", "));
        else
            details << tr("Allowed folders: src/modules/%1/implementation/ and tests/%1/").arg(node.id);
        if (m_update)
            details << tr("Contract changes: %1").arg(m_update->changedPaths().join(", "));
        item->setData(Details, details.join('\n'));
        if (eligible && error.isEmpty() && (state != Decision::Accepted || impact.affected() || manual)) {
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(selectByDefault ? Qt::Checked : Qt::Unchecked);
            if (firstAffected < 0 && impact.affected()) firstAffected = index - 1;
        } else {
            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
        }
    }
    auto *details = new QPlainTextEdit(this);
    details->setObjectName("generationImpactDetails");
    details->setAccessibleName(tr("Affected files and dependencies"));
    details->setReadOnly(true);
    details->setMinimumHeight(60);
    layout->addWidget(details, 1);
    auto *count = label({});
    count->setObjectName("generationPlanCount");
    label(tr("Each request sends module instructions, contracts and approved file paths to the provider and may incur charges. "
             "Accept all files and close each review to continue. Closing early or rejecting a file stops the queue."));
    auto *actions = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    layout->addWidget(actions);
    auto *resume = actions->addButton(tr("Resume review"), QDialogButtonBox::ActionRole);
    resume->setObjectName("resumePlannedReview");
    auto *contracts = actions->addButton(tr("Update project files only"), QDialogButtonBox::ActionRole);
    contracts->setObjectName("updateContractsOnly");
    contracts->setAutoDefault(false);
    contracts->setVisible(local);
    connect(contracts, &QPushButton::clicked, this, [this] {
        m_contractsOnly = true;
        accept();
    });
    auto *start = actions->addButton(tr("Start generation"), QDialogButtonBox::ActionRole);
    start->setObjectName("startGenerationPlan");
    start->setProperty("role", "primary");
    start->setToolTip(tr("Check one or more modules before starting."));
    resume->setToolTip(tr("Select a module awaiting review. Resuming sends no request."));
    start->setAutoDefault(false);
    resume->setAutoDefault(false);
    actions->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    actions->button(QDialogButtonBox::Cancel)->setDefault(true);
    const auto update = [this, count, start, resume, pending, only, details, contracts, local] {
        const auto size = selectedNodes().size();
        count->setText(tr("Selected modules: %1    Planned AI requests: %1").arg(size)
                       + tr("    Awaiting review: %1").arg(pending));
        start->setEnabled(size > 0);
        contracts->setEnabled(local && size == 0);
        const auto *row = m_nodes->currentItem();
        resume->setEnabled(row && row->data(AwaitingReview).toBool());
        only->setEnabled(row && row->data(CanSelect).toBool());
        if (row) details->setPlainText(row->data(Details).toString());
    };
    connect(affected, &QPushButton::clicked, this, [this, update] {
        const QSignalBlocker guard(m_nodes);
        for (int i = 0; i < m_nodes->count(); ++i) {
            auto *item = m_nodes->item(i);
            if (!item->data(CanSelect).toBool()) continue;
            const bool selected = item->data(Recommended).toBool();
            if (selected) item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            if (item->flags().testFlag(Qt::ItemIsUserCheckable))
                item->setCheckState(selected ? Qt::Checked : Qt::Unchecked);
        }
        update();
    });
    connect(only, &QPushButton::clicked, this, [this] { selectOnly(m_nodes->currentItem()->data(NodeId).toString()); });
    connect(m_nodes, &QListWidget::itemChanged, this, update);
    connect(m_nodes, &QListWidget::currentRowChanged, this, update);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(start, &QPushButton::clicked, this, &QDialog::accept);
    connect(resume, &QPushButton::clicked, this, [this] {
        m_resumeNode = m_nodes->currentItem()->data(NodeId).toString();
        accept();
    });
    if (m_nodes->count()) m_nodes->setCurrentRow(firstAffected < 0 ? 0 : firstAffected);
    update();
}

void GenerationPlanDialog::selectOnly(const QString &nodeId)
{
    for (int i = 0; i < m_nodes->count(); ++i) {
        auto *item = m_nodes->item(i);
        const bool select = item->data(NodeId).toString() == nodeId;
        if (select) m_nodes->setCurrentRow(i);
        if (!item->data(CanSelect).toBool()) continue;
        if (select) item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        if (item->flags().testFlag(Qt::ItemIsUserCheckable))
            item->setCheckState(select ? Qt::Checked : Qt::Unchecked);
    }
}

QVector<GenerationPlanDialog::Request> GenerationPlanDialog::selectedNodes() const
{
    QVector<Request> requests;
    for (int i = 0; i < m_nodes->count(); ++i) {
        const auto *item = m_nodes->item(i);
        if (item->flags().testFlag(Qt::ItemIsUserCheckable) && item->checkState() == Qt::Checked)
            requests.append(item->data(PlannedRequest).value<Request>());
    }
    if (!requests.isEmpty()) requests.first().update = m_update;
    return requests;
}

QString GenerationPlanDialog::initialRequestError(ReviewStore::InitialStatus status)
{
    switch (status) {
    case ReviewStore::InitialStatus::Ready: return {};
    case ReviewStore::InitialStatus::HistoryFull: return tr("Review history full. Use a new workspace.");
    case ReviewStore::InitialStatus::PendingBatch:
        return tr("Candidate missing its review. Keep this workspace and use a new one.");
    case ReviewStore::InitialStatus::Invalid: return tr("Review unavailable or outdated");
    }
    Q_UNREACHABLE();
}

bool GenerationPlanDialog::canRequest(const QString &workspace, const Request &expected, const QString &identity)
{
    QJsonObject manifest;
    if (expected.update) {
        if (!expected.update->verify(workspace, nullptr)) return false;
        manifest = expected.update->previewManifest();
    } else if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)) manifest = {};
    const auto current = inspect(workspace, expected.nodeId, identity, manifest);
    return current.initial == ReviewStore::InitialStatus::Ready
        && (current.decision == Decision::New || current.decision == Decision::Rejected
            || current.decision == Decision::Accepted)
        && current.request.files == expected.files
        && current.request.initialRevision == expected.initialRevision;
}

bool GenerationPlanDialog::accepted(const QString &workspace, const QString &nodeId, const QString &identity,
                                    const QString &sessionId)
{
    QJsonObject manifest;
    if (sessionId.isEmpty() || !WorkspaceIo::loadManifest(workspace, manifest, nullptr)) return false;
    const auto current = inspect(workspace, nodeId, identity, manifest);
    return current.current && current.modified.isEmpty()
        && current.request.initialRevision.reviewId == sessionId && current.decision == Decision::Accepted;
}
