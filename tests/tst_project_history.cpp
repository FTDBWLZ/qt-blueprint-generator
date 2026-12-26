#include "app/project_paths.h"
#include "app/candidate_review_dialog.h"
#include "ai/ai_client.h"
#include <QAction>
#include <QComboBox>
#include <QListWidget>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTimer>
#include "editor_fixture.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"
#include "app/project_history.h"
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace ProjectHistory;
namespace {
bool write(const QString &path, const QByteArray &body)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
        && file.write(body) == body.size();
}

const QString source = QStringLiteral("src/modules/compute/implementation/compute.cpp");
const QString formal = "generated-project/" + source;

class InlineClient final : public IAiClient {
public:
    using IAiClient::IAiClient;
    void generate(const AiRequest &request) override
    {
        emit responseReady(request.requestId,
            R"({"nodeId":"compute","summary":"offline","files":[{"path":"src/modules/compute/implementation/compute.cpp","content":"// accepted"}]})");
    }
};

struct Fixture {
    QTemporaryDir root;
    QString project = root.filePath("blueprint");
    QString workspace = root.filePath("workspace");
    QString blueprint = QDir(project).filePath("blueprint.json");
    QString path(const QString &name) const { return QDir(workspace).filePath(name); }
    bool setup()
    {
        return QDir().mkpath(workspace)
            && write(blueprint, EditorFixture::read(EditorFixture::path("blueprint.json")));
    }
    Store store() const { return Store(project, workspace); }
};
}

class ProjectHistoryTest : public QObject {
    Q_OBJECT
    QTemporaryDir settings;
    std::optional<BlueprintV2Runtime::Plan> plan;
private slots:
    void initTestCase()
    {
        QVERIFY(settings.isValid());
        QCoreApplication::setOrganizationName("HistoryTests");
        QCoreApplication::setApplicationName("Editor");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
    }

