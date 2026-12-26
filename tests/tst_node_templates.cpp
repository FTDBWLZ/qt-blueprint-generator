#include "app/node_templates.h"
#include "app/blueprint_v2_view.h"
#include "app/main_window.h"
#include "app/node_template_dialog.h"
#include "ui/theme.h"

#include <QDialog>
#include <QGraphicsView>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTableWidget>
#include <QTimer>
#include <QTranslator>

#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <filesystem>

namespace {
QJsonObject jsonFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

NodeTemplates::Context fixture()
{
    const auto registry = jsonFile(QStringLiteral(V2_EDITOR_TRUST_FILE));
    auto doc = jsonFile(QStringLiteral(V2_GENERATION_FIXTURE_DIR "/blueprint.json"));
    doc["pluginLocks"] = registry["trustedLocks"];
    QJsonArray nodes;
    QSet<QString> types;
    for (const auto &value : doc["nodes"].toArray()) {
        const auto node = value.toObject();
        types.insert(node["typeId"].toString());
        nodes.append(QJsonObject{{"kind", "known"}, {"nodeId", node["id"]}, {"data", node}});
    }
    return {{{"document", doc}, {"nodes", nodes}}, registry, types};
}

QJsonObject capturePair(QString &error)
{
    return NodeTemplates::capture(fixture(), {2, 1}, {{"compute", {20, 100}}, {"result", {420, 50}}}, error);
}

void setFirstNode(QJsonObject &entry, const QString &key, const QJsonValue &value)
{
    auto nodes = entry["nodes"].toArray();
    auto first = nodes.first().toObject();
    first[key] = value;
    nodes[0] = first;
    entry["nodes"] = nodes;
}
} // namespace

class NodeTemplatesTest final : public QObject
{
    Q_OBJECT
private slots:
    void capturesOnlySelectionWithInternalPortsAndRelativeLayout()
    {
        QString error;
        auto entry = capturePair(error);
        QVERIFY2(!entry.isEmpty(), qPrintable(error));
        QCOMPARE(entry["nodes"].toArray().size(), 2);
        QCOMPARE(entry["edges"].toArray().size(), 3);
        QCOMPARE(entry["reconnect"].toArray().size(), 2);
        QVERIFY(!QJsonDocument(entry).toJson().contains("flow-start"));
        auto ctx = fixture();
        auto plan = NodeTemplates::prepare(ctx, entry, error);
        QVERIFY2(!plan.edits.isEmpty(), qPrintable(error));
        QCOMPARE(plan.edits.size(), 5);
        const auto first = plan.edits.at(0).toObject()["nodeId"].toString();
        const auto second = plan.edits.at(1).toObject()["nodeId"].toString();
        QCOMPARE(plan.offsets.value(second) - plan.offsets.value(first), QPointF(400, -50));
        for (int i = 2; i < plan.edits.size(); ++i) {
            auto edge = plan.edits[i].toObject();
            QCOMPARE(edge["kind"].toString(), QStringLiteral("add-edge"));
            QCOMPARE(edge["from"].toObject()["nodeId"].toString(), first);
            QCOMPARE(edge["to"].toObject()["nodeId"].toString(), second);
        }
        const auto single = NodeTemplates::capture(ctx, {1}, {}, error);
        QCOMPARE(single["nodes"].toArray().size(), 1);
        QVERIFY(single["edges"].toArray().isEmpty());
        QCOMPARE(single["reconnect"].toArray().size(), 4);
        QCOMPARE(NodeTemplates::prepare(ctx, single, error).edits.size(), 1);
    }

