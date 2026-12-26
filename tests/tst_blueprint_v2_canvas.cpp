#include "app/blueprint_v2_canvas_helpers.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_view.h"
#include "canvas_test_geometry.h"
#include "app/blueprint_v2_reader.h"
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "ui/theme.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsLineItem>
#include <QElapsedTimer>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QHelpEvent>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QtTest/QtTest>

#include <cmath>

namespace {

QJsonObject makePort(const QString &id,
                     const QString &name,
                     const QString &direction,
                     const QString &kind,
                     const QString &typeId)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("direction"), direction},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("typeId"), typeId},
    };
}

QJsonObject makeNodeData(const QString &id,
                         const QString &unitId,
                         const QString &typeId,
                         const QJsonArray &ports,
                         const QJsonObject &properties = {})
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("unitId"), unitId},
        {QStringLiteral("typeId"), typeId},
        {QStringLiteral("nodeDefinitionVersion"), QStringLiteral("1.0.0")},
        {QStringLiteral("properties"), properties},
        {QStringLiteral("ports"), ports},
    };
}

QJsonObject makeReadResult(const QJsonArray &docNodes,
                           const QJsonArray &docEdges,
                           const QJsonArray &docChannels = {},
                           const QString &unitId = QStringLiteral("main"))
{
    QJsonArray viewNodes;
    for (int i = 0; i < docNodes.size(); ++i) {
        const QJsonObject data = docNodes.at(i).toObject();
        viewNodes.append(QJsonObject{
            {QStringLiteral("sourceIndex"), i},
            {QStringLiteral("nodeId"), data.value(QStringLiteral("id")).toString()},
            {QStringLiteral("unitId"), data.value(QStringLiteral("unitId")).toString()},
            {QStringLiteral("typeId"), data.value(QStringLiteral("typeId")).toString()},
            {QStringLiteral("nodeDefinitionVersion"), data.value(QStringLiteral("nodeDefinitionVersion")).toString()},
            {QStringLiteral("kind"), QStringLiteral("known")},
            {QStringLiteral("title"), data.value(QStringLiteral("id")).toString()},
            {QStringLiteral("data"), data},
        });
    }
    QJsonObject doc{
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("projectId"), QStringLiteral("canvas-test")},
        {QStringLiteral("projectName"), QStringLiteral("Canvas Test")},
        {QStringLiteral("pluginLocks"), QJsonArray{}},
        {QStringLiteral("units"), QJsonArray{
                                      QJsonObject{
                                          {QStringLiteral("id"), unitId},
                                          {QStringLiteral("targetId"), QStringLiteral("org.blueprint.qt/widgets")},
                                          {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
                                          {QStringLiteral("settings"), QJsonObject{}},
                                      },
                                  }},
        {QStringLiteral("nodes"), docNodes},
        {QStringLiteral("edges"), docEdges},
        {QStringLiteral("channels"), docChannels},
        {QStringLiteral("driverBindings"), QJsonArray{}},
    };
    return QJsonObject{
        {QStringLiteral("status"), QStringLiteral("read")},
        {QStringLiteral("semanticValid"), true},
        {QStringLiteral("canGenerate"), false},
        {QStringLiteral("sourceText"), QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Compact))},
        {QStringLiteral("diagnostics"), QJsonArray{}},
        {QStringLiteral("document"), doc},
        {QStringLiteral("nodes"), viewNodes},
    };
}

QJsonObject makeSampleReadResult()
{
    const QJsonArray nodes{
        makeNodeData(QStringLiteral("start"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/start"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-out"), QStringLiteral("Flow"), QStringLiteral("out"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                     }),
        makeNodeData(QStringLiteral("compute"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/logic-module"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("flow-out"), QStringLiteral("Flow"), QStringLiteral("out"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("msg-out"), QStringLiteral("Message"), QStringLiteral("out"),
                                  QStringLiteral("data"), QStringLiteral("org.blueprint.qt/QString@1")),
                     }),
        makeNodeData(QStringLiteral("result"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/ui-page"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("msg-in"), QStringLiteral("Message"), QStringLiteral("in"),
                                  QStringLiteral("data"), QStringLiteral("org.blueprint.qt/QString@1")),
                     }),
        makeNodeData(QStringLiteral("isolated"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/end"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                     }),
    };
    const QJsonArray edges{
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-start-compute")},
            {QStringLiteral("kind"), QStringLiteral("control")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("start")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
        },
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-compute-result")},
            {QStringLiteral("kind"), QStringLiteral("control")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("result")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
        },
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-msg")},
            {QStringLiteral("kind"), QStringLiteral("data")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("msg-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("result")},
                                                   {QStringLiteral("portId"), QStringLiteral("msg-in")}}},
        },
    };
    return makeReadResult(nodes, edges);
}

QJsonArray makeSampleCatalog()
{
    return QJsonArray{
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/start")},
            {QStringLiteral("displayName"), QStringLiteral("Start Node")},
            {QStringLiteral("category"), QStringLiteral("Flow")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/end")},
            {QStringLiteral("displayName"), QStringLiteral("End Node")},
            {QStringLiteral("category"), QStringLiteral("Flow")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
            {QStringLiteral("displayName"), QStringLiteral("Logic Module")},
            {QStringLiteral("category"), QStringLiteral("Logic")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/ui-page")},
            {QStringLiteral("displayName"), QStringLiteral("UI Page")},
            {QStringLiteral("category"), QStringLiteral("UI")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
    };
}

QGraphicsRectItem *nodeItemForIndex(QGraphicsScene *scene, int sourceIndex)
{
    for (QGraphicsItem *item : scene->items()) {
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex) {
            return dynamic_cast<QGraphicsRectItem *>(item);
        }
    }
    return nullptr;
}

// Sample the centre of each input in scene units, independent of the screen DPI.
QColor inputColour(QGraphicsRectItem *node, int index)
{
    QImage patch(8, 8, QImage::Format_ARGB32);
    patch.fill(Qt::transparent);
    QPainter painter(&patch);
    const auto centre = node->mapToScene(0, expectedPortY(index));
    node->scene()->render(&painter, QRectF(0, 0, 8, 8), QRectF(centre - QPointF(4, 4), QSizeF(8, 8)));
    painter.end();
    return patch.pixelColor(4, 4);
}

QGraphicsLineItem *edgeItemForId(QGraphicsScene *scene, const QString &edgeId)
{
    for (QGraphicsItem *item : scene->items()) {
        if (auto *line = dynamic_cast<QGraphicsLineItem *>(item)) {
            if (line->data(1).toString() == edgeId) {
                return line;
            }
        }
    }
    return nullptr;
}

QGraphicsPathItem *portDragPreviewItem(QGraphicsScene *scene)
{
    for (QGraphicsItem *item : scene->items()) {
        if (auto *path = dynamic_cast<QGraphicsPathItem *>(item)) {
            if (path->data(1).toString() == QStringLiteral("v2PortDragPreview")) {
                return path;
            }
        }
    }
    return nullptr;
}

void sendHeldMouseMove(QGraphicsView *view, const QPoint &pos, Qt::MouseButton held,
                       Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)),
                     Qt::NoButton, held, modifiers);
    QApplication::sendEvent(view->viewport(), &move);
}

bool pointsNear(const QPointF &a, const QPointF &b, qreal eps = 2.0)
{
    return std::fabs(a.x() - b.x()) <= eps && std::fabs(a.y() - b.y()) <= eps;
}

class PopupMenuDriver
{
public:
    PopupMenuDriver(const QString &actionObjectName, bool &triggered)
        : m_targetName(actionObjectName)
        , m_triggered(triggered)
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu || m_done) {
                return;
            }
            m_done = true;
            m_timer.stop();
            for (QAction *act : menu->actions()) {
                if (act->objectName() == m_targetName && act->isEnabled()) {
                    m_triggered = true;
                    menu->setActiveAction(act);
                    QTest::keyClick(menu, Qt::Key_Return);
                    return;
                }
            }
            menu->close();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [this] {
            m_timer.stop();
            while (QWidget *popup = QApplication::activePopupWidget()) {
                popup->close();
            }
        });
        m_deadline.start(2000);
    }

private:
    QString m_targetName;
    bool &m_triggered;
    bool m_done = false;
    QTimer m_timer;
    QTimer m_deadline;
};

class ConfirmDialogDriver
{
public:
    ConfirmDialogDriver(bool accept, QString &capturedObjectName, QString &capturedInfo)
        : m_accept(accept)
        , m_objectName(capturedObjectName)
        , m_info(capturedInfo)
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || m_done) {
                return;
            }
            m_done = true;
            m_timer.stop();
            m_objectName = box->objectName();
            m_info = box->text() + QLatin1Char('\n') + box->informativeText();
            if (m_accept) {
                if (auto *confirmBtn = box->findChild<QPushButton *>(QStringLiteral("v2ConfirmDeleteButton"))) {
                    confirmBtn->click();
                    return;
                }
            }
            box->reject();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [this] {
            m_timer.stop();
            while (QWidget *modal = QApplication::activeModalWidget()) {
                if (auto *dlg = qobject_cast<QDialog *>(modal)) {
                    dlg->reject();
                } else {
                    modal->close();
                }
            }
        });
        m_deadline.start(2000);
    }

private:
    bool m_accept = false;
    QString &m_objectName;
    QString &m_info;
    bool m_done = false;
    QTimer m_timer;
    QTimer m_deadline;
};

int countLeafItems(QTreeWidget *tree)
{
    int count = 0;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = tree->topLevelItem(i);
        for (int j = 0; j < top->childCount(); ++j) {
            if (!top->child(j)->data(0, Qt::UserRole).toString().isEmpty()) {
                ++count;
            }
        }
    }
    return count;
}

QTreeWidgetItem *findLeafByTypeId(QTreeWidget *tree, const QString &typeId)
{
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = tree->topLevelItem(i);
        for (int j = 0; j < top->childCount(); ++j) {
            QTreeWidgetItem *leaf = top->child(j);
            if (leaf->data(0, Qt::UserRole).toString() == typeId) {
                return leaf;
            }
        }
    }
    return nullptr;
}

} // namespace

class BlueprintV2CanvasTest final : public QObject
{
    Q_OBJECT

private slots:
    void trustedCatalogAndRejectedBatchLeaveCanvasReadyForRetry()
    {
#ifndef V2_READER_ENTRY
        QSKIP("Reader unavailable");
#else
        QFile bundle(V2_EDITOR_TRUST_FILE);
        QVERIFY(bundle.open(QIODevice::ReadOnly));
        const auto registry = QJsonDocument::fromJson(bundle.readAll()).object();
        BlueprintV2Reader reader;
        reader.setConfiguration(V2_NODE_EXECUTABLE, V2_READER_ENTRY);
        QSignalSpy done(&reader, &BlueprintV2Reader::finished);
        reader.catalog(registry);
        QVERIFY(done.wait(20000));
        const auto catalog = done.takeFirst().first().toJsonObject()["result"].toObject()["nodes"].toArray();
        QCOMPARE(catalog.size(), 4);
        QTemporaryDir project;
        QVERIFY(project.isValid());
        reader.createProject(project.path(), "canvas", "Canvas", "org.blueprint.qt/widgets", registry);
        QVERIFY(done.wait(20000));
        const auto initial = done.takeFirst().first().toJsonObject()["readResult"].toObject();
        const auto source = initial["sourceText"].toString();
        QVERIFY(!source.isEmpty());
        BlueprintV2View view;
        view.openDocument(initial);
        view.setEditorCatalog(catalog, "main");
        view.setEditorState(true, false, false, {});
        auto *tree = view.findChild<QTreeWidget *>("v2NodeLibraryTree");
        auto *add = view.findChild<QPushButton *>("v2AddNodeButton");
        QVERIFY(tree && add);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        for (const auto &type : {"org.blueprint.qt/start", "org.blueprint.qt/ui-page"}) {
            auto *leaf = findLeafByTypeId(tree, type);
            QVERIFY(leaf);
            tree->setCurrentItem(leaf);
            add->click();
        }
        QCOMPARE(requests.size(), 2);
        QJsonArray batch{requests.takeFirst().first().toJsonArray().first().toObject(),
                         requests.takeFirst().first().toJsonArray().first().toObject()};
        reader.preview(source, batch, registry);
        QVERIFY(done.wait(20000));
        const auto accepted = done.takeFirst().first().toJsonObject()["readResult"].toObject();
        view.setReply(accepted);
        const auto positions = view.exportLayout().positions;
        QVERIFY(positions.contains("start") && positions.contains("ui-page"));

        tree->setCurrentItem(findLeafByTypeId(tree, "org.blueprint.qt/start"));
        add->click();
        QCOMPARE(requests.size(), 1);
        const auto next = requests.takeFirst().first().toJsonArray().first().toObject();
        QCOMPARE(next["nodeId"].toString(), QStringLiteral("start-2"));
        batch.append(next);
        batch.append(BlueprintV2CanvasHelpers::makeAddEdgeEdit(
            "edge-1", "start", "flow-out", "ui-page", "message-in"));
        view.setEditorState(false, false, false, {});
        reader.preview(source, batch, registry);
        add->click();
        QVERIFY(requests.isEmpty());
        QVERIFY(done.wait(20000));
        const auto rejected = done.takeFirst().first().toJsonObject();
        QCOMPARE(rejected["result"].toObject()["status"].toString(), QStringLiteral("failed"));
        QVERIFY(!rejected.contains("readResult"));
        QVERIFY(QJsonDocument(rejected).toJson().contains("EDGE_KIND"));
        const auto error = rejected["result"].toObject()["code"].toString();
        QVERIFY(!error.isEmpty());
        view.setEditorState(true, true, false, error);
        QCOMPARE(view.exportLayout().positions, positions);
        // A second rejection may have the exact same diagnostic.
        add->click();
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.takeFirst().first().toJsonArray().first().toObject(), next);
        view.setEditorState(false, false, false, error);
        view.setEditorState(true, true, false, error);
        add->click();
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().first().toJsonArray().first().toObject(), next);
        // The busy notification still carries the previous attempt's error.
        view.setEditorState(false, false, false, error);
        batch.replace(batch.size() - 1, BlueprintV2CanvasHelpers::makeAddEdgeEdit(
            "edge-1", "start", "flow-out", "ui-page", "flow-in"));
        reader.preview(source, batch, registry);
        QVERIFY(done.wait(20000));
        const auto retried = done.takeFirst().first().toJsonObject();
        QCOMPARE(retried["result"].toObject()["status"].toString(), QStringLiteral("prepared"));
        view.setReply(retried["readResult"].toObject());
        view.setEditorState(true, true, false, {});
        QCOMPARE(view.selectedSourceIndex(), 2);
        QVERIFY(view.exportLayout().positions.contains("start-2"));