    void persistedHistoryRestoresReviewedProjectWithoutChangingOriginal()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, f.workspace, &error), qPrintable(error));
        const GenerationResult generated{"compute", "offline", {{source, {}, "// version one\n"}}};
        QVERIFY(GenerationService::persistCandidate(f.workspace, "v1", generated, "local", "query", &error));
        auto review = ReviewStore::openInitial(f.workspace, "v1", generated, plan->documentSha256, &error);
        QVERIFY2(review, qPrintable(error));
        const auto preview = GenerationService::previewCandidate(f.workspace, "v1", "compute", source, &error);
        QVERIFY(preview);
        QVERIFY2(GenerationService::acceptCandidate(f.workspace, *preview, false, {}, &error, &*review),
                 qPrintable(error));
        const auto original = EditorFixture::read(f.blueprint);
        QVERIFY(write(f.path("incremental/module-baselines.json"), R"({"version":1})"));
        QVERIFY(write(f.path("generated-project/src/manual.cpp"), "// hand-written\n"));
        QVERIFY(write(f.path("generated-project/src/.env"), "API_KEY=ignored"));
        QVERIFY(write(f.path("generated-project/src/CMakeFiles/probe.cpp"), "ignore me"));
        QVERIFY(write(f.path("build/CMakeCache.txt"), "ignore me"));
        QVERIFY(write(f.path("settings.json"), "password=ignored"));
        QVERIFY2(f.store().save("After review", "Passed smoke test", true, &error), qPrintable(error));
        // Construct a fresh store, just as the editor does after restarting.
        const Store reopened = f.store();
        Catalog list;
        QVERIFY2(reopened.list(list, &error), qPrintable(error));
        QCOMPARE(list.versions.size(), 1);
        QCOMPARE(list.versions.first().name, "After review");
        QCOMPARE(list.versions.first().notes, "Passed smoke test");
        QVERIFY(list.bytes > 0);
        QVERIFY(write(f.path(formal), "// edited after checkpoint\n"));
        QVERIFY(QFile::remove(f.path("incremental/module-baselines.json")));
        auto modified = QJsonDocument::fromJson(original).object();
        auto nodes = modified["nodes"].toArray();
        nodes.removeAt(1);
        modified["nodes"] = nodes;
        QVERIFY(write(f.blueprint, QJsonDocument(modified).toJson()));
        Preview diff;
        QVERIFY2(reopened.preview(list.versions.first().id, diff, &error), qPrintable(error));
        QVERIFY(diff.changed.contains("workspace/" + formal));
        QVERIFY(diff.changed.contains("blueprint/blueprint.json"));
        QVERIFY(diff.structure.contains("compute"));
        QVERIFY(!diff.saved.contains("workspace/settings.json"));
        QVERIFY(!diff.saved.contains("workspace/generated-project/src/.env"));
        QVERIFY(!diff.saved.contains("workspace/generated-project/src/CMakeFiles/probe.cpp"));
        QVERIFY(!diff.saved.contains("workspace/build/CMakeCache.txt"));
        QTemporaryDir destination;
        QString restored;
        QVERIFY2(reopened.restore(diff, destination.path(), "Recovered", restored, &error), qPrintable(error));
        QCOMPARE(ProjectPaths::managedRoot(restored), destination.filePath("Recovered"));
        QCOMPARE(EditorFixture::read(QDir(restored).filePath("blueprint.json")), original);
        const QString workspace = destination.filePath("Recovered/workspace");
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, workspace, &error), qPrintable(error));
        const auto copy = ReviewStore::loadLatest(workspace, "compute", &error);
        QVERIFY2(copy, qPrintable(error));
        QCOMPARE(copy->id, review->id);
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath(formal)), "// version one\n");
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath("generated-project/src/manual.cpp")), "// hand-written\n");
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath("incremental/module-baselines.json")), R"({"version":1})");
        QCOMPARE(EditorFixture::read(f.path(formal)), "// edited after checkpoint\n");
        QCOMPARE(EditorFixture::read(f.blueprint), QJsonDocument(modified).toJson());
        QVERIFY(reopened.list(list, &error));
        QCOMPARE(list.versions.size(), 2);
        QVERIFY(!list.versions.first().manual); // safety checkpoint
        QVERIFY(reopened.remove(list.versions.last().id, &error));
        QVERIFY(reopened.list(list, &error));
        QCOMPARE(list.versions.size(), 1);
        Catalog other;
        QVERIFY(Store(restored, workspace).list(other, &error));
        QVERIFY(other.versions.isEmpty());
    }

    void refusesChangedInputAndOccupiedDestination()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error, restored;
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        QVERIFY(write(f.path(formal), "old"));
        QVERIFY(f.store().save("Old", {}, true, &error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        const auto id = list.versions.first().id;
        Preview diff;
        QVERIFY(f.store().preview(id, diff, &error));
        QVERIFY(write(f.path(formal), "new"));
        QTemporaryDir dest;
        QVERIFY(!f.store().restore(diff, dest.path(), "copy", restored, &error));
        QVERIFY(!QFileInfo::exists(dest.filePath("copy")));
        QVERIFY(f.store().preview(id, diff, &error));
        QVERIFY(write(dest.filePath("copy/keep.cpp"), "keep"));
        QVERIFY(!f.store().restore(diff, dest.path(), "copy", restored, &error));
        QCOMPARE(EditorFixture::read(dest.filePath("copy/keep.cpp")), "keep");
        QVERIFY(!f.store().restore(diff, dest.path(), "../other", restored, &error));
        QVERIFY(!f.store().restore(diff, f.workspace, "unsafe", restored, &error));
        QVERIFY(f.store().remove(id, &error));
        QVERIFY(!f.store().restore(diff, dest.path(), "new", restored, &error));
        QCOMPARE(EditorFixture::read(f.path(formal)), "new");
    }

    void rejectsSensitiveContentAndUnsafeFiles()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        QVERIFY(!f.store().save("Title", "sk-project-illustration", true, &error));
        QVERIFY(!f.store().save("Bearer synthetic-value", {}, true, &error));
        QVERIFY(write(f.path(formal), "const char *apiKey = \"synthetic-value\";"));
        QVERIFY(!f.store().save("Unsafe", {}, true, &error));
        QVERIFY(!error.contains("synthetic-value"));
        QVERIFY(write(f.path(formal), "// safe"));
        QVERIFY(write(f.path("reviews/compute.json"), R"({"api\u004bey":"synthetic-value"})"));
        QVERIFY(!f.store().save("Unsafe", {}, true, &error));
        QVERIFY(QFile::remove(f.path("reviews/compute.json")));
        QVERIFY(write(f.path(formal), QByteArray(5 * 1024 * 1024, 'X')));
        QVERIFY(!f.store().save("Too large", {}, true, &error));
        QVERIFY(QFile::remove(f.path(formal)));
        const auto other = f.root.filePath("outside");
        QVERIFY(write(other, "unrelated"));
#ifdef Q_OS_WIN
        QVERIFY(CreateHardLinkW(reinterpret_cast<LPCWSTR>(f.path(formal).utf16()),
                                reinterpret_cast<LPCWSTR>(other.utf16()), nullptr));
#else
        QVERIFY(::link(QFile::encodeName(other), QFile::encodeName(f.path(formal))) == 0);
#endif
        QVERIFY(!f.store().save("Linked", {}, true, &error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        QVERIFY(list.versions.isEmpty());
        QCOMPARE(EditorFixture::read(other), "unrelated");
    }

    void oldReviewBaselinesCannotLeakIntoHistory()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        const QByteArray former = "const char *apiKey = \"illustrative-test-key\";\n";
        QVERIFY(write(f.path(formal), former));
        const GenerationResult clean{"compute", "update", {{source, {}, "// clean\n"}}};
        QVERIFY(GenerationService::persistCandidate(f.workspace, "first", clean, "local", "q", &error));
        auto review = ReviewStore::openInitial(f.workspace, "first", clean, plan->documentSha256, &error);
        QVERIFY2(review, qPrintable(error));
        const auto first = GenerationService::previewCandidate(f.workspace, "first", "compute", source, &error);
        QVERIFY(first);
        QVERIFY2(GenerationService::acceptCandidate(f.workspace, *first, true, {}, &error, &*review),
                 qPrintable(error));
        // The latest version, its candidate and the current source are all clean.
        // The previous lineage still holds a Base64 copy of the replaced source.
        QVERIFY(GenerationService::persistCandidate(f.workspace, "second", clean, "local", "q", &error));
        auto next = ReviewStore::openInitial(f.workspace, "second", clean, plan->documentSha256, &error);
        QVERIFY2(next, qPrintable(error));
        const auto metadata = EditorFixture::read(f.path("reviews/compute.json"));
        QVERIFY(metadata.contains(former.toBase64()));
        QVERIFY(!metadata.contains("illustrative-test-key"));
        QCOMPARE(EditorFixture::read(f.path(formal)), "// clean\n");
        QVERIFY(!f.store().save("Guard", {}, false, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!error.contains("illustrative-test-key"));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        QVERIFY(list.versions.isEmpty());
        QCOMPARE(EditorFixture::read(f.path("reviews/compute.json")), metadata);
    }

    void reviewedFilesInsideBuildNamedFoldersRoundTrip()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        const auto file = QStringLiteral("src/modules/compute/implementation/build/format.cpp");
        const GenerationResult generated{"compute", "format", {{file, {}, "// initial\n"}}};
        QVERIFY2(GenerationService::persistCandidate(f.workspace, "format", generated, "local", "q", &error),
                 qPrintable(error));
        auto review = ReviewStore::openInitial(f.workspace, "format", generated, plan->documentSha256, &error);
        QVERIFY2(review, qPrintable(error));
        const auto preview = GenerationService::previewCandidate(f.workspace, "format", "compute", file, &error);
        QVERIFY(preview);
        QVERIFY(GenerationService::acceptCandidate(f.workspace, *preview, false, {}, &error, &*review));
        const auto relative = "generated-project/" + file;
        QVERIFY(write(f.path(relative), "// hand edited\n"));
        QVERIFY(write(f.path("generated-project/src/modules/compute/implementation/build/transient.cpp"), "// ignored"));
        QVERIFY2(f.store().save("Version", {}, true, &error), qPrintable(error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        Preview diff;
        QVERIFY(f.store().preview(list.versions.first().id, diff, &error));
        QCOMPARE(diff.saved.value("workspace/" + relative), "// hand edited\n");
        QVERIFY(!diff.saved.contains("workspace/generated-project/src/modules/compute/implementation/build/transient.cpp"));
        QTemporaryDir dest;
        QString restored;
        QVERIFY2(f.store().restore(diff, dest.path(), "Recovered", restored, &error), qPrintable(error));
        QCOMPARE(EditorFixture::read(dest.filePath("Recovered/workspace/" + relative)), "// hand edited\n");
    }

    void longCandidateCanBeSnapshottedBeforeAcceptance()
    {
        Fixture f;
        const auto generation = "generation_" + QString(32, 'a');
        const auto candidate = "candidates/" + generation + "/compute/" + source;
        // Match the length that failed in a normal generated output folder.
        f.workspace = f.path(QString(qMax<qsizetype>(1, 261 - f.path(candidate).size()), 'x'));
        QVERIFY(f.path(candidate).size() >= 262);
        QVERIFY(f.setup());
        QString error;
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, f.workspace, &error), qPrintable(error));
        const GenerationResult generated{"compute", "offline", {{source, {}, "// long candidate\n"}}};
        QVERIFY2(GenerationService::persistCandidate(f.workspace, generation, generated, "local", "q", &error),
                 qPrintable(error));
        auto review = ReviewStore::openInitial(f.workspace, generation, generated, plan->documentSha256, &error);
        QVERIFY2(review, qPrintable(error));
        const auto preview = GenerationService::previewCandidate(f.workspace, generation, "compute", source, &error);
        QVERIFY2(preview, qPrintable(error));
        QVERIFY2(f.store().save("Before accepting code", {}, false, &error), qPrintable(error));
        QVERIFY2(GenerationService::acceptCandidate(f.workspace, *preview, false, {}, &error, &*review),
                 qPrintable(error));
        QCOMPARE(EditorFixture::read(f.path(formal)), "// long candidate\n");
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.size(), 1);
        Preview diff;
        QVERIFY2(f.store().preview(list.versions.first().id, diff, &error), qPrintable(error));
        QCOMPARE(diff.saved.value("workspace/" + candidate), "// long candidate\n");
        QVERIFY(!diff.saved.contains("workspace/" + formal));
    }

