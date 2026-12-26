// Manual, isolated benchmark. See doc/p2f-9.md for inputs and measurement boundaries.
#include "app/blueprint_v2_canvas_helpers.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_view.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMap>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QJsonDocument>
#include <QLineEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#elif defined(Q_OS_UNIX)
#include <sys/resource.h>
#endif

namespace {

double lastRouteMs = -1;
QtMessageHandler originalLog = nullptr;

void logTiming(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (qstrcmp(context.category, "blueprint.canvas.routing") == 0 && message.contains(" ns ")) {
        lastRouteMs = message.section(' ', -1).toLongLong() / 1.0e6;
    } else if (originalLog) {
        originalLog(type, context, message);
    }
}

void check(bool ok, const QString &what)
{
    if (!ok)
        throw std::runtime_error(what.toStdString());
}

QByteArray readBytes(const QString &path)
{
    QFile f(path);
    check(f.open(QIODevice::ReadOnly), f.errorString());
    return f.readAll();
}

double peakMiB()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS info{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof(info)))
        return double(info.PeakWorkingSetSize) / (1024 * 1024);
#elif defined(Q_OS_UNIX)
    rusage info{};
    if (getrusage(RUSAGE_SELF, &info) == 0) {
#ifdef Q_OS_MACOS
        return double(info.ru_maxrss) / (1024 * 1024);
#else
        return double(info.ru_maxrss) / 1024;
#endif
    }
#endif
    return -1;
}

QString nodeId(int n)
{
    return QStringLiteral("component-%1").arg(n, 4, 10, QLatin1Char('0'));
}

// The exact same topology is used for both layouts. Every pair also carries two
// data wires. Keep the control path linear and each input singly connected.
QJsonObject project(const QJsonObject &registry, int count)
{
    QHash<QString, QJsonObject> defs;
    for (const auto &descriptor : registry["descriptors"].toArray()) {
        for (const auto &node : descriptor.toObject()["nodeDefinitions"].toArray())
            defs.insert(node.toObject()["typeId"].toString(), node.toObject());
    }
    QJsonArray nodes, edges;
    const auto connectPair = [&](int i, const QString &name) {
        const QJsonObject from{{"nodeId", nodeId(i-1)}, {"portId", name + "-out"}};
        const QJsonObject to{{"nodeId", nodeId(i)}, {"portId", name + "-in"}};
        edges.append(QJsonObject{{"id", name + QString::number(i)}, {"kind", name == "flow" ? "control" : "data"},
                                 {"source", from}, {"target", to}});
    };
    for (int i = 0; i < count; ++i) {
        const bool paired = i > 0 && i < count - 1;
        QString type = i == 0 ? "start" : i == count - 1 ? "end" : i % 2 ? "logic-module" : "ui-page";
        type.prepend("org.blueprint.qt/");
        const auto def = defs.value(type);
        check(!def.isEmpty(), "Node definition not found: " + type);
        QJsonObject properties{{"name", nodeId(i)}};
        if (paired)
            properties["description"] = "Pass the current value and its status.";
        QJsonArray ports;
        for (const auto &raw : def["ports"].toArray()) {
            auto port = raw.toObject();
            port.remove("maxConnections");
            port.remove("minConnections");
            ports.append(port);
        }
        nodes.append(QJsonObject{{"id", nodeId(i)}, {"typeId", type}, {"unitId", "main"},
                                 {"nodeDefinitionVersion", def["nodeDefinitionVersion"]},
                                 {"properties", properties}, {"ports", ports}});
        if (i) connectPair(i, "flow");
        if (paired && i % 2 == 0) {
            connectPair(i, "message");
            connectPair(i, "count");
        }
    }
    const QJsonObject unit{{"id", "main"}, {"targetId", "org.blueprint.qt/widgets"},
                           {"pluginId", "org.blueprint.qt"}, {"settings", QJsonObject{}}};
    return {{"schemaVersion", 2}, {"projectId", "large-graph"}, {"projectName", "Benchmark"},
            {"pluginLocks", registry["trustedLocks"]}, {"units", QJsonArray{unit}},
            {"nodes", nodes}, {"edges", edges}, {"channels", QJsonArray{}},
            {"driverBindings", QJsonArray{}}, {"extensions", QJsonObject{}}};
}