    void newIdsCannotReconnectDanglingProjectEdges()
    {
        QString error;
        auto ctx = fixture();
        auto doc = ctx.readResult["document"].toObject();
        auto edges = doc["edges"].toArray();
        auto orphan = edges.at(1).toObject();
        orphan["id"] = "EDGE-1";
        orphan["source"] = QJsonObject{{"nodeId", "logic-module"}, {"portId", "flow-out"}};
        orphan["target"] = QJsonObject{{"nodeId", "UI-PAGE"}, {"portId", "flow-in"}};
        edges.append(orphan);
        doc["edges"] = edges;
        doc["channels"] = QJsonArray{QJsonObject{
            {"id", "edge-2"}, {"source", QJsonObject{{"nodeId", "logic-module-2"}}},
            {"target", QJsonObject{{"nodeId", "ui-page-2"}}}}};
        ctx.readResult["document"] = doc;

        const auto entry = capturePair(error);
        const auto plan = NodeTemplates::prepare(ctx, entry, error);
        QVERIFY2(!plan.edits.isEmpty(), qPrintable(error));
        QCOMPARE(plan.edits.at(0).toObject()["nodeId"].toString(), QStringLiteral("logic-module-3"));
        QCOMPARE(plan.edits.at(1).toObject()["nodeId"].toString(), QStringLiteral("ui-page-3"));
        QCOMPARE(plan.edits.at(2).toObject()["edgeId"].toString(), QStringLiteral("edge-3"));
        QCOMPARE(plan.edits.at(2).toObject()["from"].toObject()["nodeId"], plan.edits.at(0).toObject()["nodeId"]);
        QCOMPARE(plan.edits.at(2).toObject()["to"].toObject()["nodeId"], plan.edits.at(1).toObject()["nodeId"]);
    }

    void quickInsertWaitsForExplicitEnterAfterComposition()
    {
        QTemporaryDir local;
        QVERIFY(local.isValid());
        QString error;
        NodeTemplateLibrary library(local.path());
        QVERIFY(library.open(error));
        QVERIFY(library.add(capturePair(error), error));
        NodeTemplateDialog dialog(fixture(), {}, {}, nullptr, local.path());
        dialog.show();
        dialog.activateWindow();
        auto *filter = dialog.findChild<QLineEdit *>("templateSearch");
        auto *list = dialog.findChild<QListWidget *>("templateList");
        QVERIFY(filter && list);
        QTRY_VERIFY(filter->hasFocus());
        QInputMethodEvent composing("ni", {});
        QApplication::sendEvent(filter, &composing);
        QTest::keyClick(filter, Qt::Key_Return);
        QInputMethodEvent ended;
        QApplication::sendEvent(filter, &ended);
        QVERIFY(dialog.plan().edits.isEmpty());
        for (auto *control : {static_cast<QWidget *>(filter), static_cast<QWidget *>(list)}) {
            control->setFocus();
            QTest::keyClick(control, Qt::Key_Return, Qt::ControlModifier);
            QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {}, true);
            QApplication::sendEvent(control, &repeat);
            QVERIFY(dialog.plan().edits.isEmpty());
        }
        QTest::keyClick(list, Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(dialog.plan().edits.size(), 5);
    }

    void rejectsAmbiguityMissingDependenciesAndIncompatibleVersions()
    {
        QString error;
        auto ctx = fixture();
        QVERIFY(NodeTemplates::capture(ctx, {}, {}, error).isEmpty());
        QVERIFY(NodeTemplates::capture(ctx, {8}, {}, error).isEmpty());
        auto doc = ctx.readResult["document"].toObject();
        auto nodes = doc["nodes"].toArray();
        nodes.append(nodes.at(1));
        doc["nodes"] = nodes;
        ctx.readResult["document"] = doc;
        QVERIFY(NodeTemplates::capture(ctx, {1}, {}, error).isEmpty());
        auto entry = capturePair(error);
        ctx = fixture();
        ctx.catalog.remove(QStringLiteral("org.blueprint.qt/ui-page"));
        QVERIFY(NodeTemplates::prepare(ctx, entry, error).edits.isEmpty());
        QVERIFY(error.contains("ui-page"));
        ctx = fixture();
        doc = ctx.readResult["document"].toObject();
        auto locks = doc["pluginLocks"].toArray();
        locks.removeLast();
        doc["pluginLocks"] = locks;
        ctx.readResult["document"] = doc;
        QVERIFY(NodeTemplates::prepare(ctx, entry, error).edits.isEmpty());
        QVERIFY(error.contains("org.blueprint.core"));
        ctx = fixture();
        auto deps = entry["dependencies"].toArray();
        auto lock = deps.first().toObject();
        lock["version"] = "9.0.0";
        deps[0] = lock;
        entry["dependencies"] = deps;
        QVERIFY(NodeTemplates::prepare(ctx, entry, error).edits.isEmpty());
        QVERIFY(error.contains("9.0.0"));
        entry = capturePair(error);
        setFirstNode(entry, "nodeDefinitionVersion", "2.1.0");
        QVERIFY(NodeTemplates::prepare(ctx, entry, error).edits.isEmpty());
        QVERIFY(error.contains("2.1.0"));
    }

