#include "app/generation_controller.h"
#include "app/generation_plan_dialog.h"
#include "generation/incremental_generation.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QJsonArray>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTranslator>
#include <QtTest>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
BlueprintDocument pipeline()
{
    BlueprintDocument d;
    d.projectId = "sensor-project";
    d.projectName = "Readings";
    d.target = "qt6-widgets-cpp17-cmake";
    for (const auto &id : QStringList{"start", "probe", "filter", "plot", "end"}) {
        BlueprintNode node;
        node.id = node.name = id;
        node.description = "Work for " + id;
        node.type = id == "start" ? NodeType::Start : id == "end" ? NodeType::End
                  : id == "plot" ? NodeType::UiPage : NodeType::LogicModule;
        if (!d.nodes.isEmpty())
            d.edges.append({"flow-" + id, d.nodes.last().id, id, {}});
        d.nodes.append(node);
    }
    d.nodes[1].name = "Sensor";
    d.nodes[2].name = "Format reading";
    d.nodes[3].name = "Dashboard";
    d.nodes[1].outputs = d.nodes[2].inputs = {{"reading", "double", {}}};
    d.nodes[2].outputs = d.nodes[3].inputs = {{"display", "QString", {}}};
    return d;
}

QString source(const QString &node)
{
    return "src/modules/" + node + "/implementation/" + node + ".cpp";
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.flush();
}

const auto manifestPath = QStringLiteral("generation-manifest.json");
const auto receiptPath = QStringLiteral("incremental/module-baselines.json");

class Deferred final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    AiRequest request;
    void generate(const AiRequest &r) override { request = r; }
    void reply(const QString &node)
    {
        const QJsonObject file{{"path", source(node)}, {"content", "// New " + node}};
        const QJsonObject json{{"nodeId", node}, {"summary", "Changed"}, {"files", QJsonArray{file}}};
        emit responseReady(request.requestId, QJsonDocument(json).toJson());
    }
};

GenerationResult candidate(const QString &node)
{
    return {node, "Summary", {{source(node), {}, "// Candidate for " + node}}};
}

bool accepted(const QString &workspace, const QString &node, const QString &identity = "old")
{
    auto result = candidate(node);
    const QString id = "gen-" + node;
    if (!GenerationService::persistCandidate(workspace, id, result, "fake", "fake")) return false;
    auto session = ReviewStore::openInitial(workspace, id, result, identity);
    auto preview = GenerationService::previewCandidate(workspace, id, node, source(node));
    return session && preview && GenerationService::acceptCandidate(workspace, *preview, false, {}, nullptr, &*session);
}

bool seed(const QString &workspace)
{
    return ProjectScaffolder::createRuntime(pipeline(), workspace)
        && accepted(workspace, "probe") && accepted(workspace, "filter") && accepted(workspace, "plot");
}
}