#endif
    }

    void helpersCatalogFilterIdAndOrderedDeletePlan()
    {
        const auto parsed = BlueprintV2CanvasHelpers::parseCatalogNodes(makeSampleCatalog());
        QCOMPARE(parsed.size(), 4);
        QCOMPARE(BlueprintV2CanvasHelpers::catalogCategories(parsed),
                 QStringList({QStringLiteral("Flow"), QStringLiteral("Logic"), QStringLiteral("UI")}));

        const auto flowOnly = BlueprintV2CanvasHelpers::filterCatalogNodes(parsed, QStringLiteral("Flow"), {});
        QCOMPARE(flowOnly.size(), 2);

        const auto searchLogic = BlueprintV2CanvasHelpers::filterCatalogNodes(parsed, {}, QStringLiteral("logic-module"));
        QCOMPARE(searchLogic.size(), 1);
        QCOMPARE(searchLogic.constFirst().typeId, QStringLiteral("org.blueprint.qt/logic-module"));

        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("org.blueprint.qt/logic-module")),
                 QStringLiteral("logic-module"));
        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("org.example/My_Node.v1@2")),
                 QStringLiteral("my-node-v1"));
        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("///")),
                 QStringLiteral("node"));

        QSet<QString> existingNodes;
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module"));
        existingNodes.insert(QStringLiteral("logic-module"));
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module-2"));
        existingNodes.insert(QStringLiteral("logic-module-2"));
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module-3"));

        QSet<QString> existingEdges{QStringLiteral("edge-1")};
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextEdgeId(existingEdges), QStringLiteral("edge-2"));

        // Multi-delete ordered replay: deleting compute (index 1) and result (index 2)
        // must list exact current incident edges at each step (shared edges removed only at step 1).
        const QJsonObject sample = makeSampleReadResult();
        const BlueprintV2DeletePlan plan = BlueprintV2CanvasHelpers::buildDeletePlan(
            sample, {1, 2}, {QStringLiteral("e-compute-result")});
        QCOMPARE(plan.deletedNodeIds, QStringList({QStringLiteral("compute"), QStringLiteral("result")}));
        QCOMPARE(plan.incidentEdges.size(), 3);
        QCOMPARE(plan.edits.size(), 2);

        const QJsonObject step0 = plan.edits.at(0).toObject();
        QCOMPARE(step0.value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(step0.value(QStringLiteral("nodeId")).toString(), QStringLiteral("compute"));
        QCOMPARE(step0.value(QStringLiteral("edgeIds")).toArray(),
                 QJsonArray({QStringLiteral("e-start-compute"), QStringLiteral("e-compute-result"), QStringLiteral("e-msg")}));

        const QJsonObject step1 = plan.edits.at(1).toObject();
        QCOMPARE(step1.value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(step1.value(QStringLiteral("nodeId")).toString(), QStringLiteral("result"));
        // All edges incident to result were already removed with compute at step 0!
        QCOMPARE(step1.value(QStringLiteral("edgeIds")).toArray(), QJsonArray{});
    }

    void findCanvasNodesByNameIdAndTypeWithoutEditing()
    {
        const auto first = makeNodeData("left", "main", "org.blueprint.qt/logic-module", {}, {{"name", "Producer"}});
        const auto second = makeNodeData("right", "main", "org.blueprint.qt/logic-module", {},
                                         {{"label", QStringLiteral("  温度   传感器  ")}});
        BlueprintV2Layout layout;
        layout.positions.insert("left", QPointF(-2000, 0));
        layout.positions.insert("right", QPointF(2000, 0));
        layout.center = QPointF(0, 0);
        layout.zoom = 1.25;
        BlueprintV2View view;
        view.resize(960, 640);
        view.show();
        view.activateWindow();
        view.openDocument(makeReadResult({first, second}, {}), &layout);
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(false, false, false); // Navigation also works read-only.
        auto *gv = view.graphicsView();
        gv->setFocus();
        QCoreApplication::processEvents();
        auto *find = view.findChild<QToolButton *>("v2FindNodeButton");
        auto *query = view.findChild<QLineEdit *>("v2FindNodeEdit");
        auto *status = view.findChild<QLabel *>("v2FindNodeStatus");
        auto *previous = view.findChild<QToolButton *>("v2FindPreviousButton");
        auto *next = view.findChild<QToolButton *>("v2FindNextButton");
        auto *library = view.findChild<QLineEdit *>("v2NodeLibrarySearchEdit");
        QVERIFY(find && query && status && previous && next && library);
        QVERIFY(find->isEnabled() && !query->isVisible());
        library->setText("start");
        QSignalSpy topology(&view, &BlueprintV2View::topologyRequested);
        QSignalSpy changed(&view, &BlueprintV2View::layoutChanged);
        QTest::keyClick(gv, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(query->hasFocus());
        query->setText("  PRODUCER ");
        QCOMPARE(view.selectedSourceIndex(), 0);
        auto *left = nodeItemForIndex(gv->scene(), 0);
        QVERIFY(left && pointsNear(view.viewportCenter(), left->sceneBoundingRect().center()));
        query->setText("right");
        QCOMPARE(view.selectedSourceIndex(), 1);
        auto *right = nodeItemForIndex(gv->scene(), 1);
        QVERIFY(right && pointsNear(view.viewportCenter(), right->sceneBoundingRect().center()));
        QCOMPARE(view.viewportZoom(), layout.zoom);
        query->setText("Logic-Module");
        QCOMPARE(status->text(), QStringLiteral("1 / 2"));
        QTest::keyClick(query, Qt::Key_Return);
        QCOMPARE(view.selectedSourceIndex(), 1);
        QCOMPARE(status->text(), QStringLiteral("2 / 2"));
        next->click();
        QCOMPARE(view.selectedSourceIndex(), 0);
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(view.selectedSourceIndex(), 1);
        previous->click();
        QCOMPARE(view.selectedSourceIndex(), 0);
        query->setText("missing");
        QVERIFY(!previous->isEnabled() && !next->isEnabled());
        QCOMPARE(status->text(), QStringLiteral("No matches"));
        QCOMPARE(view.selectedSourceIndex(), 0);
        QCOMPARE(library->text(), QStringLiteral("start"));
        QCOMPARE(view.exportLayout().positions, layout.positions);
        QVERIFY(!view.isLayoutModified() && changed.isEmpty() && topology.isEmpty());

        // A node without a name uses its label, with the card's whitespace folding.
        query->setText(QStringLiteral("温度 传感器"));
        QCOMPARE(status->text(), QStringLiteral("1 / 1"));
        QCOMPARE(view.selectedSourceIndex(), 1);

        // Rebuilds must not leave dangling matches or move the viewport.
        query->setText("right");
        const auto center = view.viewportCenter();
        view.setReply(makeReadResult({first}, {}));
        QVERIFY(!next->isEnabled());
        QVERIFY(pointsNear(view.viewportCenter(), center));
        view.setReply(makeReadResult({second, first}, {}));
        next->click();
        QCOMPARE(view.selectedSourceIndex(), 0);
        view.refreshPresentation();
        QCOMPARE(status->text(), QStringLiteral("1 / 1"));
        QTest::keyClick(query, Qt::Key_Escape);
        QVERIFY(!query->isVisible() && gv->hasFocus());
        find->click();
        QVERIFY(query->isVisible());
        view.clearDocument();
        QVERIFY(!query->isVisible() && query->text().isEmpty() && !find->isEnabled());
    }

    void libraryVisibilityZoomAndConnectionInspector()
    {
        BlueprintV2View view;
        view.resize(960, 640);
        view.show();
        view.openDocument(makeReadResult({}, {}));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();
        auto *empty = view.findChild<QLabel *>("v2EmptyCanvasGuide");
        auto *toggle = view.findChild<QToolButton *>("v2LibraryToggle");
        auto *library = view.findChild<QWidget *>("v2NodeLibraryPanel");
        QVERIFY(empty && empty->isVisible() && library && library->isVisible() && toggle);
        toggle->click();
        QVERIFY(!library->isVisible());
        toggle->click();
        QVERIFY(library->isVisible());

        view.setReply(makeSampleReadResult());
        QVERIFY(!empty->isVisible());
        auto *zoom = view.findChild<QToolButton *>("v2ZoomIn");
        auto *percent = view.findChild<QLabel *>("v2ZoomPercent");
        auto *locate = view.findChild<QToolButton *>("v2LocateSelection");
        auto *properties = view.findChild<QPlainTextEdit *>("v2Properties");
        QVERIFY(zoom && percent && locate && properties);
        view.setViewportState({2000, 3000}, 1.0);
        QCOMPARE(percent->text(), QString("100%"));
        zoom->click();
        QCOMPARE(percent->text(), QString("115%"));
        auto *scene = view.graphicsView()->scene();
        scene->clearSelection();
        auto *edge = edgeItemForId(scene, "e-start-compute");
        QVERIFY(edge);
        edge->setSelected(true);
        QVERIFY(locate->isEnabled());
        const auto info = properties->toPlainText();
        QVERIFY(info.contains("Flow"));
        QVERIFY(!info.contains("nodeId") && !info.contains("e-start-compute"));
        locate->click();
        QVERIFY(pointsNear(view.viewportCenter(), edge->sceneBoundingRect().center(), 3.0));
        QCOMPARE(view.viewportZoom(), 1.15);
    }

    void fitButtonAndHomeRestoreCanvasOverview()
    {
        BlueprintV2View view;
        view.resize(900, 600);
        view.show();
        view.activateWindow();
        view.openDocument(makeSampleReadResult());
        auto *gv = view.graphicsView();
        auto *fit = view.findChild<QToolButton *>("v2FitViewButton");
        QVERIFY(fit && fit->isEnabled());
        QCoreApplication::processEvents();
        view.setViewportState(QPointF(-5000, 4000), 2.0);
        fit->click();
        const auto center = view.viewportCenter();
        const auto zoom = view.viewportZoom();
        QVERIFY(zoom < 2.0);
        view.setViewportState(QPointF(3500, 3000), 2.0);
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Home);
        QVERIFY(pointsNear(view.viewportCenter(), center));
        QCOMPARE(view.viewportZoom(), zoom);
    }

    void unchangedViewportDoesNotDirtyLayout_data()
    {
        QTest::addColumn<int>("key");
        QTest::addColumn<double>("restoredZoom");
        QTest::newRow("fit") << int(Qt::Key_Home) << 1.0;
        QTest::newRow("reset") << int(Qt::Key_0) << 1.0;
        QTest::newRow("zoom-in-at-limit") << int(Qt::Key_Plus) << BlueprintV2View::MaxZoom;
        QTest::newRow("zoom-out-at-limit") << int(Qt::Key_Minus) << BlueprintV2View::MinZoom;
        QTest::newRow("restored-above-limit") << int(Qt::Key_Plus) << 4.0;
        QTest::newRow("restored-below-limit") << int(Qt::Key_Minus) << 0.1;
    }

    void unchangedViewportDoesNotDirtyLayout()
    {
        QFETCH(int, key);
        QFETCH(double, restoredZoom);
        BlueprintV2Layout saved;
        saved.center = {120, 180};
        saved.zoom = restoredZoom;
        BlueprintV2View view;
        view.resize(900, 600);
        view.show();
        view.activateWindow();
        view.openDocument(makeSampleReadResult(), &saved);
        auto *gv = view.graphicsView();
        gv->setFocus();
        QCoreApplication::processEvents();
        if (key == Qt::Key_Home) view.fitView();
        else if (key == Qt::Key_0) view.resetView();
        else QCOMPARE(view.viewportZoom(), restoredZoom);
        view.setLayoutModified(false);
        QCoreApplication::processEvents();
        const auto before = view.exportLayout();
        QSignalSpy changed(&view, &BlueprintV2View::layoutChanged);
        QTest::keyClick(gv, Qt::Key(key), key == Qt::Key_Home ? Qt::NoModifier : Qt::ControlModifier);
        if (key == Qt::Key_Plus || key == Qt::Key_Minus) {
            const QPoint anchor(30, 30);
            QWheelEvent wheel(anchor, gv->viewport()->mapToGlobal(anchor), QPoint(),
                              QPoint(0, key == Qt::Key_Plus ? 120 : -120), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(gv->viewport(), &wheel);
        }
        QCOMPARE(view.viewportZoom(), before.zoom);
        QVERIFY(pointsNear(view.viewportCenter(), before.center));
        QCOMPARE(changed.size(), 0);
        QVERIFY(!view.isLayoutModified());

        QTest::keyClick(gv, key == Qt::Key_Plus ? Qt::Key_Minus : Qt::Key_Plus, Qt::ControlModifier);
        QVERIFY(key == Qt::Key_Plus ? view.viewportZoom() < before.zoom : view.viewportZoom() > before.zoom);
        QVERIFY(view.isLayoutModified());
        QCOMPARE(changed.size(), 1);
    }

    void libraryAddsKeepCardsClearAndNewNodeVisible_data()
    {
        QTest::addColumn<QSize>("windowSize");
        QTest::addColumn<double>("zoom");
        QTest::addColumn<bool>("snap");
        QTest::newRow("roomy") << QSize(1350, 780) << 0.65 << false;
        QTest::newRow("narrow-zoomed") << QSize(800, 500) << 1.8 << true;
    }

    void libraryAddsKeepCardsClearAndNewNodeVisible()
    {
        QFETCH(QSize, windowSize);
        QFETCH(double, zoom);
        QFETCH(bool, snap);
        BlueprintV2View view;
        view.resize(windowSize);
        view.show();
        view.openDocument(makeReadResult({}, {}));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false, {});
        view.setGridSnapEnabled(snap);
        QCoreApplication::processEvents();
        view.setViewportState(QPointF(410, -150), zoom);
        auto *tree = view.findChild<QTreeWidget *>("v2NodeLibraryTree");
        auto *add = view.findChild<QPushButton *>("v2AddNodeButton");
        auto *gv = view.graphicsView();
        QVERIFY(tree && add);
        QSignalSpy edits(&view, &BlueprintV2View::topologyRequested);
        QSignalSpy changes(&view, &BlueprintV2View::layoutChanged);
        const auto samples = makeSampleReadResult()["document"].toObject()["nodes"].toArray();
        QJsonArray nodes;
        QVector<QPointF> positions;
        for (int i = 0; i < samples.size(); ++i) {
            auto data = samples.at(i).toObject();
            const auto type = data["typeId"].toString();
            auto *leaf = findLeafByTypeId(tree, type);
            QVERIFY(leaf);
            tree->scrollToItem(leaf);
            const auto point = tree->visualItemRect(leaf).center();
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            if (i == 0)
                QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            else if (i == 1)
                QTest::mouseClick(add, Qt::LeftButton);
            else
                QTest::keyClick(tree, Qt::Key_Return);
            QCOMPARE(edits.size(), 1);
            const auto edit = edits.takeFirst().first().toJsonArray().first().toObject();
            QCOMPARE(edit["typeId"].toString(), type);
            data["id"] = edit["nodeId"];
            if (i == 1) {
                // The accepted node can have more port rows than the catalog sample.
                auto ports = data["ports"].toArray();
                ports.append(makePort("long-out", QString("long port name ").repeated(12),
                                      "out", "data", "org.blueprint.qt/QString@1"));
                data["ports"] = ports;
            }
            nodes.append(data);
            view.setReply(makeReadResult(nodes, {}));
            QCoreApplication::processEvents();
            QCOMPARE(view.selectedSourceIndex(), i);
            QCOMPARE(view.viewportZoom(), zoom);
            QCOMPARE(changes.size(), i + 1);
            QVERIFY(changes.last().first().toBool());
            auto *added = nodeItemForIndex(gv->scene(), i);
            QVERIFY(added);
            const auto bounds = added->sceneBoundingRect();
            const auto visible = gv->mapToScene(gv->viewport()->rect()).boundingRect().adjusted(-2, -2, 2, 2);
            if (visible.width() > bounds.width() + 8 && visible.height() > bounds.height() + 8)
                QVERIFY(visible.contains(bounds));
            else
                QVERIFY(visible.contains(added->mapToScene(32, 14))); // Keep the title in reach.
            for (int j = 0; j < i; ++j) {
                QCOMPARE(view.nodePosition(j), positions[j]);
                auto *existing = nodeItemForIndex(gv->scene(), j);
                QVERIFY(existing);
                QVERIFY2(!existing->sceneBoundingRect().intersects(bounds.adjusted(-8, -8, 8, 8)),
                         "Auto-placed cards must leave ports and titles accessible");
            }
            const auto pos = view.nodePosition(i);
            if (snap) {
                QCOMPARE(pos.x(), std::round(pos.x() / view.gridStep()) * view.gridStep());
                QCOMPARE(pos.y(), std::round(pos.y() / view.gridStep()) * view.gridStep());
            }
            positions.append(pos);
        }
    }

    void libraryAddsStayPersistableAtLayoutLimits_data()
    {
        QTest::addColumn<QPointF>("center");
        QTest::addColumn<double>("zoom");
        QTest::addColumn<bool>("snap");
        QTest::newRow("top") << QPointF(0, -9999920) << 1.0 << false;
        QTest::newRow("left-snapped") << QPointF(-9999830, 0) << 1.0 << true;
        QTest::newRow("top-left-zoomed") << QPointF(-9999920, -9999920) << 1.8 << true;
        QTest::newRow("bottom-right-zoomed") << QPointF(9999920, 9999920) << 1.8 << true;
    }

    void libraryAddsStayPersistableAtLayoutLimits()
    {
        QFETCH(QPointF, center);
        QFETCH(double, zoom);
        QFETCH(bool, snap);
        BlueprintV2View view;
        view.resize(980, 600);
        view.show();
        view.openDocument(makeReadResult({}, {}));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false, {});
        view.setGridSnapEnabled(snap);
        QCoreApplication::processEvents();
        view.setViewportState(center, zoom);
        auto *search = view.findChild<QLineEdit *>("v2NodeLibrarySearchEdit");
        QVERIFY(search);
        search->setText("logic");
        QSignalSpy edits(&view, &BlueprintV2View::topologyRequested);
        const auto sample = makeSampleReadResult()["document"].toObject()["nodes"].toArray().at(1).toObject();
        QJsonArray nodes;
        for (int i = 0; i < 3; ++i) {
            QTest::keyClick(search, Qt::Key_Return);
            QCOMPARE(edits.size(), 1);
            const auto id = edits.takeFirst().first().toJsonArray().first().toObject()["nodeId"].toString();
            auto node = sample;
            node["id"] = id;
            nodes.append(node);
            const auto reply = makeReadResult(nodes, {});
            view.setReply(reply);
            const auto saved = view.exportLayout();
            QVERIFY(saved.positions.contains(id));
            QCOMPARE(saved.positions.size(), i + 1);
            const auto position = view.nodePosition(i);
            QCOMPARE(saved.positions.value(id), position);
            if (snap) {
                QCOMPARE(position.x(), std::round(position.x() / view.gridStep()) * view.gridStep());
                QCOMPARE(position.y(), std::round(position.y() / view.gridStep()) * view.gridStep());
            }
            QCOMPARE(saved.center, view.viewportCenter());
            auto *gv = view.graphicsView();
            auto *card = nodeItemForIndex(gv->scene(), i);
            QVERIFY(card && gv->viewport()->rect().contains(gv->mapFromScene(card->mapToScene(32, 14))));
            for (int j = 0; j < i; ++j) {
                auto *old = nodeItemForIndex(gv->scene(), j);
                QVERIFY(old && !old->sceneBoundingRect().intersects(card->sceneBoundingRect()));
            }
            view.setReply(reply);
            QCOMPARE(view.exportLayout().positions, saved.positions);
            QVERIFY(pointsNear(view.viewportCenter(), saved.center));
        }
    }

    void librarySearchEnterAddsOnlyOneUnambiguousMatch()
    {
        BlueprintV2View view;
        view.resize(1000, 680);
        view.show();
        view.activateWindow();
        view.openDocument(makeReadResult({}, {}));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false, {});
        auto *search = view.findChild<QLineEdit *>("v2NodeLibrarySearchEdit");
        auto *tree = view.findChild<QTreeWidget *>("v2NodeLibraryTree");
        auto *add = view.findChild<QPushButton *>("v2AddNodeButton");
        QVERIFY(search && tree && add);
        search->setFocus();
        QTRY_VERIFY(search->hasFocus());
        QSignalSpy edits(&view, &BlueprintV2View::topologyRequested);
        QTest::keyClicks(search, "logic");
        QCOMPARE(countLeafItems(tree), 1);
        QVERIFY(add->isEnabled());
        QCOMPARE(tree->currentItem(), findLeafByTypeId(tree, "org.blueprint.qt/logic-module"));
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(edits.size(), 1);
        const auto edit = edits.takeFirst().first().toJsonArray().first().toObject();
        QCOMPARE(edit["typeId"].toString(), QStringLiteral("org.blueprint.qt/logic-module"));
        QVERIFY(search->hasFocus());
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r", true, 2);
        QApplication::sendEvent(search, &repeat);
        QTest::keyClick(search, Qt::Key_Return, Qt::ControlModifier);
        QTest::keyClick(search, Qt::Key_Return, Qt::ShiftModifier);
        QInputMethodEvent composing("a", {});
        QApplication::sendEvent(search, &composing);
        QTest::keyClick(search, Qt::Key_Return);
        QInputMethodEvent ended;
        QApplication::sendEvent(search, &ended);
        QVERIFY(edits.isEmpty());
        view.setEditorState(false, false, false, {});
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(edits.isEmpty());
        view.setEditorState(true, false, false, {});
        for (const auto *text : {"org.blueprint.qt", "", "  ", "missing"}) {
            search->setText(text);
            QTest::keyClick(search, Qt::Key_Return);
            QVERIFY(edits.isEmpty());
        }
        search->setText("ui-page");
        QTest::keyClick(search, Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.first().first().toJsonArray().first().toObject()["typeId"].toString(),
                 QStringLiteral("org.blueprint.qt/ui-page"));
    }

    void longCardTextStaysInsideCardAndKeepsPortLabels()
    {
        BlueprintV2View view;
        auto data = makeSampleReadResult()["document"].toObject()["nodes"].toArray()[1].toObject();
        data["properties"] = QJsonObject{{"name", QStringLiteral("很长的中文模块名称").repeated(15)},
                                         {"description", QStringLiteral("第一行\n显示问候语和次数").repeated(20)}};
        view.openDocument(makeReadResult({data}, {}));
        const auto *node = nodeItemForIndex(view.graphicsView()->scene(), 0);
        QVERIFY(node);
        QVector<QRectF> labels;
        int roleLabels = 0;
        for (auto *item : node->childItems()) {
            auto *text = dynamic_cast<QGraphicsTextItem *>(item);
            if (!text || text->toPlainText().isEmpty()) continue;
            const auto area = text->mapRectToParent(text->boundingRect());
            QVERIFY(node->rect().contains(area));
            for (const auto &other : labels)
                QVERIFY(!area.intersects(other));
            labels.append(area);
            if (text->toPlainText() == BlueprintV2View::tr("Logic")) ++roleLabels;
        }
        // Title, role, two description lines and one label per static port.
        QCOMPARE(roleLabels, 1);
        QCOMPARE(labels.size(), 4 + data["ports"].toArray().size());
        // The control ports share the first row. Only the data output needs a second row.
        int firstRow = 0, secondRow = 0;
        for (const auto &label : labels) {
            if (qAbs(label.center().y() - expectedPortY(0)) < 0.5) ++firstRow;
            if (qAbs(label.center().y() - expectedPortY(1)) < 0.5) ++secondRow;
        }
        QCOMPARE(firstRow, 2);
        QCOMPARE(secondRow, 1);
    }

    void automaticPlacementAvoidsCardBodies()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();
        const auto sample = makeSampleReadResult()["document"].toObject()["nodes"].toArray();
        QJsonArray nodes{sample[0], sample[1]};
        BlueprintV2Layout partial;
        partial.positions.insert("compute", QPointF(30, 48));
        view.openDocument(makeReadResult(nodes, {}), &partial);
        QCOMPARE(view.nodePosition(1), QPointF(30, 48));
        const auto rect = [&](int index) {
            auto *item = nodeItemForIndex(view.graphicsView()->scene(), index);
            return item->mapRectToScene(item->rect());
        };
        QVERIFY(!rect(0).intersects(rect(1)));
        const QPointF startPosition = view.nodePosition(0);
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false, {});
        view.setViewportState(rect(1).center(), 1.0);
        auto *tree = view.findChild<QTreeWidget *>("v2NodeLibraryTree");
        tree->setCurrentItem(findLeafByTypeId(tree, "org.blueprint.qt/logic-module"));
        auto *add = view.findChild<QPushButton *>("v2AddNodeButton");
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        add->click();
        add->click();
        QCOMPARE(requests.size(), 2);
        for (const auto &request : requests) {
            auto data = sample[1].toObject();
            data["id"] = request.at(0).toJsonArray().first().toObject()["nodeId"];
            nodes.append(data);
        }
        view.setReply(makeReadResult(nodes, {}));
        QCOMPARE(view.selectedSourceIndex(), 3);
        QCOMPARE(view.nodePosition(0), startPosition);
        QCOMPARE(view.nodePosition(1), QPointF(30, 48));
        for (int i = 0; i < nodes.size(); ++i)
            for (int j = 0; j < i; ++j)
                QVERIFY(!rect(i).intersects(rect(j)));
    }

    void nodeLibraryCategorySearchAndCreateAtPosition()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject initial = makeSampleReadResult();
        view.openDocument(initial);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        auto *panel = view.findChild<QWidget *>(QStringLiteral("v2NodeLibraryPanel"));
        auto *category = view.findChild<QComboBox *>(QStringLiteral("v2NodeLibraryCategoryCombo"));
        auto *search = view.findChild<QLineEdit *>(QStringLiteral("v2NodeLibrarySearchEdit"));
        auto *tree = view.findChild<QTreeWidget *>(QStringLiteral("v2NodeLibraryTree"));
        auto *addButton = view.findChild<QPushButton *>(QStringLiteral("v2AddNodeButton"));
        QVERIFY(panel && panel->isVisible());
        QVERIFY(category && search && tree && addButton);
        QCOMPARE(countLeafItems(tree), 4);
        QVERIFY(!addButton->isEnabled());
        QCOMPARE(addButton->toolTip(), QStringLiteral("Select a node type in the library first."));
        QCOMPARE(addButton->accessibleDescription(), addButton->toolTip());
        search->setText("no-such-type");
        QVERIFY(!addButton->isEnabled());
        QCOMPARE(addButton->toolTip(), QStringLiteral("Clear the search or choose another category."));
        search->clear();

        // Filter by category.
        const int flowIdx = category->findData(QStringLiteral("Flow"));
        QVERIFY(flowIdx > 0);
        category->setCurrentIndex(flowIdx);
        QCOMPARE(countLeafItems(tree), 2);

        // Filter by search within category.
        search->setText(QStringLiteral("end"));
        QCOMPARE(countLeafItems(tree), 1);
        QVERIFY(findLeafByTypeId(tree, QStringLiteral("org.blueprint.qt/end")) != nullptr);

        // Clear filters.
        category->setCurrentIndex(0);
        search->clear();
        QCOMPARE(countLeafItems(tree), 4);

        // Select a node type and click Add to Canvas twice rapidly before setReply:
        // verifies normalized base ID + pending ID reservation (no duplicate IDs in flight).
        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        QTreeWidgetItem *logicLeaf = findLeafByTypeId(tree, QStringLiteral("org.blueprint.qt/logic-module"));
        QVERIFY(logicLeaf);
        tree->setCurrentItem(logicLeaf);
        QVERIFY(addButton->isEnabled());
        QCOMPARE(addButton->toolTip(), QStringLiteral("Add the selected node to the canvas."));
        view.setEditState(false, true, {});
        QVERIFY(!addButton->isEnabled());
        QCOMPARE(addButton->toolTip(), QStringLiteral("Wait for the current operation to finish."));
        view.setEditState(false, false, {});
        QVERIFY(addButton->isEnabled());
        addButton->click();
        addButton->click();
        QCOMPARE(topoSpy.size(), 2);
        const QJsonArray addEdits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(addEdits.size(), 1);
        const QJsonObject addObj = addEdits.at(0).toObject();
        QCOMPARE(addObj.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QCOMPARE(addObj.value(QStringLiteral("typeId")).toString(), QStringLiteral("org.blueprint.qt/logic-module"));
        QCOMPARE(addObj.value(QStringLiteral("unitId")).toString(), QStringLiteral("main"));
        QCOMPARE(addObj.value(QStringLiteral("nodeId")).toString(), QStringLiteral("logic-module"));
        const QJsonObject addObj2 = topoSpy.at(1).at(0).toJsonArray().at(0).toObject();
        QCOMPARE(addObj2.value(QStringLiteral("nodeId")).toString(), QStringLiteral("logic-module-2"));

        // Non-empty editor error clears pending reservations cleanly.
        view.setEditorState(true, false, false, QStringLiteral("Preview rejected"));
        view.setEditorState(true, false, false, {});

        // Drag-and-drop at an exact canvas position with grid snap enabled, then verify layout placement.
        view.setGridSnapEnabled(true);
        QGraphicsView *gv = view.graphicsView();
        const QPoint dropVpPos(gv->viewport()->width() / 2 + 53, gv->viewport()->height() / 2 - 37);
        const QPointF rawDropScene = gv->mapToScene(dropVpPos);
        const QPointF expectedSnapped(
            std::round(rawDropScene.x() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep,
            std::round(rawDropScene.y() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep);

        QMimeData mime;
        mime.setData(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType),
                     QByteArray("org.blueprint.qt/ui-page"));
        QDragEnterEvent dragEnter(dropVpPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &dragEnter);
        QVERIFY(dragEnter.isAccepted());

        QSignalSpy layoutSpy(&view, &BlueprintV2View::layoutChanged);
        QDropEvent dropEvent(QPointF(dropVpPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QCOMPARE(topoSpy.size(), 3);

        const QJsonObject droppedEdit = topoSpy.at(2).at(0).toJsonArray().at(0).toObject();
        const QString createdNodeId = droppedEdit.value(QStringLiteral("nodeId")).toString();
        QCOMPARE(droppedEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QCOMPARE(droppedEdit.value(QStringLiteral("typeId")).toString(), QStringLiteral("org.blueprint.qt/ui-page"));
        QCOMPARE(createdNodeId, QStringLiteral("ui-page"));

        // Simulate Core accepting the preview and returning updated readResult with the new node appended.
        QJsonArray updatedNodes = initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray();
        updatedNodes.append(makeNodeData(createdNodeId, QStringLiteral("main"), QStringLiteral("org.blueprint.qt/ui-page"), {}));
        const QJsonObject updatedReply = makeReadResult(
            updatedNodes,
            initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("edges")).toArray());
        view.setReply(updatedReply);
        QCoreApplication::processEvents();

        const int newIndex = updatedNodes.size() - 1;
        QVERIFY2(pointsNear(view.nodePosition(newIndex), expectedSnapped, 0.5),
                 qPrintable(QStringLiteral("placed (%1,%2) vs expected (%3,%4)")
                                .arg(view.nodePosition(newIndex).x()).arg(view.nodePosition(newIndex).y())
                                .arg(expectedSnapped.x()).arg(expectedSnapped.y())));
        QCOMPARE(view.selectedSourceIndex(), newIndex);
        QVERIFY(view.exportLayout().positions.contains(createdNodeId));
        QVERIFY(pointsNear(view.exportLayout().positions.value(createdNodeId), expectedSnapped, 0.5));
        QVERIFY(layoutSpy.size() >= 1);

        // Verify context menu "Add Node" submenu on empty canvas creates at exact right-click scenePos.
        const QPoint emptyVp(18, 18);
        const QPointF emptyScene = gv->mapToScene(emptyVp);
        const QPointF expectedCtxSnapped(
            std::round(emptyScene.x() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep,
            std::round(emptyScene.y() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep);
        bool addMenuTriggered = false;
        {
            QTimer menuTimer;
            QTimer deadlineTimer;
            menuTimer.setInterval(10);
            deadlineTimer.setSingleShot(true);
            bool done = false;
            QObject::connect(&menuTimer, &QTimer::timeout, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu || done) {
                    return;
                }
                done = true;
                menuTimer.stop();
                for (QAction *act : menu->actions()) {
                    if (act->menu() && act->menu()->objectName() == QStringLiteral("v2AddNodeMenu")) {
                        QMenu *addMenu = act->menu();
                        // Categories submenu -> pick first leaf action.
                        for (QAction *catAct : addMenu->actions()) {
                            QMenu *sub = catAct->menu();
                            if (sub && !sub->actions().isEmpty()) {
                                addMenuTriggered = true;
                                QAction *leaf = sub->actions().constFirst();
                                menu->setActiveAction(act);
                                addMenu->popup(menu->pos());
                                addMenu->setActiveAction(catAct);
                                sub->popup(addMenu->pos());
                                sub->setActiveAction(leaf);
                                QTest::keyClick(sub, Qt::Key_Return);
                                return;
                            }
                        }
                    }
                }
                menu->close();
            });
            QObject::connect(&deadlineTimer, &QTimer::timeout, [&] {
                menuTimer.stop();
                while (QWidget *popup = QApplication::activePopupWidget()) {
                    popup->close();
                }
            });
            menuTimer.start();
            deadlineTimer.start(2000);
            QContextMenuEvent emptyCtx(QContextMenuEvent::Mouse, emptyVp, gv->viewport()->mapToGlobal(emptyVp));
            QApplication::sendEvent(gv->viewport(), &emptyCtx);
        }
        QVERIFY(addMenuTriggered);
        QCOMPARE(topoSpy.size(), 4);
        const QJsonObject ctxAddEdit = topoSpy.at(3).at(0).toJsonArray().at(0).toObject();
        const QString ctxCreatedId = ctxAddEdit.value(QStringLiteral("nodeId")).toString();
        QCOMPARE(ctxAddEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QJsonArray ctxNodes = updatedNodes;
        ctxNodes.append(makeNodeData(ctxCreatedId, QStringLiteral("main"),
                                     ctxAddEdit.value(QStringLiteral("typeId")).toString(), {}));
        view.setReply(makeReadResult(
            ctxNodes,
            initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("edges")).toArray()));
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(view.nodePosition(ctxNodes.size() - 1), expectedCtxSnapped, 0.5));

        // Read-only gating: disabling editor prevents add/drop emissions.
        view.setEditorState(false, false, false, {});
        QVERIFY(!addButton->isEnabled());
        QDropEvent blockedDrop(QPointF(dropVpPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &blockedDrop);
        QVERIFY(!blockedDrop.isAccepted());
        QCOMPARE(topoSpy.size(), 4);
    }

    void outputToInputPortDragVisualFeedbackAndNoQtSemantics()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject sample = makeSampleReadResult();
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), QPointF(0.0, 0.0));
        layout.positions.insert(QStringLiteral("compute"), QPointF(420.0, 260.0));
        layout.positions.insert(QStringLiteral("result"), QPointF(420.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(0.0, 260.0));
        layout.center = QPointF(380.0, 180.0);
        layout.zoom = 0.75;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsRectItem *startNode = nodeItemForIndex(gv->scene(), 0);
        QGraphicsRectItem *resultNode = nodeItemForIndex(gv->scene(), 2);
        QVERIFY(startNode && resultNode);

        // Connecting start.flow-out (control) -> result.msg-in (data) proves Qt performs NO semantic validation!
        const QPointF outScene = startNode->mapToScene(QPointF(startNode->rect().width(), expectedPortY(0)));
        const QPointF inScene = resultNode->mapToScene(QPointF(0.0, expectedPortY(1)));
        const QPoint outVp = gv->mapFromScene(outScene);
        const QPoint midVp = gv->mapFromScene((outScene + inScene) * 0.5);
        const QPoint inVp = gv->mapFromScene(inScene);
        QVERIFY(gv->viewport()->rect().contains(outVp));
        QVERIFY(gv->viewport()->rect().contains(inVp));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);

        // Press on output port -> preview curve appears.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QGraphicsPathItem *preview = portDragPreviewItem(gv->scene());
        QVERIFY2(preview != nullptr, "dragging from output port must show a visual preview curve");
        QVERIFY(!preview->data(0).isValid());
        QCOMPARE(preview->pen().style(), Qt::DashLine);
        auto *hint = view.findChild<QLabel *>(QStringLiteral("v2PortDragHint"));
        QVERIFY(hint && hint->isVisible());
        QVERIFY(hint->testAttribute(Qt::WA_TransparentForMouseEvents));

        // Move through empty space -> still dashed.
        sendHeldMouseMove(gv, midVp, Qt::LeftButton);
        QVERIFY(portDragPreviewItem(gv->scene()) != nullptr);
        QCOMPARE(preview->pen().style(), Qt::DashLine);

        // Crossing a card away from a port keeps the free preview attached to the pointer.
        for (auto *node : {resultNode, startNode}) {
            const auto cursor = gv->mapFromScene(node->sceneBoundingRect().center());
            sendHeldMouseMove(gv, cursor, Qt::LeftButton);
            QVERIFY(!preview->path().isEmpty());
            QCOMPARE(preview->pen().style(), Qt::DashLine);
            QVERIFY(pointsNear(preview->path().currentPosition(), gv->mapToScene(cursor)));
        }

        auto *isolatedNode = nodeItemForIndex(gv->scene(), 3);
        QVERIFY(isolatedNode);
        sendHeldMouseMove(gv, gv->mapFromScene(isolatedNode->mapToScene(0, expectedPortY(0))), Qt::LeftButton);
        QVERIFY(hint->text().contains("control output already has a connection"));

        // Hover over target input port -> neutral target-snap focus (solid accent, NOT portCompatible green).
        sendHeldMouseMove(gv, inVp, Qt::LeftButton);
        QCOMPARE(preview->pen().style(), Qt::SolidLine);
        QCOMPARE(preview->pen().color(), EditorTheme::colors().accent);
        QVERIFY(preview->pen().color() != EditorTheme::colors().portCompatible);
        QVERIFY(hint->text().contains(QStringLiteral("Port kinds differ")));

        // Release on input port -> emits exact add-edge edit and cleans up preview.
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QVERIFY(hint->isHidden());
        QCOMPARE(topoSpy.size(), 1);

        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 1);
        const QJsonObject edgeEdit = edits.at(0).toObject();
        QCOMPARE(edgeEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-edge"));
        QCOMPARE(edgeEdit.value(QStringLiteral("edgeId")).toString(), QStringLiteral("edge-1"));
        QCOMPARE(edgeEdit.value(QStringLiteral("from")).toObject().value(QStringLiteral("nodeId")).toString(),
                 QStringLiteral("start"));
        QCOMPARE(edgeEdit.value(QStringLiteral("from")).toObject().value(QStringLiteral("portId")).toString(),
                 QStringLiteral("flow-out"));
        QCOMPARE(edgeEdit.value(QStringLiteral("to")).toObject().value(QStringLiteral("nodeId")).toString(),
                 QStringLiteral("result"));
        QCOMPARE(edgeEdit.value(QStringLiteral("to")).toObject().value(QStringLiteral("portId")).toString(),
                 QStringLiteral("msg-in"));

        // Rapid second drag before setReply reserves pending edge IDs -> edge-2.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        sendHeldMouseMove(gv, inVp, Qt::LeftButton);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QCOMPARE(topoSpy.size(), 2);
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("edgeId")).toString(),
                 QStringLiteral("edge-2"));

        // Escape cancels an active port drag without emitting.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QVERIFY(portDragPreviewItem(gv->scene()) != nullptr);
        QTest::keyClick(gv, Qt::Key_Escape);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QVERIFY(hint->isHidden());
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QCOMPARE(topoSpy.size(), 2);

        // Pressing an input port must NOT start an edge drag (output -> input only).
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QCOMPARE(topoSpy.size(), 2);
    }

    void portSuggestionsHighlightFreeMatchesAndExplainOtherPorts()
    {
        const auto nodes = QJsonArray{
            makeNodeData("source", "main", "org.blueprint.qt/logic-module", {
                makePort("out", "message", "out", "data", "org.blueprint.qt/QString@1"),
            }),
            makeNodeData("target", "main", "org.blueprint.qt/ui-page", {
                makePort("in", "message", "in", "data", "org.blueprint.qt/QString@1"),
                makePort("count", "count", "in", "data", "org.blueprint.qt/int@1"),
                makePort("renamed", "text", "in", "data", "org.blueprint.qt/QString@1"),
                makePort("flow-in", "Flow", "in", "control", "org.blueprint.core/control-flow@1"),
            }),
            makeNodeData("busy", "main", "org.blueprint.qt/logic-module", {
                makePort("in", "message", "in", "data", "org.blueprint.qt/QString@1"),
                makePort("out", "message", "out", "data", "org.blueprint.qt/QString@1"),
                makePort("flow-out", "Flow", "out", "control", "org.blueprint.core/control-flow@1"),
            }),
        };
        const QJsonObject edge{{"id", "used"}, {"kind", "data"},
                               {"source", QJsonObject{{"nodeId", "source"}, {"portId", "out"}}},
                               {"target", QJsonObject{{"nodeId", "busy"}, {"portId", "in"}}}};
        BlueprintV2View view;
        view.resize(1400, 850);
        view.show();
        BlueprintV2Layout layout;
        layout.positions.insert("source", QPointF(0, 0));
        layout.positions.insert("target", QPointF(450, 0));
        layout.positions.insert("busy", QPointF(450, 270));
        layout.center = QPointF(480, 240);
        layout.zoom = 0.7;
        view.openDocument(makeReadResult(nodes, {edge}), &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false);
        QCoreApplication::processEvents();

        auto *gv = view.graphicsView();
        auto *source = nodeItemForIndex(gv->scene(), 0);
        auto *target = nodeItemForIndex(gv->scene(), 1);
        auto *busy = nodeItemForIndex(gv->scene(), 2);
        auto *hint = view.findChild<QLabel *>("v2PortDragHint");
        QVERIFY(source && target && busy && hint);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        const auto port = [gv](QGraphicsRectItem *node, int index, bool output = false) {
            return gv->mapFromScene(node->mapToScene(output ? node->rect().width() : 0, expectedPortY(index)));
        };
        const QPoint start = port(source, 0, true);
        QVERIFY(gv->viewport()->rect().contains(start));
        QVERIFY(gv->viewport()->rect().contains(port(busy, 0, true)));
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QVERIFY(hint->isVisible());
        QVERIFY(hint->text().contains("suggestions"));
        QCOMPARE(inputColour(target, 0), EditorTheme::colors().accent);
        // Core may allow a conversion or multiple connections to an input.
        QCOMPARE(inputColour(target, 1), EditorTheme::colors().portInput);
        QCOMPARE(inputColour(busy, 0), EditorTheme::colors().portInput);
        sendHeldMouseMove(gv, port(target, 1), Qt::LeftButton);
        QVERIFY(hint->text().contains("Port types differ"));
        QVERIFY(hint->text().contains("Release to check"));
        sendHeldMouseMove(gv, port(target, 2), Qt::LeftButton);
        QVERIFY(hint->text().contains("port names differ"));
        sendHeldMouseMove(gv, port(busy, 0), Qt::LeftButton);
        QVERIFY(hint->text().contains("already has a connection"));
        QVERIFY(hint->text().contains("Release to check"));
        sendHeldMouseMove(gv, port(busy, 0, true), Qt::LeftButton);
        QVERIFY(hint->text().contains("This is an output"));
        QVERIFY(gv->viewport()->rect().contains(hint->geometry()));
        sendHeldMouseMove(gv, port(target, 0), Qt::LeftButton);
        QVERIFY(hint->text().contains("Release to check"));

        // Switching to a busy or read-only state mid-gesture drops all drag feedback.
        view.setEditorState(false, false, false);
        QVERIFY(hint->isHidden());
        QCOMPARE(inputColour(target, 0), EditorTheme::colors().portInput);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, port(target, 0));
        QVERIFY(requests.isEmpty());
        QVERIFY(!view.isLayoutModified());

        view.setEditorState(true, false, false);
        for (const auto &drop : {port(target, 1), port(busy, 0)}) {
            QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
            sendHeldMouseMove(gv, drop, Qt::LeftButton);
            QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, drop);
            QCOMPARE(requests.size(), 1);
            const auto edit = requests.takeFirst().at(0).toJsonArray().at(0).toObject();
            QCOMPARE(edit.value("to").toObject().value("portId").toString(),
                     drop == port(target, 1) ? QStringLiteral("count") : QStringLiteral("in"));
            QVERIFY(hint->isHidden());
        }

        // A new control edge changes the direct predecessor. Refresh suggestions
        // from the new document and leave the final validation to Core.
        const QJsonObject flow{{"id", "next"}, {"kind", "control"},
                               {"source", QJsonObject{{"nodeId", "busy"}, {"portId", "flow-out"}}},
                               {"target", QJsonObject{{"nodeId", "target"}, {"portId", "flow-in"}}}};
        view.setReply(makeReadResult(nodes, {edge, flow}));
        view.setEditorState(true, false, false);
        target = nodeItemForIndex(gv->scene(), 1);
        QVERIFY(target);
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QVERIFY(hint->text().contains("No suggested inputs"));
        QVERIFY(hint->text().contains("Drop on an input to check"));
        sendHeldMouseMove(gv, port(target, 0), Qt::LeftButton);
        QVERIFY(hint->text().contains("previous node"));
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, port(target, 0));
        QCOMPARE(requests.size(), 1);
        QVERIFY(hint->isHidden());
    }

    void qtControlSuggestionsAvoidCyclesAndKeepUiPageTerminal()
    {
        const auto input = makePort("in", "Flow", "in", "control", "org.blueprint.core/control-flow@1");
        const auto output = makePort("out", "Flow", "out", "control", "org.blueprint.core/control-flow@1");
        const QJsonArray nodes{
            makeNodeData("a", "main", "org.blueprint.qt/logic-module", {input, output}),
            makeNodeData("b", "main", "org.blueprint.qt/logic-module", {input, output}),
            makeNodeData("page", "main", "org.blueprint.qt/ui-page", {input, output}),
            makeNodeData("end", "main", "org.blueprint.qt/end", {input}),
        };
        const QJsonObject edge{{"id", "next"}, {"kind", "control"},
                               {"source", QJsonObject{{"nodeId", "a"}, {"portId", "out"}}},
                               {"target", QJsonObject{{"nodeId", "b"}, {"portId", "in"}}}};
        BlueprintV2Layout layout;
        layout.positions.insert("a", QPointF(0, 0));
        layout.positions.insert("b", QPointF(450, 0));
        layout.positions.insert("page", QPointF(0, 260));
        layout.positions.insert("end", QPointF(450, 260));
        layout.center = QPointF(390, 230);
        layout.zoom = 0.6;
        BlueprintV2View view;
        view.resize(1400, 850);
        view.show();
        view.openDocument(makeReadResult(nodes, {edge}), &layout);
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false);
        QCoreApplication::processEvents();

        auto *gv = view.graphicsView();
        auto *hint = view.findChild<QLabel *>("v2PortDragHint");
        auto *a = nodeItemForIndex(gv->scene(), 0);
        auto *end = nodeItemForIndex(gv->scene(), 3);
        QVERIFY(hint && a && end);
        const auto target = gv->mapFromScene(a->mapToScene(0, expectedPortY(0)));
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        for (int source : {1, 2}) {
            auto *node = nodeItemForIndex(gv->scene(), source);
            QVERIFY(node);
            // Press the visible outer half of the port as well as the centre.
            const qreal x = node->rect().width() + (source == 1 ? 0.0 : 3.0);
            const auto start = gv->mapFromScene(node->mapToScene(x, expectedPortY(0)));
            QVERIFY(gv->viewport()->rect().contains(start));
            QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
            QVERIFY(portDragPreviewItem(gv->scene()));
            QCOMPARE(inputColour(a, 0), EditorTheme::colors().portInput);
            QCOMPARE(inputColour(end, 0), EditorTheme::colors().accent);
            sendHeldMouseMove(gv, target, Qt::LeftButton);
            QVERIFY(hint->text().contains(source == 1 ? "cycle" : "directly to End"));
            QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, target);
        }
        QCOMPARE(requests.size(), 2); // Core still validates both drops.
    }

    void missingInputUsesStructuredDiagnosticAndUniquePredecessorOutput()
    {
        const auto sample = makeSampleReadResult().value("document").toObject();
        auto nodes = sample.value("nodes").toArray();
        auto edges = sample.value("edges").toArray();
        edges.removeLast(); // Remove compute.msg-out -> result.msg-in.
        const QJsonObject diagnostic{{"code", "QT_DATA_INPUT_UNBOUND"}, {"nodeId", "result"}, {"portId", "msg-in"}};
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        view.openDocument(makeReadResult(nodes, edges));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false);
        auto *hint = view.findChild<QLabel *>("v2MissingInputHint");
        auto *locate = view.findChild<QPushButton *>("v2LocateInputButton");
        auto *repair = view.findChild<QPushButton *>("v2ConnectInputButton");
        QVERIFY(hint && locate && repair);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);

        // A message alone cannot authorize an edit.
        view.setGenerationCapability(false, "QT_DATA_INPUT_UNBOUND: result.msg-in");
        QVERIFY(hint->isHidden() && repair->isHidden());
        view.setGenerationCapability(false, "compile failed", diagnostic);
        QCoreApplication::processEvents();
        QVERIFY(hint->isVisible() && locate->isVisible() && repair->isVisible());
        QVERIFY(hint->text().contains("result.msg-in"));
        QVERIFY(hint->text().contains("compute.msg-out"));
        view.setViewportState(QPointF(-5000, -5000), 1.0);
        locate->click();
        QCOMPARE(view.selectedSourceIndex(), 2);
        QVERIFY(pointsNear(view.viewportCenter(), view.nodePosition(2) + QPointF(0, expectedPortY(1))));
        QVERIFY(requests.isEmpty());

        view.setEditorState(false, false, false);
        QVERIFY(locate->isVisible() && repair->isHidden());
        repair->click();
        QVERIFY(requests.isEmpty());
        view.setEditorState(true, false, false);
        repair->click();
        repair->click(); // Wait for the topology preview before offering another repair.
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.takeFirst().first().toJsonArray(),
                 QJsonArray{BlueprintV2CanvasHelpers::makeAddEdgeEdit("edge-1", "compute", "msg-out", "result", "msg-in")});

        view.setReply(makeSampleReadResult());
        QVERIFY(hint->isHidden() && locate->isHidden() && repair->isHidden());
        view.setGenerationCapability(false, "stale", diagnostic);
        QVERIFY(hint->isHidden() && repair->isHidden());

        // Two matching outputs make a one-click repair ambiguous.
        auto compute = nodes.at(1).toObject();
        auto ports = compute.value("ports").toArray();
        ports.append(makePort("other", "Message", "out", "data", "org.blueprint.qt/QString@1"));
        compute["ports"] = ports;
        nodes[1] = compute;
        view.setReply(makeReadResult(nodes, edges));
        view.setGenerationCapability(false, "compile failed", diagnostic);
        QVERIFY(locate->isVisible() && repair->isHidden());
        QVERIFY(hint->text().contains("matching output"));
        view.setGenerationCapability(false);
        QVERIFY(hint->isHidden() && locate->isHidden() && repair->isHidden());
    }

    void forwardEdgesReserveVerticalLanesAcrossRows()
    {
        const auto sample = makeSampleReadResult().value("document").toObject();
        const auto nodes = sample.value("nodes").toArray();
        const auto edges = sample.value("edges").toArray();
        auto upper = nodes.at(1).toObject();
        upper["id"] = "upper";
        auto data = edges.at(2).toObject();
        data["source"] = QJsonObject{{"nodeId", "upper"}, {"portId", "msg-out"}};

        // The upward control wire and the downward data wire would otherwise
        // choose the same bend in the narrow space between columns.
        BlueprintV2Layout layout;
        const qreal rowPitch = expectedPortY(1) - expectedPortY(0);
        layout.positions = {{"upper", {0, 0}}, {"compute", {0, 384 + rowPitch}}, {"result", {384, 384}}};
        BlueprintV2View view;
        view.openDocument(makeReadResult({upper, nodes.at(1), nodes.at(2)}, {edges.at(1), data}), &layout);
        auto *scene = view.graphicsView()->scene();
        auto *flow = edgeItemForId(scene, "e-compute-result");
        auto *message = edgeItemForId(scene, "e-msg");
        QVERIFY(flow && message);
        QVERIFY(flow->line().y1() > flow->line().y2());
        QVERIFY(message->line().y1() < flow->line().y2());
        QCOMPARE(message->line().y2(), flow->line().y1());
        QPainterPath strip;
        strip.addRect(336, flow->line().center().y() - 2, 48, 4);
        const auto controlHit = flow->shape().intersected(strip).boundingRect();
        const auto dataHit = message->shape().intersected(strip).boundingRect();
        QVERIFY(!controlHit.isEmpty() && !dataHit.isEmpty());
        QVERIFY(qAbs(controlHit.center().x() - dataHit.center().x()) >= 12);
    }

    void reverseEdgesUseSeparateLanesBetweenRows()
    {
        QFile file(QFINDTESTDATA("fixtures/p2b-qt-generation/blueprint.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto doc = QJsonDocument::fromJson(file.readAll()).object();
        const auto nodes = doc.value("nodes").toArray();
        const auto edges = doc.value("edges").toArray();
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        view.openDocument(makeReadResult(nodes, edges));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();
        view.fitView();
        auto *gv = view.graphicsView();
        auto *scene = gv->scene();
        auto *compute = nodeItemForIndex(scene, 1);
        auto *result = nodeItemForIndex(scene, 2);
        auto *forward = edgeItemForId(scene, "flow-start");
        QVERIFY(compute && result && forward);
        const auto direct = forward->line();
        QVERIFY(forward->shape().contains(direct.center()));
        const qreal gapTop = compute->mapRectToScene(compute->rect()).bottom();
        const qreal gapBottom = result->mapRectToScene(result->rect()).top();
        const QStringList ids{"flow-result", "data-message", "data-count"};
        const auto originalPos = result->pos();
        for (int i = 0; i < ids.size(); ++i) {
            auto *edge = edgeItemForId(scene, ids.at(i));
            QVERIFY(edge);
            const auto line = edge->line();
            const qreal laneY = gapTop + (gapBottom - gapTop) * (3 - i) / 4;
            const QPointF lane(line.center().x(), laneY);
            const QPointF right(line.x1() + 16 + 12 * (2 - i), gapTop);
            const QPointF left(line.x2() - 16 - 12 * i, gapBottom);
            for (const auto &point : {right, lane, left}) {
                QVERIFY(gv->viewport()->rect().contains(gv->mapFromScene(point)));
                QCOMPARE(scene->itemAt(point, QTransform()), static_cast<QGraphicsItem *>(edge));
            }
            QVERIFY(!edge->shape().contains(line.pointAt(0.25)));
            QVERIFY(edge->shape().contains(line.p1() + QPointF(14, 0)));
            QVERIFY(edge->shape().contains(line.p2() - QPointF(14, 0)));
            QVERIFY(edge->toolTip().contains(ids.at(i)));
            QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, gv->mapFromScene(lane));
            QCOMPARE(view.selectedEdgeIds(), QStringList{ids.at(i)});
        }

        // A narrow gap still requires a safe path with horizontal port exits.
        auto *edge = edgeItemForId(scene, ids.first());
        const auto initial = edge->line();
        const QPointF outer(initial.x1() + 40, gapTop);
        result->setPos(originalPos.x(), gapTop + 24);
        QVERIFY(edge->line() != initial);
        QVERIFY(!edge->shape().contains(edge->line().pointAt(0.25)));
        QVERIFY(edge->shape().contains(edge->line().p1() + QPointF(14, 0)));
        QVERIFY(edge->shape().contains(edge->line().p2() - QPointF(14, 0)));
        result->setPos(originalPos);
        QCOMPARE(edge->line(), initial);
        QVERIFY(edge->shape().contains(outer));
        QCOMPARE(forward->line(), direct);
        QVERIFY(forward->shape().contains(direct.center()));
    }

    void reverseEdgesAvoidOccupiedRows()
    {
        const auto node = [](const QString &id, const QString &direction) {
            return makeNodeData(id, "main", "org.blueprint.qt/logic-module",
                                {makePort("port", "Value", direction, "data", "org.blueprint.qt/QString@1")});
        };
        const auto wire = [](const QString &id, const QString &from, const QString &to) {
            return QJsonObject{{"id", id}, {"kind", "data"},
                               {"source", QJsonObject{{"nodeId", from}, {"portId", "port"}}},
                               {"target", QJsonObject{{"nodeId", to}, {"portId", "port"}}}};
        };
        QJsonArray nodes{node("A", "out"), node("B", "out"), node("C", "in"), node("D", "in")};
        BlueprintV2Layout layout;
        layout.positions.insert("A", QPointF(864, 0));
        layout.positions.insert("B", QPointF(1296, 0));
        layout.positions.insert("C", QPointF(0, 384));
        layout.positions.insert("D", QPointF(432, 384));
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        auto *gv = view.graphicsView();
        auto *scene = gv->scene();
        // Two unrelated pairs and fan-out from the same port both used to
        // put the entire middle segment under the last wire in paint order.
        for (const auto &source : QStringList{"B", "A"}) {
            const QJsonArray edges{wire("first", "A", "C"), wire("second", source, "D")};
            const QJsonArray channels{wire("metadata", source, "D")};
            view.openDocument(makeReadResult(nodes, edges, channels), &layout);
            view.setEditorState(true, false, false, {});
            QCoreApplication::processEvents();
            view.fitView();
            auto *first = edgeItemForId(scene, "first");
            auto *second = edgeItemForId(scene, "second");
            auto *a = nodeItemForIndex(scene, 0);
            QVERIFY(first && second && a);
            const auto y = (a->mapRectToScene(a->rect()).bottom() + layout.positions.value("C").y()) / 2;
            const QPointF one(first->line().center().x(), y);
            const QPointF two(second->line().center().x(), y + 20);
            QVERIFY(first->shape().contains(one) && !second->shape().contains(one));
            QVERIFY(second->shape().contains(two) && !first->shape().contains(two));

            // The read-only channel must paint on the second wire's assigned lane.
            QGraphicsLineItem *channel = nullptr;
            for (auto *item : scene->items()) {
                auto *line = dynamic_cast<QGraphicsLineItem *>(item);
                if (line && line->pen().style() == Qt::DashLine) channel = line;
            }
            QVERIFY(channel && channel->shape().isEmpty());
            QImage patch(32, 32, QImage::Format_ARGB32);
            patch.fill(Qt::transparent);
            QPainter painter(&patch);
            painter.translate(16 - two.x(), 6 - y);
            channel->paint(&painter, nullptr, nullptr);
            painter.end();
            const auto painted = [&](int row) {
                for (int x = 0; x < patch.width(); ++x)
                    if (patch.pixelColor(x, row).alpha()) return true;
                return false;
            };
            QVERIFY(!painted(6) && painted(26));

            QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, gv->mapFromScene(one));
            QCOMPARE(view.selectedEdgeIds(), QStringList{"first"});
            QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, gv->mapFromScene(two));
            QCOMPARE(view.selectedEdgeIds(), QStringList{"second"});
        }

        // With three rows the geometric midpoint is inside the middle row.
        nodes.append(node("E", "in"));
        nodes.append(node("F", "in"));
        view.openDocument(makeReadResult(nodes, {wire("long", "B", "E")}));
        auto *edge = edgeItemForId(scene, "long");
        auto *middle = nodeItemForIndex(scene, 2);
        QVERIFY(edge && middle);
        const auto card = middle->mapRectToScene(middle->rect());
        const qreal x = card.center().x();
        QVERIFY(!edge->shape().contains(QPointF(x, card.center().y())));
        QVERIFY(edge->shape().contains(QPointF(x, card.bottom() + 20))
                || edge->shape().contains(QPointF(x, card.top() - 20)));
    }

    void forwardCurveHitFollowsVisibleStroke()
    {
        const auto doc = makeSampleReadResult()["document"].toObject();
        const auto nodes = doc["nodes"].toArray();
        const auto edge = doc["edges"].toArray().first().toObject();
        BlueprintV2Layout layout;
        layout.positions = {{"start", {0, 0}}, {"compute", {576, 192}}};
        BlueprintV2View view;
        view.openDocument(makeReadResult({nodes[0], nodes[1]}, {edge}), &layout);
        auto *wire = edgeItemForId(view.graphicsView()->scene(), edge["id"].toString());
        QVERIFY(wire);
        const auto line = wire->line();
        QVERIFY(wire->shape().contains(line.center()));
        // The first shoulder must be selectable, not the old horizontal elbow.
        QVERIFY(wire->shape().contains(line.p1() + QPointF(77, 30)));
        QVERIFY(!wire->shape().contains(line.p1() + QPointF(77, 0)));
    }

    void obstacleReroutesWithoutChangingTopology()
    {
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        const auto sample = makeSampleReadResult().value("document").toObject();
        const auto edges = sample.value("edges").toArray();
        BlueprintV2Layout layout;
        layout.positions.insert("start", {0, 0});
        layout.positions.insert("compute", {1104, 0});
        layout.positions.insert("result", {1536, 0});
        layout.positions.insert("isolated", {480, 480});
        view.openDocument(makeReadResult(sample.value("nodes").toArray(), {edges.first()}), &layout);
        auto *scene = view.graphicsView()->scene();
        auto *edge = edgeItemForId(scene, "e-start-compute");
        auto *other = nodeItemForIndex(scene, 3);
        auto *warning = view.findChild<QLabel *>("v2RoutingWarning");
        QVERIFY(edge && other && warning);
        QSignalSpy topology(&view, &BlueprintV2View::topologyRequested);
        const auto line = edge->line();
        QVERIFY(edge->shape().contains(line.center()));
        QElapsedTimer elapsed;
        elapsed.start();
        for (int i = 0; i < 100; ++i)
            other->setPos(480 + i % 4 * 24, 0);
        qInfo() << "100 synchronous obstacle moves (ms)" << elapsed.elapsed();
        QVERIFY(!edge->shape().contains(line.center()));
        QVERIFY(!edge->shape().isEmpty());
        QVERIFY(!edge->shape().intersects(other->mapRectToScene(other->rect()).adjusted(6, 6, -6, -6)));
        QVERIFY(warning->isHidden());
        auto *gv = view.graphicsView();
        QCoreApplication::processEvents();
        const auto viewportSize = gv->viewport()->size();
        const auto input = gv->mapFromScene(line.p2());
        other->setPos(960, 0);
        QCoreApplication::processEvents();
        QVERIFY(warning->isVisible());
        QVERIFY(warning->testAttribute(Qt::WA_TransparentForMouseEvents));
        QCOMPARE(gv->viewport()->size(), viewportSize);
        QCOMPARE(gv->mapFromScene(line.p2()), input);
        QVERIFY(edge->shape().isEmpty());
        // The warning belongs to the window, not to the part of the canvas on display.
        const auto place = warning->geometry();
        const auto corner = gv->mapToScene(QPoint());
        gv->verticalScrollBar()->setValue(gv->verticalScrollBar()->value() + 40);
        gv->horizontalScrollBar()->setValue(gv->horizontalScrollBar()->value() + 40);
        QVERIFY(gv->mapToScene(QPoint()) != corner);
        QCOMPARE(warning->geometry(), place);
        other->setPos(480, 480);
        QVERIFY(warning->isHidden());
        QCOMPARE(edge->line(), line);
        QVERIFY(edge->shape().contains(line.center()));
        QVERIFY(topology.isEmpty());
    }

    void nearbyCardChangesCurveEvenWhenRoutingLaneStaysClear()
    {
        const auto doc = makeSampleReadResult()["document"].toObject();
        const auto reply = makeReadResult(doc["nodes"].toArray(), doc["edges"].toArray());
        BlueprintV2Layout positions;
        positions.positions = {{"start", {10.25, 10.25}}, {"compute", {1630.25, 320.75}},
                               {"result", {2250.5, 40.25}}, {"isolated", {400, 850}}};
        BlueprintV2View view;
        view.setGridSnapEnabled(false);
        view.openDocument(reply, &positions);
        auto *scene = view.graphicsView()->scene();
        auto *wire = edgeItemForId(scene, "e-start-compute");
        auto *other = nodeItemForIndex(scene, 3);
        QVERIFY(wire && other);
        const auto curve = wire->shape();
        // The orthogonal lane is at x≈988. This card only enters the
        // smoothing corridor, so the raw bend positions still match.
        other->setPos(420, 300);
        QVERIFY(wire->shape() != curve);
        BlueprintV2View fresh;
        const auto moved = view.exportLayout();
        fresh.openDocument(reply, &moved);
        auto *rebuilt = edgeItemForId(fresh.graphicsView()->scene(), "e-start-compute");
        QVERIFY(rebuilt);
        QCOMPARE(wire->shape(), rebuilt->shape());
        other->setPos(400, 850);
        QCOMPARE(wire->shape(), curve);
    }

    void blockedEdgeLeavesMultiSelection()
    {
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        const auto sample = makeSampleReadResult().value("document").toObject();
        BlueprintV2Layout layout;
        layout.positions = {{"start", {0, 0}}, {"compute", {1104, 0}},
                            {"result", {1536, 0}}, {"isolated", {480, 480}}};
        view.openDocument(makeReadResult(sample["nodes"].toArray(), {sample["edges"].toArray().first()}), &layout);
        view.setEditorState(true, false, false, {});
        view.fitView();
        QCoreApplication::processEvents();
        auto *gv = view.graphicsView();
        auto *edge = edgeItemForId(gv->scene(), "e-start-compute");
        auto *node = nodeItemForIndex(gv->scene(), 3);
        QVERIFY(edge && node);
        const auto center = node->sceneBoundingRect().center();
        const auto start = gv->mapFromScene(center);
        const auto end = gv->mapFromScene(center + QPointF(960, 0) - node->pos());
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, gv->mapFromScene(edge->line().center()));
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::ControlModifier, start);
        QVERIFY(edge->isSelected() && node->isSelected());
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        sendHeldMouseMove(gv, end, Qt::LeftButton);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, end);
        QVERIFY(edge->shape().isEmpty() && !edge->isSelected());
        QVERIFY(view.selectedEdgeIds().isEmpty() && node->isSelected());

        QSignalSpy topology(&view, &BlueprintV2View::topologyRequested);
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topology.size(), 1);
        const auto edits = topology.first().first().toJsonArray();
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.first().toObject()["kind"].toString(), QStringLiteral("remove-node"));
        QCOMPARE(edits.first().toObject()["nodeId"].toString(), QStringLiteral("isolated"));
        node->setPos(480, 480);
        QVERIFY(!edge->shape().isEmpty() && !edge->isSelected());
    }

    void edgeLabelsRespectAvailableSpace()
    {
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        const auto sample = makeSampleReadResult().value("document").toObject();
        const auto nodes = sample.value("nodes").toArray();
        auto relation = sample.value("edges").toArray().first().toObject();
        relation["id"] = QStringLiteral("flow");
        BlueprintV2Layout layout;
        layout.positions.insert("start", QPointF(0, 0));
        layout.positions.insert("compute", QPointF(384, 0));
        layout.positions.insert("result", QPointF(1400, 0));
        layout.positions.insert("isolated", QPointF(0, 480));
        view.openDocument(makeReadResult(nodes, {relation}), &layout);
        auto *scene = view.graphicsView()->scene();
        auto *edge = edgeItemForId(scene, "flow");
        auto *target = nodeItemForIndex(scene, 1);
        auto *other = nodeItemForIndex(scene, 3);
        QVERIFY(edge && target && other);
        QVERIFY(edge->toolTip().contains(" · flow"));
        QVERIFY(edge->toolTip().contains("start.flow-out"));
        QVERIFY(edge->toolTip().contains("compute.flow-in"));

        // Sample the label background, not individual glyphs or font-dependent widths.
        const auto hasLabel = [scene, &edge](qreal scale) {
            QImage patch(24, 12, QImage::Format_ARGB32);
            patch.fill(Qt::transparent);
            QPainter painter(&patch);
            QRectF source(0, 0, patch.width() / scale, patch.height() / scale);
            source.moveCenter(edge->line().center());
            scene->render(&painter, patch.rect(), source);
            painter.end();
            for (int y = 0; y < patch.height(); ++y)
                for (int x = 0; x < patch.width(); ++x)
                    if (patch.pixelColor(x, y) == EditorTheme::colors().surface) return true;
            return false;
        };
        QVERIFY(!hasLabel(1.0));
        QVERIFY(edge->shape().contains(edge->line().center()));
        target->setPos(880, 0);
        QVERIFY(hasLabel(1.0));
        QVERIFY(!hasLabel(0.5));
        QVERIFY(edge->shape().contains(edge->line().center()));
        // Move across the label's right end and then completely off the
        // wire. Both halves must be repainted even if the input is blocked.
        const auto midpoint = edge->line().center();
        const QPointF away(midpoint.x() + 180, 480);
        other->setPos(away);
        view.setViewportState(midpoint, 1.0);
        QCoreApplication::processEvents();
        // Observe actual viewport updates: Qt can repaint an item directly
        // without emitting QGraphicsScene::changed.
        struct PaintProbe : QObject {
            QPoint point;
            bool painted = false;
            bool eventFilter(QObject *, QEvent *event) override
            {
                if (event->type() == QEvent::Paint && static_cast<QPaintEvent *>(event)->region().contains(point))
                    painted = true;
                return false;
            }
        } probe;
        probe.point = view.graphicsView()->mapFromScene(midpoint);
        auto *viewport = view.graphicsView()->viewport();
        QVERIFY(viewport->rect().contains(probe.point));
        viewport->installEventFilter(&probe);
        other->setPos(midpoint.x() + 32, 0);
        QTRY_VERIFY(probe.painted);
        QVERIFY(!hasLabel(1.0));
        probe.painted = false;
        other->setPos(away);
        QTRY_VERIFY(probe.painted);
        viewport->removeEventFilter(&probe);
        QVERIFY(hasLabel(1.0));
        other->setPos(0, 480);
        target->setPos(384, 0);
        QVERIFY(!hasLabel(1.0));
        QVERIFY(edge->toolTip().contains(" · flow"));

        const QString longId = QStringLiteral("<b>edge</b>") + QStringLiteral("超长中文连线名称").repeated(45);
        relation["id"] = longId;
        layout.positions.insert("compute", QPointF(880, 0));
        view.openDocument(makeReadResult(nodes, {relation}), &layout);
        edge = edgeItemForId(scene, longId);
        QVERIFY(edge);
        QVERIFY(!hasLabel(1.0));
        QVERIFY(edge->toolTip().contains(longId.toHtmlEscaped()));
        QVERIFY(!edge->toolTip().contains("<b>"));
    }

    void edgeSelectionAndDeletionAndChannelsNonDeletable_data()
    {
        QTest::addColumn<bool>("reverse");
        QTest::newRow("forward") << false;
        QTest::newRow("reverse") << true;
    }

    void edgeSelectionAndDeletionAndChannelsNonDeletable()
    {
        QFETCH(bool, reverse);
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        QJsonObject sample = makeSampleReadResult();
        const auto edgeId = reverse ? QStringLiteral("E1") : QStringLiteral("e-start-compute");
        if (reverse) {
            const auto doc = sample.value("document").toObject();
            const auto nodes = doc.value("nodes").toArray();
            auto relation = doc.value("edges").toArray().first().toObject();
            relation["id"] = edgeId;
            sample = makeReadResult({nodes.at(0), nodes.at(1)}, {relation});
        }
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), reverse ? QPointF(480, 0) : QPointF(0, 0));
        layout.positions.insert(QStringLiteral("compute"), reverse ? QPointF(0, 384) : QPointF(480, 0));
        layout.positions.insert(QStringLiteral("result"), QPointF(960.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(480.0, 320.0));
        layout.center = QPointF(480.0, 120.0);
        layout.zoom = 1.0;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsLineItem *edge = edgeItemForId(gv->scene(), edgeId);
        QVERIFY(edge);
        QVERIFY(!edge->data(0).isValid());

        auto midpoint = edge->line().center();
        if (reverse) {
            auto *start = nodeItemForIndex(gv->scene(), 0);
            auto *compute = nodeItemForIndex(gv->scene(), 1);
            QVERIFY(start && compute);
            midpoint.setY((start->mapRectToScene(start->rect()).bottom() + compute->pos().y()) / 2);
            QVERIFY(edge->shape().contains(midpoint));
            // Sample above the stroke on the label and both wings of the
            // right-pointing arrow, without relying on the current theme.
            const auto paintedAt = [edge](const QPointF &point) {
                QImage patch(32, 32, QImage::Format_ARGB32);
                patch.fill(Qt::transparent);
                QPainter painter(&patch);
                painter.translate(QPointF(16, 16) - point);
                edge->paint(&painter, nullptr, nullptr);
                painter.end();
                return patch.pixelColor(16, 16).alpha() > 0;
            };
            QVERIFY(paintedAt(edge->line().p2() + QPointF(-9, -3)));
            QVERIFY(paintedAt(edge->line().p2() + QPointF(-9, 2)));
            QVERIFY(paintedAt(midpoint - QPointF(0, 5)));
        }
        const QPoint edgeMidVp = gv->mapFromScene(midpoint);
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, edgeMidVp);
        QCOMPARE(view.selectedEdgeIds(), QStringList{edgeId});
        QVERIFY(view.selectedSourceIndices().isEmpty());
        // Technical identifiers now belong to the explicit developer view.
        auto *developer = view.findChild<QCheckBox *>("v2DeveloperInfo");
        QVERIFY(developer && !developer->isChecked());
        developer->setChecked(true);
        QVERIFY(view.findChild<QPlainTextEdit *>(QStringLiteral("v2Properties"))
                    ->toPlainText()
                    .contains(edgeId));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 1);
        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("remove-edge"));
        // Context menu Delete Edge on an edge item.
        bool deleteEdgeMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2DeleteSelectionAction"), deleteEdgeMenuClicked);
            QContextMenuEvent edgeCtx(QContextMenuEvent::Mouse, edgeMidVp, gv->viewport()->mapToGlobal(edgeMidVp));
            QApplication::sendEvent(gv->viewport(), &edgeCtx);
        }
        QVERIFY(deleteEdgeMenuClicked);
        QCOMPARE(topoSpy.size(), 2);
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("remove-edge"));
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("edgeId")).toString(),
                 edgeId);

        // Declared channel items are metadata-only: non-selectable and non-deletable.
        QJsonObject withChannel = makeReadResult(
            sample.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray(),
            QJsonArray{},
            QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("chan-meta")},
                    {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("start")},
                                                           {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
                    {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                           {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
                },
            });
        view.openDocument(withChannel, &layout);
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();
        QGraphicsLineItem *channelLine = nullptr;
        for (QGraphicsItem *item : gv->scene()->items()) {
            if (auto *line = dynamic_cast<QGraphicsLineItem *>(item)) {
                channelLine = line;
                break;
            }
        }
        QVERIFY(channelLine != nullptr);
        QVERIFY(!(channelLine->flags() & QGraphicsItem::ItemIsSelectable));
        QVERIFY(!channelLine->data(0).isValid());
        QVERIFY(!channelLine->data(1).isValid());
        const QPoint chanMidVp = gv->mapFromScene(midpoint);
        const auto hover = [gv, chanMidVp] {
            QHelpEvent help(QEvent::ToolTip, chanMidVp, gv->viewport()->mapToGlobal(chanMidVp));
            QApplication::sendEvent(gv->viewport(), &help);
            const auto text = QToolTip::text();
            QToolTip::hideText();
            return text;
        };
        QVERIFY(channelLine->shape().isEmpty());
        QVERIFY(hover().contains("chan-meta"));
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, chanMidVp);
        QVERIFY(view.selectedEdgeIds().isEmpty());
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 2);

        // A coincident channel must not override a real edge's tip or selection.
        const auto doc = sample.value("document").toObject();
        const auto channels = withChannel.value("document").toObject().value("channels").toArray();
        view.openDocument(makeReadResult(doc.value("nodes").toArray(), doc.value("edges").toArray(), channels), &layout);
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();
        QVERIFY(hover().contains(edgeId));
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, chanMidVp);
        QCOMPARE(view.selectedEdgeIds(), QStringList{edgeId});
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 3);
        QCOMPARE(topoSpy.last().first().toJsonArray().first().toObject().value("edgeId").toString(),
                 edgeId);
    }

    void selectAllNotifiesOnceAndPreservesSelectedEdges()
    {
        BlueprintV2View view;
        view.openDocument(makeSampleReadResult());
        auto *scene = view.graphicsView()->scene();
        for (auto *item : scene->items()) {
            if (item->data(1).toString() == QStringLiteral("e-start-compute"))
                item->setSelected(true);
        }
        QCOMPARE(view.selectedEdgeIds(), QStringList{"e-start-compute"});
        QSignalSpy changed(&view, &BlueprintV2View::selectionChanged);
        QSignalSpy sceneChanged(scene, &QGraphicsScene::selectionChanged);
        view.selectAllNodes();
        QCOMPARE(view.selectedSourceIndices(), QVector<int>({0, 1, 2, 3}));
        QCOMPARE(view.selectedEdgeIds(), QStringList{"e-start-compute"});
        QCOMPARE(changed.size(), 1);
        QCOMPARE(sceneChanged.size(), 1);
        view.selectAllNodes();
        QCOMPARE(changed.size(), 1);
        view.clearDocument();
        view.selectAllNodes();
        QVERIFY(view.selectedSourceIndices().isEmpty());
    }

    void groupDragPublishesOnlyTheFinalPositionsPerMove()
    {
        BlueprintV2View view;
        view.resize(1300, 780);
        view.show();
        view.setGridSnapEnabled(false);
        view.openDocument(makeSampleReadResult());
        QCoreApplication::processEvents();
        view.selectAllNodes();
        const auto before = view.exportLayout().positions;
        auto *canvas = view.graphicsView();
        const auto *anchor = nodeItemForIndex(canvas->scene(), 0);
        QVERIFY(anchor);
        const auto start = canvas->mapFromScene(anchor->mapToScene(80, 15));
        const auto finish = start + QPoint(28, 22);
        QVERIFY(canvas->viewport()->rect().contains(start));
        QTest::mousePress(canvas->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QSignalSpy changes(&view, &BlueprintV2View::layoutChanged);
        sendHeldMouseMove(canvas, finish, Qt::LeftButton);
        QTest::mouseRelease(canvas->viewport(), Qt::LeftButton, Qt::NoModifier, finish);
        const auto after = view.exportLayout().positions;
        const auto delta = after.value("start") - before.value("start");
        QVERIFY(!delta.isNull());
        for (auto it = before.cbegin(); it != before.cend(); ++it)
            QCOMPARE(after.value(it.key()), it.value() + delta);
        QCOMPARE(changes.size(), 1);
    }

    void longDeletionConfirmationListsEveryWireAndDefaultsToCancel()
    {
        BlueprintV2View view;
        view.resize(1100, 700);
        view.show();
        const auto doc = makeSampleReadResult()["document"].toObject();
        QJsonArray edges;
        for (int i = 0; i < 60; ++i) {
            auto edge = doc["edges"].toArray().at(0).toObject();
            edge["id"] = QStringLiteral("wire-%1").arg(i);
            edges.append(edge);
        }
        view.openDocument(makeReadResult(doc["nodes"].toArray(), edges));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false);
        view.selectAllNodes();
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        QString details;
        bool cancelDefault = false;
        QTimer::singleShot(0, &view, [&] {
            auto *box = view.findChild<QMessageBox *>("v2DeleteIncidentEdgesDialog");
            if (!box) return;
            details = box->detailedText();
            cancelDefault = box->defaultButton() == box->button(QMessageBox::Cancel);
            box->reject();
        });
        QTest::keyClick(view.graphicsView(), Qt::Key_Delete);
        QVERIFY(cancelDefault);
        QVERIFY(requests.isEmpty());
        QCOMPARE(details.count("wire-"), 60);
        QVERIFY(details.contains("wire-59 (start.flow-out"));
    }

    void largeSelectionUsesOneExplicitRemovalCommand()
    {
        BlueprintV2View view;
        view.resize(1280, 760);
        view.show();
        QJsonArray nodes;
        const auto prototype = makeSampleReadResult()["nodes"].toArray().at(1).toObject()["data"].toObject();
        for (int i = 0; i < 300; ++i) {
            auto node = prototype;
            node["id"] = QString("n%1").arg(i);
            nodes.append(node);
        }
        view.openDocument(makeReadResult(nodes, {}));
        view.setEditorCatalog(makeSampleCatalog(), "main");
        view.setEditorState(true, false, false);
        QCoreApplication::processEvents();
        view.selectAllNodes();
        QCOMPARE(view.selectedSourceIndices().size(), 300);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        view.graphicsView()->setFocus();
        QTest::keyClick(view.graphicsView(), Qt::Key_Delete);
        QCOMPARE(requests.size(), 1);
        const auto edits = requests.first().at(0).toJsonArray();
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.first().toObject()["kind"].toString(), QStringLiteral("remove-selection"));
        const auto items = edits.first().toObject()["items"].toArray();
        QCOMPARE(items.size(), 300);
        for (int i = 0; i < items.size(); ++i) {
            const auto entry = items.at(i).toObject();
            QCOMPARE(entry["nodeId"].toString(), QString("n%1").arg(i));
            QCOMPARE(entry["kind"].toString(), QStringLiteral("remove-node"));
            QCOMPARE(entry["edgeIds"].toArray().size(), 0);
        }
        // The signal only requests a preview. Never remove nodes optimistically.
        QCOMPARE(view.exportLayout().positions.size(), 300);
    }

    void marqueeMultiDeleteWithExplicitIncidentEdgeConfirmation()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject sample = makeSampleReadResult();
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), QPointF(0.0, 0.0));
        layout.positions.insert(QStringLiteral("compute"), QPointF(420.0, 0.0));
        layout.positions.insert(QStringLiteral("result"), QPointF(840.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(0.0, 380.0));
        layout.center = QPointF(500.0, 180.0);
        layout.zoom = 0.8;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsRectItem *computeNode = nodeItemForIndex(gv->scene(), 1);
        QGraphicsRectItem *resultNode = nodeItemForIndex(gv->scene(), 2);
        QGraphicsRectItem *isolatedNode = nodeItemForIndex(gv->scene(), 3);
        QVERIFY(computeNode && resultNode && isolatedNode);

        // Marquee-select compute & result with Ctrl + Left Drag.
        const QRectF band = computeNode->sceneBoundingRect().united(resultNode->sceneBoundingRect());
        const QPoint startVp = gv->mapFromScene(band.topLeft() - QPointF(24.0, 24.0));
        const QPoint endVp = gv->mapFromScene(band.bottomRight() + QPointF(24.0, 24.0));
        gv->scene()->clearSelection();
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::ControlModifier, startVp);
        sendHeldMouseMove(gv, endVp, Qt::LeftButton, Qt::ControlModifier);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::ControlModifier, endVp);
        QCOMPARE(view.selectedSourceIndices(), QVector<int>({1, 2}));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        gv->setFocus();

        // First attempt: user cancels the explicit incident-edge confirmation -> nothing emitted.
        QString dialogObjName;
        QString dialogInfoText;
        {
            ConfirmDialogDriver cancelDriver(false, dialogObjName, dialogInfoText);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(dialogObjName, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-start-compute")));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-compute-result")));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-msg")));
        QCOMPARE(topoSpy.size(), 0);

        // Second attempt: user confirms -> exact ordered remove-node edits emitted.
        QString confirmObjName;
        QString confirmInfoText;
        {
            ConfirmDialogDriver acceptDriver(true, confirmObjName, confirmInfoText);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(confirmObjName, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QCOMPARE(topoSpy.size(), 1);
        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 2);
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("compute"));
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("edgeIds")).toArray().size(), 3);
        QCOMPARE(edits.at(1).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("result"));
        QCOMPARE(edits.at(1).toObject().value(QStringLiteral("edgeIds")).toArray().size(), 0);

        // Deleting an isolated node (0 incident edges) needs no confirmation dialog.
        gv->scene()->clearSelection();
        isolatedNode->setSelected(true);
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 2);
        const QJsonArray isolatedEdits = topoSpy.at(1).at(0).toJsonArray();
        QCOMPARE(isolatedEdits.size(), 1);
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("isolated"));
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("edgeIds")).toArray(), QJsonArray{});
    }

    void mixedDeletionConfirmsExactlyTheRequestedEdges()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        view.openDocument(makeSampleReadResult());
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        auto *gv = view.graphicsView();
        auto *start = nodeItemForIndex(gv->scene(), 0);
        auto *isolated = nodeItemForIndex(gv->scene(), 3);
        auto *connected = edgeItemForId(gv->scene(), "e-start-compute");
        auto *separate = edgeItemForId(gv->scene(), "e-compute-result");
        QVERIFY(start && isolated && connected && separate);
        gv->scene()->clearSelection();
        start->setSelected(true);
        connected->setSelected(true); // Already removed with the selected node.
        separate->setSelected(true);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        QString name, prompt;
        {
            ConfirmDialogDriver cancel(false, name, prompt);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(name, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QVERIFY(prompt.contains("selected nodes (1) and all listed edges (2)"));
        QVERIFY(prompt.contains("Connected to selected nodes (1)\n• e-start-compute (start.flow-out → compute.flow-in)"));
        QVERIFY(prompt.contains("Selected separately (1)\n• e-compute-result (compute.flow-out → result.flow-in)"));
        QCOMPARE(prompt.count("e-start-compute"), 1);
        QCOMPARE(prompt.count("e-compute-result"), 1);
        QVERIFY(!prompt.contains("e-msg"));
        QVERIFY(requests.isEmpty());

        QString confirmed;
        {
            ConfirmDialogDriver accept(true, name, confirmed);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(confirmed, prompt);
        QCOMPARE(requests.size(), 1);
        const auto removeSeparate = BlueprintV2CanvasHelpers::makeRemoveEdgeEdit("e-compute-result");
        const QJsonArray expected{
            removeSeparate, BlueprintV2CanvasHelpers::makeRemoveNodeEdit("start", {"e-start-compute"})};
        QCOMPARE(requests.takeFirst().first().toJsonArray(), expected);

        // A node without incident edges still needs confirmation when another edge is selected.
        gv->scene()->clearSelection();
        isolated->setSelected(true);
        separate->setSelected(true);
        prompt.clear();
        {
            ConfirmDialogDriver accept(true, name, prompt);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QVERIFY(prompt.contains("selected nodes (1) and all listed edges (1)"));
        QVERIFY(prompt.contains("Selected separately (1)\n• e-compute-result"));
        QVERIFY(!prompt.contains("e-start-compute"));
        QCOMPARE(requests.size(), 1);
        const QJsonArray isolatedExpected{
            removeSeparate, BlueprintV2CanvasHelpers::makeRemoveNodeEdit("isolated", {})};
        QCOMPARE(requests.takeFirst().first().toJsonArray(), isolatedExpected);
    }

    void spacePanRestoresCursorOnReleaseAndFocusLoss()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        view.openDocument(makeSampleReadResult());
        auto *gv = view.graphicsView();
        auto *viewport = gv->viewport();
        gv->setFocus();
        QTRY_VERIFY(gv->hasFocus());
        const auto idle = viewport->cursor().shape();
        QTest::keyPress(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), Qt::OpenHandCursor);
        gv->clearFocus();
        QVERIFY(!gv->hasFocus());
        QCOMPARE(viewport->cursor().shape(), idle);
        QTest::keyRelease(gv, Qt::Key_Space);

        gv->setFocus();
        QTest::keyPress(gv, Qt::Key_Space);
        const QPoint start = viewport->rect().center();
        const QPoint end = start + QPoint(QApplication::startDragDistance() + 20, 0);
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, start);
        sendHeldMouseMove(gv, end, Qt::LeftButton);
        QCOMPARE(viewport->cursor().shape(), Qt::ClosedHandCursor);
        gv->clearFocus();
        QCOMPARE(viewport->cursor().shape(), idle);
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, end);
        QTest::keyRelease(gv, Qt::Key_Space);

        gv->setFocus();
        QTest::keyPress(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), Qt::OpenHandCursor);
        QTest::keyRelease(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), idle);
    }

    void undoRedoShortcutsButtonsContextMenuAndPropertiesSignal()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        view.openDocument(makeSampleReadResult());
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, true, false, QStringLiteral("Sample core diagnostic error"));
        QCoreApplication::processEvents();

        auto *errorLabel = view.findChild<QLabel *>(QStringLiteral("v2EditorError"));
        auto *undoBtn = view.findChild<QPushButton *>(QStringLiteral("v2UndoButton"));
        auto *redoBtn = view.findChild<QPushButton *>(QStringLiteral("v2RedoButton"));
        auto *editValuesBtn = view.findChild<QPushButton *>(QStringLiteral("v2EditValuesButton"));
        QVERIFY(errorLabel && errorLabel->isVisible());
        QCOMPARE(errorLabel->text(), QStringLiteral("Sample core diagnostic error"));
        QVERIFY(undoBtn && undoBtn->isEnabled());
        QVERIFY(redoBtn && !redoBtn->isEnabled());
        QVERIFY(editValuesBtn && editValuesBtn->isEnabled());
        QVERIFY(!view.findChild<QPushButton *>("v2EditPropertiesButton"));

        QSignalSpy undoSpy(&view, &BlueprintV2View::undoRequested);
        QSignalSpy redoSpy(&view, &BlueprintV2View::redoRequested);
        QSignalSpy propsSpy(&view, &BlueprintV2View::editPropertiesRequested);

        // Button & shortcut undo.
        undoBtn->click();
        QCOMPARE(undoSpy.size(), 1);

        QGraphicsView *gv = view.graphicsView();
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(undoSpy.size(), 2);

        // Redo disabled -> Ctrl+Y / Ctrl+Shift+Z do not emit.
        QTest::keyClick(gv, Qt::Key_Y, Qt::ControlModifier);
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(redoSpy.size(), 0);

        // Enable redo and clear error.
        view.setEditorState(true, false, true, {});
        QVERIFY(!errorLabel->isVisible());
        QVERIFY(!undoBtn->isEnabled());
        QVERIFY(redoBtn->isEnabled());

        redoBtn->click();
        QTest::keyClick(gv, Qt::Key_Y, Qt::ControlModifier);
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(redoSpy.size(), 3);

        // Context menu redo on empty canvas.
        bool redoMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2RedoAction"), redoMenuClicked);
            QContextMenuEvent ctxEvent(QContextMenuEvent::Mouse, QPoint(5, 5), gv->viewport()->mapToGlobal(QPoint(5, 5)));
            QApplication::sendEvent(gv->viewport(), &ctxEvent);
        }
        QVERIFY(redoMenuClicked);
        QCOMPARE(redoSpy.size(), 4);

        // All three gestures share the same properties action.
        editValuesBtn->click();
        QCOMPARE(propsSpy.size(), 1);

        QGraphicsRectItem *node0 = nodeItemForIndex(gv->scene(), 0);
        QVERIFY(node0);
        const QPoint node0CenterVp = gv->mapFromScene(node0->sceneBoundingRect().center());
        QTest::mouseDClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, node0CenterVp);
        QCOMPARE(view.selectedSourceIndex(), 0);
        QCOMPARE(propsSpy.size(), 2);

        bool propsMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2EditPropertiesAction"), propsMenuClicked);
            QContextMenuEvent nodeCtx(QContextMenuEvent::Mouse, node0CenterVp, gv->viewport()->mapToGlobal(node0CenterVp));
            QApplication::sendEvent(gv->viewport(), &nodeCtx);
        }
        QVERIFY(propsMenuClicked);
        QCOMPARE(propsSpy.size(), 3);
    }

    void layoutPersistenceAcrossDeleteUndoAndThemeSwitch()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject full = makeSampleReadResult();
        BlueprintV2Layout initialLayout;
        initialLayout.positions.insert(QStringLiteral("start"), QPointF(48.0, 72.0));
        initialLayout.positions.insert(QStringLiteral("compute"), QPointF(480.0, 96.0));
        initialLayout.positions.insert(QStringLiteral("result"), QPointF(912.0, 144.0));
        initialLayout.positions.insert(QStringLiteral("isolated"), QPointF(192.0, 384.0));
        initialLayout.center = QPointF(480.0, 200.0);
        initialLayout.zoom = 1.0;

        view.openDocument(full, &initialLayout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, true, false, {});
        QCoreApplication::processEvents();

        // Simulate deleting "compute" (index 1): "result" shifts from index 2 -> 1,
        // and MUST stay at (912, 144) instead of jumping to compute's old (480, 96)!
        QJsonArray withoutCompute;
        const QJsonArray allDocNodes = full.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray();
        for (int i = 0; i < allDocNodes.size(); ++i) {
            if (i != 1) {
                withoutCompute.append(allDocNodes.at(i));
            }
        }
        view.setReply(makeReadResult(withoutCompute, QJsonArray{}));
        QCoreApplication::processEvents();

        QVERIFY(pointsNear(view.nodePosition(0), QPointF(48.0, 72.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(1), QPointF(912.0, 144.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(2), QPointF(192.0, 384.0), 0.5));
        QVERIFY(!view.exportLayout().positions.contains(QStringLiteral("compute")));

        // Simulate Undo restoring "compute": it must return to its exact previous position (480, 96)!
        view.setReply(full);
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(view.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(2), QPointF(912.0, 144.0), 0.5));

        // Save layout via BlueprintV2LayoutStore and reload in a fresh view.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString blueprintFile = dir.filePath(QStringLiteral("blueprint.json"));
        {
            QFile file(blueprintFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{}");
        }
        BlueprintV2LayoutStore store;
        BlueprintV2Layout loaded;
        bool found = false;
        QString error;
        QVERIFY2(store.open(blueprintFile, loaded, found, error), qPrintable(error));
        QVERIFY(!found);
        const BlueprintV2Layout exported = view.exportLayout();
        QVERIFY2(store.save(exported, error), qPrintable(error));

        BlueprintV2LayoutStore reopenStore;
        QVERIFY2(reopenStore.open(blueprintFile, loaded, found, error), qPrintable(error));
        QVERIFY(found);

        BlueprintV2View reopened;
        reopened.resize(1200, 760);
        reopened.show();
        reopened.openDocument(full, &loaded);
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QVERIFY(pointsNear(reopened.nodePosition(2), QPointF(912.0, 144.0), 0.5));

        // Theme switch (Dark <-> Light) and LanguageChange preserve positions cleanly.
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Dark);
        reopened.refreshPresentation();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QEvent langEvent(QEvent::LanguageChange);
        QApplication::sendEvent(&reopened, &langEvent);
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
        reopened.refreshPresentation();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
    }
};

QTEST_MAIN(BlueprintV2CanvasTest)
#include "tst_blueprint_v2_canvas.moc"