    void importedDataCannotEncodeOperationsOrReferToExistingNodes()
    {
        QString error;
        const auto entry = capturePair(error);
        auto unsafe = entry;
        unsafe["edits"] = QJsonArray{QJsonObject{{"kind","remove-node"}, {"nodeId", "compute"}}};
        QVERIFY(!NodeTemplates::validate(unsafe, error));
        unsafe = entry;
        auto edges = unsafe["edges"].toArray();
        auto edge = edges.first().toObject();
        edge["from"] = QJsonObject{{"nodeId", "compute"}, {"portId", "flow-out"}};
        edges[0] = edge;
        unsafe["edges"] = edges;
        QVERIFY(!NodeTemplates::validate(unsafe, error));
        unsafe = entry;
        unsafe["schemaVersion"] = 55;
        QVERIFY(!NodeTemplates::validate(unsafe, error));
        unsafe = entry;
        setFirstNode(unsafe, "x", 1e30);
        QVERIFY(!NodeTemplates::validate(unsafe, error));
    }

    void versionsPersistWithNoOverwriteAndConcurrentUpdatesFailClosed()
    {
        QString error;
        QTemporaryDir local, second;
        QVERIFY(local.isValid() && second.isValid());
        NodeTemplateLibrary a(local.path()), b(local.path());
        QVERIFY2(a.open(error), qPrintable(error));
        QVERIFY2(b.open(error), qPrintable(error));
        auto entry = capturePair(error);
        entry["name"] = "示例";
        QVERIFY2(a.add(entry, error), qPrintable(error));
        QVERIFY(!a.add(entry, error));
        entry["version"] = "2.0.0";
        QVERIFY(!b.add(entry, error));
        QVERIFY(a.add(entry, error));
        QVERIFY(b.open(error));
        QCOMPARE(b.entries().size(), 2);
        const auto path = second.filePath("sensor.bpt.json");
        QVERIFY2(NodeTemplateLibrary::exportTemplate(entry, path, error), qPrintable(error));
        QVERIFY(!NodeTemplateLibrary::exportTemplate(entry, path, error));
        QVERIFY(!NodeTemplateLibrary::exportTemplate(entry, second.filePath("blueprint.json"), error));
        QCOMPARE(NodeTemplateLibrary::readTemplate(path, error), entry);
        QVERIFY(b.remove(0, error));
        QVERIFY(!a.remove(1, error));
        QVERIFY(a.open(error));
        QCOMPARE(a.entries(), QJsonArray{entry});
    }


    void parentTraversalAndSharedFilesAreNotTemplateStorage()
    {
        QTemporaryDir local;
        QVERIFY(local.isValid());
        QString error;
        const auto entry = capturePair(error);
        const auto file = local.filePath("module.bpt.json");
        QVERIFY(NodeTemplateLibrary::exportTemplate(entry, file, error));
        QVERIFY(QDir(local.path()).mkdir("nested"));
        const auto alias = local.filePath("nested/..");
        QVERIFY(NodeTemplateLibrary::readTemplate(alias + "/module.bpt.json", error).isEmpty());
        QVERIFY(!NodeTemplateLibrary::exportTemplate(entry, alias + "/other.bpt.json", error));
        QVERIFY(!QFileInfo::exists(local.filePath("other.bpt.json")));
        NodeTemplateLibrary redirected(alias);
        QVERIFY(!redirected.open(error));
        QVERIFY(!redirected.add(entry, error));
        QVERIFY(!QFileInfo::exists(local.filePath("library.json")));

        std::error_code failure;
        const auto shared = local.filePath("shared.bpt.json");
        std::filesystem::create_hard_link(QFileInfo(file).filesystemFilePath(),
                                          QFileInfo(shared).filesystemFilePath(), failure);
        if (!failure) {
            QVERIFY(NodeTemplateLibrary::readTemplate(shared, error).isEmpty());
            QVERIFY(NodeTemplateLibrary::readTemplate(file, error).isEmpty());
            QCOMPARE(jsonFile(file), entry);
        }
    }