class IncrementalGenerationTest : public QObject
{
    Q_OBJECT
private slots:
    void unchangedAcceptedModulesRequireExplicitSelection()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        GenerationPlanDialog dialog(pipeline(), dir.path(), "old", {});
        auto *list = dialog.findChild<QListWidget *>("generationPlanNodes");
        auto *only = dialog.findChild<QPushButton *>("generationOnlySelected");
        QVERIFY(list && only);
        QCOMPARE(dialog.selectedNodes().size(), 0);
        list->setCurrentRow(1);
        only->click();
        const auto selected = dialog.selectedNodes();
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.first().nodeId, "filter");
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.first(), "old"));
    }

    void propertyOnlyPreviewDoesNotWrite()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto before = readFile(dir.filePath("generation-manifest.json"));
        auto next = pipeline();
        next.nodes[1].constraints.append("Poll every two seconds");
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        GenerationPlanDialog dialog(next, dir.path(), "new", {}, nullptr, update);
        const auto selected = dialog.selectedNodes();
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.first().nodeId, "probe");
        QVERIFY(selected.first().update);
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.first(), "new"));
        dialog.reject();
        QCOMPARE(readFile(dir.filePath("generation-manifest.json")), before);
        QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        QVERIFY(!ProjectScaffolder::createRuntime(next, dir.path()));
    }

    void deferredUpdate_data()
    {
        QTest::addColumn<QString>("scenario");
        for (const auto *name : {"cancel", "provider-error", "late-edit", "success"})
            QTest::newRow(name) << QString(name);
    }

    void deferredUpdate()
    {
        QFETCH(QString, scenario);
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto file = dir.filePath("generated-project/" + source("probe"));
        const auto other = dir.filePath("generated-project/" + source("plot"));
        const auto before = readFile(dir.filePath(manifestPath));
        QVERIFY(writeFile(file, "// unshared manual fix"));
        QVERIFY(writeFile(other, "// unrelated extension"));
        const auto untouched = QFileInfo(other).lastModified();
        auto next = pipeline();
        next.nodes[1].description = "Add a timer";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        GenerationPlanDialog dialog(next, dir.path(), "new", {}, nullptr, update);
        QVERIFY(dialog.selectedNodes().isEmpty()); // manual edits require an explicit choice
        auto *details = dialog.findChild<QPlainTextEdit *>("generationImpactDetails");
        auto *only = dialog.findChild<QPushButton *>("generationOnlySelected");
        QVERIFY(details && details->toPlainText().contains("Edited or missing"));
        QVERIFY(only && only->isEnabled());
        only->click();
        const auto request = dialog.selectedNodes().first();
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), request, "new"));
        QPointer<Deferred> client;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            client = new Deferred(parent);
            return client.data();
        });
        QVERIFY2(controller.startRuntime(next, request.nodeId, dir.path(), {}, {}, request.update, "new"),
                 qPrintable(controller.errorMessage()));
        QTRY_VERIFY(client && !client->request.requestId.isNull());
        const auto prompt = client->request.prompt;
        QVERIFY(prompt.contains("Add a timer"));
        QVERIFY(prompt.contains(source("probe")));
        QVERIFY(!prompt.contains("unshared manual fix"));
        QVERIFY(!prompt.contains("unrelated extension"));
        QVERIFY(!prompt.contains("Work for plot"));
        QVERIFY(!prompt.contains("Work for filter"));
        QVERIFY(!prompt.contains(source("filter")));
        QCOMPARE(readFile(dir.filePath(manifestPath)), before);
        if (scenario == "cancel") {
            controller.cancel();
            if (client) client->reply("probe");
            QCOMPARE(controller.state(), GenerationController::State::Cancelled);
        } else if (scenario == "provider-error") {
            emit client->requestFailed(client->request.requestId, {AiErrorKind::Timeout, 0, {}});
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
        } else if (scenario == "late-edit") {
            QVERIFY(writeFile(file, "// edited while waiting"));
            QVERIFY(!GenerationPlanDialog::canRequest(dir.path(), request, "new"));
            client->reply("probe");
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QCOMPARE(readFile(file), "// edited while waiting");
        } else {
            client->reply("probe");
            QTRY_VERIFY2(controller.state() == GenerationController::State::Success, qPrintable(controller.errorMessage()));
            QVERIFY(controller.candidateBatch());
            const auto batch = *controller.candidateBatch();
            QVERIFY(ProjectScaffolder::createRuntime(next, dir.path()));
            QVERIFY(readFile(dir.filePath(manifestPath)) != before);
            const auto receipt = readFile(dir.filePath(receiptPath));
            QVERIFY(!receipt.isEmpty());
            QVERIFY(!receipt.contains("unshared manual fix"));
            QVERIFY(!receipt.contains("Work for probe"));
            QVERIFY(!receipt.contains("Add a timer"));
            // Even before the editor handles candidateReady, the batch is resumable.
            auto session = ReviewStore::loadLatest(dir.path(), "probe", &error);
            QVERIFY2(session, qPrintable(error));
            QCOMPARE(session->id, batch.generationId);
            QCOMPARE(session->sourceIdentity, "new");
            QCOMPARE(session->versions.size(), 1);
            QCOMPARE(session->versions.first().files.first().baselineContent.value(), "// unshared manual fix");
            auto preview = GenerationService::previewCandidate(dir.path(), batch.generationId, "probe", source("probe"));
            QVERIFY(preview && preview->conflict);
            QCOMPARE(preview->currentContent.value(), "// unshared manual fix");
            QCOMPARE(preview->candidateContent, "// New probe");
            QVERIFY(!GenerationService::acceptCandidate(dir.path(), *preview, false, {}, &error, &*session));
            QVERIFY(writeFile(file, "// newer local version"));
            QVERIFY(!GenerationService::acceptCandidate(dir.path(), *preview, true, {}, &error, &*session));
            QVERIFY(GenerationService::rejectCandidate(dir.path(), batch.generationId, "probe", source("probe"),
                                                       &error, &*session));
            QCOMPARE(readFile(file), "// newer local version");
            GenerationPlanDialog reopened(next, dir.path(), "new", {});
            QVERIFY(reopened.selectedNodes().isEmpty());
            reopened.selectOnly("probe");
            QVERIFY(GenerationPlanDialog::canRequest(dir.path(), reopened.selectedNodes().first(), "new"));
            QVERIFY2(controller.startRuntime(next, "probe", dir.path(), {}), qPrintable(controller.errorMessage()));
            QTRY_VERIFY(client && !client->request.requestId.isNull());
            QVERIFY(client->request.prompt.contains(source("probe")));
            QVERIFY(!client->request.prompt.contains("newer local version"));
            QVERIFY(!client->request.prompt.contains(source("filter")));
            controller.cancel();
        }
        if (scenario != "success") {
            QCOMPARE(readFile(dir.filePath(manifestPath)), before);
            QVERIFY(!QFileInfo::exists(dir.filePath(receiptPath)));
            QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        }
        QCOMPARE(readFile(other), "// unrelated extension");
        QCOMPARE(QFileInfo(other).lastModified(), untouched);
    }

    void localUpdateAndUntrackedExtensions()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto extension = dir.filePath("generated-project/src/modules/probe/implementation/extra.cpp");
        QVERIFY(writeFile(extension, "// handwritten helper"));
        auto next = pipeline();
        next.nodes.first().description = "An updated project introduction";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        GenerationPlanDialog dialog(next, dir.path(), "new", {}, nullptr, update);
        QVERIFY(dialog.selectedNodes().isEmpty());
        auto *button = dialog.findChild<QPushButton *>("updateContractsOnly");
        auto *details = dialog.findChild<QPlainTextEdit *>("generationImpactDetails");
        QVERIFY(button && button->isEnabled());
        QVERIFY(details && details->toPlainText().contains("extra.cpp"));
        button->click();
        QVERIFY(dialog.contractsOnly());
        const auto old = readFile(dir.filePath("generated-project/" + source("probe")));
        QVERIFY2(update->applyContracts(dir.path(), &error), qPrintable(error));
        QVERIFY(ProjectScaffolder::createRuntime(next, dir.path()));
        QCOMPARE(readFile(extension), "// handwritten helper");
        QCOMPARE(readFile(dir.filePath("generated-project/" + source("probe"))), old);
        QVERIFY(!update->applyContracts(dir.path(), &error));
        GenerationPlanDialog revised(next, dir.path(), "new", {});
        revised.selectOnly("probe");
        const auto selected = revised.selectedNodes();
        QCOMPARE(selected.size(), 1);
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.first(), "new"));
        QVERIFY(writeFile(extension, "// edited helper"));
        QVERIFY(!GenerationPlanDialog::canRequest(dir.path(), selected.first(), "new"));
    }

    void addedModuleHasNoPriorReview()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        auto next = pipeline();
        auto format = next.nodes.at(2);
        format.id = format.name = "format";
        format.inputs = format.outputs;
        next.nodes.insert(3, format);
        next.edges[2].source = "format";
        next.edges.insert(2, BlueprintEdge{"to-format", "filter", "format", {}});
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        GenerationPlanDialog dialog(next, dir.path(), "new", {}, nullptr, update);
        const auto selected = dialog.selectedNodes();
        QCOMPARE(selected.size(), 2);
        QCOMPARE(selected.first().nodeId, "format");
        QCOMPARE(selected.last().nodeId, "plot");
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.first(), "new"));
        auto result = candidate("format");
        QVERIFY2(GenerationService::persistCandidate(dir.path(), "add", result, "fake", "fake", &error,
                                                    update.get()), qPrintable(error));
        QVERIFY(ReviewStore::openInitial(dir.path(), "add", result, "new"));
        QVERIFY(ProjectScaffolder::createRuntime(next, dir.path()));
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.last(), "new"));
        QVERIFY(!QFileInfo::exists(dir.filePath("generated-project/" + source("format"))));
        QStringList removed;
        QVERIFY(!IncrementalGeneration::plan(dir.path(), pipeline(), &error, &removed));
        QCOMPARE(removed, QStringList{"format"});
        QVERIFY(error.contains("format"));
        auto renamed = next;
        renamed.nodes[3].id = renamed.edges[2].target = renamed.edges[3].source = "convert";
        QVERIFY(!IncrementalGeneration::plan(dir.path(), renamed, &error, &removed));
        QCOMPARE(removed, QStringList{"format"});
        QVERIFY(error.contains("format") && error.contains("convert"));
    }

    void newReviewWithoutEnoughSnapshotBudgetDoesNotAdvanceWorkspace()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto before = readFile(dir.filePath(manifestPath));
        const auto reviewPath = dir.filePath("reviews/probe.json");
        const auto previous = readFile(reviewPath);
        QJsonArray files;
        for (int i = 0; i < 5; ++i) {
            const auto path = QString("src/modules/probe/implementation/helper%1.cpp").arg(i);
            QVERIFY(writeFile(dir.filePath("generated-project/" + path), QByteArray(220 * 1024, ' ')));
            files.append(QJsonObject{{"path", path}, {"content", "// replacement"}});
        }
        auto next = pipeline();
        next.nodes[1].description += " timed";
        QString error;
        const auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        QPointer<Deferred> client;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            client = new Deferred(parent);
            return client.data();
        });
        QVERIFY(controller.startRuntime(next, "probe", dir.path(), {}, {}, update, "new"));
        QTRY_VERIFY(client && !client->request.requestId.isNull());
        const QJsonObject reply{{"nodeId", "probe"}, {"summary", "Changed"}, {"files", files}};
        emit client->responseReady(client->request.requestId, QJsonDocument(reply).toJson());
        QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
        QVERIFY2(controller.errorMessage().contains("snapshots exceed"), qPrintable(controller.errorMessage()));
        QCOMPARE(readFile(reviewPath), previous);
        QCOMPARE(readFile(dir.filePath(manifestPath)), before);
        QVERIFY(!QFileInfo::exists(dir.filePath(receiptPath)));
        QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        QVERIFY(update->verify(dir.path(), &error));
    }

    void changingAnotherModulesReviewInvalidatesTheTransition()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        auto next = pipeline();
        next.nodes[1].description += " timed";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        const auto manifest = readFile(dir.filePath(manifestPath));
        const auto review = dir.filePath("reviews/plot.json");
        const auto original = readFile(review);
        QVERIFY(writeFile(review, original + "\n"));
        QVERIFY(!update->verify(dir.path(), &error));
        QVERIFY(!GenerationService::persistCandidate(dir.path(), "stale", candidate("probe"),
                                                     "fake", "fake", &error, update.get()));
        QCOMPARE(readFile(dir.filePath(manifestPath)), manifest);
        QCOMPARE(readFile(review), original + "\n");
        QVERIFY(writeFile(review, original));
        QVERIFY(update->verify(dir.path(), &error));
    }

    void unrecognizedPriorBaselineDataCannotBeOverwritten()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        auto next = pipeline();
        next.nodes.first().description += " version 2";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        QVERIFY(update->applyContracts(dir.path(), &error));
        const auto path = dir.filePath(receiptPath);
        auto history = QJsonDocument::fromJson(readFile(path)).object();
        auto records = history["modules"].toObject();
        records["unmanaged"] = "a local annotation";
        history["modules"] = records;
        const auto annotated = QJsonDocument(history).toJson();
        QVERIFY(writeFile(path, annotated));
        next.nodes.first().description += " version 3";
        const auto second = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY(!second);
        QCOMPARE(readFile(path), annotated);
    }

    void missingReviewWrongProjectAndTamperedContractsBlockChanges()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        auto next = pipeline();
        next.projectId = "elsewhere";
        QString error;
        QVERIFY(!IncrementalGeneration::plan(dir.path(), next, &error));
        next = pipeline();
        next.nodes[1].description += " timed";
        const auto path = dir.filePath("generated-project/src/modules/filter/contract.h");
        const auto original = readFile(path);
        QVERIFY(writeFile(path, "// changed"));
        QVERIFY(!IncrementalGeneration::plan(dir.path(), next, &error));
        QVERIFY(writeFile(path, original));
        auto result = candidate("probe");
        QVERIFY(GenerationService::persistCandidate(dir.path(), "pending", result, "fake", "fake"));
        QVERIFY(!IncrementalGeneration::plan(dir.path(), next, &error));
        auto review = ReviewStore::openInitial(dir.path(), "pending", result, "old");
        QVERIFY(review);
        QVERIFY(!IncrementalGeneration::plan(dir.path(), next, &error));
        QVERIFY(GenerationService::cancelCandidate(dir.path(), "pending", "probe", &error, &*review));
        QVERIFY2(IncrementalGeneration::plan(dir.path(), next, &error), qPrintable(error));
        QVERIFY(QFile::rename(dir.filePath("reviews/probe.json"), dir.filePath("backup.json")));
        QVERIFY(!IncrementalGeneration::plan(dir.path(), next, &error));
    }

    void priorReviewEditsRemainConflicts()
    {
        QTemporaryDir dir;
        QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        const auto result = candidate("probe");
        QVERIFY(GenerationService::persistCandidate(dir.path(), "first", result, "fake", "fake"));
        auto review = ReviewStore::openInitial(dir.path(), "first", result, "old");
        auto preview = GenerationService::previewCandidate(dir.path(), "first", "probe", source("probe"));
        QVERIFY(review && preview);
        QVERIFY(GenerationService::acceptCandidate(dir.path(), *preview, false, QByteArray("// manual"),
                                                   nullptr, &*review));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "next", result, "fake", "fake"));
        review = ReviewStore::openInitial(dir.path(), "next", result, "old");
        preview = GenerationService::previewCandidate(dir.path(), "next", "probe", source("probe"));
        QVERIFY(review && preview && preview->conflict);
        QVERIFY(!GenerationService::acceptCandidate(dir.path(), *preview, false, {}, nullptr, &*review));
        QCOMPARE(readFile(dir.filePath("generated-project/" + source("probe"))), "// manual");
    }

