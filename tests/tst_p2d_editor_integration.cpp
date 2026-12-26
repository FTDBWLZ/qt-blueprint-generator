#include "ai/ai_client.h"
#include "app/blueprint_v2_edit_dialog.h"
#include "app/blueprint_v2_history.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_view.h"
#include "canvas_test_geometry.h"
#include "app/candidate_review_dialog.h"
#include "app/editor_chrome.h"
#include "app/main_window.h"
#include "app/project_paths.h"
#include "generation/workspace_io.h"
#include "workspace/build_service.h"
#include "workspace/runtime_launcher.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QtTest>

#include <functional>

namespace {

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QString genFixture(const QString &name)
{
    return QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(name);
}

QString multiUnitFixture(const QString &name)
{
    return QDir(QStringLiteral(V2_FIXTURE_DIR)).filePath(name);
}

QString editorTrustPath()
{
    return QStringLiteral(V2_EDITOR_TRUST_FILE);
}

QJsonObject editorTrustRegistry()
{
    return QJsonDocument::fromJson(readBytes(editorTrustPath())).object();
}

void configure(MainWindow &w)
{
    w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
}

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 25000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
    }
    return predicate();
}

QByteArray qtProjectJsonWithEditorLocks(bool withOpaqueAndCrLf = false)
{
    QJsonObject doc = QJsonDocument::fromJson(readBytes(genFixture(QStringLiteral("blueprint.json")))).object();
    doc.insert(QStringLiteral("pluginLocks"),
               editorTrustRegistry().value(QStringLiteral("trustedLocks")).toArray());
    if (withOpaqueAndCrLf) {
        doc.insert(QStringLiteral("extensions"),
                   QJsonObject{{QStringLiteral("opaque"), QStringLiteral("kept")}});
    }
    QByteArray bytes = QJsonDocument(doc).toJson();
    if (withOpaqueAndCrLf)
        bytes.replace("\n", "\r\n");
    return bytes;
}

QString copyQtProject(QTemporaryDir &projectDir)
{
    writeBytes(projectDir.filePath(QStringLiteral("blueprint.json")), qtProjectJsonWithEditorLocks());
    return projectDir.path();
}

QLineEdit *findPropertyEdit(QDialog *dialog, const QString &propertyName)
{
    if (!dialog)
        return nullptr;
    for (QLineEdit *edit : dialog->findChildren<QLineEdit *>()) {
        if (edit->property("propertyName").toString() == propertyName)
            return edit;
    }
    return nullptr;
}

void selectSourceIndex(MainWindow &w, int sourceIndex)
{
    auto *view = w.findChild<QGraphicsView *>(QStringLiteral("v2GraphicsView"));
    QVERIFY(view);
    view->scene()->clearSelection();
    for (QGraphicsItem *item : view->scene()->items()) {
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex) {
            item->setSelected(true);
        }
    }
    QCoreApplication::processEvents();
}

QGraphicsItem *nodeItemForIndex(QGraphicsScene *scene, int sourceIndex)
{
    for (QGraphicsItem *item : scene->items()) {
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex)
            return item;
    }
    return nullptr;
}

bool dragNode(MainWindow &w, int sourceIndex, const QPoint &delta)
{
    BlueprintV2View *v2 = w.v2View();
    if (!v2) return false;
    QGraphicsView *graphics = v2->graphicsView();
    QGraphicsItem *item = nodeItemForIndex(graphics->scene(), sourceIndex);
    if (!item) return false;
    graphics->centerOn(item->sceneBoundingRect().center());
    QCoreApplication::processEvents();
    const QPoint start = graphics->mapFromScene(item->sceneBoundingRect().center());
    QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start);
    QMouseEvent move(QEvent::MouseMove, QPointF(start + delta),
                     QPointF(graphics->viewport()->mapToGlobal(start + delta)),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(graphics->viewport(), &move);
    QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start + delta);
    QCoreApplication::processEvents();
    return true;
}

bool editViaDialog(MainWindow &w, const std::function<bool(QDialog *)> &mutator)
{
    bool accepted = false;
    QString dialogError;
    QTimer::singleShot(0, &w, [&w, mutator, &accepted, &dialogError] {
        auto *dialog = w.findChild<QDialog *>(QStringLiteral("v2EditValuesDialog"));
        if (!dialog)
            return;
        QObject::connect(dialog, &QDialog::accepted, dialog, [&accepted] { accepted = true; });
        QTimer::singleShot(10000, dialog, [dialog, &dialogError] {
            if (auto *err = dialog->findChild<QLabel *>(QStringLiteral("v2EditError")))
                dialogError = err->text();
            qWarning().noquote() << "editViaDialog timed out after 10s; v2EditError:" << dialogError;
            dialog->reject();
        });
        if (!mutator(dialog)) {
            if (auto *err = dialog->findChild<QLabel *>(QStringLiteral("v2EditError")))
                dialogError = err->text();
            qWarning().noquote() << "editViaDialog mutator failed; v2EditError:" << dialogError;
            dialog->reject();
            return;
        }
        auto *apply = dialog->findChild<QPushButton *>(QStringLiteral("v2ApplyPreviewButton"));
        if (!apply) {
            dialog->reject();
            return;
        }
        apply->click();
    });
    auto *button = w.findChild<QPushButton *>(QStringLiteral("v2EditValuesButton"));
    if (!button || !button->isEnabled())
        return false;
    button->click();
    if (!accepted && !dialogError.isEmpty()) {
        qWarning().noquote() << "editViaDialog failed:" << dialogError;
    }
    return accepted;
}

bool applyTopology(MainWindow &w, const QJsonArray &edits)
{
    QSignalSpy previewed(&w, &MainWindow::v2PreviewFinished);
    emit w.v2View()->topologyRequested(edits);
    if (!waitFor([&] { return !previewed.isEmpty(); }))
        return false;
    return previewed.constFirst().at(0).toBool();
}

QJsonObject addNode(const QString &id, const QString &type)
{
    return {{"kind", "add-node"}, {"nodeId", id}, {"typeId", "org.blueprint.qt/" + type},
            {"unitId", "main"}, {"properties", QJsonObject{}}};
}

// The first entry of each pair is a node ID, the second a port ID.
QJsonObject addEdge(const QString &id, const QStringList &from, const QStringList &to)
{
    return {{"kind", "add-edge"}, {"edgeId", id},
            {"from", QJsonObject{{"nodeId", from.at(0)}, {"portId", from.at(1)}}},
            {"to", QJsonObject{{"nodeId", to.at(0)}, {"portId", to.at(1)}}}};
}

bool createProject(MainWindow &w, const QString &directory)
{
    QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
    configure(w);
    w.show();
    w.createV2Project(directory, "guide", "Guide", "org.blueprint.qt/widgets", editorTrustRegistry());
    return waitFor([&] { return !checked.isEmpty(); });
}

class PromptDriver {
public:
    explicit PromptDriver(QVector<QMessageBox::ButtonRole> roles, int deadlineMs = 25000)
        : m_roles(std::move(roles))
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || box == m_last) return;
            m_last = box;
            ++seen;
            const auto role = m_next < m_roles.size() ? m_roles.at(m_next++) : QMessageBox::RejectRole;
            for (auto *button : box->buttons()) {
                if (box->buttonRole(button) == role && button->isEnabled()) {
                    chosen << role;
                    button->click();
                    return;
                }
            }
            chosen << QMessageBox::InvalidRole;
            box->reject();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->reject();
        });
        m_deadline.start(deadlineMs);
    }
    int seen = 0;
    QVector<QMessageBox::ButtonRole> chosen;

private:
    QVector<QMessageBox::ButtonRole> m_roles;
    qsizetype m_next = 0;
    QPointer<QMessageBox> m_last;
    QTimer m_timer;
    QTimer m_deadline;
};

class FakeQtCandidateClient final : public IAiClient {
public:
    using IAiClient::IAiClient;
    void generate(const AiRequest &request) override
    {
        const QString content = QString::fromUtf8(readBytes(genFixture(QStringLiteral("candidates/compute.cpp"))));
        const QJsonObject response{
            {QStringLiteral("nodeId"), QStringLiteral("compute")},
            {QStringLiteral("summary"), QStringLiteral("P2D fake candidate")},
            {QStringLiteral("files"), QJsonArray{QJsonObject{
                {QStringLiteral("path"), QStringLiteral("src/modules/compute/implementation/compute.cpp")},
                {QStringLiteral("content"), content}}}}};
        const QUuid reqId = request.requestId;
        QTimer::singleShot(0, this, [this, reqId, response] {
            emit responseReady(reqId, QJsonDocument(response).toJson(QJsonDocument::Compact));
        });
    }
};

class DeferredFakeClient final : public IAiClient {
public:
    using IAiClient::IAiClient;
    AiRequest lastRequest;
    void generate(const AiRequest &request) override { lastRequest = request; }
    void emitCandidate()
    {
        const QString content = QString::fromUtf8(readBytes(genFixture(QStringLiteral("candidates/compute.cpp"))));
        const QJsonObject response{
            {QStringLiteral("nodeId"), QStringLiteral("compute")},
            {QStringLiteral("summary"), QStringLiteral("Deferred fake candidate")},
            {QStringLiteral("files"), QJsonArray{QJsonObject{
                {QStringLiteral("path"), QStringLiteral("src/modules/compute/implementation/compute.cpp")},
                {QStringLiteral("content"), content}}}}};
        emit responseReady(lastRequest.requestId, QJsonDocument(response).toJson(QJsonDocument::Compact));
    }
};

bool acceptAllReviewFiles(MainWindow &w)
{
    auto *dialog = w.findChild<CandidateReviewDialog *>();
    if (!dialog) return false;
    auto *list = dialog->findChild<QListWidget *>(QStringLiteral("candidateFiles"));
    auto *accept = dialog->findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
    if (!list || !accept) return false;
    for (int i = 0; i < list->count(); ++i) {
        list->setCurrentRow(i);
        if (!accept->isEnabled()) return false;
        accept->click();
    }
    dialog->reject();
    return true;
}

} // namespace

class P2dEditorIntegrationTest : public QObject {
    Q_OBJECT

private slots:
    void invalidHistoryIndicesNeverDiscardEdits()
    {
        const QJsonObject valid{{"kind", "port-name"}, {"sourceIndex", 0}, {"portIndex", 0},
                                {"portId", "flow"}, {"value", "Flow"}};
        auto targets = [](const QJsonObject &entry) {
            return QJsonObject{{"nodes", QJsonArray{QJsonObject{
                {"sourceIndex", entry.value("sourceIndex")}, {"ports", QJsonArray{entry}}}}}};
        };
        QVERIFY(BlueprintV2History::matchesBaselineScalar(valid, targets(valid)));
        for (const QString &key : {QStringLiteral("sourceIndex"), QStringLiteral("portIndex")}) {
            for (const auto &bad : QJsonArray{-1, 0.5, 2147483648.0, "0", QJsonValue::Null}) {
                QJsonObject malformed = valid;
                malformed.insert(key, bad);
                QVERIFY(!BlueprintV2History::matchesBaselineScalar(valid, targets(malformed)));
                QCOMPARE(BlueprintV2History::appendEdits({}, {malformed}, targets(malformed)).size(), 1);
            }
        }
    }