BlueprintV2Layout layout(int count, bool crossing)
{
    BlueprintV2Layout saved;
    for (int i = 0; i < count; ++i) {
        // Crossing case: permute rows inside alternating column groups. Ends
        // of rows wrap back across nine intervening card columns.
        const int col = i % 10;
        int row = i / 10;
        if (crossing && col % 2)
            row = row / 5 * 5 + 4 - row % 5;
        saved.positions.insert(nodeId(i), QPointF(col * 480, row * 336));
    }
    saved.center = saved.positions.value(nodeId(1)) + QPointF(160, 88);
    saved.zoom = 1.0;
    return saved;
}

template<typename Action>
double timed(Action action)
{
    QElapsedTimer t;
    t.start();
    action();
    return double(t.nsecsElapsed()) / 1.0e6;
}

template<typename Action>
double median(int samples, Action action)
{
    QVector<double> durations;
    for (int i = 0; i < samples; ++i)
        durations.append(timed([&] { action(i); }));
    std::sort(durations.begin(), durations.end());
    return durations.at(samples / 2);
}

QJsonObject finish(QSignalSpy &spy, const QString &expected)
{
    check(!spy.isEmpty() || spy.wait(120000), "Reader timed out");
    const auto args = spy.takeFirst();
    const auto reply = args[0].toJsonObject();
    const auto result = reply["result"].toObject();
    check(result["status"] == expected,
          expected + ": " + args[1].toString() + " " + QString::fromUtf8(QJsonDocument(result).toJson().left(400)));
    return reply;
}

void paint(QGraphicsView *graphics)
{
    QApplication::processEvents();
    graphics->viewport()->repaint();
}