#ifdef Q_OS_WIN
    void reviewWriteFailureMustLeaveOldWorkspaceUsable()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto before = readFile(dir.filePath(manifestPath));
        auto next = pipeline();
        next.nodes[1].description += " timed";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        const QString path = QDir::toNativeSeparators(dir.filePath("reviews/probe.json"));
        const auto previous = readFile(path);
        QPointer<Deferred> client;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            client = new Deferred(parent);
            return client.data();
        });
        {
            const auto handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(handle != INVALID_HANDLE_VALUE);
            const auto release = qScopeGuard([&] { CloseHandle(handle); });
            QVERIFY(controller.startRuntime(next, "probe", dir.path(), {}, {}, update, "new"));
            QTRY_VERIFY(client && !client->request.requestId.isNull());
            client->reply("probe");
            QTRY_VERIFY(controller.state() != GenerationController::State::Generating);
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(!controller.candidateBatch());
        }
        QCOMPARE(readFile(path), previous);
        QCOMPARE(readFile(dir.filePath(manifestPath)), before);
        QVERIFY(!QFileInfo::exists(dir.filePath(receiptPath)));
        QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        QVERIFY(update->verify(dir.path(), &error));
        QVERIFY(controller.startRuntime(next, "probe", dir.path(), {}, {}, update, "new"));
        QTRY_VERIFY(client && !client->request.requestId.isNull());
        client->reply("probe");
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);
        const auto batch = controller.candidateBatch();
        const auto resumed = ReviewStore::loadLatest(dir.path(), "probe", &error);
        QVERIFY2(batch && resumed, qPrintable(error));
        QCOMPARE(resumed->id, batch->generationId);
        QCOMPARE(resumed->sourceIdentity, QStringLiteral("new"));
        QVERIFY(ProjectScaffolder::createRuntime(next, dir.path()));
    }

    void lateReplacementFailureRollsBackScaffoldAndCandidate()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        const auto before = readFile(dir.filePath(manifestPath));
        auto next = pipeline();
        next.nodes[1].description += " timed";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        const auto path = QDir::toNativeSeparators(dir.filePath("generated-project/src/contracts/source-blueprint.json"));
        {
            const auto handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(handle != INVALID_HANDLE_VALUE);
            const auto release = qScopeGuard([&] { CloseHandle(handle); });
            QVERIFY(!GenerationService::persistCandidate(dir.path(), "blocked", candidate("probe"),
                                                        "fake", "fake", &error, update.get()));
            QVERIFY2(error.contains("all committed files restored"), qPrintable(error));
        }
        QCOMPARE(readFile(dir.filePath(manifestPath)), before);
        QVERIFY(!QFileInfo::exists(dir.filePath(receiptPath)));
        QVERIFY(!QFileInfo::exists(dir.filePath("candidates/blocked/probe/" + source("probe"))));
        QVERIFY(ProjectScaffolder::createRuntime(pipeline(), dir.path()));
        QVERIFY(update->verify(dir.path(), &error));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "retry", candidate("probe"),
                                                   "fake", "fake", &error, update.get()));
        QVERIFY(ProjectScaffolder::createRuntime(next, dir.path()));
    }