#ifdef Q_OS_WIN
    void longCandidateAncestorStillRejectsJunctions()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto holder = root.filePath("holder");
        const auto target = root.filePath("target");
        const auto deep = QString(125, 'a') + '/' + QString(125, 'b');
        const auto relative = deep + "/alias/candidate.cpp";
        QVERIFY(root.filePath(deep + "/alias").size() > MAX_PATH);
        QVERIFY(QDir().mkpath(holder));
        QVERIFY(QDir().mkpath(QFileInfo(root.filePath(deep)).absolutePath()));
        QVERIFY(write(QDir(target).filePath("candidate.cpp"), "// original"));
        // Create the junction with short paths, then put it beyond MAX_PATH.
        QProcess link;
        link.start("cmd.exe", {"/d", "/c", "mklink", "/J",
            QDir::toNativeSeparators(QDir(holder).filePath("alias")), QDir::toNativeSeparators(target)});
        QVERIFY(link.waitForFinished());
        if (link.exitCode() != 0) QSKIP("Windows junction creation unavailable");
        const bool moved = QDir().rename(holder, root.filePath(deep));
        const bool exists = QFileInfo::exists(root.filePath(relative));
        const bool allowed = WorkspaceIo::checkPath(root.path(), relative, nullptr);
        const auto alias = QDir(moved ? root.filePath(deep) : holder).filePath("alias");
        const auto extended = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(alias);
        QVERIFY(RemoveDirectoryW(reinterpret_cast<LPCWSTR>(extended.utf16())));
        QVERIFY(moved && exists);
        QVERIFY(!allowed);
        QCOMPARE(EditorFixture::read(QDir(target).filePath("candidate.cpp")), "// original");
    }

    void longSourceStillRejectsHardLinks()
    {
        Fixture f;
        QVERIFY(f.setup());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        const auto folder = f.path("generated-project/src/") + QString(120, 'a') + '/' + QString(120, 'b');
        const auto file = folder + QStringLiteral("/模块 校准.cpp");
        QVERIFY(file.size() > MAX_PATH);
        QVERIFY(write(file, "// original"));
        QString error;
        QVERIFY2(f.store().save("Long source", {}, true, &error), qPrintable(error));
        Catalog catalog;
        QVERIFY(f.store().list(catalog, &error));
        QCOMPARE(catalog.versions.size(), 1);
        Preview preview;
        QVERIFY(f.store().preview(catalog.versions.first().id, preview, &error));
        QTemporaryDir destination;
        QString restored;
        QVERIFY2(f.store().restore(preview, destination.path(), "Copy", restored, &error), qPrintable(error));
        QCOMPARE(EditorFixture::read(destination.filePath("Copy/workspace/" + QDir(f.workspace).relativeFilePath(file))),
                 "// original");
        const auto outside = f.root.filePath("external.cpp");
        const auto extended = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(file);
        QVERIFY(CreateHardLinkW(reinterpret_cast<LPCWSTR>(outside.utf16()),
                                reinterpret_cast<LPCWSTR>(extended.utf16()), nullptr));
        QVERIFY(!f.store().save("Linked", {}, false, &error));
        QCOMPARE(EditorFixture::read(outside), "// original");
    }