QJsonObject measure(int count, bool crossing)
{
    const auto registry = QJsonDocument::fromJson(readBytes(V2_EDITOR_TRUST_FILE)).object();
    QTemporaryDir dir;
    check(dir.isValid(), "Cannot create a temporary project");
    const auto path = dir.filePath("blueprint.json");
    auto document = project(registry, count);
    const int edgeCount = document["edges"].toArray().size();
    const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    QFile file(path);
    check(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size(), file.errorString());
    file.close();
    QJsonObject metrics{{"nodes", count}, {"edges", edgeCount}, {"layout", crossing ? "crossing" : "dense"},
                        {"qt", qVersion()}, {"platform", QApplication::platformName()}, {"inputBytes", bytes.size()}};
    BlueprintV2Reader reader;
    reader.setConfiguration(V2_NODE_EXECUTABLE, V2_READER_ENTRY); // Use the normal 15-second reader deadline.
    QSignalSpy done(&reader, &BlueprintV2Reader::finished);
    QJsonObject loaded, saved;
    metrics["readerLoadMs"] = timed([&] {
        reader.load(dir.path(), registry);
        loaded = finish(done, "loaded");
    });
    const QJsonArray edits{QJsonObject{{"kind", "project-name"}, {"value", "Saved benchmark"}}};
    metrics["readerSaveMs"] = timed([&] {
        reader.save(dir.path(), loaded["readResult"].toObject()["sourceText"].toString(),
                    loaded["result"].toObject()["sha256"].toString(), edits, registry);
        saved = finish(done, "saved");
    });
    document["projectName"] = "Saved benchmark";
    check(QJsonDocument::fromJson(readBytes(path)).object() == document, "Round-trip mismatch");
    const auto reply = saved["readResult"].toObject();
    check(reply["nodes"].toArray().size() == count, "Node count mismatch");
    BlueprintV2View view;
    view.resize(1280, 760);
    view.show();
    auto *graphics = view.graphicsView();
    paint(graphics);
    const auto positions = layout(count, crossing);
    metrics["sceneOpenMs"] = timed([&] {
        view.openDocument(reply, &positions);
        view.setEditorState(true, false, false);
        paint(graphics);
    });
    check(view.exportLayout().positions == positions.positions, "Position mismatch");
    QGraphicsItem *target = nullptr;
    metrics["openRouteMs"] = lastRouteMs;
    const auto checkPaths = [&] {
        QMap<QString, QPainterPath> shapes;
        int wires = 0;
        for (auto *item : graphics->scene()->items()) {
            if (item->data(0).isValid() && item->data(0).toInt() == 1)
                target = item;
            if (dynamic_cast<QGraphicsLineItem *>(item) && !item->data(1).toString().isEmpty()) {
                ++wires;
                shapes.insert(item->data(1).toString(), item->shape());
                check(!item->shape().isEmpty(), "Blocked wire: " + item->data(1).toString());
            }
        }
        check(wires == edgeCount && shapes.size() == edgeCount && target, "Scene missing edges or target");
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (auto it = shapes.cbegin(); it != shapes.cend(); ++it) {
            QByteArray data;
            QDataStream stream(&data, QIODevice::WriteOnly);
            stream << it.key() << it.value();
            hash.addData(data);
        }
        return QString::fromLatin1(hash.result().toHex());
    };
    metrics["initialWires"] = checkPaths();

    // Position changes outside a drag route synchronously. Measure this user
    // visible cost, not just the time spent in the path search routine.
    const auto initialPosition = target->pos();
    metrics["moveRouteMs"] = median(3, [&](int i) {
        target->setPos(initialPosition + QPointF((i % 2) ? 0 : 12, 8));
    });
    metrics["movedWires"] = checkPaths();
    paint(graphics);
    metrics["dragMs"] = median(3, [&](int i) {
        const QPoint pos = graphics->mapFromScene(target->scenePos() + QPointF(90, 20));
        const QPoint end = pos + QPoint(i % 2 ? -26 : 26, 12);
        check(graphics->viewport()->rect().contains(pos), "Target out of view");
        const auto old = target->pos();
        QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, pos);
        QMouseEvent move(QEvent::MouseMove, QPointF(end), QPointF(graphics->viewport()->mapToGlobal(end)),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(graphics->viewport(), &move);
        QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, end);
        paint(graphics);
        check(target->pos() != old, "Drag did not move the card");
    });
    metrics["draggedWires"] = checkPaths();
    const auto center = view.viewportCenter();
    metrics["panMs"] = median(7, [&](int i) {
        view.setViewportState(center + QPointF(32 * (i + 1), 15 * (i + 1)), 1.0);
        paint(graphics);
    });
    check(view.viewportCenter() != center, "Pan did not change the viewport");
    metrics["zoomMs"] = median(7, [&](int i) {
        view.setViewportState(center, 1.0 + .05 * (i + 1));
        paint(graphics);
    });
    check(view.viewportZoom() > 1, "Zoom did not change");
    auto *find = view.findChild<QToolButton *>("v2FindNodeButton");
    auto *query = view.findChild<QLineEdit *>("v2FindNodeEdit");
    check(find && query, "Search unavailable");
    find->click();
    metrics["findMs"] = median(5, [&](int i) {
        query->setText(nodeId(count - i - 1));
        paint(graphics);
        check(view.selectedSourceIndex() == count - i - 1, "Wrong search result");
    });
    find->click();
    metrics["selectMs"] = timed([&] {
        view.selectAllNodes();
        paint(graphics);
    });
    const auto selected = view.selectedSourceIndices();
    check(selected.size() == count, "Selection is incomplete");
    const int batch = count / 5;
    BlueprintV2DeletePlan plan;
    metrics["deletePlanMs"] = median(3, [&](int) {
        plan = BlueprintV2CanvasHelpers::buildDeletePlan(reply, selected.mid(1, batch), {});
    });
    check(plan.deletedNodeIds.size() == batch, "Delete plan is incomplete");
    metrics["deleteCount"] = batch;
    QJsonObject deletion;
    metrics["deletePreviewMs"] = timed([&] {
        reader.preview(reply["sourceText"].toString(), plan.edits, registry);
        deletion = finish(done, "prepared")["readResult"].toObject();
    });
    check(deletion["nodes"].toArray().size() == count - batch, "Delete preview is incomplete");
    metrics["deleteRefreshMs"] = timed([&] {
        view.setReply(deletion);
        paint(graphics);
    });
    check(view.exportLayout().positions.size() == count - batch, "Wrong nodes after deleting");
    check(QJsonDocument::fromJson(readBytes(path)).object() == document, "Preview modified project");
    metrics["peakWorkingSetMiB"] = peakMiB();
    return metrics;
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QLoggingCategory::setFilterRules("blueprint.canvas.routing.debug=true");
    originalLog = qInstallMessageHandler(logTiming);
    try {
        const auto args = app.arguments();
        const int count = args.value(1).toInt();
        const auto mode = args.value(2);
        check((count == 100 || count == 500 || count == 1000) && (mode == "dense" || mode == "crossing"),
              "Usage: benchmark_blueprint_v2 <100|500|1000> <dense|crossing>");
        const auto result = measure(count, mode == "crossing");
        puts(QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
        return 0;
    } catch (const std::exception &error) {
        fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
