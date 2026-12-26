#include "editor_fixture.h"
#include "app/main_window.h"
#include "app/candidate_review_dialog.h"
#include "app/workspace_browser_widget.h"
#include "ai/fake_ai_client.h"
#include "generation/project_scaffolder.h"
#include "blueprint/blueprint_validator.h"
#include <QAction>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QtTest>

namespace {
class DeferredClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    AiRequest request;
    void generate(const AiRequest &value) override { request = value; }
};
QByteArray response()
{
    return "{\"nodeId\":\"compute\",\"summary\":\"done\",\"files\":[{\"path\":\"src/modules/compute/implementation/worker.cpp\",\"content\":\"// candidate\"}]}";
}
class SynchronousClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    void generate(const AiRequest &value) override { emit responseReady(value.requestId, response()); }
};
bool prepare(MainWindow &window, const QString &workspace)
{
    auto *directory = new QTemporaryDir;
    QObject::connect(&window, &QObject::destroyed, [directory] { delete directory; });
    window.show();
    if (!EditorFixture::install(window, directory->path())) return false;
    window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace);
    return EditorFixture::selectNode(window, 1);
}
QByteArray readFile(const QString &path)
{
    QFile f(path); if (!f.open(QIODevice::ReadOnly)) return {}; return f.readAll();
}
bool writeFile(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QMap<QString, QByteArray> fileHashes(const QString &root)
{
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        hashes.insert(QDir(root).relativeFilePath(path), QCryptographicHash::hash(readFile(path), QCryptographicHash::Sha256));
    }
    return hashes;
}

}

class GenerationWorkflowTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName("BlueprintWorkflowTests");
        QCoreApplication::setApplicationName("OfflineWorkflow");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }
    void init() { QSettings().clear(); }
    void generationActionIsRuntimeOnly()
    {
        MainWindow window;
        QVERIFY(window.setLanguage("en"));
        auto *runtime = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *legacy = window.findChild<QAction *>("generateLegacyModuleAction");
        auto *ai = window.findChild<QMenu *>("aiMenu");
        auto *toolbar = window.findChild<QToolBar *>("blueprintToolbar");
        QVERIFY(runtime && ai && toolbar);
        QVERIFY(!legacy);
        QCOMPARE(runtime->text(), QString("Generate runtime module"));
        QVERIFY(ai->actions().contains(runtime));
        QVERIFY(toolbar->actions().contains(runtime));
        QCOMPARE(toolbar->widgetForAction(runtime)->property("role").toString(), QString("primary"));
        QVERIFY(!runtime->isEnabled());
    }
    void browseCanceledOnFirstLaunchPreservesDefaultInput()
    {
        MainWindow window;
        window.show();
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(path && browse && browser);
        const QString inputBeforeDialog = path->text();
        QVERIFY(inputBeforeDialog.isEmpty());
        QVERIFY(browser->workspacePath().isEmpty());
        path->setFocus(); QApplication::processEvents();
        bool picked = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                picked = true;
                picker->reject();
            }
        });
        QTest::mouseClick(browse, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(picked);
        QCOMPARE(path->text(), inputBeforeDialog);
        QVERIFY(browser->workspacePath().isEmpty());
    }
    void browseCanceledBeforeWorkspaceCommitPreservesPendingInput()
    {
        QTemporaryDir dir;
        MainWindow window;
        window.show();
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(path && browse && browser);
        QVERIFY(browser->workspacePath().isEmpty());
        path->setFocus(); QApplication::processEvents();
        path->setText(dir.path());
        bool picked = false;
        QString initialDirectory;
        QTimer::singleShot(0, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                picked = true;
                initialDirectory = picker->directory().absolutePath();
                picker->reject();
            }
        });
        QTest::mouseClick(browse, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(picked);
        QCOMPARE(initialDirectory, dir.path());
        QCOMPARE(path->text(), dir.path());
        QVERIFY(browser->workspacePath().isEmpty());
        QVERIFY(QDir(dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }
    void browseWorkspaceUsesDirectoryDialogAndDirtyPreflight_data()
    {
        QTest::addColumn<bool>("dirty");
        QTest::addColumn<bool>("pendingPath");
        QTest::addColumn<bool>("acceptPicker");
        QTest::addColumn<int>("decision");
        QTest::addColumn<bool>("saveFailure");
        QTest::newRow("empty-chinese-directory") << false << false << true << int(QMessageBox::NoRole) << false;
        QTest::newRow("picker-cancel") << false << false << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("dirty-picker-cancel") << true << false << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("pending-dirty-picker-cancel") << true << true << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("save") << true << false << true << int(QMessageBox::AcceptRole) << false;
        QTest::newRow("discard") << true << false << true << int(QMessageBox::DestructiveRole) << false;
        QTest::newRow("dirty-cancel") << true << false << true << int(QMessageBox::RejectRole) << false;
        QTest::newRow("pending-dirty-cancel") << true << true << true << int(QMessageBox::RejectRole) << false;
        QTest::newRow("save-failure") << true << false << true << int(QMessageBox::AcceptRole) << true;
    }
    void browseWorkspaceUsesDirectoryDialogAndDirtyPreflight()
    {
        QFETCH(bool, dirty);
        QFETCH(bool, pendingPath);
        QFETCH(bool, acceptPicker);
        QFETCH(int, decision);
        QFETCH(bool, saveFailure);
        QTemporaryDir dir;
        const QString first = dir.path() + "/first";
        const QString second = dir.path() + QString::fromUtf8("/中文空工作目录");
        const QString pending = dir.path() + "/pending";
        QVERIFY(QDir().mkpath(first)); QVERIFY(QDir().mkpath(second)); QVERIFY(QDir().mkpath(pending));
        MainWindow window;
        QVERIFY(window.setLanguage("en"));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(first);
        window.show();
        auto *pathEdit = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        QVERIFY2(browse, "Workspace root needs a Browse directory button");
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::create(plan->document, first));
        const QString original = first + "/generated-project/src/custom.cpp";
        QVERIFY(writeFile(original, "original"));
        window.findChild<QAction *>("workspaceEditorAction")->trigger();
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(browser); QCOMPARE(browser->workspacePath(), first);
        browser->openFile("src/custom.cpp");
        auto *preview = browser->findChild<QPlainTextEdit *>("workspacePreview");
        QVERIFY(preview); QVERIFY(!preview->isReadOnly());
        if (dirty) { preview->moveCursor(QTextCursor::End); QTest::keyClicks(preview, " changed"); }
        if (saveFailure) { QVERIFY(QFile::remove(original)); QVERIFY(QDir().mkpath(original)); }
        pathEdit->setFocus();
        QApplication::processEvents();
        if (pendingPath) pathEdit->setText(pending);
        const QString inputBeforeDialog = pathEdit->text();
        int pickerCount = 0;
        int promptCount = 0;
        QString pickerTitle;
        QFileDialog::FileMode pickerMode = QFileDialog::AnyFile;
        QString workspaceWhilePicking;
        QTimer dialogs;
        dialogs.setInterval(5);
        connect(&dialogs, &QTimer::timeout, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                ++pickerCount;
                pickerTitle = picker->windowTitle(); pickerMode = picker->fileMode();
                workspaceWhilePicking = browser->workspacePath();
                if (acceptPicker) {
                    picker->setDirectory(second); picker->selectFile(second);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                } else picker->reject();
            } else if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++promptCount;
                for (auto *button : box->buttons()) {
                    if (box->buttonRole(button) == decision) { button->click(); return; }
                }
                box->reject();
            }
        });
        dialogs.start();
        QTest::mouseClick(browse, Qt::LeftButton);
        dialogs.stop();
        QApplication::processEvents();
        QCOMPARE(pickerCount, 1);
        QCOMPARE(pickerTitle, QString("Select workspace directory"));
        QCOMPARE(pickerMode, QFileDialog::Directory);
        QCOMPARE(workspaceWhilePicking, first);
        QCOMPARE(promptCount, dirty && acceptPicker ? 1 : 0);
        const bool switched = acceptPicker && (!dirty || (decision != QMessageBox::RejectRole && !saveFailure));
        QCOMPARE(pathEdit->text(), !acceptPicker ? inputBeforeDialog : switched ? second : first);
        QCOMPARE(browser->workspacePath(), switched ? second : first);
        QCOMPARE(preview->toPlainText(), switched ? QString() : dirty ? QString("original changed") : QString("original"));
        QCOMPARE(browser->hasUnsavedChanges(), dirty && !switched);
        if (saveFailure) QVERIFY(QFileInfo(original).isDir());
        else QCOMPARE(readFile(original), dirty && switched && decision == QMessageBox::AcceptRole
                          ? QByteArray("original changed") : QByteArray("original"));
        QVERIFY(QDir(second).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }
    void scaffoldFailureReachesGuiWithoutChangingOldProject_data()
    {
        QTest::addColumn<QString>("failure");
        QTest::addColumn<QString>("reason");
        QTest::newRow("blueprint-mismatch") << "mismatch" << "Blueprint or scaffold version changed; use a new workspace";
        QTest::newRow("protected-changed") << "changed" << "Scaffold file was manually changed or removed: src/main.cpp";
        QTest::newRow("untracked-project") << "untracked" << "Refusing to overwrite an untracked project file: src/main.cpp";
    }
    void scaffoldFailureReachesGuiWithoutChangingOldProject()
    {
        QFETCH(QString, failure);
        QFETCH(QString, reason);
        QTemporaryDir dir;
        int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++calls; return new DeferredClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepare(window, dir.path()));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        auto old = plan->document;
        if (failure == "mismatch") old.nodes[1].description += " old contract";
        if (failure != "untracked") QVERIFY(ProjectScaffolder::createRuntime(old, dir.path()));
        if (failure != "mismatch") QVERIFY(writeFile(dir.path() + "/generated-project/src/main.cpp", "// manual source"));
        const auto before = fileHashes(dir.path());
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        auto *status = window.findChild<QLabel *>("generationStatus");
        QCOMPARE(calls, 0);
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(fileHashes(dir.path()), before);
        QVERIFY2(status->text().contains(reason), qPrintable(status->text()));
        QVERIFY(status->text().contains("Could not initialize workspace scaffold:"));
        const QString english = status->text();
        QVERIFY(window.setLanguage("zh_CN"));
        QVERIFY(status->text().contains(QString::fromUtf8("无法初始化工作区工程骨架：")));
        QVERIFY(status->text().contains(reason));
        QVERIFY(window.setLanguage("en"));
        QCOMPARE(status->text(), english);
        QTemporaryDir empty;
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(empty.path());
        generate->trigger();
        QCOMPARE(calls, 1);
        QVERIFY(status->text().contains("Generating"));
        QVERIFY(!status->text().contains(reason));
        window.findChild<QAction *>("cancelGenerationAction")->trigger();
        QCOMPARE(fileHashes(dir.path()), before);
    }
    void synchronousCompletionUsesCapturedBlueprint()
    {
        QTemporaryDir dir;
        MainWindow window([](const AiProviderSettings &, QObject *parent) {
            return new SynchronousClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        QVERIFY(!generate->isEnabled());
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(readFile(dir.path()+"/generated-project/src/modules/compute/implementation/worker.cpp"), QByteArray("// candidate"));
        QVERIFY(readFile(dir.path()+"/generation-manifest.json").contains("accepted"));
        dialog->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        const auto accepted = fileHashes(dir.path());

        // Editing a completed blueprint retires the old result, even if the edit is undone.
        QVERIFY(EditorFixture::removeEdge(window));
        window.undoV2();
        QTRY_VERIFY_WITH_TIMEOUT(window.isV2GenerationAvailable(), 30000);
        QVERIFY(EditorFixture::selectNode(window, 1));
        QVERIFY(generate->isEnabled());
        QCOMPARE(window.findChild<QLabel *>("generationStatus")->text(), QStringLiteral("Ready to generate"));
        QVERIFY(!window.findChild<QLabel *>("buildProjectSummary")->text().contains("Cancelled"));
        QCOMPARE(fileHashes(dir.path()), accepted);
    }
    void runtimeGenerationRejectsLegacyWorkspaceWithoutWriting()
    {
        QTemporaryDir dir; int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) { ++calls; return new DeferredClient(parent); });
        QVERIFY(window.setLanguage("en")); QVERIFY(prepare(window, dir.path()));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::create(plan->document, dir.path()));
        const auto before = fileHashes(dir.path());
        window.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QCOMPARE(calls, 0); QCOMPARE(fileHashes(dir.path()), before);
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(window.findChild<QLabel *>("generationStatus")->text().contains("new workspace"));
    }
    void staleResponseCannotReplaceNewRequest()
    {
        QTemporaryDir dir;
        DeferredClient *client = nullptr;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            client = new DeferredClient(parent); return client;
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *status = window.findChild<QLabel *>("generationStatus");
        generate->trigger();
        QPointer<DeferredClient> old = client;
        const QUuid oldId = client->request.requestId;
        window.findChild<QAction *>("cancelGenerationAction")->trigger();
        generate->trigger();
        QVERIFY(client != old.data());
        if (old) emit old->responseReady(oldId, response());
        emit client->responseReady(oldId, response());
        QVERIFY(status->text().contains("Generating"));
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        emit client->responseReady(client->request.requestId, response());
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("rejectCandidateButton")->click();
        QVERIFY(readFile(dir.path()+"/generation-manifest.json").contains("rejected"));
        QVERIFY(!QFileInfo::exists(dir.path()+"/generated-project/src/modules/compute/implementation/worker.cpp"));
    }
    void unsafeResponseFailsWithoutReview()
    {
        QTemporaryDir dir;
        MainWindow window([](const AiProviderSettings &, QObject *parent) {
            auto *fake = new FakeAiClient(parent);
            fake->setSuccessfulResponse("invalid response");
            return fake;
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        QTRY_VERIFY(window.findChild<QLabel *>("generationStatus")->text().contains("Failed"));
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(generate->isEnabled());
        QVERIFY(!readFile(dir.path()+"/generation-manifest.json").contains("pending"));
    }
    void selectionAndDirtyStateLimitGeneration()
    {
        QTemporaryDir dir;
        int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++calls;
            return new DeferredClient(parent);
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        QVERIFY(generate && generate->isEnabled());
        for (int index : {0, 3, 1, 2}) {
            QVERIFY(EditorFixture::selectNode(window, index));
            QCOMPARE(generate->isEnabled(), index == 1 || index == 2);
        }
        window.v2View()->selectAllNodes();
        QVERIFY(!generate->isEnabled());
        QVERIFY(EditorFixture::selectNode(window, 1));
        QVERIFY(EditorFixture::removeEdge(window));
        QVERIFY(!generate->isEnabled());
        generate->trigger();
        QCOMPARE(calls, 0);
        QVERIFY(fileHashes(dir.path()).isEmpty());
    }
private:
    QTemporaryDir m_settings;
};
QTEST_MAIN(GenerationWorkflowTest)
#include "tst_generation_workflow.moc"