#endif

    void refusesAncestorLinkEvenWhenItPointsToOriginalTree()
    {
        Fixture f;
        QVERIFY(f.setup());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        const auto parent = f.path("generated-project/src/authored");
        const auto moved = f.root.filePath("original");
        const auto sourceName = QStringLiteral("模块/热量.cpp");
        QVERIFY(write(QDir(parent).filePath(sourceName), "// retained"));
        QString error;
        QVERIFY2(f.store().save("Original", {}, true, &error), qPrintable(error));
        QVERIFY(QDir().rename(parent, moved));
#ifdef Q_OS_WIN
        QProcess link;
        link.start("cmd.exe", {"/d", "/c", "mklink", "/J", QDir::toNativeSeparators(parent),
                               QDir::toNativeSeparators(moved)});
        QVERIFY(link.waitForFinished());
        if (link.exitCode() != 0) QSKIP("Windows junction creation unavailable");
#else
        QVERIFY(QFile::link(moved, parent));
#endif
        // The nested source and its own parent still have the same identity.
        const bool accepted = f.store().save("Changed path", {}, false, &error);
#ifdef Q_OS_WIN
        const auto junction = QDir::toNativeSeparators(parent);
        QVERIFY(RemoveDirectoryW(reinterpret_cast<LPCWSTR>(junction.utf16())));
#else
        QVERIFY(QFile::remove(parent));
#endif
        QVERIFY(!accepted);
        QCOMPARE(EditorFixture::read(QDir(moved).filePath(sourceName)), "// retained");
        Catalog catalog;
        QVERIFY(f.store().list(catalog, &error));
        QCOMPARE(catalog.versions.size(), 1);
    }

    void handwrittenUnicodeSourceSurvivesRestore()
    {
        Fixture f;
        QVERIFY(f.setup());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        const QString file = QStringLiteral("generated-project/src/模块/校准 记录.cpp");
        const auto bytes = QStringLiteral("// 手写的校准步骤\r\n").toUtf8();
        QVERIFY(write(f.path(file), bytes));
        QString error;
        QVERIFY2(f.store().save("Version", {}, true, &error), qPrintable(error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        Preview diff;
        QVERIFY(f.store().preview(list.versions.first().id, diff, &error));
        QCOMPARE(diff.saved.value("workspace/" + file), bytes);
        QTemporaryDir destination;
        QString recovered;
        QVERIFY2(f.store().restore(diff, destination.path(), "Recovered", recovered, &error), qPrintable(error));
        QCOMPARE(EditorFixture::read(destination.filePath("Recovered/workspace/" + file)), bytes);
    }

    void moduleNameDoesNotTurnItsWorkspaceIntoACache()
    {
        Fixture f;
        QVERIFY(f.setup());
        auto document = plan->document;
        for (auto &node : document.nodes)
            if (node.id == "compute") node.id = "build";
        for (auto &edge : document.edges) {
            if (edge.source == "compute") edge.source = "build";
            if (edge.target == "compute") edge.target = "build";
        }
        QString error;
        QVERIFY2(ProjectScaffolder::createRuntime(document, f.workspace, &error), qPrintable(error));
        QVERIFY(write(f.path("generated-project/src/modules/build/implementation/extra.cpp"), "// edited"));
        QVERIFY2(f.store().save("Version", {}, true, &error), qPrintable(error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        Preview diff;
        QVERIFY(f.store().preview(list.versions.first().id, diff, &error));
        QVERIFY(diff.saved.contains("workspace/generated-project/src/modules/build/contract.h"));
        QVERIFY(diff.saved.contains("workspace/generated-project/tests/build/placeholder.h"));
        QCOMPARE(diff.saved.value("workspace/generated-project/src/modules/build/implementation/extra.cpp"), "// edited");
    }

    void automaticVersionsBracketReviewedGenerationAndSave()
    {
        Fixture f;
        QVERIFY(f.setup());
        MainWindow window([](const AiProviderSettings &, QObject *parent) {
            return new InlineClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        window.show();
        QVERIFY(EditorFixture::open(window, f.project));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(f.workspace);
        QVERIFY(EditorFixture::selectNode(window, 1));
        window.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        Catalog list;
        QString error;
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.size(), 1);
        QCOMPARE(list.versions.first().name, "Before generation");
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(EditorFixture::read(f.path(formal)), "// accepted");
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.size(), 2);
        QCOMPARE(list.versions.first().name, "Before accepting code");
        Preview before;
        QVERIFY2(f.store().preview(list.versions.first().id, before, &error), qPrintable(error));
        QVERIFY(!before.saved.contains("workspace/" + formal));
        QVERIFY(before.saved.contains("workspace/generation-manifest.json"));
        dialog->reject();
        QVERIFY(EditorFixture::removeEdge(window));
        QSignalSpy saved(&window, &MainWindow::v2SaveFinished);
        QVERIFY(window.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.first().name, "Before saving the blueprint");
        QVERIFY(f.store().preview(list.versions.first().id, before, &error));
        QCOMPARE(before.saved.value("blueprint/blueprint.json"), EditorFixture::read(EditorFixture::path("blueprint.json")));
        QCOMPARE(before.saved.value("workspace/" + formal), "// accepted");
    }

    void dialogCreatesConfirmsAndReopensManagedCopy()
    {
        Fixture f;
        QVERIFY(f.setup());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, f.workspace));
        QVERIFY(write(f.path(formal), "// safe value"));
        {
            MainWindow window;
            QVERIFY(window.setLanguage("zh_CN"));
            window.show();
            QVERIFY(EditorFixture::open(window, f.project));
            window.findChild<QLineEdit *>("workspacePathEdit")->setText(f.workspace);
            auto *open = window.findChild<QAction *>("projectHistoryAction");
            QVERIFY(open && open->isEnabled());
            QCOMPARE(open->text(), QString::fromUtf8("工程历史…"));
            QTimer::singleShot(0, &window, [&] {
                auto *history = window.findChild<QDialog *>("projectHistoryDialog");
                QVERIFY(history);
                auto close = qScopeGuard([&] { history->reject(); });
                QTimer::singleShot(0, history, [&] {
                    auto *form = window.findChild<QDialog *>("newVersionDialog");
                    QVERIFY(form);
                    form->findChild<QLineEdit *>("versionName")->setText("Stable");
                    form->findChild<QPlainTextEdit *>("versionNotes")->setPlainText("Known good");
                    QTest::mouseClick(form->findChild<QPushButton *>("confirmVersionButton"), Qt::LeftButton);
                });
                QTest::mouseClick(history->findChild<QPushButton *>("saveVersionButton"), Qt::LeftButton);
                QCOMPARE(history->findChild<QListWidget *>("historyVersions")->count(), 1);
            });
            open->trigger();
        }
        // Reopen the editor with newer disk contents.
        QVERIFY(write(f.path(formal), "// new value"));
        QTemporaryDir destination;
        MainWindow window;
        window.show();
        QVERIFY(EditorFixture::open(window, f.project));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(f.workspace);
        QSignalSpy loaded(&window, &MainWindow::v2LoadFinished);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        QTimer::singleShot(0, &window, [&] {
            auto *history = window.findChild<QDialog *>("projectHistoryDialog");
            QVERIFY(history);
            auto close = qScopeGuard([&] { if (history->isVisible()) history->reject(); });
            auto *choice = history->findChild<QComboBox *>("historyFiles");
            QVERIFY(choice && choice->currentText().contains("compute.cpp"));
            auto *restore = history->findChild<QPushButton *>("restoreVersionButton");
            QVERIFY(restore && restore->isEnabled());
            QTimer::singleShot(0, history, [&] {
                auto *form = window.findChild<QDialog *>("restoreVersionDialog");
                QVERIFY(form);
                QTest::keyClick(form, Qt::Key_Escape);
            });
            restore->click();
            QCOMPARE(EditorFixture::read(f.path(formal)), "// new value");
            Catalog list;
            QString error;
            QVERIFY(f.store().list(list, &error));
            QCOMPARE(list.versions.size(), 1);
            QTimer::singleShot(0, history, [&] {
                auto *form = window.findChild<QDialog *>("restoreVersionDialog");
                QVERIFY(form);
                form->findChild<QLineEdit *>("restoreParent")->setText(destination.path());
                form->findChild<QLineEdit *>("restoreFolder")->setText("Working");
                QTimer::singleShot(1000, form, [form] { form->reject(); });
                QTest::mouseClick(form->findChild<QPushButton *>("confirmRestoreButton"), Qt::LeftButton);
            });
            restore->click();
        });
        window.findChild<QAction *>("projectHistoryAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(loaded.first().first().toBool());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        QCOMPARE(window.projectDirectory(), destination.filePath("Working/blueprint"));
        const auto workspace = window.findChild<QLineEdit *>("workspacePathEdit")->text();
        QCOMPARE(workspace, destination.filePath("Working/workspace"));
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath(formal)), "// safe value");
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspace));
        QCOMPARE(EditorFixture::read(f.path(formal)), "// new value");
    }

    void corruptArchiveCannotWritePathsOrReplaceTheOriginal()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(f.store().save("First", {}, true, &error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        Preview diff;
        QVERIFY(f.store().preview(list.versions.first().id, diff, &error));
        const auto archive = QFileInfo(QSettings().fileName()).dir().filePath("project-history/"
            + ProjectPaths::directoryKey(f.project).section('/', -1) + ".json");
        const auto original = EditorFixture::read(f.blueprint);
        const auto root = QJsonDocument::fromJson(EditorFixture::read(archive)).object();
        auto corrupt = root;
        auto version = root["versions"].toArray().first().toObject();
        QTemporaryDir destination;
        QString restored;
        const QStringList paths{"workspace/../../escape.cpp",
            "workspace/generated-project/src/模块/../../escape.cpp",
            "workspace/generated-project/src/模块/CON.cpp",
            "workspace/generated-project/src/模块/stream:other.cpp"};
        for (const auto &path : paths) {
            auto files = root["versions"].toArray().first().toObject()["files"].toObject();
            files[path] = files.value("blueprint/blueprint.json");
            version["files"] = files;
            corrupt["versions"] = QJsonArray{version};
            QVERIFY(write(archive, QJsonDocument(corrupt).toJson()));
            QVERIFY(!f.store().list(list, &error));
            QVERIFY(!f.store().restore(diff, destination.path(), "Recovered", restored, &error));
            QVERIFY(QDir(destination.path()).isEmpty());
        }
        corrupt = root;
        auto blobs = root["blobs"].toObject();
        blobs[blobs.keys().first()] = "ZmFrZQ==";
        corrupt["blobs"] = blobs;
        QVERIFY(write(archive, QJsonDocument(corrupt).toJson()));
        QVERIFY(!f.store().list(list, &error));
        QVERIFY(!f.store().save("Inconsistent", {}, true, &error));
        QCOMPARE(EditorFixture::read(f.blueprint), original);
    }

    void forgedContentWithMatchingDigestIsStillScreened()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(f.store().save("First", {}, true, &error));
        const auto archive = QFileInfo(QSettings().fileName()).dir().filePath("project-history/"
            + ProjectPaths::directoryKey(f.project).section('/', -1) + ".json");
        const auto original = EditorFixture::read(f.blueprint);
        auto doc = QJsonDocument::fromJson(original).object();
        doc["projectName"] = "API_KEY=synthetic-only";
        const auto body = QJsonDocument(doc).toJson();
        const auto digest = WorkspaceIo::sha256(body);
        auto altered = QJsonDocument::fromJson(EditorFixture::read(archive)).object();
        auto version = altered["versions"].toArray().first().toObject();
        version["files"] = QJsonObject{{"blueprint/blueprint.json", digest}};
        altered["versions"] = QJsonArray{version};
        altered["blobs"] = QJsonObject{{digest, QString::fromLatin1(body.toBase64())}};
        QVERIFY(write(archive, QJsonDocument(altered).toJson()));
        Catalog catalog;
        QVERIFY(!f.store().list(catalog, &error));
        QVERIFY(!f.store().save("Second", {}, false, &error));
        QVERIFY(!error.contains("synthetic-only"));
        QCOMPARE(EditorFixture::read(f.blueprint), original);
    }

    void attemptsWithIdenticalInputsDoNotEvictOlderHistory()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        for (int i = 0; i < MaxVersions - 2; ++i)
            QVERIFY(f.store().save(QString::number(i), {}, true, &error));
        QVERIFY(!f.store().save("Too many pinned", {}, true, &error));
        for (int i = 0; i < 3; ++i)
            QVERIFY(f.store().save("Before generation", {}, false, &error));
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.size(), MaxVersions - 1);
        QCOMPARE(list.versions.last().name, "0");
        QVERIFY(f.store().remove(list.versions.last().id, &error));
        QVERIFY(f.store().save("Free slot", {}, true, &error));
    }

    void boundedAutomaticVersionsKeepNamedOnes()
    {
        Fixture f;
        QVERIFY(f.setup());
        QString error;
        QVERIFY(f.store().save("Keep", {}, true, &error));
        for (int i = 0; i < MaxVersions + 2; ++i) {
            QVERIFY(write(f.blueprint, EditorFixture::read(f.blueprint) + ' '));
            QVERIFY2(f.store().save(QString::number(i), {}, false, &error), qPrintable(error));
        }
        Catalog list;
        QVERIFY(f.store().list(list, &error));
        QCOMPARE(list.versions.size(), MaxVersions);
        QCOMPARE(list.versions.last().name, "Keep");
        QVERIFY(list.bytes <= MaxArchiveBytes);
        // Replacing the project directory must not grant access to prior versions.
        QVERIFY(QDir(f.root.path()).rename("blueprint", "moved"));
        QVERIFY(f.setup());
        QVERIFY(f.store().list(list, &error));
        QVERIFY(list.versions.isEmpty());
    }
};

QTEST_MAIN(ProjectHistoryTest)
#include "tst_project_history.moc"