#endif

    void interfaceChangesReachConsumersButNotUnrelatedFiles()
    {
        QTemporaryDir dir;
        QVERIFY(seed(dir.path()));
        auto next = pipeline();
        next.nodes[1].outputs[0].type = next.nodes[2].inputs[0].type = "int";
        QString error;
        auto update = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(update, qPrintable(error));
        QTranslator translator;
        if (qEnvironmentVariableIsSet("BLUEPRINT_P2F6_SCREENSHOTS")) {
            QVERIFY(translator.load(":/i18n/BlueprintEditor_zh_CN.qm"));
            QVERIFY(QCoreApplication::installTranslator(&translator));
        }
        AiProviderSettings provider;
        provider.model = "fixture";
        provider.endpoint = QUrl("https://example.invalid/v1/chat/completions");
        GenerationPlanDialog dialog(next, dir.path(), "new", provider, nullptr, update);
        const auto selected = dialog.selectedNodes();
        QCOMPARE(selected.size(), 2);
        QCOMPARE(selected.at(0).nodeId, "probe");
        QCOMPARE(selected.at(1).nodeId, "filter");
        QVERIFY(!selected.last().update);
        auto *details = dialog.findChild<QPlainTextEdit *>("generationImpactDetails");
        QVERIFY(details && details->toPlainText().contains("filter"));
        QVERIFY(details->toPlainText().contains(source("probe")));
        QVERIFY(details->toPlainText().contains("reading (double)"));
        QVERIFY(details->toPlainText().contains("reading (int)"));
        QVERIFY(!update->applyContracts(dir.path(), &error));
        QVERIFY(!details->toPlainText().contains(source("plot")));
        if (qEnvironmentVariableIsSet("BLUEPRINT_P2F6_SCREENSHOTS")) {
            dialog.show();
            QTest::qWait(100);
            const auto folder = QDir(qEnvironmentVariable("BLUEPRINT_P2F6_SCREENSHOTS"));
            QVERIFY(dialog.grab().save(folder.filePath("incremental.png")));
        }
        const auto file = dir.filePath("generated-project/" + source("filter"));
        const auto original = readFile(file);
        const auto modified = QFileInfo(file).lastModified();
        auto result = candidate("probe");
        result.files[0].content += " v2";
        QVERIFY2(GenerationService::persistCandidate(dir.path(), "v2-probe", result, "fake", "fake",
                                                    &error, update.get()), qPrintable(error));
        auto session = ReviewStore::openInitial(dir.path(), "v2-probe", result, "new", &error);
        QVERIFY2(session, qPrintable(error));
        auto preview = GenerationService::previewCandidate(dir.path(), "v2-probe", "probe", source("probe"));
        QVERIFY(preview && !preview->conflict);
        GenerationPlanDialog pending(next, dir.path(), "new", {});
        auto *resume = pending.findChild<QPushButton *>("resumePlannedReview");
        auto *list = pending.findChild<QListWidget *>("generationPlanNodes");
        QVERIFY(list && resume);
        list->setCurrentRow(0);
        QVERIFY(resume->isEnabled());
        resume->click();
        QCOMPARE(pending.resumeNode(), "probe");
        QVERIFY(GenerationService::acceptCandidate(dir.path(), *preview, false, {}, nullptr, &*session));
        QVERIFY(GenerationPlanDialog::canRequest(dir.path(), selected.last(), "new"));
        GenerationPlanDialog reopened(next, dir.path(), "new", {});
        QCOMPARE(reopened.selectedNodes().size(), 1);
        QCOMPARE(reopened.selectedNodes().first().nodeId, "filter");
        // A second blueprint edit must retain the skipped module's original baseline.
        next.nodes[1].description += " with timer";
        auto second = IncrementalGeneration::plan(dir.path(), next, &error);
        QVERIFY2(second, qPrintable(error));
        GenerationPlanDialog again(next, dir.path(), "third", {}, nullptr, second);
        QCOMPARE(again.selectedNodes().size(), 2);
        QCOMPARE(again.selectedNodes().last().nodeId, "filter");
        QCOMPARE(readFile(file), original);
        QCOMPARE(QFileInfo(file).lastModified(), modified);
    }
};
QTEST_MAIN(IncrementalGenerationTest)
#include "tst_incremental_generation.moc"