    void invalidLibraryAndOversizedImportsLeaveDiskUntouched()
    {
        QTemporaryDir dir;
        QString error;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("library.json");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray invalid = R"({"schemaVersion":2,"templates":[]})";
        QCOMPARE(file.write(invalid), invalid.size());
        file.close();
        NodeTemplateLibrary locked(dir.path());
        QVERIFY(!locked.open(error));
        QVERIFY(!locked.add(capturePair(error), error));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), invalid);
        file.close();
        file.setFileName(dir.filePath("oversized.bpt.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(512 * 1024 + 1));
        file.close();
        QVERIFY(NodeTemplateLibrary::readTemplate(file.fileName(), error).isEmpty());
        QVERIFY(!error.isEmpty());

        auto entry = capturePair(error);
        auto nodes = entry["nodes"].toArray();
        auto node = nodes.first().toObject();
        while (nodes.size() < 65) {
            node["id"] = QStringLiteral("copy-%1").arg(nodes.size());
            nodes.append(node);
        }
        entry["nodes"] = nodes;
        QVERIFY(!NodeTemplates::validate(entry, error));
        QVERIFY(error.contains("64"));
        entry = capturePair(error);
        auto locks = entry["dependencies"].toArray();
        locks.removeFirst();
        entry["dependencies"] = locks;
        QVERIFY(NodeTemplates::prepare(fixture(), entry, error).edits.isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void staleDialogCannotInsertAndIncompatibleVersionsExplainWhy()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString error;
        NodeTemplateLibrary library(dir.path());
        QVERIFY(library.open(error));
        auto entry = capturePair(error);
        QVERIFY(library.add(entry, error));
        entry["version"] = "3";
        setFirstNode(entry, "nodeDefinitionVersion", "2.2.0");
        QVERIFY(library.add(entry, error));
        auto ctx = fixture();
        QJsonArray catalog;
        for (const auto &type : std::as_const(ctx.catalog)) catalog.append(QJsonObject{{"typeId", type}});
        BlueprintV2View view;
        view.openDocument(ctx.readResult);
        view.setEditorCatalog(catalog, "main", ctx.registry);
        view.setEditorState(true, false, false);
        QSignalSpy requested(&view, &BlueprintV2View::topologyRequested);
        bool attempted = false;
        QTimer::singleShot(0, &view, [&] {
            auto *dialog = qobject_cast<NodeTemplateDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto guard = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto *insert = dialog->findChild<QPushButton *>("templateInsert");
            QVERIFY(insert && !insert->isEnabled());
            QVERIFY(dialog->findChild<QPlainTextEdit *>("templateSummary")->toPlainText().contains("2.2.0"));
            dialog->findChild<QListWidget *>("templateList")->setCurrentRow(1);
            QVERIFY(insert->isEnabled());
            view.setReply(ctx.readResult);
            insert->click();
            attempted = dialog->result() == QDialog::Accepted;
        });
        view.openTemplateLibrary(dir.path());
        QVERIFY(attempted);
        QCOMPARE(requested.size(), 0);
        QVERIFY(!view.operationStatus().isEmpty());
    }

    void editableDefaultsSearchVersionsAndCancel()
    {
        QTemporaryDir local;
        QVERIFY(local.isValid());
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
        const QString shots = qEnvironmentVariable("BLUEPRINT_P2F7_SCREENSHOTS");
        QTranslator zh;
        if (!shots.isEmpty()) {
            QVERIFY(QDir(shots).isAbsolute());
            QVERIFY(zh.load(QDir(shots).filePath("BlueprintEditor_zh_CN.qm")));
            qApp->installTranslator(&zh);
        }

        NodeTemplateDialog dialog(fixture(), {1, 2}, {{"compute", {0, 0}}, {"result", {480, 0}}}, nullptr, local.path());
        dialog.show();
        QCoreApplication::processEvents();
        auto *insert = dialog.findChild<QPushButton *>("templateInsert");
        auto *list = dialog.findChild<QListWidget *>("templateList");
        auto *search = dialog.findChild<QLineEdit *>("templateSearch");
        QVERIFY(insert && list && search && !insert->isEnabled());
        bool saved = false;
        QTimer::singleShot(0, &dialog, [&] {
            auto *editor = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(editor && editor != &dialog);
            auto guard = qScopeGuard([&] { if (editor->isVisible()) editor->reject(); });
            editor->findChild<QLineEdit *>("templateName")->setText(QStringLiteral("采样结果面板"));
            editor->findChild<QLineEdit *>("templateCategory")->setText(QStringLiteral("仪表与监测"));
            editor->findChild<QPlainTextEdit *>("templateDescription")->setPlainText(QStringLiteral("整理采样结果，在界面上显示读数与状态。"));
            auto *defaults = editor->findChild<QTableWidget *>("templateDefaults");
            QVERIFY(defaults);
            QCOMPARE(defaults->rowCount(), 4);
            for (int row = 0; row < defaults->rowCount(); ++row) {
                auto *item = defaults->item(row, 0);
                const bool first = item->data(Qt::UserRole).toInt() == 0;
                const bool description = item->data(Qt::UserRole + 1).toString() == "description";
                if (description && !first) item->setCheckState(Qt::Unchecked);
                auto *field = qobject_cast<QLineEdit *>(defaults->cellWidget(row, 1));
                QVERIFY(field);
                field->setText(first
                    ? (description ? QStringLiteral("汇总采样值并生成状态消息") : QStringLiteral("整理读数"))
                    : (description ? QStringLiteral("显示数据和状态") : QStringLiteral("结果页面")));
            }
            auto *save = editor->findChild<QPushButton *>("templateCommit");
            QVERIFY(save);
            save->setFocus();
            QCoreApplication::processEvents();
            if (!shots.isEmpty()) QVERIFY(editor->grab().save(QDir(shots).filePath("save.png")));
            QTest::mouseClick(save, Qt::LeftButton);
            saved = editor->result() == QDialog::Accepted;
        });
        dialog.saveSelection();
        QVERIFY(saved);
        QCOMPARE(list->count(), 1);
        search->setText("no such category");
        QCOMPARE(list->count(), 0);
        QVERIFY(!insert->isEnabled());
        search->setText(QStringLiteral("仪表"));
        QCOMPARE(list->count(), 1);
        QVERIFY(insert->isEnabled());
        auto *params = dialog.findChild<QTableWidget *>("templateParameters");
        QCOMPARE(params->rowCount(), 3);
        auto *field = qobject_cast<QLineEdit *>(params->cellWidget(0, 1));
        QVERIFY(field);
        field->setText(QStringLiteral("剔除无效样本，按每小时汇总结果"));
        search->setText(QStringLiteral("仪表与监测"));
        insert->setFocus();
        QCoreApplication::processEvents();
        if (!shots.isEmpty()) QVERIFY(dialog.grab().save(QDir(shots).filePath("library.png")));
        QTest::mouseClick(insert, Qt::LeftButton);
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        const auto plan = dialog.plan();
        QCOMPARE(plan.edits.size(), 5);
        QCOMPARE(plan.edits.first().toObject()["properties"].toObject()["description"].toString(),
                 QStringLiteral("剔除无效样本，按每小时汇总结果"));

        NodeTemplateDialog reopened(fixture(), {}, {}, nullptr, local.path());
        reopened.show();
        QCoreApplication::processEvents();
        auto *restored = reopened.findChild<QTableWidget *>("templateParameters");
        QCOMPARE(qobject_cast<QLineEdit *>(restored->cellWidget(0, 1))->text(), QStringLiteral("汇总采样值并生成状态消息"));
        QTimer::singleShot(0, &reopened, [&] {
            auto *editor = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(editor && editor != &reopened);
            auto guard = qScopeGuard([&] { if (editor->isVisible()) editor->reject(); });
            editor->findChild<QLineEdit *>("templateVersionText")->setText("2.1");
            editor->findChild<QPushButton *>("templateCommit")->click();
        });
        reopened.findChild<QPushButton *>("templateVersion")->click();
        QCOMPARE(reopened.findChild<QListWidget *>("templateList")->count(), 2);
        QTimer::singleShot(0, &reopened, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) box->reject();
        });
        reopened.findChild<QPushButton *>("templateRemove")->click();
        QCOMPARE(reopened.findChild<QListWidget *>("templateList")->count(), 2);
        reopened.reject();
        QVERIFY(reopened.plan().edits.isEmpty());
    }

    void insertsTwoIndependentCopiesWithOneUndoEachThroughRealReader_data()
    {
        QTest::addColumn<bool>("replaceWithTemplate");
        QTest::newRow("template") << true;
        QTest::newRow("library-node") << false;
    }

    void insertsTwoIndependentCopiesWithOneUndoEachThroughRealReader()
    {
        QFETCH(bool, replaceWithTemplate);
        if (!QFileInfo::exists(QStringLiteral(V2_NODE_EXECUTABLE)) || !QFileInfo::exists(QStringLiteral(V2_READER_ENTRY)))
            QSKIP("Optional Reader runtime unavailable.");
        QTemporaryDir local, project;
        QVERIFY(local.isValid() && project.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, local.path());
        QCoreApplication::setOrganizationName("BlueprintTemplateTests");
        QCoreApplication::setApplicationName("BlueprintTemplateTests");
        QString error;
        auto entry = capturePair(error);
        setFirstNode(entry, "portNames", QJsonObject{{"message-out", QStringLiteral("状态")}});
        NodeTemplateLibrary library(local.path());
        QVERIFY(library.open(error));
        QVERIFY(library.add(entry, error));
        QFile file(project.filePath("blueprint.json"));
        const auto original = QJsonDocument(fixture().readResult["document"].toObject()).toJson();
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(original), original.size());
        file.close();

        MainWindow window;
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
        window.resize(1280, 720);
        window.show();
        QSignalSpy catalog(&window, &MainWindow::v2CatalogFinished);
        QSignalSpy preview(&window, &MainWindow::v2PreviewFinished);
        window.openV2Project(project.path(), QStringLiteral(V2_EDITOR_TRUST_FILE));
        QTRY_COMPARE_WITH_TIMEOUT(catalog.size(), 1, 25000);
        QVERIFY(catalog.first().first().toBool());
        auto *view = window.v2View();
        auto *action = view->findChild<QPushButton *>("v2TemplateButton");
        QVERIFY(action);
        QTRY_VERIFY_WITH_TIMEOUT(action->isEnabled(), 25000);
        // Capture an actual selection from MainWindow as well as inserting a portable pair.
        view->selectAllNodes();
        const auto capturedDirectory = local.filePath("captured");
        QTimer::singleShot(0, view, [&] {
            auto *dialog = qobject_cast<NodeTemplateDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto guard = qScopeGuard([&] { dialog->reject(); });
            auto *save = dialog->findChild<QPushButton *>("templateSaveSelection");
            QVERIFY2(save && save->isEnabled(), save ? qPrintable(save->toolTip()) : "No save button");
            QTimer::singleShot(0, dialog, [&] {
                auto *editor = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(editor && editor != dialog);
                auto close = qScopeGuard([&] { if (editor->isVisible()) editor->reject(); });
                editor->findChild<QPushButton *>("templateCommit")->click();
                QCOMPARE(editor->result(), int(QDialog::Accepted));
            });
            save->click();
        });
        view->openTemplateLibrary(capturedDirectory);
        NodeTemplateLibrary captured(capturedDirectory);
        QVERIFY2(captured.open(error), qPrintable(error));
        QCOMPARE(captured.entries().size(), 1);
        QCOMPARE(captured.entries().first().toObject()["nodes"].toArray().size(), 4);
        QCOMPARE(captured.entries().first().toObject()["edges"].toArray().size(), 5);
        QCOMPARE(preview.size(), 0);
        QVERIFY(!window.canUndoV2());
        const auto initialLayout = view->exportLayout().positions;
        const auto initialText = window.v2AcceptedSourceText();
        QCOMPARE(initialText.toUtf8(), original);
        const auto insert = [&](const QString &value) {
            QTimer::singleShot(0, view, [&, value] {
                auto *dialog = qobject_cast<NodeTemplateDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                auto guard = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
                auto *params = dialog->findChild<QTableWidget *>("templateParameters");
                QVERIFY(params && params->rowCount() > 0);
                auto *field = qobject_cast<QLineEdit *>(params->cellWidget(0, 1));
                QVERIFY(field);
                field->setText(value);
                auto *filter = dialog->findChild<QLineEdit *>("templateSearch");
                filter->setFocus();
                QTest::keyClick(filter, Qt::Key_Return);
            });
            view->openTemplateLibrary(local.path());
        };
        insert("first instance");
        QTRY_COMPARE_WITH_TIMEOUT(preview.size(), 1, 25000);
        QVERIFY(preview.last().first().toBool());
        QCOMPARE(view->selectedSourceIndices().size(), 2);
        const auto firstCopy = window.v2AcceptedSourceText();
        QVERIFY(firstCopy.contains("first instance"));
        const auto firstLayout = view->exportLayout().positions;
        QCOMPARE(firstLayout.size(), initialLayout.size() + 2);
        for (auto it = initialLayout.begin(); it != initialLayout.end(); ++it)
            QCOMPARE(firstLayout.value(it.key()), it.value());
        QCOMPARE(view->nodePosition(5) - view->nodePosition(4), QPointF(400, -50));
        insert("second instance");
        QTRY_COMPARE_WITH_TIMEOUT(preview.size(), 2, 25000);
        QVERIFY(preview.last().first().toBool());
        const auto both = window.v2AcceptedSourceText();
        QCOMPARE(both.count("first instance"), 1);
        QCOMPARE(both.count("second instance"), 1);
        const auto doc = QJsonDocument::fromJson(both.toUtf8()).object();
        const auto nodes = doc["nodes"].toArray(), edges = doc["edges"].toArray();
        QCOMPARE(nodes.size(), 8);
        QCOMPARE(edges.size(), 11);
        for (int n = 0; n < 2; ++n) {
            const auto copy = nodes.at(4 + n * 2).toObject();
            QCOMPARE(copy["ports"].toArray().at(2).toObject()["name"].toString(), QStringLiteral("状态"));
            const auto src = copy.value("id");
            const auto dst = nodes.at(5 + n * 2).toObject().value("id");
            for (int i = 0; i < 3; ++i) {
                const auto edge = edges.at(5 + n * 3 + i).toObject();
                QCOMPARE(edge["source"].toObject()["nodeId"], src);
                QCOMPARE(edge["target"].toObject()["nodeId"], dst);
            }
        }
        QVERIFY(view->nodePosition(4) != view->nodePosition(6));
        const auto secondLayout = view->exportLayout().positions;
        // A new copy after deletion must not steal the old copy's layout.
        QTimer::singleShot(0, view, [] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            auto *remove = box->findChild<QPushButton *>("v2ConfirmDeleteButton");
            if (remove) remove->click();
            else box->reject();
        });
        QTest::keyClick(view->graphicsView(), Qt::Key_Delete);
        QTRY_COMPARE_WITH_TIMEOUT(preview.size(), 3, 25000);
        QVERIFY(preview.last().first().toBool());
        QCOMPARE(view->exportLayout().positions.size(), firstLayout.size());
        view->setViewportState(QPointF(4000, 4000), 1.0);
        if (replaceWithTemplate) {
            insert("replacement");
        } else {
            auto *search = view->findChild<QLineEdit *>("v2NodeLibrarySearchEdit");
            QVERIFY(search);
            search->setFocus();
            search->setText("logic-module");
            QTest::keyClick(search, Qt::Key_Return);
        }
        QTRY_COMPARE_WITH_TIMEOUT(preview.size(), 4, 25000);
        QVERIFY(preview.last().first().toBool());
        QCOMPARE(view->exportLayout().positions.size(), firstLayout.size() + (replaceWithTemplate ? 2 : 1));
        if (replaceWithTemplate) QVERIFY(window.v2AcceptedSourceText().contains("replacement"));
        window.undoV2();
        window.undoV2();
        QCOMPARE(window.v2AcceptedSourceText(), both);
        QCOMPARE(view->exportLayout().positions, secondLayout);

        window.undoV2();
        QCOMPARE(window.v2AcceptedSourceText(), firstCopy);
        window.undoV2();
        QCOMPARE(window.v2AcceptedSourceText(), initialText);
        QVERIFY(!window.canUndoV2());
        window.redoV2();
        window.redoV2();
        QCOMPARE(window.v2AcceptedSourceText(), both);
        QCOMPARE(view->exportLayout().positions, secondLayout);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), original);
        file.close();
        QSignalSpy saved(&window, &MainWindow::v2SaveFinished);
        QVERIFY(window.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), both.toUtf8());
    }
};

QTEST_MAIN(NodeTemplatesTest)
#include "tst_node_templates.moc"