    void initTestCase()
    {
        if (!QFileInfo::exists(QStringLiteral(V2_NODE_EXECUTABLE))
            || !QFileInfo::exists(QStringLiteral(V2_READER_ENTRY))
            || !QFileInfo::exists(editorTrustPath())) {
            QSKIP("Optional Node reader runtime or editor trust bundle is unavailable; skipping P2D real-CLI tests.");
        }
        QCoreApplication::setOrganizationName(QStringLiteral("BlueprintP2dTests"));
        QCoreApplication::setApplicationName(QStringLiteral("BlueprintP2dTests"));
        QSettings().clear();
    }

    void init()
    {
        QSettings().clear();
    }

    void contextMenuPlacementSurvivesSaveAndClose()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        configure(w);
        w.resize(1400, 850);
        w.show();
        QSignalSpy catalog(&w, &MainWindow::v2CatalogFinished);
        w.createV2Project(project.path(), "graph", "Graph", "org.blueprint.qt/widgets", editorTrustRegistry());
        QTRY_VERIFY_WITH_TIMEOUT(!catalog.isEmpty(), 20000);
        QVERIFY(catalog.first().first().toBool());
        QVERIFY(!w.isV2LayoutModified());

        auto *view = w.v2View();
        auto *gv = view->graphicsView();
        const QPoint click(83, 67);
        const QPointF expected = gv->mapToScene(click);
        QSignalSpy preview(&w, &MainWindow::v2PreviewFinished);
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, view, [view] {
            if (auto *menu = view->findChild<QMenu *>("v2CanvasContextMenu"))
                menu->close();
        });
        deadline.start(3000);
        QTimer::singleShot(0, view, [view] {
            auto *menu = view->findChild<QMenu *>("v2CanvasContextMenu");
            if (!menu) return;
            auto *add = menu->findChild<QMenu *>("v2AddNodeMenu");
            if (!add) {
                menu->close();
                return;
            }
            menu->setActiveAction(add->menuAction());
            add->popup(menu->pos());
            while (!add->actions().isEmpty()) {
                auto *action = add->actions().first();
                add->setActiveAction(action);
                if (!action->menu()) {
                    QTest::keyClick(add, Qt::Key_Return);
                    return;
                }
                add = action->menu();
                add->popup(menu->pos());
            }
            menu->close();
        });
        QContextMenuEvent event(QContextMenuEvent::Mouse, click, gv->viewport()->mapToGlobal(click));
        QApplication::sendEvent(gv->viewport(), &event);
        deadline.stop();
        QTRY_VERIFY_WITH_TIMEOUT(!preview.isEmpty(), 20000);
        QVERIFY(preview.first().first().toBool());
        const auto positions = view->exportLayout().positions;
        QCOMPARE(positions.size(), 1);
        QCOMPARE(positions.constBegin().value(), expected);
        QVERIFY(w.isV2LayoutModified());
        QVERIFY(view->isLayoutModified());

        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 20000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(w.isV2LayoutModified());
        {
            PromptDriver cancel({QMessageBox::RejectRole});
            QVERIFY(!w.close());
            QCOMPARE(cancel.seen, 1);
        }
        {
            PromptDriver save({QMessageBox::AcceptRole});
            QVERIFY(w.close());
            QCOMPARE(save.seen, 1);
        }
        QVERIFY(!w.isV2LayoutModified());
        MainWindow reopened;
        configure(reopened);
        QSignalSpy loaded(&reopened, &MainWindow::v2LoadFinished);
        reopened.openV2Project(project.path(), editorTrustPath());
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 20000);
        QVERIFY(loaded.first().first().toBool());
        QCOMPARE(reopened.v2View()->exportLayout().positions, positions);
        QVERIFY(!reopened.isV2LayoutModified());
    }

    void buildChainWithLibraryAndPortGestures()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        configure(w);
        w.resize(1400, 850);
        w.show();
        QSignalSpy catalog(&w, &MainWindow::v2CatalogFinished);
        w.createV2Project(project.path(), "graph", "Graph", "org.blueprint.qt/widgets", editorTrustRegistry());
        QTRY_VERIFY_WITH_TIMEOUT(!catalog.isEmpty(), 20000);
        QVERIFY(catalog.takeFirst().first().toBool());
        auto *view = w.v2View();
        auto *tree = view->findChild<QTreeWidget *>("v2NodeLibraryTree");
        auto *add = view->findChild<QPushButton *>("v2AddNodeButton");
        QVERIFY(tree && add);
        QSignalSpy preview(&w, &MainWindow::v2PreviewFinished);
        int index = 0;
        for (const QString &suffix : QStringList{"start", "logic-module", "ui-page", "end"}) {
            QTreeWidgetItemIterator it(tree);
            while (*it && (*it)->data(0, Qt::UserRole).toString() != "org.blueprint.qt/" + suffix)
                ++it;
            QVERIFY(*it);
            tree->setCurrentItem(*it);
            view->setViewportState(QPointF(index++ * 460, 180), 0.5);
            QTRY_VERIFY(add->isEnabled());
            QTest::mouseClick(add, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!preview.isEmpty(), 20000);
            QVERIFY(preview.takeFirst().first().toBool());
        }
        auto *gv = view->graphicsView();
        struct Link { int from, outputRow, to, inputRow; };
        const Link links[] = {{0,0,1,0}, {1,0,2,0}, {2,0,3,0}, {1,1,2,1}, {1,2,2,2}};
        for (auto link : links) {
            auto *from = dynamic_cast<QGraphicsRectItem *>(nodeItemForIndex(gv->scene(), link.from));
            auto *to = nodeItemForIndex(gv->scene(), link.to);
            QVERIFY(from && to);
            const auto a = from->mapToScene(QPointF(from->rect().width(), expectedPortY(link.outputRow)));
            const auto b = to->mapToScene(QPointF(0, expectedPortY(link.inputRow)));
            view->setViewportState((a + b) / 2, 0.75);
            QCoreApplication::processEvents();
            const QPoint start = gv->mapFromScene(a), end = gv->mapFromScene(b);
            QVERIFY(gv->viewport()->rect().contains(start) && gv->viewport()->rect().contains(end));
            QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
            QMouseEvent move(QEvent::MouseMove, end, gv->viewport()->mapToGlobal(end),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(gv->viewport(), &move);
            QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, end);
            QTRY_VERIFY_WITH_TIMEOUT(!preview.isEmpty(), 20000);
            QVERIFY(preview.takeFirst().first().toBool());
        }
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 20000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(w.saveV2Layout());
        QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 20000);
        const auto positions = view->exportLayout().positions;
        QCOMPARE(positions.size(), 4);
        MainWindow reopened;
        configure(reopened);
        reopened.openV2Project(project.path(), editorTrustPath());
        QTRY_VERIFY_WITH_TIMEOUT(reopened.isV2GenerationAvailable(), 20000);
        QCOMPARE(reopened.v2View()->exportLayout().positions, positions);
    }

    void rejectedConnectionsSayWhy_data()
    {
        QTest::addColumn<QStringList>("from");
        QTest::addColumn<QStringList>("to");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("reason");
        QTest::newRow("text to number") << QStringList{"logic", "message-out"} << QStringList{"page", "count-in"} << "EDGE_TYPE"
            << "These ports carry different types of data. Connect ports of the same type.";
        QTest::newRow("data to execution") << QStringList{"logic", "message-out"} << QStringList{"page", "flow-in"} << "EDGE_KIND"
            << "Connect execution ports to execution ports and data ports to data ports.";
        QTest::newRow("second connection") << QStringList{"start", "flow-out"} << QStringList{"page", "flow-in"} << "PORT_CARDINALITY"
            << "This port has as many connections as it allows. Delete one before adding another.";
    }

    void rejectedConnectionsSayWhy()
    {
        QFETCH(QStringList, from);
        QFETCH(QStringList, to);
        QFETCH(QString, code);
        QFETCH(QString, reason);
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        QVERIFY(createProject(w, project.path()));
        QVERIFY(applyTopology(w, {addNode("start", "start"), addNode("logic", "logic-module"), addNode("page", "ui-page"),
                                  addEdge("flow", {"start", "flow-out"}, {"logic", "flow-in"})}));
        QVERIFY(!applyTopology(w, {addEdge("wrong", from, to)}));
        auto *message = w.findChild<QLabel *>("v2EditorError");
        QVERIFY(message && message->isVisible());
        QVERIFY2(message->text().contains(reason), qPrintable(message->text()));
        QVERIFY(!message->text().contains(code));

        // The check code moves to Developer information instead of disappearing.
        auto *details = w.findChild<QPlainTextEdit *>("v2Diagnostics");
        QVERIFY(details && !details->isVisible());
        w.findChild<QAbstractButton *>("v2DeveloperInfo")->setChecked(true);
        QVERIFY(details->isVisible());
        QVERIFY2(details->toPlainText().contains(code), qPrintable(details->toPlainText()));
        w.setTheme(EditorTheme::Theme::Dark);
        QVERIFY(details->toPlainText().contains(code));
        w.setTheme(EditorTheme::Theme::Light);
        // The next accepted change makes it outdated.
        QVERIFY(applyTopology(w, {addEdge("text", {"logic", "message-out"}, {"page", "message-in"})}));
        QVERIFY(!details->toPlainText().contains(code));
    }

    void failedChecksNameTheCause_data()
    {
        QTest::addColumn<QStringList>("steps");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("reason");
        const QString page = "Keep one page and connect it directly before the End node, then press F5.";
        QTest::newRow("page before logic") << QStringList{"start", "ui-page", "logic-module", "end"} << "QT_UI_PAGE_NOT_TERMINAL" << page;
        QTest::newRow("two pages") << QStringList{"start", "ui-page", "ui-page", "end"} << "QT_UI_PAGE_COUNT" << page;
        QTest::newRow("no logic") << QStringList{"start", "ui-page", "end"} << "QT_DATA_INPUT_UNBOUND"
            << "Connect the input to a matching output of the previous step. If it has none, put a logic module in between.";
    }

    void failedChecksNameTheCause()
    {
        QFETCH(QStringList, steps);
        QFETCH(QString, code);
        QFETCH(QString, reason);
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        QVERIFY(createProject(w, project.path()));
        QJsonArray edits;
        for (int i = 0; i < steps.size(); ++i) edits << addNode("n" + QString::number(i), steps.at(i));
        for (int i = 1; i < steps.size(); ++i)
            edits << addEdge("e" + QString::number(i), {"n" + QString::number(i - 1), "flow-out"}, {"n" + QString::number(i), "flow-in"});
        QVERIFY(applyTopology(w, edits));
        QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
        w.findChild<QAction *>("saveAndCheckAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 25000);
        QVERIFY(!checked.first().first().toBool());
        QCOMPARE(w.findChild<QLabel *>("v2OperationStatus")->text(), "Check failed: " + reason);
        const auto details = w.findChild<QPlainTextEdit *>("v2Diagnostics")->toPlainText();
        QVERIFY2(details.contains(code), qPrintable(details));
    }

    void failedSavePointsToTheFile()
    {
#ifndef Q_OS_WIN
        QSKIP("Only Windows refuses to replace a file that another program holds open.");
#endif
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        QVERIFY(createProject(w, project.path()));
        QVERIFY(applyTopology(w, {addNode("start", "start")}));
        QFile held(project.filePath("blueprint.json"));
        QVERIFY(held.open(QIODevice::ReadOnly));
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(!saved.first().first().toBool());
        const auto status = w.findChild<QLabel *>("v2OperationStatus")->text();
        QVERIFY2(status.contains("close other programs that use the project file"), qPrintable(status));
        QVERIFY(w.isV2SemanticModified());
    }

    void newProjectShowsWhatToAddAndKeepsTheNextStepVisible()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        MainWindow w;
        QVERIFY(createProject(w, project.path()));
        auto *next = w.findChild<QLabel *>("workflowNextStep");
        QVERIFY(next);
        // Status bar messages stay until the next one. They must not cover the next step.
        QVERIFY(!w.statusBar()->currentMessage().isEmpty());
        QVERIFY(next->isVisible() && next->width() > 1);
        // The message names the repair. The label stays short, so both fit side by side.
        QCOMPARE(next->text(), "Next: Save and check (F5)");
        QCOMPARE(next->toolTip(), w.statusBar()->currentMessage());
        // An empty canvas is a start, not a failed check.
        QCOMPARE(w.statusBar()->currentMessage(),
                 "Keep one Start and one End node, connect the steps and press F5.");
        auto *operation = w.findChild<QLabel *>("v2OperationStatus");
        QVERIFY(operation && !operation->text().contains("Check failed"));
        auto *check = w.findChild<QAction *>("saveAndCheckAction");
        QVERIFY(check && check->isEnabled());
        QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
        check->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 25000);
        QVERIFY(!checked.first().first().toBool());
        QVERIFY(operation->text().contains("Check failed"));
        QVERIFY(operation->text().contains("F5"));
    }

    void diskChangedDuringCheckKeepsReloadAdvice()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        copyQtProject(project);
        MainWindow w;
        configure(w);
        QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
        w.show();
        w.openV2Project(project.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 25000);
        QVERIFY(checked.takeFirst().first().toBool());

        const auto file = project.filePath("blueprint.json");
        const auto changed = readBytes(file) + "\n";
        auto *check = w.findChild<QAction *>("saveAndCheckAction");
        QVERIFY(check && check->isEnabled());
        check->trigger();
        // Change the file after the preflight, before Qt can deliver the compile reply.
        QCOMPARE(checked.size(), 0);
        writeBytes(file, changed);
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 25000);
        QVERIFY(!checked.first().first().toBool());
        QVERIFY(!w.isV2GenerationAvailable());
        QVERIFY(w.v2CompileError().contains("Explicitly reload"));
        const auto message = w.statusBar()->currentMessage();
        QVERIFY2(message.contains(w.v2CompileError()), qPrintable(message));
        auto *status = w.findChild<QLabel *>("v2OperationStatus");
        QVERIFY(status && status->text().contains(w.v2CompileError()));
        QCOMPARE(readBytes(file), changed);
    }

    void finishedBuildThatCannotRunSaysWhatToChange_data()
    {
        QTest::addColumn<bool>("multiConfig");
        QTest::newRow("multi-config") << true;
        QTest::newRow("missing executable") << false;
    }

    void finishedBuildThatCannotRunSaysWhatToChange()
    {
        QFETCH(bool, multiConfig);
        QTemporaryDir project, output;
        QVERIFY(project.isValid() && output.isValid());
        copyQtProject(project);
        MainWindow w;
        QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
        configure(w);
        w.show();
        w.openV2Project(project.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 25000);
        QVERIFY(checked.first().first().toBool());
        auto *run = w.findChild<QAction *>("runGeneratedAction");
        auto *next = w.findChild<QLabel *>("workflowNextStep");
        auto *runtime = w.findChild<RuntimeLauncher *>();
        QVERIFY(run && next && runtime);
        QCOMPARE(run->toolTip(), "Build this project before running it");

        // A multi-config build needs different advice from a missing single-config executable.
        BuildRequest request;
        request.sourceDirectory = output.filePath("generated-project");
        request.buildDirectory = output.filePath("build");
        QVERIFY(QDir().mkpath(request.sourceDirectory) && QDir().mkpath(request.buildDirectory));
        writeBytes(request.sourceDirectory + "/CMakeLists.txt", "project(GeneratedBlueprint)\n");
        writeBytes(request.buildDirectory + "/CMakeCache.txt",
                   "CMAKE_HOME_DIRECTORY:INTERNAL=" + request.sourceDirectory.toUtf8()
                   + "\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\n"
                   + (multiConfig ? "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n" : "CMAKE_GENERATOR:INTERNAL=Ninja\n"));
        BuildResult built;
        built.success = built.configureStarted = built.buildStarted = true;
        built.configureExitCode = built.buildExitCode = 0;
        QVERIFY(!runtime->recordBuild(request, built));
        emit w.findChild<BuildService *>()->finished(built);
        QVERIFY(!run->isEnabled());
        auto *summary = w.findChild<QLabel *>("buildProjectSummary");
        QVERIFY(summary);
        if (multiConfig) {
            QVERIFY2(run->toolTip().contains("Set the generator to Ninja"), qPrintable(run->toolTip()));
            QCOMPARE(next->text(), "Next: Export, or rebuild with Ninja to run it here");
        } else {
            QVERIFY2(run->toolTip().contains("Could not verify generated_app"), qPrintable(run->toolTip()));
            QVERIFY2(!next->text().contains("Ninja"), qPrintable(next->text()));
            QVERIFY(!summary->text().contains("Ninja"));
        }

        // The advice belongs to that build only, including all visible labels.
        w.findChild<QLineEdit *>("buildDirectoryEdit")->setText(output.filePath("another"));
        QVERIFY(runtime->unavailableReason().isEmpty());
        QCOMPARE(run->toolTip(), "Build this project before running it");
        QVERIFY(!next->text().contains("Ninja"));
        QVERIFY(!next->toolTip().contains("Ninja"));
        QVERIFY(!summary->text().contains("Ninja"));
    }

    void newProjectSuggestsAUsableParentFolder()
    {
        QTemporaryDir projects;
        QVERIFY(projects.isValid());
        MainWindow w;
        configure(w);
        const auto suggestion = [&w] {
            QString text;
            QTimer::singleShot(0, &w, [&] {
                auto *dialog = w.findChild<BlueprintV2ProjectDialog *>();
                QVERIFY(dialog);
                text = dialog->directory();
                dialog->reject();
            });
            w.findChild<QAction *>("newV2ProjectAction")->trigger();
            return text;
        };
        const auto documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        const auto fallback = ProjectPaths::check(documents, "unused-name").isEmpty() ? documents : QString();
        QCOMPARE(suggestion(), fallback);
        // A folder that was removed since then is no use.
        EditorChrome::recentDirectories(projects.filePath("removed/first"));
        QCOMPARE(suggestion(), fallback);
        EditorChrome::recentDirectories(projects.filePath("second"));
        QCOMPARE(suggestion(), projects.path());
    }

    void createProjectPopulatesCatalogAndRejectsNonEmptyDirectory()
    {
        QTemporaryDir newProjectDir, occupiedDir;
        QVERIFY(newProjectDir.isValid() && occupiedDir.isValid());
        const QJsonObject registry = editorTrustRegistry();
        QVERIFY(!registry.value(QStringLiteral("descriptors")).toArray().isEmpty());
        writeBytes(occupiedDir.filePath(QStringLiteral("keep.txt")), "keep");

        MainWindow w;
        configure(w);
        QSignalSpy created(&w, &MainWindow::v2CreateFinished);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        QSignalSpy cataloged(&w, &MainWindow::v2CatalogFinished);
        w.createV2Project(newProjectDir.path(), QStringLiteral("p2d-created"),
                          QStringLiteral("Created P2D Project"),
                          QStringLiteral("org.blueprint.qt/widgets"), registry);

        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 1, 25000);
        QVERIFY(created.constFirst().at(0).toBool());
        QCOMPARE(loaded.size(), 1);
        QVERIFY(loaded.constFirst().at(0).toBool());
        QVERIFY(w.isV2Mode());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(newProjectDir.path())));
        QVERIFY(!w.isModified());
        QVERIFY(QFileInfo::exists(newProjectDir.filePath(QStringLiteral("blueprint.json"))));

        const QJsonObject doc = QJsonDocument::fromJson(
            readBytes(newProjectDir.filePath(QStringLiteral("blueprint.json")))).object();
        QCOMPARE(doc.value(QStringLiteral("schemaVersion")).toInt(), 2);
        QCOMPARE(doc.value(QStringLiteral("projectId")).toString(), QStringLiteral("p2d-created"));
        QCOMPARE(doc.value(QStringLiteral("projectName")).toString(), QStringLiteral("Created P2D Project"));
        QCOMPARE(doc.value(QStringLiteral("units")).toArray().size(), 1);
        QVERIFY(doc.value(QStringLiteral("nodes")).toArray().isEmpty());
        QVERIFY(doc.value(QStringLiteral("edges")).toArray().isEmpty());
        QVERIFY(doc.value(QStringLiteral("channels")).toArray().isEmpty());
        QVERIFY(doc.value(QStringLiteral("driverBindings")).toArray().isEmpty());

        QTRY_COMPARE_WITH_TIMEOUT(cataloged.size(), 1, 25000);
        QVERIFY(cataloged.constFirst().at(0).toBool());
        const QJsonArray catalog = w.v2CatalogNodes();
        QVERIFY(catalog.size() >= 4);
        bool foundLogic = false;
        for (const QJsonValue &v : catalog) {
            const QJsonObject node = v.toObject();
            QVERIFY(node.value(QStringLiteral("supportedTargets")).toArray().contains(QStringLiteral("org.blueprint.qt/widgets")));
            if (node.value(QStringLiteral("typeId")).toString() == QLatin1String("org.blueprint.qt/logic-module"))
                foundLogic = true;
        }
        QVERIFY(foundLogic);

        // Creating into a non-empty directory must fail without replacing active project or touching disk.
        w.createV2Project(occupiedDir.path(), QStringLiteral("blocked"),
                          QStringLiteral("Blocked"),
                          QStringLiteral("org.blueprint.qt/widgets"), registry);
        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 2, 25000);
        QVERIFY(!created.at(1).at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(newProjectDir.path())));
        QCOMPARE(readBytes(occupiedDir.filePath(QStringLiteral("keep.txt"))), QByteArray("keep"));
        QVERIFY(!QFileInfo::exists(occupiedDir.filePath(QStringLiteral("blueprint.json"))));

        // Triggering New Blueprint v2... opens BlueprintV2ProjectDialog and cancelling keeps state intact.
        bool dialogOpened = false;
        QTimer::singleShot(0, &w, [&dialogOpened] {
            auto *dialog = qobject_cast<BlueprintV2ProjectDialog *>(QApplication::activeModalWidget());
            if (dialog) {
                dialogOpened = true;
                dialog->reject();
            }
        });
        auto *newV2Action = w.findChild<QAction *>(QStringLiteral("newV2ProjectAction"));
        QVERIFY(newV2Action && newV2Action->isEnabled());
        newV2Action->trigger();
        QVERIFY(dialogOpened);
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(newProjectDir.path())));
    }

    void staleAsyncCatalogAndTargetFilteringAreEnforced()
    {
        QTemporaryDir projectA, projectB, runtime;
        QVERIFY(projectA.isValid() && projectB.isValid() && runtime.isValid());
        copyQtProject(projectA);
        copyQtProject(projectB);

        // Wrapper script: forwards non-catalog ops to the real CLI. For catalog calls, the first
        // call can be held until the second request starts, independent of CLI startup time. Subsequent calls
        // return a fresh matching node + a mismatched-target node immediately.
        const QByteArray cliUrl = QJsonDocument(QJsonArray{QStringLiteral(V2_READER_ENTRY)}).toJson(QJsonDocument::Compact);
        const QByteArray counterFile = QJsonDocument(QJsonArray{runtime.filePath(QStringLiteral("catalog-count.txt"))}).toJson(QJsonDocument::Compact);
        const QByteArray script =
            "const fs = require('node:fs');\n"
            "const { spawn } = require('node:child_process');\n"
            "let s = '';\n"
            "process.stdin.on('data', d => s += d);\n"
            "process.stdin.on('end', () => {\n"
            "  const req = JSON.parse(s);\n"
            "  if (req.operation === 'catalog') {\n"
            "    const counterPath = " + counterFile.mid(1, counterFile.size() - 2) + ";\n"
            "    let n = 0;\n"
            "    try { n = Number(fs.readFileSync(counterPath, 'utf8')) || 0; } catch {}\n"
            "    fs.writeFileSync(counterPath, String(n + 1));\n"
            "    const isFirst = n === 0;\n"
            "    const reply = {\n"
            "      protocolVersion: 2, requestId: req.requestId, operation: 'catalog', canGenerate: false,\n"
            "      result: {\n"
            "        status: 'catalog',\n"
            "        targets: [{ targetId: 'org.blueprint.qt/widgets', pluginId: 'org.blueprint.qt' }],\n"
            "        nodes: [\n"
            "          { typeId: isFirst ? 'org.stale/matching' : 'org.fresh/matching', displayName: 'Matching', category: isFirst ? 'org.stale' : 'org.fresh', pluginId: isFirst ? 'org.stale' : 'org.fresh', supportedTargets: ['org.blueprint.qt/widgets'] },\n"
            "          { typeId: 'org.other/wrong-target', displayName: 'WrongTarget', category: 'org.other', pluginId: 'org.other', supportedTargets: ['org.other/embedded'] }\n"
            "        ]\n"
            "      }\n"
            "    };\n"
            "    const send = () => process.stdout.write(JSON.stringify(reply) + '\\n');\n"
            "    if (isFirst && fs.existsSync(counterPath + '.hold')) {\n"
            "      const poll = setInterval(() => { if (Number(fs.readFileSync(counterPath, 'utf8')) > 1) { clearInterval(poll); send(); } }, 20);\n"
            "    } else send();\n"
            "    return;\n"
            "  }\n"
            "  const child = spawn(process.execPath, [" + cliUrl.mid(1, cliUrl.size() - 2) + "], { stdio: ['pipe', 'pipe', 'pipe'] });\n"
            "  child.stdout.pipe(process.stdout);\n"
            "  child.stderr.pipe(process.stderr);\n"
            "  child.on('exit', code => process.exit(code ?? 1));\n"
            "  child.stdin.end(s);\n"
            "});\n";
        const QString wrapperPath = runtime.filePath(QStringLiteral("delayed-catalog.cjs"));
        writeBytes(wrapperPath, script);

        // 1) Target filtering: only nodes supporting org.blueprint.qt/widgets survive into v2CatalogNodes().
        {
            QFile::remove(runtime.filePath(QStringLiteral("catalog-count.txt")));
            MainWindow w;
            w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), wrapperPath);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            QSignalSpy cataloged(&w, &MainWindow::v2CatalogFinished);
            w.openV2Project(projectA.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            QVERIFY(loaded.constFirst().at(0).toBool());
            QTRY_COMPARE_WITH_TIMEOUT(cataloged.size(), 1, 25000);
            QVERIFY(cataloged.constFirst().at(0).toBool());
            const QJsonArray nodes = w.v2CatalogNodes();
            QCOMPARE(nodes.size(), 1);
            QCOMPARE(nodes.at(0).toObject().value(QStringLiteral("typeId")).toString(),
                     QStringLiteral("org.stale/matching"));
        }

        // 2) Stale async catalog from Project A must NOT cross switch into Project B (same reader config).
        {
            QFile::remove(runtime.filePath(QStringLiteral("catalog-count.txt")));
            writeBytes(runtime.filePath(QStringLiteral("catalog-count.txt.hold")), "hold");
            MainWindow w;
            w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), wrapperPath);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            QSignalSpy cataloged(&w, &MainWindow::v2CatalogFinished);
            w.openV2Project(projectA.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            QVERIFY(loaded.constFirst().at(0).toBool());
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(runtime.filePath("catalog-count.txt")), 10000);
            // Delayed catalog for Project A is now in flight; immediately switch to Project B.
            w.openV2Project(projectB.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 25000);
            QVERIFY(loaded.at(1).at(0).toBool());
            QTRY_COMPARE_WITH_TIMEOUT(cataloged.size(), 1, 25000);
            QTest::qWait(550);
            QCOMPARE(cataloged.size(), 1);
            QCOMPARE(w.v2CatalogNodes().size(), 1);
            QCOMPARE(w.v2CatalogNodes().at(0).toObject().value(QStringLiteral("typeId")).toString(),
                     QStringLiteral("org.fresh/matching"));
        }

        // Closing the window must cancel a pending catalog request.
        {
            QFile::remove(runtime.filePath(QStringLiteral("catalog-count.txt")));
            auto w = std::make_unique<MainWindow>();
            w->setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), wrapperPath);
            QSignalSpy loaded(w.get(), &MainWindow::v2LoadFinished);
            QSignalSpy cataloged(w.get(), &MainWindow::v2CatalogFinished);
            w->openV2Project(projectA.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            w.reset();
            QTest::qWait(550);
            QCOMPARE(cataloged.size(), 0);
        }
    }

    void saveAsWritesAcceptedLosslessTextAndPreservesOriginal()
    {
        QTemporaryDir projectDir, targetDir, occupiedDir;
        QVERIFY(projectDir.isValid() && targetDir.isValid() && occupiedDir.isValid());

        const QByteArray original = qtProjectJsonWithEditorLocks(/*withOpaqueAndCrLf=*/true);
        writeBytes(projectDir.filePath(QStringLiteral("blueprint.json")), original);
        writeBytes(occupiedDir.filePath(QStringLiteral("existing.txt")), "busy");

        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.constFirst().at(0).toBool());

        auto *saveAsAction = w.findChild<QAction *>(QStringLiteral("saveProjectAsAction"));
        QVERIFY(saveAsAction && saveAsAction->isEnabled());

        // Make unsaved topology + property edits.
        QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("add-node")},
            {QStringLiteral("nodeId"), QStringLiteral("extra")},
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
            {QStringLiteral("unitId"), QStringLiteral("main")},
            {QStringLiteral("properties"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Extra")}}}
        }}));
        QVERIFY(editViaDialog(w, [](QDialog *dialog) {
            auto *nameEdit = dialog->findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
            if (!nameEdit) return false;
            nameEdit->setText(QStringLiteral("SavedAs Copy"));
            return true;
        }));
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());
        const QString expectedAccepted = w.v2AcceptedSourceText();
        QVERIFY(expectedAccepted.contains(QStringLiteral("SavedAs Copy")));
        QVERIFY(expectedAccepted.contains(QStringLiteral("\"extra\"")));
        QCOMPARE(readBytes(projectDir.filePath(QStringLiteral("blueprint.json"))), original);

        // Save As to a non-empty directory must fail and retain original project + dirty draft + history.
        QSignalSpy savedAs(&w, &MainWindow::v2SaveAsFinished);
        QVERIFY(w.saveProjectAs(occupiedDir.path()));
        QTRY_COMPARE_WITH_TIMEOUT(savedAs.size(), 1, 25000);
        QVERIFY(!savedAs.constFirst().at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(projectDir.path())));
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());
        QVERIFY(!QFileInfo::exists(occupiedDir.filePath(QStringLiteral("blueprint.json"))));

        // Save As to an empty directory writes exact accepted lossless text, switches active directory,
        // and resets undo/redo history at the new saved checkpoint.
        QVERIFY(w.saveProjectAs(targetDir.path()));
        QTRY_COMPARE_WITH_TIMEOUT(savedAs.size(), 2, 25000);
        QVERIFY(savedAs.at(1).at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(targetDir.path())));
        QVERIFY(!w.isModified());
        QVERIFY(!w.canUndoV2());
        QVERIFY(!w.canRedoV2());
        QCOMPARE(readBytes(projectDir.filePath(QStringLiteral("blueprint.json"))), original);
        const QByteArray written = readBytes(targetDir.filePath(QStringLiteral("blueprint.json")));
        QCOMPARE(QString::fromUtf8(written), expectedAccepted);
        QVERIFY(written.contains("\"opaque\""));
        QVERIFY(written.contains("\r\n"));

        // Read-only directory keeps Save As disabled and rejected.
        w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 25000);
        QVERIFY(!saveAsAction->isEnabled());
        QTemporaryDir unused;
        QVERIFY(!w.saveProjectAs(unused.path()));
    }

    void topologyEditsAndPropertiesRemainStableAcrossSourceIndexShifts()
    {
        QTemporaryDir projectDir;
        QVERIFY(projectDir.isValid());
        copyQtProject(projectDir);

        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.constFirst().at(0).toBool());

        // 1) Edit "result" (initially at sourceIndex 2) BEFORE removing "compute" (sourceIndex 1).
        selectSourceIndex(w, 2);
        QVERIFY(editViaDialog(w, [](QDialog *dialog) {
            auto *nameProp = findPropertyEdit(dialog, QStringLiteral("name"));
            if (!nameProp) return false;
            nameProp->setText(QStringLiteral("ResultStable"));
            return true;
        }));
        QVERIFY(w.isV2SemanticModified());

        // 2) Remove "compute" with exact incident edge IDs -> shifts "result" to sourceIndex 1.
        QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("remove-node")},
            {QStringLiteral("nodeId"), QStringLiteral("compute")},
            {QStringLiteral("edgeIds"), QJsonArray{
                QStringLiteral("flow-start"),
                QStringLiteral("flow-result"),
                QStringLiteral("data-message"),
                QStringLiteral("data-count")
            }}
        }}));

        // 3) Surviving "result" at shifted sourceIndex 1 retained "ResultStable" and can be edited again.
        selectSourceIndex(w, 1);
        QString seenBeforeSecondEdit;
        QVERIFY(editViaDialog(w, [&seenBeforeSecondEdit](QDialog *dialog) {
            auto *nameProp = findPropertyEdit(dialog, QStringLiteral("name"));
            if (!nameProp) return false;
            seenBeforeSecondEdit = nameProp->text();
            nameProp->setText(QStringLiteral("ResultAfterShift"));
            return true;
        }));
        QCOMPARE(seenBeforeSecondEdit, QStringLiteral("ResultStable"));

        // 4) Add a new node "extra" (inherits declared defaults + override, becomes sourceIndex 3) and connect it.
        // Every input port has at most 1 connection (maxConnections=1).
        QVERIFY(applyTopology(w, QJsonArray{
            QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add-node")},
                {QStringLiteral("nodeId"), QStringLiteral("extra")},
                {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
                {QStringLiteral("unitId"), QStringLiteral("main")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("ExtraInitial")}
                }}
            },
            QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add-edge")},
                {QStringLiteral("edgeId"), QStringLiteral("flow-start-extra")},
                {QStringLiteral("from"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("start")}, {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
                {QStringLiteral("to"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("extra")}, {QStringLiteral("portId"), QStringLiteral("flow-in")}}}
            }
        }));

        selectSourceIndex(w, 3);
        QString seenExtraInitial;
        QVERIFY(editViaDialog(w, [&seenExtraInitial](QDialog *dialog) {
            auto *nameProp = findPropertyEdit(dialog, QStringLiteral("name"));
            if (!nameProp) return false;
            seenExtraInitial = nameProp->text();
            nameProp->setText(QStringLiteral("ExtraEdited"));
            return true;
        }));
        QCOMPARE(seenExtraInitial, QStringLiteral("ExtraInitial"));

        // 5) Invalid topology edit (wrong incident edgeIds) must be rejected without mutating accepted state.
        QVERIFY(!w.isV2LayoutModified());
        const QString beforeReject = w.v2AcceptedSourceText();
        QVERIFY(!applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("remove-node")},
            {QStringLiteral("nodeId"), QStringLiteral("extra")},
            {QStringLiteral("edgeIds"), QJsonArray{}} // missing "flow-start-extra"
        }}));
        QCOMPARE(w.v2AcceptedSourceText(), beforeReject);
        QVERIFY(!w.isV2LayoutModified());

        // 6) Save and verify disk JSON reflects every surviving & newly-added property edit.
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(saved.constFirst().at(0).toBool());
        QVERIFY(!w.isModified());

        const QJsonObject savedDoc = QJsonDocument::fromJson(
            readBytes(projectDir.filePath(QStringLiteral("blueprint.json")))).object();
        const QJsonArray nodes = savedDoc.value(QStringLiteral("nodes")).toArray();
        QCOMPARE(nodes.size(), 4);
        QCOMPARE(nodes.at(1).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("result"));
        QCOMPARE(nodes.at(1).toObject().value(QStringLiteral("properties")).toObject().value(QStringLiteral("name")).toString(),
                 QStringLiteral("ResultAfterShift"));
        QCOMPARE(nodes.at(3).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("extra"));
        QCOMPARE(nodes.at(3).toObject().value(QStringLiteral("properties")).toObject().value(QStringLiteral("name")).toString(),
                 QStringLiteral("ExtraEdited"));
    }

    void missingDataInputCanBeRepairedUndoneAndSaved()
    {
        QTemporaryDir projectDir;
        QVERIFY(projectDir.isValid());
        auto document = QJsonDocument::fromJson(qtProjectJsonWithEditorLocks()).object();
        auto edges = document.value("edges").toArray();
        for (int i = 0; i < edges.size(); ++i) {
            if (edges.at(i).toObject().value("id") == "data-message") {
                edges.removeAt(i);
                break;
            }
        }
        document.insert(QStringLiteral("edges"), edges);
        const auto path = projectDir.filePath(QStringLiteral("blueprint.json"));
        const auto original = QJsonDocument(document).toJson();
        writeBytes(path, original);

        MainWindow w;
        configure(w);
        QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 25000);
        QVERIFY(!compiled.constFirst().at(0).toBool());
        auto *hint = w.findChild<QLabel *>(QStringLiteral("v2MissingInputHint"));
        auto *repair = w.findChild<QPushButton *>(QStringLiteral("v2ConnectInputButton"));
        QVERIFY(hint && !hint->isHidden());
        QVERIFY(hint->text().contains(QStringLiteral("result.message-in")));
        QVERIFY(hint->text().contains(QStringLiteral("compute.message-out")));
        QVERIFY(repair && !repair->isHidden() && repair->isEnabled());

        QSignalSpy previewed(&w, &MainWindow::v2PreviewFinished);
        repair->click();
        QTRY_COMPARE_WITH_TIMEOUT(previewed.size(), 1, 25000);
        QVERIFY(previewed.constFirst().at(0).toBool());
        QVERIFY(w.canUndoV2());
        QVERIFY(hint->isHidden() && repair->isHidden());
        QCOMPARE(readBytes(path), original);

        w.undoV2();
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(!w.canUndoV2() && w.canRedoV2());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 2, 25000);
        QVERIFY(!compiled.at(1).at(0).toBool());
        QVERIFY(!hint->isHidden() && !repair->isHidden());

        w.redoV2();
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(hint->isHidden() && repair->isHidden());
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(saved.constFirst().at(0).toBool());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 3, 25000);
        QVERIFY(compiled.at(2).at(0).toBool());
        QVERIFY(hint->isHidden() && repair->isHidden());
        QCOMPARE(QJsonDocument::fromJson(readBytes(path)).object().value("edges").toArray().size(),
                 edges.size() + 1);
    }

    void largeDeletionKeepsEditsOnEitherSideOfReindexedNodes()
    {
        const QJsonObject original{{"kind", "node-property"}, {"sourceIndex", 0},
                                   {"property", "name"}, {"valueLiteral", "\"First\""}};
        const QJsonObject targets{{"nodes", QJsonArray{QJsonObject{
            {"sourceIndex", 0}, {"properties", QJsonArray{original}}}}}};
        QJsonObject renamed = original;
        renamed["valueLiteral"] = "\"Before deletion\"";
        QJsonArray items;
        for (int i = 0; i < 300; ++i)
            items.append(QJsonObject{{"kind", "remove-node"}, {"nodeId", QString("n%1").arg(i)},
                                     {"edgeIds", QJsonArray{}}});
        const QJsonObject selection{{"kind", "remove-selection"}, {"items", items}};
        // After deletion source index 0 belongs to a different node. Giving it
        // the old node's original value must not drop either rename.
        auto edits = BlueprintV2History::appendEdits({renamed}, {selection}, targets);
        edits = BlueprintV2History::appendEdits(edits, {original}, targets);
        QCOMPARE(edits, QJsonArray({renamed, selection, original}));
    }

    void deletingExactly256ItemsLeavesRoomForOtherEdits()
    {
        const QJsonObject rename{{"kind", "project-name"}, {"value", "Renamed"}};
        QJsonArray items;
        for (int i = 0; i < 256; ++i)
            items.append(QJsonObject{{"kind", "remove-edge"}, {"edgeId", QString("e%1").arg(i)}});
        const QJsonObject selection{{"kind", "remove-selection"}, {"items", items}};
        const auto before = BlueprintV2History::appendEdits({rename}, items, {});
        QCOMPARE(before, QJsonArray({rename, selection}));
        const auto deleted = BlueprintV2History::appendEdits({}, items, {});
        const auto after = BlueprintV2History::appendEdits(deleted, {rename}, {});
        QCOMPARE(after, QJsonArray({selection, rename}));

        QJsonArray small{items.first(), items.last()};
        QCOMPARE(BlueprintV2History::appendEdits({}, small, {}), small);
        auto mixed = items;
        mixed.replace(mixed.size() - 1, rename);
        QCOMPARE(BlueprintV2History::appendEdits({}, mixed, {}), mixed);

        // A high-fanout deletion already fitting the ordinary command limit
        // must not be forced through the stricter grouped-reference limit.
        QJsonArray incident;
        for (int i = 0; i < 4096; ++i) incident.append(QString("fan%1").arg(i));
        items.replace(items.size() - 1,
                      QJsonObject{{"kind", "remove-node"}, {"nodeId", "hub"}, {"edgeIds", incident}});
        QCOMPARE(BlueprintV2History::appendEdits({}, items, {}), items);
    }

    void largeDeletionPreviewsUndoesAndSavesThroughTheReader()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        const QString path = project.filePath(QStringLiteral("blueprint.json"));
        auto doc = QJsonDocument::fromJson(qtProjectJsonWithEditorLocks(true)).object();
        auto nodes = doc["nodes"].toArray();
        const auto prototype = nodes.at(1).toObject();
        while (nodes.size() < 300) {
            auto extra = prototype;
            extra["id"] = QStringLiteral("extra-%1").arg(nodes.size());
            nodes.append(extra);
        }
        doc["nodes"] = nodes;
        const QByteArray original = QJsonDocument(doc).toJson().replace("\n", "\r\n");
        writeBytes(path, original);
        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(project.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.first().first().toBool());
        w.v2View()->selectAllNodes();
        QCOMPARE(w.v2View()->selectedSourceIndices().size(), 300);
        QSignalSpy previewed(&w, &MainWindow::v2PreviewFinished);
        {
            PromptDriver confirm({QMessageBox::AcceptRole});
            QTest::keyClick(w.v2View()->graphicsView(), Qt::Key_Delete);
            QCOMPARE(confirm.seen, 1);
        }
        QTRY_COMPARE_WITH_TIMEOUT(previewed.size(), 1, 25000);
        QVERIFY(previewed.first().first().toBool());
        const auto reduced = w.v2AcceptedSourceText().toUtf8();
        doc["nodes"] = QJsonArray{};
        doc["edges"] = QJsonArray{};
        QCOMPARE(QJsonDocument::fromJson(reduced).object(), doc);
        QCOMPARE(readBytes(path), original);
        QVERIFY(w.canUndoV2());
        w.undoV2();
        QCOMPARE(w.v2AcceptedSourceText().toUtf8(), original);
        QVERIFY(!w.canUndoV2() && w.canRedoV2());
        w.redoV2();
        QCOMPARE(w.v2AcceptedSourceText().toUtf8(), reduced);
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(saved.first().first().toBool());
        QCOMPARE(readBytes(path), reduced);
        QVERIFY(!w.canUndoV2() && !w.canRedoV2());
    }

    void groupedTransactionUndoRedoAndSaveCheckpoint()
    {
        QTemporaryDir projectDir;
        QVERIFY(projectDir.isValid());
        copyQtProject(projectDir);

        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 25000);
        QVERIFY(compiled.constFirst().at(0).toBool());
        QVERIFY(!w.canUndoV2());
        QVERIFY(!w.canRedoV2());

        // Tx1: add node "extra" (idx 4) and "extra-ui" (idx 5) so "extra-ui.message-in" has 0 prior connections (maxConnections=1).
        QVERIFY(applyTopology(w, QJsonArray{
            QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add-node")},
                {QStringLiteral("nodeId"), QStringLiteral("extra")},
                {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
                {QStringLiteral("unitId"), QStringLiteral("main")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("Extra")},
                    {QStringLiteral("description"), QStringLiteral("Step 1")}
                }}
            },
            QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add-node")},
                {QStringLiteral("nodeId"), QStringLiteral("extra-ui")},
                {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/ui-page")},
                {QStringLiteral("unitId"), QStringLiteral("main")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("ExtraUI")},
                    {QStringLiteral("description"), QStringLiteral("Step 1 UI")}
                }}
            }
        }));
        // Tx2: add edge from extra -> extra-ui (unique input connection, maxConnections=1 satisfied).
        QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("add-edge")},
            {QStringLiteral("edgeId"), QStringLiteral("extra-data")},
            {QStringLiteral("from"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("extra")}, {QStringLiteral("portId"), QStringLiteral("message-out")}}},
            {QStringLiteral("to"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("extra-ui")}, {QStringLiteral("portId"), QStringLiteral("message-in")}}}
        }}));
        // Tx3: edit extra property
        selectSourceIndex(w, 4);
        QVERIFY(editViaDialog(w, [](QDialog *dialog) {
            auto *nameProp = findPropertyEdit(dialog, QStringLiteral("name"));
            if (!nameProp) return false;
            nameProp->setText(QStringLiteral("ExtraV2"));
            return true;
        }));
        // Tx4: remove a node, its incident edge and an independently selected edge together.
        const QString beforeDelete = w.v2AcceptedSourceText();
        selectSourceIndex(w, 4);
        auto *canvas = w.v2View()->graphicsView();
        for (auto *item : canvas->scene()->items()) {
            if (item->data(1).toString() == QStringLiteral("flow-start")
                && item->flags().testFlag(QGraphicsItem::ItemIsSelectable))
                item->setSelected(true);
        }
        QCOMPARE(w.v2View()->selectedEdgeIds(), QStringList{QStringLiteral("flow-start")});
        QSignalSpy previewed(&w, &MainWindow::v2PreviewFinished);
        {
            PromptDriver confirm({QMessageBox::AcceptRole});
            QTest::keyClick(canvas, Qt::Key_Delete);
            QCOMPARE(confirm.seen, 1);
        }
        QTRY_COMPARE_WITH_TIMEOUT(previewed.size(), 1, 25000);
        QVERIFY(previewed.first().first().toBool());
        QVERIFY(!w.v2AcceptedSourceText().contains(QStringLiteral("\"extra\"")));
        QVERIFY(!w.v2AcceptedSourceText().contains(QStringLiteral("\"extra-data\"")));
        QVERIFY(!w.v2AcceptedSourceText().contains(QStringLiteral("\"flow-start\"")));
        QVERIFY(w.canUndoV2());
        QVERIFY(!w.canRedoV2());

        // A single undo restores the exact document, including both deleted edges.
        emit w.v2View()->undoRequested();
        QCOMPARE(w.v2AcceptedSourceText(), beforeDelete);
        QVERIFY(w.canRedoV2());

        // Undo Tx3, Tx2, Tx1 back to initial saved state -> clean & re-compiles!
        w.undoV2(); // reverts Tx3
        QVERIFY(w.v2AcceptedSourceText().contains(QStringLiteral("\"Extra\"")));
        w.undoV2(); // reverts Tx2
        QVERIFY(!w.v2AcceptedSourceText().contains(QStringLiteral("\"extra-data\"")));
        w.undoV2(); // reverts Tx1 -> back to saved state!
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(!w.canUndoV2());
        QVERIFY(w.canRedoV2());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 2, 25000);
        QVERIFY(compiled.at(1).at(0).toBool());

        // Redo Tx1, Tx2, Tx3 and SAVE -> verified Save is a history checkpoint clearing undo/redo!
        emit w.v2View()->redoRequested();
        w.redoV2();
        w.redoV2();
        QVERIFY(w.v2AcceptedSourceText().contains(QStringLiteral("\"ExtraV2\"")));
        QVERIFY(w.isV2SemanticModified());
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(saved.constFirst().at(0).toBool());
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(!w.canUndoV2());
        QVERIFY(!w.canRedoV2());
        QVERIFY(readBytes(projectDir.filePath(QStringLiteral("blueprint.json"))).contains("\"ExtraV2\""));

        // Subsequent edits after checkpoint build a fresh undo/redo timeline from the new saved baseline.
        QVERIFY(editViaDialog(w, [](QDialog *dialog) {
            auto *nameEdit = dialog->findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
            if (!nameEdit) return false;
            nameEdit->setText(QStringLiteral("After Checkpoint"));
            return true;
        }));
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());
        w.undoV2();
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(!w.canUndoV2());
        QVERIFY(w.canRedoV2());
    }

    void unsavedPromptsAndLayoutNeverAltersSemanticDigest()
    {
        QTemporaryDir projectDir, newDir;
        QVERIFY(projectDir.isValid() && newDir.isValid());
        const QJsonObject registry = editorTrustRegistry();
        copyQtProject(projectDir);
        const QString blueprintFile = projectDir.filePath(QStringLiteral("blueprint.json"));
        const QByteArray original = readBytes(blueprintFile);
        const QString originalDigest = WorkspaceIo::sha256(original);
        const QString layoutPath = BlueprintV2LayoutStore::pathForBlueprint(blueprintFile);
        QFile::remove(layoutPath);

        MainWindow w;
        configure(w);
        w.resize(1100, 700);
        w.show();
        QCoreApplication::processEvents();

        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 25000);
        QVERIFY(compiled.constFirst().at(0).toBool());
        QVERIFY(w.isV2GenerationAvailable());

        // Layout drag + save must NOT alter semantic digest or invalidate compile/generation!
        QVERIFY(dragNode(w, 0, QPoint(70, 40)));
        QVERIFY(w.isV2LayoutModified());
        QVERIFY(!w.isV2SemanticModified());
        QVERIFY(w.isV2GenerationAvailable());
        QCOMPARE(WorkspaceIo::sha256(readBytes(blueprintFile)), originalDigest);
        QVERIFY(w.saveV2Layout());
        QVERIFY(!w.isV2LayoutModified());
        QVERIFY(w.isV2GenerationAvailable());
        QCOMPARE(WorkspaceIo::sha256(readBytes(blueprintFile)), originalDigest);

        // Dirty layout + dirty topology -> Cancel on createV2Project preserves both.
        QVERIFY(dragNode(w, 0, QPoint(40, 30)));
        QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("add-node")},
            {QStringLiteral("nodeId"), QStringLiteral("unsaved-node")},
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
            {QStringLiteral("unitId"), QStringLiteral("main")}
        }}));
        QVERIFY(w.isV2LayoutModified());
        QVERIFY(w.isV2SemanticModified());

        QSignalSpy created(&w, &MainWindow::v2CreateFinished);
        {
            PromptDriver cancelPrompt({QMessageBox::RejectRole});
            w.createV2Project(newDir.path(), QStringLiteral("next"), QStringLiteral("Next"),
                              QStringLiteral("org.blueprint.qt/widgets"), registry);
            QCOMPARE(cancelPrompt.seen, 1);
        }
        QCOMPARE(created.size(), 1);
        QVERIFY(!created.constFirst().at(0).toBool());
        QVERIFY(w.isV2LayoutModified());
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(!QFileInfo::exists(newDir.filePath(QStringLiteral("blueprint.json"))));

        // Save on createV2Project saves layout + semantic first, then creates the new project!
        {
            PromptDriver savePrompt({QMessageBox::AcceptRole});
            w.createV2Project(newDir.path(), QStringLiteral("next"), QStringLiteral("Next"),
                              QStringLiteral("org.blueprint.qt/widgets"), registry);
            QTRY_COMPARE_WITH_TIMEOUT(created.size(), 2, 30000);
            QCOMPARE(savePrompt.seen, 1);
        }
        QVERIFY(created.at(1).at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(newDir.path())));
        QVERIFY(readBytes(blueprintFile).contains("\"unsaved-node\""));
    }

    void shaConflictPreservedAfterTopologyEdits()
    {
        QTemporaryDir projectDir;
        QVERIFY(projectDir.isValid());
        copyQtProject(projectDir);
        const QString blueprintFile = projectDir.filePath(QStringLiteral("blueprint.json"));
        const QByteArray original = readBytes(blueprintFile);

        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);

        QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("add-node")},
            {QStringLiteral("nodeId"), QStringLiteral("conflict-node")},
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
            {QStringLiteral("unitId"), QStringLiteral("main")}
        }}));
        QVERIFY(w.canUndoV2());

        // Externally modify disk file to trigger SHA conflict.
        const QByteArray externalBytes = original + "\n";
        writeBytes(blueprintFile, externalBytes);

        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(!saved.constFirst().at(0).toBool());
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());
        QCOMPARE(readBytes(blueprintFile), externalBytes);
        const auto message = w.findChild<QLabel *>(QStringLiteral("v2OperationStatus"))->text();
        QVERIFY2(message.contains(QStringLiteral("Save a copy")) && !message.contains(QStringLiteral("CONFLICT")),
                 qPrintable(message));
    }

    void staleCompileGenerationReviewAndMismatchedWorkspaceBlocked()
    {
        QTemporaryDir projectDir, workspaceDir, buildRoot;
        QVERIFY(projectDir.isValid() && workspaceDir.isValid() && buildRoot.isValid());
        copyQtProject(projectDir);

        // Part A: In-flight generation is invalidated by a topology edit; late fake AI reply cannot open review.
        {
            DeferredFakeClient *client = nullptr;
            MainWindow w([&](const AiProviderSettings &, QObject *parent) {
                client = new DeferredFakeClient(parent);
                return client;
            });
            configure(w);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
            w.openV2Project(projectDir.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(workspaceDir.path());
            QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 25000);
            QVERIFY(compiled.constFirst().at(0).toBool());

            selectSourceIndex(w, 1); // compute
            auto *genAction = w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"));
            QVERIFY(genAction && genAction->isEnabled());
            genAction->trigger();
            QVERIFY(client);
            QPointer<DeferredFakeClient> retained = client;

            QVERIFY(applyTopology(w, QJsonArray{QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add-node")},
                {QStringLiteral("nodeId"), QStringLiteral("stale-breaker")},
                {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
                {QStringLiteral("unitId"), QStringLiteral("main")}
            }}));
            QVERIFY(!w.isV2GenerationAvailable());
            if (retained)
                retained->emitCandidate();
            QTest::qWait(250);
            QVERIFY(!w.findChild<CandidateReviewDialog *>());
            QVERIFY(!QFileInfo::exists(workspaceDir.filePath(QStringLiteral("candidates"))));
        }

        // Part B: Generate workspace for Version A, edit & save Version B, verify mismatched workspace is blocked
        // for Build, Export, and Resume Review.
        {
            QTemporaryDir wsA;
            QVERIFY(wsA.isValid());
            MainWindow w([](const AiProviderSettings &, QObject *parent) {
                return new FakeQtCandidateClient(parent);
            });
            configure(w);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
            w.openV2Project(projectDir.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(wsA.path());
            QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 25000);
            QVERIFY(compiled.constFirst().at(0).toBool());

            selectSourceIndex(w, 1);
            w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"))->trigger();
            QVERIFY(waitFor([&] { return w.findChild<CandidateReviewDialog *>() != nullptr; }, 25000));
            QVERIFY(acceptAllReviewFiles(w));
            QVERIFY(waitFor([&] { return w.findChild<CandidateReviewDialog *>() == nullptr; }));

            // Edit project name and save Version B -> compiles Version B with a new blueprint digest.
            QVERIFY(editViaDialog(w, [](QDialog *dialog) {
                auto *nameEdit = dialog->findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
                if (!nameEdit) return false;
                nameEdit->setText(QStringLiteral("Version B"));
                return true;
            }));
            QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
            QVERIFY(w.saveProject());
            QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
            QVERIFY(saved.constFirst().at(0).toBool());
            QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 2, 25000);
            QVERIFY(compiled.at(1).at(0).toBool());

            // Mismatched workspace (generated for Version A) must be blocked for Build, Export, and Resume Review!
            const QString blockedBuild = buildRoot.filePath(QStringLiteral("blocked-build"));
            const QString blockedExport = buildRoot.filePath(QStringLiteral("blocked-export"));
            QVERIFY(QDir().mkpath(blockedExport));
            w.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"))->setText(blockedBuild);
            w.findChild<QLineEdit *>(QStringLiteral("exportTargetEdit"))->setText(blockedExport);
            auto *buildLog = w.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));

            w.findChild<QAction *>(QStringLiteral("toolbarBuildAction"))->trigger();
            QVERIFY(buildLog->toPlainText().contains(QStringLiteral("Build request rejected: Generated workspace")));
            QVERIFY(!w.findChild<BuildService *>()->isRunning());
            QVERIFY(!QFileInfo::exists(blockedBuild));

            w.findChild<QAction *>(QStringLiteral("toolbarExportAction"))->trigger();
            QVERIFY(buildLog->toPlainText().contains(QStringLiteral("Export failed: Generated workspace")));
            QVERIFY(QDir(blockedExport).isEmpty());

            selectSourceIndex(w, 1);
            auto *resumeAction = w.findChild<QAction *>(QStringLiteral("resumeReviewAction"));
            QVERIFY(resumeAction && resumeAction->isEnabled());
            resumeAction->trigger();
            QVERIFY(!w.findChild<CandidateReviewDialog *>());
            QVERIFY(w.findChild<QLabel *>(QStringLiteral("v2OperationStatus"))->text().contains(QStringLiteral("Generated workspace")));
        }
    }

    void mismatchedSaveAndSaveAsPayloadFailsAndPreservesDraft()
    {
        QTemporaryDir projectDir, targetDir, runtime;
        QVERIFY(projectDir.isValid() && targetDir.isValid() && runtime.isValid());
        copyQtProject(projectDir);

        MainWindow w;
        configure(w);
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.constFirst().at(0).toBool());

        QVERIFY(editViaDialog(w, [](QDialog *dialog) {
            auto *nameEdit = dialog->findChild<QLineEdit *>(QStringLiteral("v2ProjectNameEdit"));
            if (!nameEdit) return false;
            nameEdit->setText(QStringLiteral("Expected Draft"));
            return true;
        }));
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());

        // Forged CLI returns valid transport envelope for save/save-as, but with a mutated sha256.
        const QByteArray cliUrl = QJsonDocument(QJsonArray{QStringLiteral(V2_READER_ENTRY)}).toJson(QJsonDocument::Compact);
        const QByteArray script =
            "const { spawn } = require('node:child_process');\n"
            "let s = '';\n"
            "process.stdin.on('data', d => s += d);\n"
            "process.stdin.on('end', () => {\n"
            "  const req = JSON.parse(s);\n"
            "  const child = spawn(process.execPath, [" + cliUrl.mid(1, cliUrl.size() - 2) + "], { stdio: ['pipe', 'pipe', 'pipe'] });\n"
            "  let out = '';\n"
            "  child.stdout.on('data', d => out += d);\n"
            "  child.on('exit', () => {\n"
            "    const reply = JSON.parse(out);\n"
            "    if ((req.operation === 'save' || req.operation === 'save-as') && reply.result && typeof reply.result.sha256 === 'string') {\n"
            "      reply.result.sha256 = '0'.repeat(64);\n"
            "    }\n"
            "    process.stdout.write(JSON.stringify(reply) + '\\n');\n"
            "  });\n"
            "  child.stdin.end(s);\n"
            "});\n";
        const QString forgedPath = runtime.filePath(QStringLiteral("forged-save.cjs"));
        writeBytes(forgedPath, script);
        w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), forgedPath);

        // Save As with mismatched digest must fail and retain original project + draft + undo history.
        QSignalSpy savedAs(&w, &MainWindow::v2SaveAsFinished);
        QVERIFY(w.saveProjectAs(targetDir.path()));
        QTRY_COMPARE_WITH_TIMEOUT(savedAs.size(), 1, 25000);
        QVERIFY(!savedAs.constFirst().at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(projectDir.path())));
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(w.canUndoV2());

        // Save with mismatched digest must fail, preserve draft, and lock saving (uncertain) until reload.
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QVERIFY(w.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 25000);
        QVERIFY(!saved.constFirst().at(0).toBool());
        QVERIFY(w.isV2SemanticModified());
        QVERIFY(!w.saveProject());
        QVERIFY(w.findChild<QLabel *>(QStringLiteral("v2OperationStatus"))->text().contains(QStringLiteral("SHA-256")));
    }

    void projectRequestsBlockWorkspaceActions()
    {
        QTemporaryDir source, target;
        QVERIFY(source.isValid() && target.isValid());
        copyQtProject(source);
        MainWindow w;
        configure(w);
        w.show();
        const auto busy = [&] {
            for (auto name : {"newV2ProjectAction", "openV2ProjectAction", "saveProjectAsAction",
                              "toolbarBuildAction", "toolbarExportAction"}) {
                const auto *action = w.findChild<QAction *>(name);
                if (!action || action->isEnabled()) return false;
            }
            return true;
        };
        QSignalSpy created(&w, &MainWindow::v2CreateFinished);
        w.createV2Project(target.path(), "busy", "Busy", "org.blueprint.qt/widgets", editorTrustRegistry());
        QVERIFY(busy());
        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 1, 25000);
        QVERIFY(created.first().first().toBool());
        QVERIFY(w.findChild<QAction *>("openV2ProjectAction")->isEnabled());
        w.openV2Project(source.path(), editorTrustPath());
        QVERIFY(busy());
        QVERIFY(w.close());
        QVERIFY(!w.isVisible());
    }

    void emptyEditorRejectsLegacyProjectWithoutWriting()
    {
        QTemporaryDir old;
        QVERIFY(old.isValid());
        const auto file = old.filePath("blueprint.json");
        const QByteArray bytes = R"({"schemaVersion":1,"nodes":[],"edges":[]})";
        writeBytes(file, bytes);
        writeBytes(old.filePath("layout.json"), "legacy-layout");
        MainWindow w;
        configure(w);
        w.show();
        QVERIFY(!w.isV2Mode());
        QVERIFY(w.v2View()->isVisible());
        QVERIFY(!w.findChild<QAction *>("generateLegacyModuleAction"));
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(old.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(!loaded.first().first().toBool());
        QVERIFY(!w.isV2Mode());
        QVERIFY(!w.saveProjectAs(old.path()));
        QCOMPARE(readBytes(file), bytes);
        QCOMPARE(readBytes(old.filePath("layout.json")), QByteArray("legacy-layout"));
    }

    void saveAsCopiesCleanLayoutAndProtectsExistingTarget_data()
    {
        QTest::addColumn<bool>("conflict");
        QTest::newRow("clean-layout") << false;
        QTest::newRow("target-layout-conflict") << true;
    }

    void saveAsCopiesCleanLayoutAndProtectsExistingTarget()
    {
        QFETCH(bool, conflict);
        QTemporaryDir source, target;
        QVERIFY(source.isValid() && target.isValid());
        copyQtProject(source);
        const QString sourceFile = source.filePath("blueprint.json");
        const QString targetFile = target.filePath("blueprint.json");
        const QString sourceLayout = BlueprintV2LayoutStore::pathForBlueprint(sourceFile);
        const QString targetLayout = BlueprintV2LayoutStore::pathForBlueprint(targetFile);
        const auto original = readBytes(sourceFile);
        BlueprintV2Layout expected;
        {
            MainWindow w;
            configure(w);
            w.resize(1100, 700);
            w.show();
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            w.openV2Project(source.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            QVERIFY(loaded.first().first().toBool());
            QVERIFY(dragNode(w, 0, QPoint(80, 50)));
            w.v2View()->setViewportState(QPointF(300, 175), 0.75);
            QVERIFY(w.saveV2Layout());
            QVERIFY(!w.isV2LayoutModified());
            expected = w.v2View()->exportLayout();
            const auto saved = readBytes(sourceLayout);
            QVERIFY(!saved.isEmpty());
            QVERIFY(!QFileInfo::exists(targetLayout));
            QSignalSpy savedAs(&w, &MainWindow::v2SaveAsFinished);
            QVERIFY(w.saveProjectAs(target.path()));
            if (conflict)
                writeBytes(targetLayout, R"({"schemaVersion":1,"center":{"x":0,"y":0},"zoom":1,"positions":[]})");
            const auto other = conflict ? readBytes(targetLayout) : QByteArray{};
            QTRY_COMPARE_WITH_TIMEOUT(savedAs.size(), 1, 25000);
            QVERIFY(savedAs.first().first().toBool());
            QCOMPARE(readBytes(sourceFile), original);
            QCOMPARE(readBytes(targetFile), original);
            QCOMPARE(readBytes(sourceLayout), saved);
            if (conflict) {
                QVERIFY(w.isV2LayoutModified());
                QVERIFY(!w.saveV2Layout());
                QCOMPARE(readBytes(targetLayout), other);
                return;
            }
            QVERIFY(!w.isV2LayoutModified());
            BlueprintV2LayoutStore store;
            BlueprintV2Layout copied;
            QString error;
            bool found = false;
            QVERIFY2(store.open(targetFile, copied, found, error), qPrintable(error));
            QVERIFY(found);
            QCOMPARE(copied.positions, expected.positions);
            QCOMPARE(copied.zoom, expected.zoom);
            // Fractional zoom can change the last bit of the mapped viewport center.
            QVERIFY(QLineF(copied.center, expected.center).length() < 1e-6);
            QVERIFY(w.close());
        }
        MainWindow reopened;
        configure(reopened);
        reopened.resize(1100, 700);
        reopened.show();
        QSignalSpy loaded(&reopened, &MainWindow::v2LoadFinished);
        reopened.openV2Project(target.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.first().first().toBool());
        const auto restored = reopened.v2View()->exportLayout();
        QCOMPARE(restored.positions, expected.positions);
        QCOMPARE(restored.zoom, expected.zoom);
        QVERIFY(QLineF(restored.center, expected.center).length() < 3.0);
    }

    void saveAsPreservesLatestLayoutMovedDuringInFlightWriteAndRestoresOnReopen()
    {
        QTemporaryDir projectDir, targetDir;
        QVERIFY(projectDir.isValid() && targetDir.isValid());
        copyQtProject(projectDir);
        QFile::remove(BlueprintV2LayoutStore::pathForBlueprint(targetDir.filePath(QStringLiteral("blueprint.json"))));

        MainWindow w;
        configure(w);
        w.resize(1100, 700);
        w.show();
        QCoreApplication::processEvents();

        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(projectDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.constFirst().at(0).toBool());

        QGraphicsView *graphics = w.v2View()->graphicsView();
        QGraphicsItem *item = nodeItemForIndex(graphics->scene(), 0);
        QVERIFY(item);
        graphics->centerOn(item->sceneBoundingRect().center());
        QCoreApplication::processEvents();
        const QPointF beforePos = w.v2View()->nodePosition(0);
        QSignalSpy savedAs(&w, &MainWindow::v2SaveAsFinished);
        QVERIFY(w.saveProjectAs(targetDir.path()));
        // Save As can relayout the viewport. Resolve the hit point after starting
        // the write and dispatch the drag without pumping queued completion events.
        const QPoint start = graphics->mapFromScene(item->sceneBoundingRect().center());
        const QPoint end = start + QPoint(80, 50);
        QVERIFY(graphics->viewport()->rect().contains(start));
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(start),
                          QPointF(graphics->viewport()->mapToGlobal(start)),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(graphics->viewport(), &press);
        QCOMPARE(graphics->scene()->mouseGrabberItem(), item);
        QMouseEvent move(QEvent::MouseMove, QPointF(end),
                         QPointF(graphics->viewport()->mapToGlobal(end)),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(graphics->viewport(), &move);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(end),
                            QPointF(graphics->viewport()->mapToGlobal(end)),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(graphics->viewport(), &release);
        QVERIFY(savedAs.isEmpty());
        const QPointF movedPos = w.v2View()->nodePosition(0);
        QVERIFY(qAbs(movedPos.x() - beforePos.x()) > 1.0 || qAbs(movedPos.y() - beforePos.y()) > 1.0);

        QTRY_COMPARE_WITH_TIMEOUT(savedAs.size(), 1, 25000);
        QVERIFY(savedAs.constFirst().at(0).toBool());
        QCOMPARE(w.projectDirectory(), QDir::cleanPath(QDir::fromNativeSeparators(targetDir.path())));
        QVERIFY(!w.isV2LayoutModified());
        const QPointF afterSaveAsPos = w.v2View()->nodePosition(0);
        QVERIFY(qAbs(afterSaveAsPos.x() - movedPos.x()) <= 1e-3 && qAbs(afterSaveAsPos.y() - movedPos.y()) <= 1e-3);

        // Reopen the Save As target and confirm the latest moved node position is restored.
        w.openV2Project(targetDir.path(), editorTrustPath());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 25000);
        QVERIFY(loaded.at(1).at(0).toBool());
        const QPointF restoredPos = w.v2View()->nodePosition(0);
        QVERIFY(qAbs(restoredPos.x() - movedPos.x()) <= 1e-3 && qAbs(restoredPos.y() - movedPos.y()) <= 1e-3);
    }

    void forgedLoadSha256IsRejectedBeforeReplacingCurrentProject()
    {
        QTemporaryDir projectA, projectB, runtime;
        QVERIFY(projectA.isValid() && projectB.isValid() && runtime.isValid());
        copyQtProject(projectA);
        QJsonObject docB = QJsonDocument::fromJson(qtProjectJsonWithEditorLocks()).object();
        docB.insert(QStringLiteral("projectName"), QStringLiteral("Forged Target B"));
        writeBytes(projectB.filePath(QStringLiteral("blueprint.json")), QJsonDocument(docB).toJson());

        const QByteArray cliUrl = QJsonDocument(QJsonArray{QStringLiteral(V2_READER_ENTRY)}).toJson(QJsonDocument::Compact);
        const QByteArray script =
            "const { spawn } = require('node:child_process');\n"
            "let s = '';\n"
            "process.stdin.on('data', d => s += d);\n"
            "process.stdin.on('end', () => {\n"
            "  const req = JSON.parse(s);\n"
            "  const child = spawn(process.execPath, [" + cliUrl.mid(1, cliUrl.size() - 2) + "], { stdio: ['pipe', 'pipe', 'pipe'] });\n"
            "  let out = '';\n"
            "  child.stdout.on('data', d => out += d);\n"
            "  child.on('exit', () => {\n"
            "    const reply = JSON.parse(out);\n"
            "    if (req.operation === 'load' && reply.result && typeof reply.result.sha256 === 'string') {\n"
            "      reply.result.sha256 = '0'.repeat(64);\n"
            "    }\n"
            "    process.stdout.write(JSON.stringify(reply) + '\\n');\n"
            "  });\n"
            "  child.stdin.end(s);\n"
            "});\n";
        const QString forgedLoadPath = runtime.filePath(QStringLiteral("forged-load.cjs"));
        writeBytes(forgedLoadPath, script);

        // 1) Active v2 Project A must remain untouched when loading Project B with a forged result.sha256.
        {
            MainWindow w;
            configure(w);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            w.openV2Project(projectA.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            QVERIFY(loaded.constFirst().at(0).toBool());
            const QString prevDir = w.projectDirectory();
            const QString prevTitle = w.windowTitle();
            const QString prevSource = w.v2AcceptedSourceText();

            w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), forgedLoadPath);
            w.openV2Project(projectB.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 25000);
            QVERIFY(!loaded.at(1).at(0).toBool());
            QVERIFY(w.isV2Mode());
            QCOMPARE(w.projectDirectory(), prevDir);
            QCOMPARE(w.windowTitle(), prevTitle);
            QCOMPARE(w.v2AcceptedSourceText(), prevSource);
        }

        // 2) Empty editor must also remain untouched when load returns a forged result.sha256.
        {
            MainWindow w;
            w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), forgedLoadPath);
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            w.openV2Project(projectB.path(), editorTrustPath());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
            QVERIFY(!loaded.constFirst().at(0).toBool());
            QVERIFY(!w.isV2Mode());
            QVERIFY(w.projectDirectory().isEmpty());
        }
    }

    void multiUnitGuardAndLegacyFilePreserved()
    {
        QTemporaryDir multiDir, legacyDir;
        QVERIFY(multiDir.isValid() && legacyDir.isValid());
        writeBytes(multiDir.filePath(QStringLiteral("blueprint.json")),
                   readBytes(multiUnitFixture(QStringLiteral("blueprint.json"))));

        MainWindow w;
        configure(w);

        // Multi-unit v2 project keeps P1.2D scalar editing working while blocking P2D topology edits.
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(multiDir.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 25000);
        QVERIFY(loaded.constFirst().at(0).toBool());
        QVERIFY(w.v2CatalogNodes().isEmpty());
        QVERIFY(!applyTopology(w, QJsonArray{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("add-node")},
            {QStringLiteral("nodeId"), QStringLiteral("bad")},
            {QStringLiteral("typeId"), QStringLiteral("org.example.pipeline/source")},
            {QStringLiteral("unitId"), QStringLiteral("main")}
        }}));
        QVERIFY(!w.isV2SemanticModified());

        const auto legacy = legacyDir.filePath("blueprint.json");
        const QByteArray bytes = R"({"schemaVersion":1,"nodes":[],"edges":[]})";
        writeBytes(legacy, bytes);
        const auto original = w.projectDirectory();
        w.openV2Project(legacyDir.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 25000);
        QVERIFY(!loaded.last().first().toBool());
        QCOMPARE(w.projectDirectory(), original);
        QCOMPARE(readBytes(legacy), bytes);
    }
};

QTEST_MAIN(P2dEditorIntegrationTest)
#include "tst_p2d_editor_integration.moc"
