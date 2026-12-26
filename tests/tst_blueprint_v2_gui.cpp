#include "app/main_window.h"
#include "workspace/runtime_launcher.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_edit_dialog.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_view.h"
#include "app/workspace_browser_widget.h"
#include <QStatusBar>
#include "ai/ai_client.h"
#include "app/candidate_review_dialog.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "workspace/build_service.h"
#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFile>
#include <QTemporaryDir>
#include <QDir>
#include <QAction>
#include <QPlainTextEdit>
#include <QGraphicsView>
#include <QGraphicsItem>
#include <QTimer>
#include <QMessageBox>
#include <QPushButton>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QSettings>
#include <QScopeGuard>
#include <QPointer>
#include <QDirIterator>
#include <QDockWidget>
#include <QUrl>
#include <QGraphicsTextItem>
#include <QClipboard>
#include <QWheelEvent>
#include <QDialogButtonBox>
#include <QProcess>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QFileInfo>
#include <QGraphicsScene>
#include <QGraphicsRectItem>
#include <QGraphicsLineItem>
#include <QLineF>
#include <QMouseEvent>
#include <QHash>
#include <QStringList>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QListWidget>
#include <functional>
#include <cmath>

namespace {
QByteArray read(const QString &path) { QFile file(path); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); }
void write(const QString &path, const QByteArray &bytes) { QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); QCOMPARE(file.write(bytes), bytes.size()); }
QString fixture(const char *name) { return QDir(QStringLiteral(V2_FIXTURE_DIR)).filePath(QString::fromUtf8(name)); }
void configure(MainWindow &w) { w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY)); }
void editProjectName(MainWindow &w,const QString &name) {
    QTimer::singleShot(0,&w,[&w,name]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QVERIFY(dialog);dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText(name);dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});
    auto *button=w.findChild<QPushButton *>("v2EditValuesButton");QVERIFY(button);QVERIFY(button->isEnabled());button->click();
}
QByteArray malformedSuccessScript(const QJsonObject &base,const QByteArray &mutation) {
    return "const base="+QJsonDocument(base).toJson(QJsonDocument::Compact)+
      ";let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>{const r=JSON.parse(s);const read=base.readResult;const status={load:'loaded',preview:'prepared',save:'saved'}[r.operation];let reply={protocolVersion:2,requestId:r.requestId,operation:r.operation,canGenerate:false,writable:true,readResult:structuredClone(read),editTargets:base.editTargets,result:{status,canGenerate:false,readResult:structuredClone(read),sha256:base.result.sha256,writeState:'verified',sourceText:read.sourceText,diagnostics:read.diagnostics}};"+
      mutation+"process.stdout.write(JSON.stringify(reply));});";
}
QJsonObject blueprint() { return QJsonDocument::fromJson(read(fixture("blueprint.json"))).object(); }
QString bundle(QTemporaryDir &temporary) {
    const QString path = temporary.filePath("信任.json");
    // Independent fixture pins, deliberately not derived from blueprint pluginLocks.
    QJsonArray pins{
      QJsonObject{{"pluginId","org.example.pipeline"},{"package","pipeline-plugin"},{"version","1.2.0"},{"sha256",QString(64,'a')},{"pluginApiVersion","1.0-draft"}},
      QJsonObject{{"pluginId","org.example.math"},{"package","math-plugin"},{"version","2.0.0"},{"sha256",QString(64,'b')},{"pluginApiVersion","1.0-draft"}}};
    QFile file(path); if (!file.open(QIODevice::WriteOnly)) return {};
    file.write(QJsonDocument(QJsonObject{{"descriptors", QJsonDocument::fromJson(read(fixture("descriptors.json"))).array()},{"trustedLocks",pins}}).toJson()); return path;
}
QMap<QString,QByteArray> files(const QString &path) {
    QMap<QString,QByteArray> result; QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while(it.hasNext()) { auto p=it.next(); result[QDir(path).relativeFilePath(p)]=read(p); } return result;
}
class Answers {
public:
    explicit Answers(QVector<QMessageBox::ButtonRole> values) : answers(std::move(values)) {
        timer.setInterval(10); QObject::connect(&timer,&QTimer::timeout,[this] {
          auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); if (!box || last==box) return;
          last=box; ++count; auto role=next<answers.size()?answers[next++]:QMessageBox::RejectRole;
          for(auto *button:box->buttons()) if(box->buttonRole(button)==role) {button->click();return;} box->reject();
        }); timer.start();
    }
    int count=0;
private:
    QVector<QMessageBox::ButtonRole> answers; qsizetype next=0; QPointer<QMessageBox> last; QTimer timer;
};

// Single source of truth: the store resolves the external layout path, so the tests never
// maintain an independent hash of the canonicalization scheme.
QString v2LayoutFilePathFor(const QString &blueprintFile) {
    return BlueprintV2LayoutStore::pathForBlueprint(blueprintFile);
}
bool v2PointsNear(const QPointF &lhs, const QPointF &rhs, double epsilon = 1e-6) {
    return qAbs(lhs.x() - rhs.x()) <= epsilon && qAbs(lhs.y() - rhs.y()) <= epsilon;
}
bool v2OnGrid(qreal value) {
    const qreal step = BlueprintV2View::GridStep;
    return qAbs(value - std::round(value / step) * step) <= 1e-6;
}
qreal v2GridFraction(qreal value) {
    const qreal step = BlueprintV2View::GridStep;
    return value - std::floor(value / step) * step;
}
QGraphicsItem *v2NodeForIndex(QGraphicsScene *scene, int sourceIndex) {
    for (QGraphicsItem *item : scene->items())
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex) return item;
    return nullptr;
}
void v2SendHeldMouseMove(QGraphicsView *view, const QPoint &position, Qt::MouseButton held,
                         Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(QEvent::MouseMove, QPointF(position), QPointF(view->viewport()->mapToGlobal(position)),
                      Qt::NoButton, held, modifiers);
    QApplication::sendEvent(view->viewport(), &event);
}
void v2SendWheel(QGraphicsView *view, int deltaY) {
    const QPoint anchor = view->viewport()->rect().center();
    QWheelEvent wheel(anchor, view->viewport()->mapToGlobal(anchor), QPoint(), QPoint(0, deltaY),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(view->viewport(), &wheel);
}
bool v2WaitFor(const std::function<bool()> &predicate, int timeoutMs = 20000) {
    QElapsedTimer elapsed; elapsed.start();
    while (!predicate() && elapsed.elapsed() < timeoutMs) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return predicate();
}
bool v2Open(MainWindow &w, const QString &directory, const QString &bundlePath = {}) {
    QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
    w.openV2Project(directory, bundlePath);
    if (!v2WaitFor([&] { return !loaded.isEmpty(); })) return false;
    return loaded.constFirst().at(0).toBool();
}
QString v2GenerationFixture(const QString &name) {
    return QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(name);
}
QString v2GenerationProject(QTemporaryDir &project) {
    const QByteArray source = read(v2GenerationFixture(QStringLiteral("blueprint.json")));
    QFile::remove(project.filePath(QStringLiteral("blueprint.json")));
    write(project.filePath(QStringLiteral("blueprint.json")), source);
    return project.path();
}
void v2SelectSourceIndex(MainWindow &w, int sourceIndex) {
    QGraphicsView *view = w.findChild<QGraphicsView *>(QStringLiteral("v2GraphicsView"));
    if (!view) return;
    view->scene()->clearSelection();
    for (QGraphicsItem *item : view->scene()->items())
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex)
            item->setSelected(true);
    QCoreApplication::processEvents();
}
// Emits the fixture's real compute/result candidate code for the compiled contract.
class V2CandidateClient : public IAiClient {
public:
    using IAiClient::IAiClient;
    QStringList *requestedNodes = nullptr;
    void generate(const AiRequest &request) override {
        const bool compute = request.prompt.contains(QStringLiteral("Module_b04a12f6483ea24a"));
        const QString nodeId = compute ? QStringLiteral("compute") : QStringLiteral("result");
        if (requestedNodes) requestedNodes->append(nodeId);
        const QString file = compute ? QStringLiteral("compute.cpp") : QStringLiteral("result.cpp");
        const QString content = QString::fromUtf8(read(v2GenerationFixture(QStringLiteral("candidates/") + file)));
        const QJsonObject response{
            {"nodeId", nodeId}, {"summary", QStringLiteral("P2B fixture candidate")},
            {"files", QJsonArray{QJsonObject{{"path", QStringLiteral("src/modules/%1/implementation/%2").arg(nodeId, file)},
                                             {"content", content}}}}};
        const auto requestId = request.requestId;
        QTimer::singleShot(0, this, [this, requestId, response] {
            emit responseReady(requestId, QJsonDocument(response).toJson(QJsonDocument::Compact));
        });
    }
};
class V2DeferredClient : public IAiClient {
public:
    using IAiClient::IAiClient;
    AiRequest request;
    void generate(const AiRequest &value) override { request = value; }
    void replyWithFixture() {
        const QString content = QString::fromUtf8(read(v2GenerationFixture(QStringLiteral("candidates/compute.cpp"))));
        const QJsonObject response{
            {"nodeId", QStringLiteral("compute")}, {"summary", QStringLiteral("late fixture candidate")},
            {"files", QJsonArray{QJsonObject{{"path", QStringLiteral("src/modules/compute/implementation/compute.cpp")},
                                             {"content", content}}}}};
        emit responseReady(request.requestId, QJsonDocument(response).toJson(QJsonDocument::Compact));
    }
};
void createBlank(MainWindow &w, const QString &directory)
{
    const auto trust = QJsonDocument::fromJson(read(v2GenerationFixture("trust.json"))).object();
    w.createV2Project(directory, "next", "Next", "org.blueprint.qt/widgets", trust);
}

bool prepareGeneration(MainWindow &w, QTemporaryDir &project, const QString &workspace)
{
    configure(w);
    if (!v2Open(w, v2GenerationProject(project), v2GenerationFixture("trust.json"))
        || !v2WaitFor([&] { return w.isV2GenerationAvailable(); })) return false;
    w.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace);
    v2SelectSourceIndex(w, 1);
    return w.findChild<QAction *>("generateSelectedNodeAction")->isEnabled();
}

struct PlanControls {
    QListWidget *nodes;
    QLabel *count;
    QPushButton *start;
    QPushButton *resume;
};

bool v2UseGenerationPlan(MainWindow &w, const std::function<void(const PlanControls &)> &interact,
                         const char *actionName = "generationPlanAction")
{
    auto *action = w.findChild<QAction *>(actionName);
    if (!action || !action->isEnabled()) return false;
    bool handled = false;
    QObject lifetime;
    QTimer::singleShot(0, &lifetime, [&] {
        QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) dialog = w.findChild<QDialog *>("generationPlanDialog");
        if (!dialog) return;
        const PlanControls ui{dialog->findChild<QListWidget *>("generationPlanNodes"),
                              dialog->findChild<QLabel *>("generationPlanCount"),
                              dialog->findChild<QPushButton *>("startGenerationPlan"),
                              dialog->findChild<QPushButton *>("resumePlannedReview")};
        if (dialog->objectName() == "generationPlanDialog" && dialog->isModal()
            && ui.nodes && ui.nodes->count() == 2 && ui.count && ui.start && ui.resume) {
            handled = true;
            interact(ui);
        }
        // Cancel the preview on a failed assertion or when no action was chosen.
        if (dialog && dialog->isVisible()) dialog->reject();
    });
    action->trigger();
    return handled && !QTest::currentTestFailed();
}

bool v2AcceptAllCandidates(MainWindow &w, bool closeReview = true) {
    auto *dialog = w.findChild<CandidateReviewDialog *>();
    if (!dialog) return false;
    auto *list = dialog->findChild<QListWidget *>(QStringLiteral("candidateFiles"));
    auto *accept = dialog->findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
    if (!list || !accept) return false;
    for (int index = 0; index < list->count(); ++index) {
        list->setCurrentRow(index);
        if (!accept->isEnabled()) return false;
        accept->click();
    }
    if (closeReview) dialog->reject();
    return true;
}
bool v2BuildAndExport(MainWindow &w, QTemporaryDir &root, QString *error) {
    const QString cmake = QStringLiteral(RUNTIME_CMAKE_COMMAND);
    const QString makeProgram = QStringLiteral(RUNTIME_MAKE_PROGRAM);
    const QString generator = QStringLiteral(RUNTIME_CMAKE_GENERATOR);
    const QString compiler = QStringLiteral(RUNTIME_CXX_COMPILER);
    const QString qtDir = QStringLiteral(RUNTIME_QT_CMAKE_DIR);
    if (cmake.isEmpty() || makeProgram.isEmpty() || compiler.isEmpty() || qtDir.isEmpty()) {
        if (error) *error = QStringLiteral("CMake toolchain or compiler is unavailable");
        return false;
    }
    const QString build = root.filePath(QStringLiteral("build"));
    const QString exported = root.filePath(QStringLiteral("exported"));
    if (!QDir().mkpath(exported)) return false;
    w.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"))->setText(build);
    w.findChild<QLineEdit *>(QStringLiteral("exportTargetEdit"))->setText(exported);
    w.setBuildToolConfiguration(cmake, {
        QStringLiteral("-G"), generator,
        QStringLiteral("-DCMAKE_MAKE_PROGRAM=") + makeProgram,
        QStringLiteral("-DCMAKE_CXX_COMPILER=") + compiler,
        QStringLiteral("-DQt6_DIR=") + qtDir,
        QStringLiteral("-DBUILD_TESTING=OFF")});
    auto *buildService = w.findChild<BuildService *>();
    auto *buildLog = w.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));
    QSignalSpy built(buildService, &BuildService::finished);
    auto *buildAction = w.findChild<QAction *>(QStringLiteral("toolbarBuildAction"));
    if (!buildAction->isEnabled()) {
        if (error) *error = buildLog ? buildLog->toPlainText() : QStringLiteral("Build is unavailable");
        return false;
    }
    buildAction->trigger();
    if (!v2WaitFor([&] { return !built.isEmpty(); }, 240000)) {
        if (error) *error = buildLog ? buildLog->toPlainText() : QStringLiteral("Build timed out");
        return false;
    }
    const auto buildResult = qvariant_cast<BuildResult>(built.constFirst().at(0));
    if (!buildResult.success) {
        if (error) *error = buildLog ? buildLog->toPlainText() : buildResult.error;
        return false;
    }
    auto *exportAction = w.findChild<QAction *>(QStringLiteral("toolbarExportAction"));
    if (!exportAction->isEnabled()) return false;
    exportAction->trigger();
    if (!QDir(exported).exists(QStringLiteral("src/runtime/workflow_controller.cpp"))) {
        if (error) *error = w.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"))->toPlainText();
        return false;
    }
    return true;
}
bool v2DragNode(MainWindow &w, int sourceIndex, const QPoint &delta) {
    BlueprintV2View *view = w.v2View();
    if (!view) return false;
    QGraphicsView *graphics = view->graphicsView();
    QGraphicsItem *item = v2NodeForIndex(graphics->scene(), sourceIndex);
    if (!item) return false;
    graphics->centerOn(item->sceneBoundingRect().center());
    QCoreApplication::processEvents();
    const QPoint start = graphics->mapFromScene(item->sceneBoundingRect().center());
    QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start);
    v2SendHeldMouseMove(graphics, start + delta, Qt::LeftButton);
    QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start + delta);
    return true;
}
QPointF v2LayoutPosition(const QString &layoutPath, const QString &id, bool *found = nullptr) {
    if (found) *found = false;
    const QJsonArray positions = QJsonDocument::fromJson(read(layoutPath)).object().value(QStringLiteral("positions")).toArray();
    for (const QJsonValue &value : positions) {
        const QJsonObject position = value.toObject();
        if (position.value(QStringLiteral("id")).toString() == id) {
            if (found) *found = true;
            return QPointF(position.value(QStringLiteral("x")).toDouble(), position.value(QStringLiteral("y")).toDouble());
        }
    }
    return QPointF();
}
// Drive the modal prompt by role and record a mismatch if its button is unavailable.
class PromptSequence {
public:
    explicit PromptSequence(QVector<QMessageBox::ButtonRole> roles, int deadlineMs = 25000)
        : m_roles(std::move(roles)) {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || box == m_last) return;
            m_last = box; ++seen;
            const auto role = m_next < m_roles.size() ? m_roles.at(m_next++) : QMessageBox::RejectRole;
            if (clickRole(box, role)) { chosen << role; return; }
            // Never silently choose a different role: record the mismatch and abort.
            chosen << QMessageBox::InvalidRole;
            box->reject();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) box->reject();
        });
        m_deadline.start(deadlineMs);
    }
    int seen = 0;
    QVector<QMessageBox::ButtonRole> chosen;
private:
    static bool clickRole(QMessageBox *box, QMessageBox::ButtonRole role) {
        for (auto *button : box->buttons())
            if (box->buttonRole(button) == role && button->isEnabled()) { button->click(); return true; }
        return false;
    }
    QVector<QMessageBox::ButtonRole> m_roles; qsizetype m_next = 0;
    QPointer<QMessageBox> m_last; QTimer m_timer, m_deadline;
};
}
class BlueprintV2GuiTest : public QObject {
 Q_OBJECT
 QTemporaryDir settingsDir;
private slots:
 void readerLoadsAndPreviewsLargeEditableLabel() {
   const QDir example(fixture("../../../examples/blueprint-v2-readonly"));
   const auto registry = QJsonDocument::fromJson(read(example.filePath("trusted-declarations.json"))).object();
   auto source = read(example.filePath("blueprint.json"));
   const QByteArray label(6 * 1024 * 1024, 'x');
   source.replace(QStringLiteral("温度").toUtf8(), label);
   QVERIFY(source.size() > label.size() && source.size() < 8 * 1024 * 1024);
   QTemporaryDir project;
   QVERIFY(project.isValid());
   write(project.filePath("blueprint.json"), source);
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(project.path(), registry);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
   {
     const auto loaded = done.takeFirst();
     QVERIFY2(loaded[1].toString().isEmpty(), qPrintable(loaded[1].toString()));
     const auto reply = loaded[0].toJsonObject();
     QCOMPARE(reply["result"].toObject()["status"].toString(), QStringLiteral("loaded"));
     QCOMPARE(reply["result"].toObject()["readResultRef"].toString(), QStringLiteral("/readResult"));
     QVERIFY(reply["writable"].toBool());
     QVERIFY(reply["readResult"].toObject()["sourceText"].toString().toUtf8() == source);
     const auto targets = reply["editTargets"].toObject()["nodes"].toArray();
     QVERIFY(!targets.isEmpty());
     const auto properties = targets.first().toObject()["properties"].toArray();
     QVERIFY(!properties.isEmpty());
     QCOMPARE(properties.first().toObject()["valueLiteral"].toString().size(), label.size() + 2);
   }
   reader.preview(QString::fromUtf8(source), {QJsonObject{{"kind","project-name"},{"value","large preview"}}}, registry);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
   const auto prepared = done.takeFirst();
   QVERIFY2(prepared[1].toString().isEmpty(), qPrintable(prepared[1].toString()));
   const auto reply = prepared[0].toJsonObject();
   QCOMPARE(reply["result"].toObject()["status"].toString(), QStringLiteral("prepared"));
   QCOMPARE(reply["readResult"].toObject()["document"].toObject()["projectName"].toString(), QStringLiteral("large preview"));
   QVERIFY(read(project.filePath("blueprint.json")) == source);
 }
 void readerReportsDeepExtensionAsCorrelatedFailure() {
   QTemporaryDir project;
   QVERIFY(project.isValid());
   auto source = QJsonDocument(blueprint()).toJson(QJsonDocument::Compact);
   source.chop(1);
   source += ",\"extensions\":{\"deep\":" + QByteArray(10000, '[') + "{\"value\":\"original\"}" + QByteArray(10000, ']') + "}}";
   write(project.filePath("blueprint.json"), source);
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(project.path(), {{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}});
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
   const auto args = done.takeFirst();
   QVERIFY2(args[1].toString().isEmpty(), qPrintable(args[1].toString()));
   QCOMPARE(args[2].value<BlueprintV2TransportOutcome>(), BlueprintV2TransportOutcome::Reply);
   const auto result = args[0].toJsonObject()["result"].toObject();
   QCOMPARE(result["status"].toString(), QStringLiteral("failed"));
   QCOMPARE(result["code"].toString(), QStringLiteral("REPLY_SERIALIZATION_FAILED"));
   QCOMPARE(result["writeState"].toString(), QStringLiteral("not-written"));
   QVERIFY(read(project.filePath("blueprint.json")) == source);
 }
 void readerAcceptsLegacyMatchingSnapshots() {
   QTemporaryDir project, runtime;
   QVERIFY(project.isValid() && runtime.isValid());
   write(project.filePath("blueprint.json"), read(fixture("blueprint.json")));
   const QJsonObject registry{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(project.path(), registry);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
   const auto base = done.takeFirst()[0].toJsonObject();
   QCOMPARE(base["result"].toObject()["status"].toString(), QStringLiteral("loaded"));
   QCOMPARE(base["result"].toObject()["readResultRef"].toString(), QStringLiteral("/readResult"));
   const auto script = runtime.filePath("legacy.cjs");
   write(script, malformedSuccessScript(base, {}));
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), script);
   reader.load(project.path(), registry);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 4000);
   const auto legacy = done.takeFirst();
   QVERIFY2(legacy[1].toString().isEmpty(), qPrintable(legacy[1].toString()));
   QCOMPARE(legacy[0].toJsonObject()["result"].toObject()["readResult"].toObject(), base["readResult"].toObject());
 }
 void malformedOperationSuccessIsRejected_data() {
   QTest::addColumn<QString>("operation");QTest::addColumn<QByteArray>("mutation");
   const QList<QPair<QByteArray,QByteArray>> variants{
     {"rejected-snapshot","reply.readResult={status:'rejected',sourceText:'',diagnostics:[],canGenerate:false};reply.result.readResult=reply.readResult;delete reply.editTargets;"},
     {"missing-wrapped-snapshot","delete reply.result.readResult;"},
     {"wrong-snapshot-reference","delete reply.result.readResult;reply.result.readResultRef='/other';"},
     {"ambiguous-snapshot-reference","reply.result.readResultRef='/readResult';"},
     {"inconsistent-wrapped-snapshot","reply.result.readResult.document.projectName='different';"},
     {"missing-metadata","delete reply.editTargets;"}};
   for(const QString operation:{"load","preview","save"})for(const auto &variant:variants)QTest::newRow(qPrintable(operation+"-"+variant.first))<<operation<<variant.second;
   QTest::newRow("prepared-source-mismatch")<<QString("preview")<<QByteArray("reply.result.sourceText='different';");
 }
 void malformedOperationSuccessIsRejected() {
   QFETCH(QString,operation);QFETCH(QByteArray,mutation);QTemporaryDir project,runtime;write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));
   BlueprintV2Reader reader;reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),QStringLiteral(V2_READER_ENTRY));QSignalSpy done(&reader,&BlueprintV2Reader::finished);const QJsonObject registry{{"descriptors",QJsonArray()},{"trustedLocks",QJsonArray()}};reader.load(project.path(),registry);QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][1].toString().isEmpty());const auto base=done[0][0].toJsonObject();
   write(runtime.filePath("malformed.cjs"),malformedSuccessScript(base,mutation));reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("malformed.cjs"));
   const QJsonArray edits{QJsonObject{{"kind","project-name"},{"value","draft"}}};
   if(operation=="load")reader.load(project.path(),registry);else if(operation=="preview")reader.preview(QString::fromUtf8(read(fixture("blueprint.json"))),edits,registry);else reader.save(project.path(),QString::fromUtf8(read(fixture("blueprint.json"))),base["result"].toObject()["sha256"].toString(),edits,registry);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(),2,4000);QVERIFY2(done[1][0].toJsonObject().isEmpty(),"malformed successful DTO must not be emitted as transport success");QVERIFY(!done[1][1].toString().isEmpty());
 }
 void malformedSavedRejectedSnapshotRetainsDraftAndBaseline() {
   QTemporaryDir project,runtime;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);const QJsonObject registry{{"descriptors",QJsonArray()},{"trustedLocks",QJsonArray()}};
   BlueprintV2Reader reader;reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),QStringLiteral(V2_READER_ENTRY));QSignalSpy baseLoaded(&reader,&BlueprintV2Reader::finished);reader.load(project.path(),registry);QTRY_COMPARE_WITH_TIMEOUT(baseLoaded.size(),1,20000);const auto base=baseLoaded[0][0].toJsonObject();
   MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"retained draft");
   write(runtime.filePath("malformed.cjs"),malformedSuccessScript(base,"reply.readResult={status:'rejected',sourceText:'',diagnostics:[],canGenerate:false};delete reply.result.readResult;delete reply.editTargets;"));w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("malformed.cjs"));QSignalSpy saved(&w,&MainWindow::v2SaveFinished);QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,4000);QVERIFY2(!saved[0][0].toBool(),"rejected snapshot cannot certify a verified save");QVERIFY(w.isModified());QVERIFY(!w.saveProject());QCOMPARE(read(project.filePath("blueprint.json")),original);QVERIFY(w.windowTitle().contains("retained draft"));
 }
 void provenNotDispatchedFailureCanSaveSameDraftAfterRuntimeRepair_data() {
   QTest::addColumn<bool>("missingEntry");QTest::newRow("missing-entry")<<true;QTest::newRow("failed-to-start")<<false;
 }
 void provenNotDispatchedFailureCanSaveSameDraftAfterRuntimeRepair() {
   QFETCH(bool,missingEntry);QTemporaryDir project;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"retry same draft");
   w.setV2ReaderConfiguration(missingEntry?QStringLiteral(V2_NODE_EXECUTABLE):project.filePath("missing-node.exe"),missingEntry?project.filePath("missing-entry.cjs"):QStringLiteral(V2_READER_ENTRY));QSignalSpy saved(&w,&MainWindow::v2SaveFinished);QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,4000);QVERIFY(!saved[0][0].toBool());QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);QVERIFY2(w.findChild<QPushButton *>("v2EditValuesButton")->isEnabled(),"a proven not-dispatched failure must preserve retryable draft state");
   configure(w);QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),2,30000);QVERIFY(saved[1][0].toBool());QVERIFY(!w.isModified());QCOMPARE(loaded.size(),1);QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(original).replace("Reading pipeline","retry same draft"));
 }
 void staleSaveContinuationCannotOverrideNestedInteraction_data() {
   QTest::addColumn<QString>("interaction");for(const QString interaction:{"nested-cancel","nested-preview"})QTest::newRow(qPrintable(interaction))<<interaction;
 }
 void staleSaveContinuationCannotOverrideNestedInteraction() {
   QFETCH(QString,interaction);QTemporaryDir project;write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"first saved draft");
   connect(&w,&MainWindow::v2SaveFinished,&w,[&](bool success){if(!success)return;if(interaction=="nested-preview")editProjectName(w,"new interaction draft");else {QTimer::singleShot(0,&w,[&]{w.findChild<QDialog *>("v2EditValuesDialog")->reject();});w.findChild<QPushButton *>("v2EditValuesButton")->click();}});
   QSignalSpy saved(&w,&MainWindow::v2SaveFinished);{Answers answers({QMessageBox::AcceptRole,QMessageBox::RejectRole});w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,30000);QTest::qWait(2000);}
   {QCOMPARE(w.projectDirectory(),project.path());QCOMPARE(w.isModified(),interaction=="nested-preview");if(interaction=="nested-preview")QVERIFY(w.windowTitle().contains("new interaction draft"));}QCOMPARE(loaded.size(),2);
 }
 void naturalLanguagePropertiesReachGeneration_data() {
   QTest::addColumn<int>("index");
   QTest::addColumn<QString>("description");
   QTest::newRow("logic") << 1 << QStringLiteral("生成问候语并把计数设为 2\n包含 \"Qt\"");
   QTest::newRow("page") << 2 << QStringLiteral("在窗口中央显示问候语和次数\n显示 \"Qt\"");
 }
 void naturalLanguagePropertiesReachGeneration() {
   QFETCH(int, index);
   QFETCH(QString, description);
   QTemporaryDir project, workspace;
   V2DeferredClient *client = nullptr;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       client = new V2DeferredClient(parent);
       return client;
   });
   configure(w);
   // The legacy P2B trust fixture accepts any properties but declares no editable keys.
   // Use the shipped declarations and document in an ordinary temporary project.
   QTemporaryDir declarations;
   const QString trust = declarations.filePath("trust.json");
   const auto catalog = read(":/qt-editor-catalog/trust.json");
   QVERIFY(!catalog.isEmpty());
   auto document = QJsonDocument::fromJson(read(v2GenerationFixture("blueprint.json"))).object();
   document["pluginLocks"] = QJsonDocument::fromJson(catalog).object()["trustedLocks"];
   write(project.filePath("blueprint.json"), QJsonDocument(document).toJson());
   write(trust, catalog);
   QVERIFY(v2Open(w, project.path(), trust));
   QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 20000);
   auto *button = w.findChild<QPushButton *>("v2EditValuesButton");
   auto *panel = w.findChild<QPlainTextEdit *>("v2Properties");
   QVERIFY(button && panel);
   QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), 10000);
   for (const int endpoint : {0, 3}) {
       v2SelectSourceIndex(w, endpoint);
       QTimer::singleShot(0, &w, [&] {
           auto *dialog = w.findChild<QDialog *>("v2EditValuesDialog");
           QVERIFY(dialog);
           const bool hasDescription = dialog->findChild<QPlainTextEdit *>("v2DescriptionEdit");
           dialog->reject();
           QVERIFY(!hasDescription);
       });
       button->click();
   }
   v2SelectSourceIndex(w, index);
   const QString original = panel->toPlainText();
   QTimer::singleShot(0, &w, [&] {
       auto *dialog = w.findChild<QDialog *>("v2EditValuesDialog");
       QVERIFY(dialog);
       auto *edit = dialog->findChild<QPlainTextEdit *>("v2DescriptionEdit");
       auto *advanced = dialog->findChild<QCheckBox *>("v2AdvancedFields");
       auto *port = dialog->findChild<QLineEdit *>("v2Port_0");
       if (!edit || !advanced || !port || port->isVisible()) {
           dialog->reject();
           QFAIL("Expected description with collapsed port settings");
       }
       advanced->click();
       const bool expanded = port->isVisible();
       advanced->click();
       edit->setPlainText(description);
       dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();
       QVERIFY(expanded);
   });
   button->click();
   QVERIFY(panel->toPlainText().contains(description));
   QVERIFY(w.canUndoV2());
   w.undoV2();
   QCOMPARE(panel->toPlainText(), original);
   w.redoV2();
   QVERIFY(panel->toPlainText().contains(description));
   QVERIFY(!client);
   QVERIFY(w.saveProject());
   QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(), 30000);
   QVERIFY(v2Open(w, project.path(), trust));
   QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 20000);
   w.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   v2SelectSourceIndex(w, index);
   QVERIFY(panel->toPlainText().contains(description));
   QVERIFY(!client);
   w.findChild<QAction *>("generateSelectedNodeAction")->trigger();
   QTRY_VERIFY(client);
   const auto quoted = QJsonDocument(QJsonArray{description}).toJson(QJsonDocument::Compact);
   QVERIFY(client->request.prompt.contains(QString::fromUtf8(quoted.mid(1, quoted.size() - 2))));
 }
 void typedFieldsRoundTripJsonWithoutTouchingOtherScalars() {
   const QJsonArray properties{
       QJsonObject{{"property", "name"}, {"valueLiteral", R"("A\u0020B")"}},
       QJsonObject{{"property", "enabled"}, {"valueLiteral", "false"}},
       QJsonObject{{"property", "count"}, {"valueLiteral", "-0"}},
       QJsonObject{{"property", "note"}, {"valueLiteral", "null"}},
       QJsonObject{{"property", "description"}, {"valueLiteral", R"("10 kg\r\nnext\u2028line")"}}
   };
   const QJsonObject node{{"sourceIndex", 2}, {"properties", properties}};
   const QJsonObject targets{{"projectName", "Demo"}, {"nodes", QJsonArray{node}}};
   BlueprintV2EditDialog dialog(targets, 2, targets, {});
   auto *text = dialog.findChild<QLineEdit *>("v2Property_0");
   auto *enabled = dialog.findChild<QCheckBox *>("v2PropertyBool_1");
   auto *count = dialog.findChild<QLineEdit *>("v2Property_2");
   auto *noteType = dialog.findChild<QComboBox *>("v2PropertyType_3");
   auto *note = dialog.findChild<QLineEdit *>("v2Property_3");
   QVERIFY(text && enabled && count && noteType && note);
   QCOMPARE(text->text(), QString("A B"));
   QVERIFY(!enabled->isChecked());
   QCOMPARE(count->text(), QString("-0"));
   QVERIFY(note->isHidden());
   QVERIFY(dialog.edits().isEmpty());

   auto *description = dialog.findChild<QPlainTextEdit *>("v2DescriptionEdit");
   QVERIFY(description);
   // Changing only a space to NBSP must count as an edit, even across line breaks.
   for (const auto &value : {QStringLiteral("10\u00a0kg\nnext\u2028line"), QStringLiteral("20\u00a0kg\nnext\u2028line")}) {
       description->setPlainText(value);
       const auto delta = dialog.deltaEdits();
       QCOMPARE(delta.size(), 1);
       const auto literal = delta.first().toObject()["valueLiteral"].toString().toUtf8();
       QCOMPARE(QJsonDocument::fromJson("[" + literal + "]").array(), QJsonArray{value});
   }
   // Shift+Enter is an ordinary line break here, not Qt's U+2028.
   description->setPlainText("first");
   description->moveCursor(QTextCursor::End);
   QTest::keyClick(description, Qt::Key_Return, Qt::ShiftModifier);
   QTest::keyClicks(description, "second");
   QCOMPARE(dialog.deltaEdits().first().toObject()["valueLiteral"].toString(), QString(R"("first\nsecond")"));
   description->setPlainText(QStringLiteral("10 kg\nnext\u2028line"));
   QVERIFY(dialog.deltaEdits().isEmpty()); // Restore the original CRLF literal.

   text->setText(QStringLiteral("温度 \"A\" \\ B\nline"));
   enabled->click();
   noteType->setCurrentIndex(0);
   note->setText("null");
   const QJsonArray edits = dialog.edits();
   QCOMPARE(edits.size(), 3);
   QCOMPARE(edits.at(0).toObject()["valueLiteral"].toString(),
            QStringLiteral("\"温度 \\\"A\\\" \\\\ B\\nline\""));
   QCOMPARE(edits.at(1).toObject()["valueLiteral"].toString(), QString("true"));
   QCOMPARE(edits.at(2).toObject()["valueLiteral"].toString(), QString("\"null\""));
   text->setText("A B");
   enabled->click();
   noteType->setCurrentIndex(3);
   QVERIFY(dialog.deltaEdits().isEmpty());

   QSignalSpy previews(&dialog, &BlueprintV2EditDialog::previewRequested);
   auto *apply = dialog.findChild<QPushButton *>("v2ApplyPreviewButton");
   count->setText("1e");
   apply->click();
   QCOMPARE(previews.size(), 0);
   QVERIFY(!dialog.findChild<QLabel *>("v2EditError")->text().isEmpty());
   count->setText("1.25e-3");
   apply->click();
   QCOMPARE(previews.size(), 1);
   QCOMPARE(dialog.edits().first().toObject()["valueLiteral"].toString(), QString("1.25e-3"));
   dialog.setPending(true);
   QVERIFY(!enabled->isEnabled() && !noteType->isEnabled() && !text->isEnabled());
 }
 void unchangedTypedFieldsKeepPendingOperationsAndResetToOriginal() {
   const auto targets = [](const QString &literal) {
       const QJsonObject prop{{"property", "name"}, {"valueLiteral", literal}};
       const QJsonObject node{{"sourceIndex", 0}, {"properties", QJsonArray{prop}}};
       return QJsonObject{{"projectName", "Demo"}, {"nodes", QJsonArray{node}}};
   };
   const QJsonObject property{{"kind", "node-property"}, {"sourceIndex", 0},
                              {"property", "name"}, {"valueLiteral", R"("A\u0020B")"}};
   const QJsonArray pending{property};
   BlueprintV2EditDialog dialog(targets("\"A B\""), 0, targets("\"Original\""), pending);
   QCOMPARE(dialog.edits(), pending);
   auto *name = dialog.findChild<QLineEdit *>("v2Property_0");
   name->setText("Original");
   QCOMPARE(dialog.deltaEdits().size(), 1);
   QVERIFY(dialog.edits().isEmpty());
 }
 void longExistingScalarsAreNotSilentlyTruncatedIntoPendingEdits() {
   const QString literal="\""+QString(40000,'x')+"\"";QJsonObject targets{{"projectName","old"},{"nodes",QJsonArray{QJsonObject{{"sourceIndex",0},{"properties",QJsonArray{QJsonObject{{"property","long"},{"valueLiteral",literal}}}},{"ports",QJsonArray()}}}}};
   BlueprintV2EditDialog dialog(targets,0,targets,{},nullptr);QCOMPARE(dialog.findChild<QLineEdit *>("v2Property_0")->text(),QString(40000, 'x'));dialog.findChild<QLineEdit *>("v2ProjectNameEdit")->setText("new");QCOMPARE(dialog.edits(),QJsonArray({QJsonObject{{"kind","project-name"},{"value","new"}}}));
 }
 void editingPreviewsWithoutWritingAndSavesTwice() {
   QTemporaryDir project, trust; const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);
   MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path(),bundle(trust));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);QVERIFY(loaded[0][0].toBool());
   auto *button=w.findChild<QPushButton *>("v2EditValuesButton");QVERIFY2(button,"v2 restricted editor is available");
   auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");for(auto *item:view->scene()->items())if(item->data(0).isValid()&&item->data(0).toInt()==0)item->setSelected(true);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QVERIFY(dialog);dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText("first edit");dialog->findChild<QLineEdit *>("v2Property_0")->setText("new label");dialog->findChild<QLineEdit *>("v2Port_0")->setText("output");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});
   button->click();QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);QVERIFY(w.windowTitle().contains('*'));QVERIFY(w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText().contains("new label"));
   bool portVisible=false;for(auto *item:view->scene()->items())if(auto *text=dynamic_cast<QGraphicsTextItem *>(item))portVisible|=text->toPlainText().contains("output");QVERIFY(portVisible);QCOMPARE(w.findChild<QAction *>("saveProjectAction")->shortcut(),QKeySequence(QKeySequence::Save));
   QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);const auto first=read(project.filePath("blueprint.json"));QCOMPARE(first,QByteArray(original).replace("Reading pipeline","first edit").replace("温度","new label").replace("可编辑显示名","output"));
   QVERIFY2(button->isEnabled(),"verified save retains editable document authority");
   w.openV2Project(project.path(),bundle(trust));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);QVERIFY(loaded[1][0].toBool());
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText("second edit");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});button->click();QVERIFY(w.isModified());QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(first).replace("first edit","second edit"));
 }
 void canonicalRepeatedEditsAndResetUseOriginalBaseline() {
   QTemporaryDir project;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);
   editProjectName(w,"one");QVERIFY(w.isModified());editProjectName(w,"two");QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);
   editProjectName(w,"Reading pipeline");QVERIFY(!w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);
   editProjectName(w,"three");QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);editProjectName(w,"four");QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(original).replace("Reading pipeline","four"));
 }
 void invalidPreviewRetainsInputAndAcceptedViewAndUnknownHasNoInternalEditor() {
   QTemporaryDir project,trust;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path(),bundle(trust));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);
   auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");for(auto *item:view->scene()->items())if(item->data(0).isValid()&&item->data(0).toInt()==0)item->setSelected(true);
   const auto snapshot=w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText();QSignalSpy preview(&w,&MainWindow::v2PreviewFinished);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");auto *input=dialog->findChild<QLineEdit *>("v2Property_0");QVERIFY(input);dialog->findChild<QComboBox *>("v2PropertyType_0")->setCurrentIndex(1);input->setText("17");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});
   QTimer timer;timer.setInterval(10);connect(&timer,&QTimer::timeout,&w,[&]{if(preview.size()!=1)return;auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QVERIFY(dialog);QCOMPARE(dialog->findChild<QLineEdit *>("v2Property_0")->text(),QString("17"));QVERIFY(dialog->findChild<QLabel *>("v2EditError")->text().contains("property value"));QCOMPARE(w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText(),snapshot);QVERIFY(!w.isModified());dialog->reject();timer.stop();});timer.start();w.findChild<QPushButton *>("v2EditValuesButton")->click();QCOMPARE(read(project.filePath("blueprint.json")),original);
   w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);for(auto *item:view->scene()->items())if(item->data(0).isValid()&&item->data(0).toInt()==0)item->setSelected(true);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QVERIFY(!dialog->findChild<QLineEdit *>("v2Property_0"));QVERIFY(!dialog->findChild<QLineEdit *>("v2Port_0"));dialog->reject();});w.findChild<QPushButton *>("v2EditValuesButton")->click();
 }
 void actualConflictAndDirectoryFailureKeepDraftAndBytes() {
   QTemporaryDir project;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"draft");
   QSignalSpy saved(&w,&MainWindow::v2SaveFinished);write(project.filePath("blueprint.json"),original+"\n");QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,30000);QVERIFY(!saved[0][0].toBool());QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original+"\n");QVERIFY(w.findChild<QLabel *>("v2OperationStatus")->text().contains("changed on disk"));
   write(project.filePath("blueprint.json"),original);write(project.filePath("README.md"),"protected");QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),2,30000);QVERIFY(!saved[1][0].toBool());QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);QCOMPARE(read(project.filePath("README.md")),QByteArray("protected"));QVERIFY(w.findChild<QLabel *>("v2OperationStatus")->text().contains("writable project directory"));
 }
 void saveReplyLossBlocksRetryAndCompetingTransitions_data() {
   QTest::addColumn<QByteArray>("script");
   QTest::newRow("timeout")<<QByteArray("setTimeout(()=>{},30000);");
   QTest::newRow("crash")<<QByteArray("setTimeout(()=>process.exit(8),100);");
   QTest::newRow("malformed")<<QByteArray("setTimeout(()=>process.stdout.write('{'),100);");
   QTest::newRow("committed-unverified")<<QByteArray("let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>setTimeout(()=>{let r=JSON.parse(s);process.stdout.write(JSON.stringify({protocolVersion:2,requestId:r.requestId,operation:'save',canGenerate:false,result:{status:'failed',code:'VERIFY_FAILED',writeState:'committed-unverified',canGenerate:false,message:'inspect disk'}}))},100));");
 }
 void saveReplyLossBlocksRetryAndCompetingTransitions() {
   QFETCH(QByteArray,script);QTemporaryDir project,runtime;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);write(runtime.filePath("failure.cjs"),script);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"draft");w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("failure.cjs"),600);
   QSignalSpy saved(&w,&MainWindow::v2SaveFinished);QVERIFY(w.saveProject());QVERIFY(!w.saveProject());QVERIFY(!w.findChild<QAction *>("newV2ProjectAction")->isEnabled());QVERIFY(w.isV2Mode());QVERIFY(!w.close());w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QCOMPARE(loaded.size(),1);configure(w);
   QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,3000);QVERIFY(!saved[0][0].toBool());QVERIFY(w.isModified());QVERIFY(!w.saveProject());QVERIFY(!w.findChild<QPushButton *>("v2EditValuesButton")->isEnabled());QVERIFY(w.findChild<QLabel *>("v2OperationStatus")->text().contains("unknown"));QCOMPARE(read(project.filePath("blueprint.json")),original);
   configure(w);{Answers answers({QMessageBox::DestructiveRole});w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);}QVERIFY(!w.isModified());QVERIFY(w.findChild<QPushButton *>("v2EditValuesButton")->isEnabled());
 }
 void dirtyV2Transitions_data() {
   QTest::addColumn<QString>("operation");QTest::addColumn<int>("role");
   for(const QString operation:{"create","close","v2"})for(auto role:{QMessageBox::AcceptRole,QMessageBox::DestructiveRole,QMessageBox::RejectRole})QTest::newRow(qPrintable(operation+QString::number(role)))<<operation<<int(role);
 }
 void dirtyV2Transitions() {
   QFETCH(QString,operation);
   QFETCH(int,role);
   QTemporaryDir project,target;
   const auto original=read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"),original);
   MainWindow w;
   configure(w);
   QVERIFY(v2Open(w, project.path()));
   editProjectName(w,"transition draft");
   QSignalSpy saved(&w,&MainWindow::v2SaveFinished);
   QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);
   QSignalSpy created(&w,&MainWindow::v2CreateFinished);
   Answers answer({static_cast<QMessageBox::ButtonRole>(role)});
   if (operation=="create") createBlank(w,target.path());
   else if (operation=="close") w.close();
   else w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   if (operation=="v2") QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(),20000);
   if (operation=="create") QTRY_VERIFY_WITH_TIMEOUT(!created.isEmpty(),30000);
   if (role==QMessageBox::AcceptRole) {
       QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,30000);
       QVERIFY(saved[0][0].toBool());
       QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(original).replace("Reading pipeline","transition draft"));
   } else {
       QVERIFY(saved.isEmpty());
       QCOMPARE(read(project.filePath("blueprint.json")),original);
   }
   if (role==QMessageBox::RejectRole) {
       QVERIFY(w.isV2Mode());
       QVERIFY(w.isModified());
       QCOMPARE(w.projectDirectory(),project.path());
       QVERIFY(files(target.path()).isEmpty());
   } else if (operation!="close") {
       const QString destination=operation=="create" ? target.path() : QStringLiteral(V2_FIXTURE_DIR);
       QTRY_COMPARE_WITH_TIMEOUT(w.projectDirectory(), QDir::cleanPath(destination),30000);
       QVERIFY(!w.isModified());
   }
 }
 void actualStoreCommitWithLostReplyRequiresReloadRatherThanRetry() {
   QTemporaryDir project,runtime;const auto original=read(fixture("blueprint.json"));write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);editProjectName(w,"committed without reply");
   const auto protocol=QUrl::fromLocalFile(QFileInfo(QStringLiteral(V2_READER_ENTRY)).dir().filePath("blueprint-document-protocol.js")).toString();
   write(runtime.filePath("lost.cjs"),("let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',async()=>{const api=await import('"+protocol+"');const r=await api.handleBlueprintDocumentRequest(JSON.parse(s));if(r.result.status!=='saved'){process.stdout.write(JSON.stringify(r));return;}setTimeout(()=>{},30000);});").toUtf8());
   w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("lost.cjs"),8000);QSignalSpy saved(&w,&MainWindow::v2SaveFinished);QVERIFY(w.saveProject());QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,12000);QVERIFY(!saved[0][0].toBool());QVERIFY(w.isModified());QVERIFY(!w.saveProject());QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(original).replace("Reading pipeline","committed without reply"));QVERIFY(w.findChild<QLabel *>("v2OperationStatus")->text().contains("unknown"));
   configure(w);{Answers answers({QMessageBox::DestructiveRole});w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);}QVERIFY(!w.isModified());QVERIFY(w.windowTitle().contains("committed without reply"));editProjectName(w,"after inspection");QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);
 }
 void selectedNodeIdentityAndDiagnosticsFollowAcceptedPreview() {
   QTemporaryDir project,trust;auto doc=blueprint();auto nodes=doc["nodes"].toArray();auto first=nodes[0].toObject();first["properties"]=QJsonObject{{"label",17}};nodes[0]=first;nodes.append(first);doc["nodes"]=nodes;const auto original=QJsonDocument(doc).toJson();write(project.filePath("blueprint.json"),original);MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path(),bundle(trust));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);
   auto *diagnostics = w.findChild<QPlainTextEdit *>("v2Diagnostics");
   QVERIFY(diagnostics);
   const auto before = diagnostics->toPlainText();
   QCOMPARE(before.count("NODE_PROPERTIES"), 2);
   QVERIFY(before.contains("/nodes/0/properties") && before.contains("/nodes/3/properties"));
   auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");for(auto *item:view->scene()->items())if(item->data(0).isValid())item->setSelected(item->data(0).toInt()==0);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QVERIFY(dialog->findChild<QLineEdit *>("v2Property_0"));for(auto *item:view->scene()->items())if(item->data(0).isValid())item->setSelected(item->data(0).toInt()==3);dialog->findChild<QComboBox *>("v2PropertyType_0")->setCurrentIndex(0);dialog->findChild<QLineEdit *>("v2Property_0")->setText("repaired first");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});w.findChild<QPushButton *>("v2EditValuesButton")->click();QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);
   QVERIFY(!w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText().contains("sourceIndex"));
   w.findChild<QCheckBox *>("v2DeveloperInfo")->click();
   const auto remaining = diagnostics->toPlainText();
   QCOMPARE(remaining.count("NODE_PROPERTIES"), 1);
   QVERIFY(!remaining.contains("/nodes/0/properties") && remaining.contains("/nodes/3/properties"));
   auto snapshot=w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText();QVERIFY(snapshot.contains("17"));QVERIFY(snapshot.contains("sourceIndex\": 3"));QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);auto after=QJsonDocument::fromJson(read(project.filePath("blueprint.json"))).object()["nodes"].toArray();QCOMPARE(after[0].toObject()["properties"].toObject()["label"].toString(),QString("repaired first"));QCOMPARE(after[3].toObject()["properties"].toObject()["label"].toInt(),17);
 }
 void chineseEditFormAndPolicyPermissions() {
   QTemporaryDir project;write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));MainWindow w;configure(w);QVERIFY(w.setLanguage("zh_CN"));QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path());QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);QVERIFY(w.findChild<QAction *>("openV2ProjectAction")->text().contains("打开"));auto *button=w.findChild<QPushButton *>("v2EditValuesButton");QCOMPARE(button->text(),QString::fromUtf8("编辑属性…"));
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QCOMPARE(dialog->windowTitle(),QString::fromUtf8("编辑属性"));QCOMPARE(dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->text(),QString::fromUtf8("应用预览（未保存）"));dialog->reject();});button->click();
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);QVERIFY(!button->isEnabled());QVERIFY(w.findChild<QLabel *>("v2ReadOnlyBanner")->text().contains(QString::fromUtf8("目录保护")));QVERIFY(!w.saveProject());
 }
 void scalarNegativeZeroAndOpaqueCrLfBytesSurviveGuiSave() {
   QTemporaryDir project,trust;const auto trustPath=bundle(trust);auto declarations=QJsonDocument::fromJson(read(trustPath)).object();auto descriptors=declarations["descriptors"].toArray();auto descriptor=descriptors[0].toObject();auto definitions=descriptor["nodeDefinitions"].toArray();auto definition=definitions[0].toObject();auto schema=definition["propertiesSchema"].toObject();auto properties=schema["properties"].toObject();properties["amount"]=QJsonObject{{"type","number"}};schema["properties"]=properties;definition["propertiesSchema"]=schema;definitions[0]=definition;descriptor["nodeDefinitions"]=definitions;descriptors[0]=descriptor;declarations["descriptors"]=descriptors;write(trustPath,QJsonDocument(declarations).toJson());
   auto doc=blueprint();auto nodes=doc["nodes"].toArray();auto node=nodes[0].toObject();auto values=node["properties"].toObject();values["amount"]=0;node["properties"]=values;nodes[0]=node;doc["nodes"]=nodes;doc["opaque"]=QJsonObject{{"raw","escaped text"}};auto original=QJsonDocument(doc).toJson().replace("\n","\r\n").replace("escaped text","escap\\u0065d text").replace("\"label\"","\"la\\u0062el\"");write(project.filePath("blueprint.json"),original);
   MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path(),trustPath);QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");for(auto *item:view->scene()->items())if(item->data(0).isValid())item->setSelected(item->data(0).toInt()==0);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QCOMPARE(dialog->findChild<QLineEdit *>("v2Property_0")->text(),QString("0"));dialog->findChild<QLineEdit *>("v2Property_0")->setText("-0");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();});w.findChild<QPushButton *>("v2EditValuesButton")->click();QVERIFY(w.isModified());QCOMPARE(read(project.filePath("blueprint.json")),original);QVERIFY(w.saveProject());QTRY_VERIFY_WITH_TIMEOUT(!w.isModified(),30000);QCOMPARE(read(project.filePath("blueprint.json")),QByteArray(original).replace("\"amount\": 0","\"amount\": -0"));
   w.openV2Project(project.path(),trustPath);QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),2,20000);for(auto *item:view->scene()->items())if(item->data(0).isValid())item->setSelected(item->data(0).toInt()==0);
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");QCOMPARE(dialog->findChild<QLineEdit *>("v2Property_0")->text(),QString("-0"));dialog->reject();});w.findChild<QPushButton *>("v2EditValuesButton")->click();
 }
 void delayedPreviewKeepsCapturedNodeAndBlocksStaleTransitions() {
   QTemporaryDir project,trust,runtime;write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));MainWindow w;configure(w);QSignalSpy loaded(&w,&MainWindow::v2LoadFinished);w.openV2Project(project.path(),bundle(trust));QTRY_COMPARE_WITH_TIMEOUT(loaded.size(),1,20000);
   const auto protocol=QUrl::fromLocalFile(QFileInfo(QStringLiteral(V2_READER_ENTRY)).dir().filePath("blueprint-document-protocol.js")).toString();write(runtime.filePath("delayed.cjs"),("let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>setTimeout(async()=>{let api=await import('"+protocol+"');process.stdout.write(JSON.stringify(await api.handleBlueprintDocumentRequest(JSON.parse(s))))},300));").toUtf8());w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("delayed.cjs"));
   QTimer::singleShot(0,&w,[&]{auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText("delayed accepted");dialog->findChild<QPushButton *>("v2ApplyPreviewButton")->click();QVERIFY(!w.findChild<QAction *>("newV2ProjectAction")->isEnabled());QVERIFY(!w.saveProject());w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QCOMPARE(loaded.size(),1);QVERIFY(w.isV2Mode());});w.findChild<QPushButton *>("v2EditValuesButton")->click();QVERIFY(w.isModified());QCOMPARE(w.projectDirectory(),project.path());QVERIFY(w.windowTitle().contains("delayed accepted"));
 }
 void staleSaveContinuationCannotOverrideACompletionListenerTransition() {
   QTemporaryDir project,other;
   write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));
   write(other.filePath("blueprint.json"),read(fixture("blueprint.json")));
   MainWindow w;
   configure(w);
   QVERIFY(v2Open(w,project.path()));
   editProjectName(w,"saved before transition");
   connect(&w,&MainWindow::v2SaveFinished,&w,[&](bool success){if(success)w.openV2Project(other.path());});
   QSignalSpy saved(&w,&MainWindow::v2SaveFinished);
   Answers answers({QMessageBox::AcceptRole});
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QTRY_COMPARE_WITH_TIMEOUT(saved.size(),1,30000);
   QTRY_COMPARE_WITH_TIMEOUT(w.projectDirectory(),other.path(),30000);
   QVERIFY(!w.isModified());
   QVERIFY(!w.canUndoV2());
 }
 void initTestCase() {
   QVERIFY2(QFileInfo::exists(QStringLiteral(V2_NODE_EXECUTABLE)) && QFileInfo::exists(QStringLiteral(V2_READER_ENTRY)), "Blueprint reader runtime is required");
   // Concurrent builds must not clear another review's confirmed provider.
   QVERIFY(settingsDir.isValid());
   QSettings::setDefaultFormat(QSettings::IniFormat);
   QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
   QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settingsDir.path());
   QCoreApplication::setOrganizationName("BlueprintV2Tests");
   QCoreApplication::setApplicationName("BlueprintV2Tests");
   QVERIFY(QSettings().fileName().startsWith(settingsDir.path() + '/'));
 }
 void init() {QSettings().clear();}
 void successfulPreviewRetiresOnlyThePreviousCheckMessage() {
   QTemporaryDir project;
   MainWindow w;
   configure(w);
   QVERIFY(w.setLanguage("zh_CN"));
   w.show();
   QSignalSpy checked(&w, &MainWindow::v2CompileFinished);
   QSignalSpy catalog(&w, &MainWindow::v2CatalogFinished);
   createBlank(w, project.path());
   QVERIFY(v2WaitFor([&] { return !checked.isEmpty() && !catalog.isEmpty(); }));
   QVERIFY(!checked.takeFirst().first().toBool() && catalog.first().first().toBool());
   const auto failure = w.statusBar()->currentMessage();
   QVERIFY2(!failure.contains("QT_END_NODE_COUNT") && failure.contains("F5"), qPrintable(failure));
   auto *search = w.findChild<QLineEdit *>("v2NodeLibrarySearchEdit");
   auto *status = w.findChild<QLabel *>("generationStatus");
   QVERIFY(search && status);
   QSignalSpy preview(&w, &MainWindow::v2PreviewFinished);
   search->setText("end");
   QTest::keyClick(search, Qt::Key_Return);
   QVERIFY(v2WaitFor([&] { return !preview.isEmpty(); }));
   QVERIFY(preview.first().first().toBool() && w.isV2SemanticModified());
   QCOMPARE(status->text(), MainWindow::tr("Save changes before generating"));
   QVERIFY(!w.statusBar()->currentMessage().contains("QT_END_NODE_COUNT"));
   QVERIFY(!w.v2View()->operationStatus().contains("QT_END_NODE_COUNT"));

   // Undo returns to the empty blueprint, so the same failure is current again.
   w.undoV2();
   QVERIFY(v2WaitFor([&] { return !checked.isEmpty(); }));
   QCOMPARE(w.statusBar()->currentMessage(), failure);
   const QString newer = QStringLiteral("Newer layout warning");
   w.statusBar()->showMessage(newer);
   w.redoV2();
   QVERIFY(w.isV2SemanticModified());
   QCOMPARE(w.statusBar()->currentMessage(), newer);
 }

 void opensRealReaderWithoutPlugins() {
   MainWindow window; configure(window);
   QSignalSpy done(&window, &MainWindow::v2LoadFinished);
   window.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
   QVERIFY(done[0][0].toBool());
   QVERIFY(window.isV2Mode());
   QVERIFY(!window.findChild<QDockWidget *>("propertiesDock"));
   auto *view = window.findChild<QGraphicsView *>("v2GraphicsView"); QVERIFY(view);
   int nodes = 0;
   for (auto *item : view->scene()->items()) if (item->data(0).isValid()) ++nodes;
   QCOMPARE(nodes, 3);
 }
 void chineseV2OpenDialogTranslatesButtons() {
   MainWindow w; QVERIFY(w.setLanguage("zh_CN")); QString openText,cancelText;
   QTimer::singleShot(0,&w,[&] {
     auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget()); if(!dialog)return;
     auto *buttons=dialog->findChild<QDialogButtonBox *>();
     if(buttons) for(auto *button:buttons->buttons()) {
       if(buttons->buttonRole(button)==QDialogButtonBox::AcceptRole)openText=button->text();
       if(buttons->buttonRole(button)==QDialogButtonBox::RejectRole)cancelText=button->text();
     }
     dialog->reject();
   });
   w.findChild<QAction *>("openV2ProjectAction")->trigger();
   QCOMPARE(openText,QString("打开")); QCOMPARE(cancelText,QString("取消")); QVERIFY(!w.isV2Mode());
 }
 void openDialogRetainsInputAndAcceptsBlueprintFile_data() {
   QTest::addColumn<bool>("openFolder");
   QTest::newRow("file") << false;
   QTest::newRow("exact-folder-and-bundle-paths") << true;
 }
 void openDialogRetainsInputAndAcceptsBlueprintFile() {
   QFETCH(bool, openFolder);
   QTemporaryDir project;
   QVERIFY(project.isValid());
   const auto folder = project.filePath(QStringLiteral("project\u3000"));
   const auto trust = project.filePath(QStringLiteral("trust.json\u3000"));
   QVERIFY(QDir().mkdir(folder));
   const auto file = QDir(folder).filePath("blueprint.json");
   write(file, read(v2GenerationFixture("blueprint.json")));
   write(trust, read(v2GenerationFixture("trust.json")));
   const auto input = QDir::toNativeSeparators(openFolder ? folder : file);
   const auto before = files(folder);
   MainWindow w;
   configure(w);
   w.show();
   QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
   QTimer::singleShot(0, &w, [&] {
       auto *dialog = w.findChild<QDialog *>("openV2ProjectDialog");
       QVERIFY(dialog);
       const auto cleanup = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
       auto *directory = dialog->findChild<QLineEdit *>("v2ProjectDirectoryEdit");
       auto *library = dialog->findChild<QLineEdit *>("v2TrustedBundleEdit");
       auto *open = dialog->findChild<QPushButton *>("confirmOpenProjectButton");
       auto *issue = dialog->findChild<QLabel *>("openProjectIssue");
       QVERIFY(directory && library && open && issue);
       directory->setText("   ");
       QVERIFY(!open->isEnabled());
       const auto missing = project.filePath("missing");
       directory->setText(missing);
       library->setText(missing);
       open->click();
       QVERIFY(dialog->isVisible() && issue->isVisible() && loaded.isEmpty());
       QCOMPARE(library->text(), missing);
       directory->setText(input);
       QVERIFY(!issue->isVisible());
       open->click();
       QVERIFY(dialog->isVisible() && issue->isVisible() && loaded.isEmpty());
       QCOMPARE(directory->text(), input);
       // An existing JSON file may be the blueprint itself, not a declaration.
       library->setText(file);
       open->click();
       QVERIFY(dialog->isVisible() && issue->isVisible() && loaded.isEmpty());
       QCOMPARE(dialog->focusWidget(), library);
       QCOMPARE(directory->text(), input);
       QCOMPARE(library->text(), file);
       const auto broken = project.filePath("broken.json");
       for (const auto &bytes : {QByteArray("{"), QByteArray(1, char(0xff)),
                                 QByteArray(R"({"descriptors":{},"trustedLocks":[]})"),
                                 QByteArray(R"({"descriptors":[],"trustedLocks":null})")}) {
           write(broken, bytes);
           library->setText(broken);
           open->click();
           QVERIFY(dialog->isVisible() && issue->isVisible() && loaded.isEmpty());
           QCOMPARE(directory->text(), input);
           QCOMPARE(library->text(), broken);
       }
       library->setText(trust);
       QVERIFY(!issue->isVisible());
       // A change after confirmation must not replace the declaration just checked.
       connect(dialog, &QDialog::accepted, dialog, [&] { write(trust, "{}"); });
       open->click();
       QCOMPARE(dialog->result(), int(QDialog::Accepted));
   });
   w.findChild<QAction *>("openV2ProjectAction")->trigger();
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
   QVERIFY(loaded.first().first().toBool());
   QCOMPARE(w.projectDirectory(), folder);
   QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 30000);
   QCOMPARE(files(folder), before);
 }
 void knownNodesSelectionAndNoWrites() {
   QTemporaryDir temp; QVERIFY(temp.isValid()); auto trust=bundle(temp); const auto before=files(temp.path());const auto beforeInput=files(QStringLiteral(V2_FIXTURE_DIR));
   MainWindow w; configure(w); QSignalSpy done(&w,&MainWindow::v2LoadFinished); w.openV2Project(QStringLiteral(V2_FIXTURE_DIR),trust);
   QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000); QVERIFY(done[0][0].toBool());
   auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");
   w.show();QCoreApplication::processEvents();
   QVERIFY(!w.findChild<QDockWidget *>("propertiesDock"));
   QVERIFY(!w.findChild<QDockWidget *>("buildExportDock")->isVisible());
   for(auto *item:view->scene()->items()) if(item->data(0).isValid()) QVERIFY(view->viewport()->rect().contains(view->mapFromScene(item->sceneBoundingRect().center())));
   for(auto *item:view->scene()->items()) if(item->data(0).isValid() && item->data(0).toInt()==0) { view->ensureVisible(item);QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->mapFromScene(item->sceneBoundingRect().center()));break; }
   auto *properties=w.findChild<QPlainTextEdit *>("v2Properties"); QVERIFY(properties->isReadOnly());
   QVERIFY(!properties->toPlainText().contains("sourceIndex"));
   QVERIFY(!properties->toPlainText().contains("org.example.pipeline/Reading@1"));
   QVERIFY(properties->toPlainText().contains("温度"));
   w.findChild<QCheckBox *>("v2DeveloperInfo")->click();
   QVERIFY(properties->toPlainText().contains("\"kind\": \"known\"")); QVERIFY(properties->toPlainText().contains("温度"));
   QVERIFY(properties->toPlainText().contains("org.example.pipeline/Reading@1"));
   auto *diagnostics=w.findChild<QPlainTextEdit *>("v2Diagnostics"); QVERIFY(diagnostics->isReadOnly());
   QVERIFY(diagnostics->toPlainText().contains("archive-value")); QVERIFY(diagnostics->toPlainText().contains("metadata only"));
   for(auto name:{"saveProjectAction","saveProjectAsAction","generateSelectedNodeAction","toolbarBuildAction","toolbarExportAction"}) {
     auto *action=w.findChild<QAction *>(name); QVERIFY(action); QVERIFY(!action->isEnabled()); action->trigger();
   }
   QVERIFY(!w.findChild<QAction *>("beginConnectionAction")); QVERIFY(!w.findChild<QAction *>("generateLegacyModuleAction")); QVERIFY(!w.saveProject()); QVERIFY(!w.saveProjectAs(temp.filePath("unexpected")));
   auto *workspace=w.findChild<WorkspaceBrowserWidget *>(); QVERIFY(!workspace->saveCurrentFile());
   QVERIFY(w.setLanguage("zh_CN")); w.setTheme(EditorTheme::Theme::Dark);
   QVERIFY(w.findChild<QLabel *>("v2ReadOnlyBanner")->text().contains("只读"));
   for(auto name:{"saveProjectAction","generateSelectedNodeAction","toolbarBuildAction"}) QVERIFY(!w.findChild<QAction *>(name)->isEnabled());
   QCOMPARE(files(temp.path()),before);QCOMPARE(files(QStringLiteral(V2_FIXTURE_DIR)),beforeInput);
 }
 void duplicateRecordsAreDistinctAndRelationshipsUnresolved() {
   QTemporaryDir temp; auto object=blueprint(); auto nodes=object["nodes"].toArray(); auto n=nodes[1].toObject(); n["id"]="source";n["properties"]=QJsonObject{{"identity","second duplicate"}}; nodes[1]=n;object["nodes"]=nodes;
   write(temp.filePath("blueprint.json"),QJsonDocument(object).toJson());
   MainWindow w;configure(w);QSignalSpy done(&w,&MainWindow::v2LoadFinished); w.openV2Project(temp.path());QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());
   auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");int count=0;
   for(auto *item:view->scene()->items()) if(item->data(0).isValid()) {++count;if(item->data(0).toInt()==1)item->setSelected(true);}
   QCOMPARE(count,3);QVERIFY(w.findChild<QPlainTextEdit *>("v2Properties")->toPlainText().contains("second duplicate"));
   auto text=w.findChild<QPlainTextEdit *>("v2Diagnostics")->toPlainText();QVERIFY(text.contains("DUPLICATE_NODE_ID"));QVERIFY(text.contains("unresolved"));QVERIFY(text.contains("archive-value"));
   int lines=0;for(auto *item:view->scene()->items()) if(dynamic_cast<QGraphicsLineItem *>(item))++lines;QCOMPARE(lines,0);
 }
 void defaultV2LayoutIsReadableAndResetPreservesMode_data() {
   QTest::addColumn<QString>("language"); QTest::addColumn<bool>("dark");
   QTest::newRow("english-light")<<QString("en")<<false;
   QTest::newRow("english-dark")<<QString("en")<<true;
   QTest::newRow("chinese-light")<<QString("zh_CN")<<false;
   QTest::newRow("chinese-dark")<<QString("zh_CN")<<true;
 }
 void defaultV2LayoutIsReadableAndResetPreservesMode() {
   QFETCH(QString,language); QFETCH(bool,dark);
   MainWindow w; configure(w); QVERIFY(w.setLanguage(language)); w.setTheme(dark ? EditorTheme::Theme::Dark : EditorTheme::Theme::Light);
   w.resize(1100,700); w.show(); QCoreApplication::processEvents();
   QVERIFY(!w.findChild<QDockWidget *>("propertiesDock"));
   QSignalSpy done(&w,&MainWindow::v2LoadFinished); w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000); QVERIFY(done[0][0].toBool()); QCoreApplication::processEvents();
   auto *banner=w.findChild<QLabel *>("v2ReadOnlyBanner"); auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");
   qInfo()<<"V2 layout: window"<<w.size()<<"banner"<<banner->size()<<"viewport"<<view->viewport()->size()<<"scene"<<view->sceneRect()<<"scale"<<view->transform().m11();
   QVERIFY2(banner->height()<=banner->fontMetrics().height()*3,qPrintable(QString("banner %1px; font %2px").arg(banner->height()).arg(banner->fontMetrics().height())));
   QVERIFY(view->viewport()->height()>w.centralWidget()->height()*0.8);
   QVERIFY(view->viewport()->width()>w.centralWidget()->width()*0.55);
   int nodes=0; QGraphicsItem *first=nullptr;
   for(auto *item:view->scene()->items()) if(item->data(0).isValid()) {
     ++nodes; if(item->data(0).toInt()==0)first=item;
     QVERIFY(view->viewport()->rect().contains(view->mapFromScene(item->sceneBoundingRect().center())));
     auto *label=dynamic_cast<QGraphicsTextItem *>(item->childItems().first()); QVERIFY(label);
     const qreal screenTextHeight=QFontMetricsF(label->font()).height()*view->transform().m22();
     QVERIFY2(screenTextHeight>=10.0,qPrintable(QString("node text height %1px").arg(screenTextHeight)));
   }
   QCOMPARE(nodes,3); QVERIFY(first);
   QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->mapFromScene(first->sceneBoundingRect().center()));
   auto *properties=w.findChild<QPlainTextEdit *>("v2Properties"); QVERIFY(properties->toPlainText().contains("温度"));
   properties->selectAll(); properties->copy(); QCOMPARE(QApplication::clipboard()->text(),properties->toPlainText());
   const qreal scale=view->transform().m11(); const QPoint center=view->viewport()->rect().center();
   QWheelEvent zoom(center,view->viewport()->mapToGlobal(center),QPoint(),QPoint(0,120),Qt::NoButton,Qt::ControlModifier,Qt::NoScrollPhase,false);
   QApplication::sendEvent(view->viewport(),&zoom); QVERIFY(view->transform().m11()>scale);
   w.findChild<QAction *>("resetLayoutAction")->trigger(); QCoreApplication::processEvents();
   QVERIFY(!w.findChild<QDockWidget *>("propertiesDock"));
   QVERIFY(!w.findChild<QDockWidget *>("buildExportDock")->isVisible());
   QVERIFY(w.isV2Mode());
   PromptSequence exitPrompt({QMessageBox::DestructiveRole});
   QVERIFY(w.close());
   QCOMPARE(exitPrompt.seen, 1);
   QCOMPARE(exitPrompt.chosen.size(), 1);
   QCOMPARE(int(exitPrompt.chosen.at(0)), int(QMessageBox::DestructiveRole));
 }
 void failedLoadsPreserveProjectAndDirtyHistory() {
   QTemporaryDir temp,project;
   MainWindow w;
   configure(w);
   write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));
   QVERIFY(v2Open(w,project.path()));
   editProjectName(w,"draft survives");
   const auto title=w.windowTitle();
   write(temp.filePath("blueprint.json"),R"({"schemaVersion":1})");
   write(temp.filePath("layout.json"),"old layout bytes");
   const auto prior=files(temp.path());
   QVERIFY(!v2Open(w,temp.path()));
   QCOMPARE(files(temp.path()),prior);
   QVERIFY(w.statusBar()->currentMessage().contains("Schema 1"));
   QVERIFY(!v2Open(w,QStringLiteral(V2_FIXTURE_DIR),temp.filePath("missing.json")));
   write(temp.filePath("bad.json"),R"({"descriptors":{},"trustedLocks":[]})");
   QVERIFY(!v2Open(w,QStringLiteral(V2_FIXTURE_DIR),temp.filePath("bad.json")));
   QCOMPARE(w.projectDirectory(),project.path());
   QCOMPARE(w.windowTitle(),title);
   QVERIFY(w.isModified());
   QVERIFY(w.canUndoV2());
   w.undoV2();
   QVERIFY(!w.isModified());
 }
 void cancelThenDiscardLeavesSavedProjectIntact() {
   QTemporaryDir project;
   MainWindow w;
   configure(w);
   const auto saved=read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"),saved);
   QVERIFY(v2Open(w,project.path()));
   editProjectName(w,"unsaved");
   { Answers answer({QMessageBox::RejectRole}); QVERIFY(!v2Open(w,QStringLiteral(V2_FIXTURE_DIR))); }
   QCOMPARE(w.projectDirectory(),project.path());
   QVERIFY(w.isModified());
   { Answers answer({QMessageBox::DestructiveRole}); QVERIFY(v2Open(w,QStringLiteral(V2_FIXTURE_DIR))); }
   QVERIFY(!w.isModified());
   QVERIFY(!w.canUndoV2());
   QVERIFY(v2Open(w,project.path()));
   QCOMPARE(read(project.filePath("blueprint.json")),saved);
   QVERIFY(!w.windowTitle().contains("unsaved"));
 }
 void processFailuresPreserveCurrentV2() {
   QTemporaryDir temp;MainWindow w;configure(w);QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());
   const auto title=w.windowTitle();const auto text=w.findChild<QPlainTextEdit *>("v2Diagnostics")->toPlainText();
   write(temp.filePath("wrong.cjs"),"process.stdin.resume();process.stdin.on('end',()=>process.stdout.write(JSON.stringify({protocolVersion:2,requestId:'wrong',status:'read',canGenerate:false,diagnostics:[]})));" );
   w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),temp.filePath("wrong.cjs"));w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),2,20000);QVERIFY(!done[1][0].toBool());QCOMPARE(w.windowTitle(),title);QCOMPARE(w.findChild<QPlainTextEdit *>("v2Diagnostics")->toPlainText(),text);
   write(temp.filePath("slow.cjs"),"setTimeout(()=>{},30000);"); w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),temp.filePath("slow.cjs"),40);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),3,2000);QVERIFY(!done[2][0].toBool());QVERIFY(w.isV2Mode());
   w.setV2ReaderConfiguration(temp.filePath("missing-node.exe"),QStringLiteral(V2_READER_ENTRY));w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),4,2000);QVERIFY(!done[3][0].toBool());QCOMPARE(w.windowTitle(),title);
 }
 void supersededReplyCannotReplaceNewerProject() {
   QTemporaryDir temp;write(temp.filePath("delayed.cjs"),"const fs=require('fs');let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>setTimeout(()=>{let r=JSON.parse(s);process.stdout.write(JSON.stringify({protocolVersion:1,requestId:r.requestId,status:'error',canGenerate:false,diagnostics:[]}))},300));");
   MainWindow w; w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),temp.filePath("delayed.cjs"));QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));configure(w);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());QTest::qWait(500);QCOMPARE(done.size(),1);QVERIFY(w.isV2Mode());
 }
 void queuedMissingRuntimeFailureCannotCancelNewerRead() {
   MainWindow w;w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),"missing-entry.cjs");QSignalSpy done(&w,&MainWindow::v2LoadFinished);
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));configure(w);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());QVERIFY(w.isV2Mode());
 }
 void duplicatePortDoesNotGuessEndpoint() {
   QTemporaryDir temp;auto object=blueprint();auto nodes=object["nodes"].toArray();auto n=nodes[0].toObject();auto ports=n["ports"].toArray();ports.append(ports[0]);n["ports"]=ports;nodes[0]=n;object["nodes"]=nodes;write(temp.filePath("blueprint.json"),QJsonDocument(object).toJson());
   MainWindow w;configure(w);QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(temp.path());QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());auto *view=w.findChild<QGraphicsView *>("v2GraphicsView");int lines=0;for(auto *item:view->scene()->items())if(dynamic_cast<QGraphicsLineItem *>(item))++lines;QCOMPARE(lines,0);QVERIFY(w.findChild<QPlainTextEdit *>("v2Diagnostics")->toPlainText().contains("DUPLICATE_PORT_ID"));
 }
 void workspaceSourceCancelPreservesDirtySource() {
   QTemporaryDir temp;BlueprintDocument document;document.projectId="source";document.projectName="Source";document.target="qt6-widgets-cpp17-cmake";BlueprintNode start;start.id="start";start.name="Start";start.type=NodeType::Start;BlueprintNode end;end.id="end";end.name="End";end.type=NodeType::End;document.nodes={start,end};document.edges={{"edge","start","end",{}}};QString error;QVERIFY2(ProjectScaffolder::create(document,temp.path(),&error),qPrintable(error));write(temp.filePath("generated-project/note.txt"),"saved");
   MainWindow w;configure(w);auto *workspace=w.findChild<WorkspaceBrowserWidget *>();QVERIFY(workspace->setWorkspacePath(temp.path()));workspace->openFile("note.txt");auto *preview=workspace->findChild<QPlainTextEdit *>("workspacePreview");QVERIFY(!preview->isReadOnly());preview->insertPlainText("dirty");QVERIFY(workspace->hasUnsavedChanges());
   QSignalSpy done(&w,&MainWindow::v2LoadFinished);{Answers answer({QMessageBox::RejectRole});w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(!done[0][0].toBool());}
   QVERIFY(!w.isV2Mode());QVERIFY(workspace->hasUnsavedChanges());QCOMPARE(read(temp.filePath("generated-project/note.txt")),QByteArray("saved"));
   {Answers answer({QMessageBox::DestructiveRole});w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),2,20000);QVERIFY(done[1][0].toBool());}
   QVERIFY(workspace->workspacePath().isEmpty());
   QVERIFY(preview->toPlainText().isEmpty());
   QVERIFY(preview->isReadOnly());
   QVERIFY(!workspace->hasUnsavedChanges());
   QVERIFY(!workspace->saveCurrentFile());
   // Explicitly reopen the source to exercise the V2 save guard after the project switch.
   QVERIFY(workspace->setWorkspacePath(temp.path()));
   workspace->openFile("note.txt");
   QCOMPARE(preview->toPlainText(), QStringLiteral("saved"));
   QVERIFY(preview->isReadOnly());QVERIFY(!workspace->saveCurrentFile());QVERIFY(workspace->findChild<QLabel *>("workspaceBrowserStatus")->text().contains("Read-only"));
   preview->insertPlainText("programmatic stale edit");QVERIFY(workspace->hasUnsavedChanges());QVERIFY(!workspace->saveCurrentFile());QCOMPARE(read(temp.filePath("generated-project/note.txt")),QByteArray("saved"));preview->setPlainText("saved");preview->document()->setModified(false);
 }
 void invalidUtf8LeavesEmptyEditorIntact() {
   QTemporaryDir temp;write(temp.filePath("blueprint.json"),QByteArray::fromHex("7bffc0807d"));MainWindow w;configure(w);QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(temp.path());QCOMPARE(done.size(),1);QVERIFY(!done[0][0].toBool());QVERIFY(!w.isV2Mode());
 }
 void saveTransitionThenReopenHasFreshHistory() {
   QTemporaryDir project;
   MainWindow w;
   configure(w);
   write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));
   QVERIFY(v2Open(w, project.path()));
   editProjectName(w, "Saved before switch");
   Answers answer({QMessageBox::AcceptRole});
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QTRY_VERIFY_WITH_TIMEOUT(w.projectDirectory()!=project.path(),30000);
   QVERIFY(v2Open(w,project.path()));
   QVERIFY(w.windowTitle().contains("Saved before switch"));
   QVERIFY(!w.canUndoV2());
   QVERIFY(!w.isModified());
 }
 void transportFailures_data() {
   QTest::addColumn<QByteArray>("script");
   const QByteArray base="let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>{const r=JSON.parse(s);";
   QTest::newRow("wrong-id")<<base+"process.stdout.write(JSON.stringify({protocolVersion:1,requestId:'other',status:'error',canGenerate:false,diagnostics:[]}))});";
   QTest::newRow("generation-enabled")<<base+"process.stdout.write(JSON.stringify({protocolVersion:1,requestId:r.requestId,status:'error',canGenerate:true,diagnostics:[]}))});";
   QTest::newRow("malformed-display-dto")<<base+"process.stdout.write(JSON.stringify({protocolVersion:1,requestId:r.requestId,status:'read',sourceText:r.sourceText,semanticValid:true,document:{nodes:[],edges:[{}],channels:[]},nodes:[],canGenerate:false,diagnostics:[]}))});";
   QTest::newRow("multiple-replies")<<base+"process.stdout.write('{}{}')});";
   QTest::newRow("nonzero-exit")<<QByteArray("process.exit(9);");
   QTest::newRow("crash")<<QByteArray("process.kill(process.pid,'SIGKILL');");
   QTest::newRow("malformed-json")<<QByteArray("process.stdout.write('{');");
   QTest::newRow("invalid-utf8")<<QByteArray("process.stdout.write(Buffer.from([0xff]));");
   QTest::newRow("oversize-stdout")<<QByteArray("process.stdout.write('x'.repeat(32*1024*1024+1));");
   QTest::newRow("oversize-stderr")<<QByteArray("process.stderr.write('x'.repeat(64*1024+1));setTimeout(()=>{},1000);");
 }
 void transportFailures() {
   QFETCH(QByteArray,script);QTemporaryDir temporary;write(temporary.filePath("boundary.cjs"),script);BlueprintV2Reader reader;reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),temporary.filePath("boundary.cjs"),2000);QSignalSpy done(&reader,&BlueprintV2Reader::finished);
   reader.read(QString::fromUtf8(read(fixture("blueprint.json"))),QJsonObject{{"descriptors",QJsonArray()},{"trustedLocks",QJsonArray()}});QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,4000);QVERIFY(done[0][0].toJsonObject().isEmpty());QVERIFY(!done[0][1].toString().isEmpty());
 }
 void childDoesNotInheritUnrelatedCredentials() {
   QTemporaryDir temp;write(temp.filePath("env.cjs"),"let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',()=>{const r=JSON.parse(s);process.stdout.write(JSON.stringify({protocolVersion:1,requestId:r.requestId,status:'error',canGenerate:false,diagnostics:[{code:process.env.BLUEPRINT_TEST_CREDENTIAL?'LEAK':'CLEAN',message:'boundary',severity:'error',path:'/'}]}))});");
   qputenv("BLUEPRINT_TEST_CREDENTIAL","synthetic-test-secret");BlueprintV2Reader reader;reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),temp.filePath("env.cjs"));QSignalSpy done(&reader,&BlueprintV2Reader::finished);reader.read("{}",{});qunsetenv("BLUEPRINT_TEST_CREDENTIAL");QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,4000);QCOMPARE(done[0][0].toJsonObject()["diagnostics"].toArray()[0].toObject()["code"].toString(),QString("CLEAN"));
 }
 void activeGenerationIsCancelledAndLateCompletionIgnored() {
   QTemporaryDir workspace,project;V2DeferredClient *client=nullptr;MainWindow w([&](const AiProviderSettings &,QObject *p){client=new V2DeferredClient(p);return client;});QVERIFY(prepareGeneration(w,project,workspace.path()));w.findChild<QAction *>("generateSelectedNodeAction")->trigger();QVERIFY(client);QPointer<V2DeferredClient> retained=client;const auto before=files(workspace.path());QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(done[0][0].toBool());if(retained)retained->replyWithFixture();QCoreApplication::processEvents();QVERIFY(!w.findChild<CandidateReviewDialog *>());QCOMPARE(files(workspace.path()),before);QVERIFY(!w.findChild<QAction *>("generateSelectedNodeAction")->isEnabled());
 }
 void activeBuildPreventsTransition() {
   QTemporaryDir temp;
   QVERIFY(QDir().mkpath(temp.filePath("generated-project")));
   write(temp.filePath("slow.cjs"), "setTimeout(()=>process.exit(0),600);");
   MainWindow w;
   configure(w);
   w.setBuildToolConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), {temp.filePath("slow.cjs")});
   w.findChild<QLineEdit *>("workspacePathEdit")->setText(temp.path());
   w.findChild<QLineEdit *>("buildDirectoryEdit")->setText(temp.filePath("build"));
   w.findChild<QAction *>("toolbarBuildAction")->trigger();
   auto *build = w.findChild<BuildService *>();
   QVERIFY(build->isRunning());
   const auto checkEntries = [&](bool enabled) {
       for (const auto *action : {"openV2ProjectAction", "newV2ProjectAction"}) {
           QCOMPARE(w.findChild<QAction *>(action)->isEnabled(), enabled);
           QCOMPARE(w.findChild<QPushButton *>(QString::fromLatin1(action) + "Button")->isEnabled(), enabled);
       }
       QCOMPARE(w.findChild<QPushButton *>("tryExampleButton")->isEnabled(), enabled);
   };
   checkEntries(false);
   QSignalSpy done(&w, &MainWindow::v2LoadFinished);
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
   QCOMPARE(done.size(), 1);
   QVERIFY(!done[0][0].toBool());
   QVERIFY(!w.isV2Mode());
   QTRY_VERIFY_WITH_TIMEOUT(!build->isRunning(), 5000);
   checkEntries(true);
 }
 void openIsBlockedWhileEditingCurrentProject() {
   QTemporaryDir project;
   MainWindow w;
   configure(w);
   const auto source = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"),source);
   QVERIFY(v2Open(w,project.path()));
   QSignalSpy loads(&w,&MainWindow::v2LoadFinished);
   bool attempted=false;
   QTimer::singleShot(0,&w,[&]{
       auto *dialog=w.findChild<QDialog *>("v2EditValuesDialog");
       if (!dialog) return;
       dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText("Unsaved");
       w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));
       attempted=true;
       dialog->reject();
   });
   w.findChild<QPushButton *>("v2EditValuesButton")->click();
   QVERIFY(attempted);
   QVERIFY(loads.isEmpty());
   QCOMPARE(w.projectDirectory(),project.path());
   QVERIFY(!w.isModified());
   QCOMPARE(read(project.filePath("blueprint.json")),source);
 }
 void saveAsNeverReplacesOldProject() {
   QTemporaryDir project, target;
   MainWindow w;
   configure(w);
   write(project.filePath("blueprint.json"),read(fixture("blueprint.json")));
   write(target.filePath("blueprint.json"),R"({"schemaVersion":1})");
   write(target.filePath("layout.json"),"preserve legacy layout");
   const auto before=files(target.path());
   QVERIFY(v2Open(w,project.path()));
   editProjectName(w,"pending");
   QSignalSpy outcome(&w,&MainWindow::v2SaveAsFinished);
   QVERIFY(w.saveProjectAs(target.path()));
   QTRY_COMPARE_WITH_TIMEOUT(outcome.size(),1,30000);
   QVERIFY(!outcome[0][0].toBool());
   QCOMPARE(files(target.path()),before);
   QCOMPARE(w.projectDirectory(),project.path());
   QVERIFY(w.isModified());
   QVERIFY(w.canUndoV2());
 }
 void sourcePreflightCannotBuildOrExportAfterV2Entry_data() {
   QTest::addColumn<bool>("exporting"); QTest::addColumn<bool>("switchWorkspace"); QTest::addColumn<bool>("rejectBuild");
   for (bool switching : {false, true}) {
     const QByteArray suffix = switching ? "-switch-workspace" : "-same-workspace";
     QTest::newRow(("build" + suffix).constData()) << false << switching << false;
     QTest::newRow(("rejected-build" + suffix).constData()) << false << switching << true;
     QTest::newRow(("export" + suffix).constData()) << true << switching << false;
   }
 }
 void sourcePreflightCannotBuildOrExportAfterV2Entry() {
   QFETCH(bool, exporting); QFETCH(bool, switchWorkspace); QFETCH(bool, rejectBuild);
   QTemporaryDir source, alternate, output, runtime;
   BlueprintDocument document; document.projectId="preflight"; document.projectName="Preflight"; document.target="qt6-widgets-cpp17-cmake";
   BlueprintNode start; start.id="start"; start.type=NodeType::Start; BlueprintNode end; end.id="end"; end.type=NodeType::End;
   document.nodes={start,end}; document.edges={{"edge","start","end",{}}}; QString error;
   QVERIFY2(ProjectScaffolder::create(document,source.path(),&error),qPrintable(error));
   QVERIFY2(ProjectScaffolder::create(document,alternate.path(),&error),qPrintable(error));
   write(source.filePath("generated-project/note.txt"),"saved");
   // Delay loading the deployed production CLI, not a synthetic Reader response.
   const QByteArray entry = QJsonDocument(QJsonArray{QUrl::fromLocalFile(QStringLiteral(V2_READER_ENTRY)).toString()}).toJson(QJsonDocument::Compact);
   write(runtime.filePath("delayed.cjs"),"setTimeout(()=>import(" + entry.mid(1,entry.size()-2) + "),250);");
   write(runtime.filePath("build.cjs"),"setTimeout(()=>process.exit(0),1000);");
   MainWindow w;
   w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),runtime.filePath("delayed.cjs"));
   w.setBuildToolConfiguration(QStringLiteral(V2_NODE_EXECUTABLE),{runtime.filePath("build.cjs")});
   auto *workspace=w.findChild<WorkspaceBrowserWidget *>(); QVERIFY(workspace->setWorkspacePath(source.path())); workspace->openFile("note.txt");
   auto *preview=workspace->findChild<QPlainTextEdit *>("workspacePreview"); preview->insertPlainText("dirty"); QVERIFY(workspace->hasUnsavedChanges());
   w.findChild<QLineEdit *>("workspacePathEdit")->setText(switchWorkspace ? alternate.path() : source.path());
   w.findChild<QLineEdit *>("buildDirectoryEdit")->setText(rejectBuild ? (switchWorkspace ? alternate : source).filePath("generated-project") : output.filePath("build"));
   w.findChild<QLineEdit *>("exportTargetEdit")->setText(output.path());
   QSignalSpy done(&w,&MainWindow::v2LoadFinished); QPointer<QMessageBox> original; int nestedPrompts=0; bool completedInsideOriginal=false;
   const auto discard=[](QMessageBox *box) { for(auto *button:box->buttons()) if(box->buttonRole(button)==QMessageBox::DestructiveRole) { button->click(); return; } };
   QTimer prompts; prompts.setInterval(10);
   connect(&prompts,&QTimer::timeout,&w,[&] {
     auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); if(!box)return;
     if(!original) original=box;
     else if(box!=original) { ++nestedPrompts; discard(box); }
   }); prompts.start();
   connect(&w,&MainWindow::v2LoadFinished,&w,[&](bool success) {
     completedInsideOriginal=success && original && QApplication::activeModalWidget()==original;
     if(original) discard(original);
   });
   // Avoid hanging the suite if the expected modal ordering stops occurring.
   QTimer deadline; deadline.setSingleShot(true); connect(&deadline,&QTimer::timeout,&w,[&] { if(auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))box->reject(); }); deadline.start(15000);
   // Loading disables Build/Export immediately. Start the load inside the
   // already-running source preflight to exercise its reentrant guard.
   QTimer::singleShot(0, &w, [&] { w.openV2Project(QStringLiteral(V2_FIXTURE_DIR)); });
   w.findChild<QAction *>(exporting ? "toolbarExportAction" : "toolbarBuildAction")->trigger();
   QCOMPARE(done.size(),1); QVERIFY(done[0][0].toBool()); QVERIFY(completedInsideOriginal); QCOMPARE(nestedPrompts,1); QVERIFY(w.isV2Mode());
   QVERIFY(!w.findChild<BuildService *>()->isRunning());
   QVERIFY(files(output.path()).isEmpty());
   QVERIFY(!w.findChild<QAction *>("toolbarBuildAction")->isEnabled());
   QVERIFY(!w.findChild<QPushButton *>("buildProjectButton")->isEnabled());
   const auto log=w.findChild<QPlainTextEdit *>("buildLog")->toPlainText();
   QVERIFY(!log.contains("Starting configure")); QVERIFY(!log.contains("Export finished"));
 }
 void failedLoadKeepsCandidateSuccessDismissesWithoutDiskWrites() {
   QTemporaryDir workspace,project,invalid;V2DeferredClient *client=nullptr;MainWindow w([&](const AiProviderSettings &,QObject *p){client=new V2DeferredClient(p);return client;});QVERIFY(prepareGeneration(w,project,workspace.path()));
   auto *generate=w.findChild<QAction *>("generateSelectedNodeAction");QVERIFY(generate->isEnabled());generate->trigger();QVERIFY(client);client->replyWithFixture();QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());const auto before=files(workspace.path());
   QPointer<CandidateReviewDialog> review=w.findChild<CandidateReviewDialog *>();write(invalid.filePath("blueprint.json"),"{");QSignalSpy done(&w,&MainWindow::v2LoadFinished);w.openV2Project(invalid.path());QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,20000);QVERIFY(!done[0][0].toBool());QVERIFY(review);QVERIFY(review->isVisible());
   w.openV2Project(QStringLiteral(V2_FIXTURE_DIR));QTRY_COMPARE_WITH_TIMEOUT(done.size(),2,20000);QVERIFY(done[1][0].toBool());QTRY_VERIFY(!review || !review->isVisible());QCOMPARE(files(workspace.path()),before);QVERIFY(!generate->isEnabled());
 }
 void v2LayoutDragUpdatesEdgesMidDragAndPersistsViewport() {
   QTemporaryDir project; QVERIFY(project.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);

   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
   w.openV2Project(project.path());
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 20000); QVERIFY(loaded[0][0].toBool()); QVERIFY(w.isV2Mode());
   BlueprintV2View *view = w.v2View(); QVERIFY(view);
   QGraphicsView *graphics = view->graphicsView(); QVERIFY(graphics);
   QCoreApplication::processEvents();

   QGraphicsItem *source = v2NodeForIndex(graphics->scene(), 0); QVERIFY(source);
   graphics->centerOn(source->sceneBoundingRect().center()); QCoreApplication::processEvents();
   const QPointF before = source->pos();
   QHash<QGraphicsLineItem *, QLineF> linesBefore;
   for (QGraphicsItem *item : graphics->scene()->items())
     if (auto *line = dynamic_cast<QGraphicsLineItem *>(item)) linesBefore.insert(line, line->line());
   QVERIFY2(!linesBefore.isEmpty(), "the fixture has resolvable edges to track");

   const QPoint start = graphics->mapFromScene(source->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start);
   v2SendHeldMouseMove(graphics, start + QPoint(90, 60), Qt::LeftButton);
   // Mid-drag, before release: the node has moved and connected edge geometry follows.
   QVERIFY2(source->pos() != before, "a real drag must move the node");
   // Wait for the scene's 16 ms routing timer with the mouse still held.
   const auto edgeFollowed = [&] {
     for (auto it = linesBefore.cbegin(); it != linesBefore.cend(); ++it)
       if (it.key()->line() != it.value()) return true;
     return false;
   };
   QTRY_VERIFY_WITH_TIMEOUT(edgeFollowed(), 500);
   QVERIFY(w.isV2LayoutModified());
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, start + QPoint(90, 60));
   const QPointF after = source->pos();
   QVERIFY(v2PointsNear(view->nodePosition(0), after));

   const BlueprintV2Layout exported = view->exportLayout();
   QVERIFY(exported.positions.contains(QStringLiteral("source")));
   QVERIFY(v2PointsNear(exported.center, view->viewportCenter()));
   QVERIFY(qAbs(exported.zoom - view->viewportZoom()) <= 1e-9);
   QCOMPARE(read(project.filePath("blueprint.json")), original);

   QAction *saveLayoutAction = w.findChild<QAction *>(QStringLiteral("saveV2LayoutAction"));
   QVERIFY(saveLayoutAction);
   QVERIFY2(saveLayoutAction->isEnabled(), "the explicit layout save action is enabled after a drag");
   QSignalSpy layoutSaved(&w, &MainWindow::v2LayoutSaveFinished);
   saveLayoutAction->trigger();
   QTRY_COMPARE_WITH_TIMEOUT(layoutSaved.size(), 1, 5000);
   QVERIFY(layoutSaved[0][0].toBool());
   QCOMPARE(read(project.filePath("blueprint.json")), original); // B2 bytes untouched by the layout save
   QVERIFY(QFileInfo::exists(v2LayoutFilePathFor(project.filePath("blueprint.json"))));

   // Independent reopen restores node positions and viewport through the real view + store.
   w.openV2Project(project.path());
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 20000); QVERIFY(loaded[1][0].toBool());
   BlueprintV2View *reopened = w.v2View(); QVERIFY(reopened);
   const BlueprintV2Layout restored = reopened->exportLayout();
   for (auto it = exported.positions.cbegin(); it != exported.positions.cend(); ++it) {
     QVERIFY2(restored.positions.contains(it.key()), qPrintable(it.key()));
     QVERIFY(v2PointsNear(restored.positions.value(it.key()), it.value()));
   }
   QVERIFY2(v2PointsNear(restored.center, exported.center, 2.0),
            qPrintable(QStringLiteral("restored center (%1, %2) vs exported (%3, %4)")
                           .arg(restored.center.x()).arg(restored.center.y())
                           .arg(exported.center.x()).arg(exported.center.y())));
   QVERIFY(qAbs(restored.zoom - exported.zoom) <= 1e-6);
   QCOMPARE(read(project.filePath("blueprint.json")), original);
 }
 void v2LayoutDuplicateIdsMoveIndependentlyAndAreOmitted() {
   QTemporaryDir project; QVERIFY(project.isValid());
   QJsonObject document = QJsonDocument::fromJson(read(fixture("blueprint.json"))).object();
   QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
   QJsonObject duplicate = nodes.at(1).toObject();
   duplicate.insert(QStringLiteral("id"), QStringLiteral("source"));
   nodes[1] = duplicate;
   document.insert(QStringLiteral("nodes"), nodes);
   const QByteArray original = QJsonDocument(document).toJson();
   write(project.filePath("blueprint.json"), original);

   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(project.path(), QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}});
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000); QVERIFY(done[0][1].toString().isEmpty());
   const QJsonObject readResult = done[0][0].toJsonObject().value(QStringLiteral("readResult")).toObject();
   QVERIFY(!readResult.isEmpty());

   BlueprintV2View view; view.resize(1100, 700); view.show(); QCoreApplication::processEvents();
   view.openDocument(readResult);
   QGraphicsView *graphics = view.graphicsView(); QVERIFY(graphics);
   QGraphicsItem *first = v2NodeForIndex(graphics->scene(), 0); QVERIFY(first);
   QGraphicsItem *second = v2NodeForIndex(graphics->scene(), 1); QVERIFY(second);

   graphics->centerOn(first->sceneBoundingRect().center()); QCoreApplication::processEvents();
   const QPointF firstBefore = first->pos();
   const QPoint firstPoint = graphics->mapFromScene(first->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, firstPoint);
   v2SendHeldMouseMove(graphics, firstPoint + QPoint(70, 30), Qt::LeftButton);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, firstPoint + QPoint(70, 30));
   QVERIFY(first->pos() != firstBefore);

   graphics->centerOn(second->sceneBoundingRect().center()); QCoreApplication::processEvents();
   const QPointF secondBefore = second->pos();
   const QPoint secondPoint = graphics->mapFromScene(second->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, secondPoint);
   v2SendHeldMouseMove(graphics, secondPoint + QPoint(-40, 60), Qt::LeftButton);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, secondPoint + QPoint(-40, 60));
   QVERIFY(second->pos() != secondBefore);
   QVERIFY(!v2PointsNear(view.nodePosition(0), view.nodePosition(1)));

   const BlueprintV2Layout captured = view.exportLayout();
   QVERIFY2(!captured.positions.contains(QStringLiteral("source")), "duplicate IDs are session-only");
   QVERIFY(captured.positions.contains(QStringLiteral("archive-consumer")));

   BlueprintV2LayoutStore store; BlueprintV2Layout stored; bool found = true; QString error;
   QVERIFY2(store.open(project.filePath("blueprint.json"), stored, found, error), qPrintable(error));
   QVERIFY(!found);
   QVERIFY2(store.save(captured, error), qPrintable(error));
   const QJsonArray onDisk = QJsonDocument::fromJson(read(v2LayoutFilePathFor(project.filePath("blueprint.json"))))
                                .object().value(QStringLiteral("positions")).toArray();
   QStringList diskIds;
   for (const QJsonValue &value : onDisk) diskIds << value.toObject().value(QStringLiteral("id")).toString();
   QCOMPARE(diskIds, QStringList{QStringLiteral("archive-consumer")});
   QCOMPARE(read(project.filePath("blueprint.json")), original);

   // A restored layout never places duplicate IDs and ignores IDs absent from the document.
   BlueprintV2Layout saved;
   saved.positions.insert(QStringLiteral("source"), QPointF(1234.0, 5678.0));
   saved.positions.insert(QStringLiteral("archive-consumer"), QPointF(321.0, 654.0));
   saved.positions.insert(QStringLiteral("ghost"), QPointF(9.0, 9.0));
   saved.center = view.viewportCenter(); saved.zoom = 1.0;
   view.openDocument(readResult, &saved);
   QVERIFY(!v2PointsNear(view.nodePosition(0), QPointF(1234.0, 5678.0), 0.5));
   QVERIFY(!v2PointsNear(view.nodePosition(1), QPointF(1234.0, 5678.0), 0.5));
   QVERIFY(v2PointsNear(view.nodePosition(2), QPointF(321.0, 654.0)));
   QVERIFY(!v2PointsNear(view.nodePosition(0), view.nodePosition(1)));
   QVERIFY(!view.exportLayout().positions.contains(QStringLiteral("ghost")));
 }
 void v2LayoutRealWheelZoomAndMiddleDragPanRoundTrip() {
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(QStringLiteral(V2_FIXTURE_DIR), QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}});
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000); QVERIFY(done[0][1].toString().isEmpty());
   const QJsonObject readResult = done[0][0].toJsonObject().value(QStringLiteral("readResult")).toObject();
   QVERIFY(!readResult.isEmpty());

   BlueprintV2View view; view.resize(1000, 700); view.show(); QCoreApplication::processEvents();
   view.openDocument(readResult);
   QGraphicsView *graphics = view.graphicsView(); QVERIFY(graphics);

   // A genuine wheel event changes the viewport zoom (up, or down when already at the ceiling).
   const double zoomBefore = graphics->transform().m11();
   const bool atCeiling = zoomBefore >= BlueprintV2View::MaxZoom - 1e-9;
   v2SendWheel(graphics, atCeiling ? -120 : 120);
   const double zoomAfter = graphics->transform().m11();
   QVERIFY2(atCeiling ? zoomAfter < zoomBefore : zoomAfter > zoomBefore,
            "a real wheel event must change the viewport zoom");

   // A genuine middle-button drag pans the viewport; zoom in near the scene corner so both
   // axes have scroll range and panning right/down moves into the scene (never clamps).
   view.setViewportState(QPointF(0.0, 0.0), 2.0);
   QCoreApplication::processEvents();
   const QPointF centerBefore = view.viewportCenter();
   const QPoint anchor = graphics->viewport()->rect().center();
   QTest::mousePress(graphics->viewport(), Qt::MiddleButton, Qt::NoModifier, anchor);
   v2SendHeldMouseMove(graphics, anchor + QPoint(120, 80), Qt::MiddleButton);
   QTest::mouseRelease(graphics->viewport(), Qt::MiddleButton, Qt::NoModifier, anchor + QPoint(120, 80));
   const QPointF centerAfter = view.viewportCenter();
   QVERIFY2(QLineF(centerBefore, centerAfter).length() > 1.0, "a real middle-drag must pan the viewport");

   const BlueprintV2Layout captured = view.exportLayout();
   QVERIFY(qAbs(captured.zoom - view.viewportZoom()) <= 1e-9);
   QVERIFY(v2PointsNear(captured.center, view.viewportCenter()));

   BlueprintV2View restored; restored.resize(1000, 700); restored.show(); QCoreApplication::processEvents();
   restored.openDocument(readResult);
   restored.setViewportState(captured.center, captured.zoom);
   QVERIFY(v2PointsNear(restored.viewportCenter(), captured.center, 2.0));
   QVERIFY(qAbs(restored.viewportZoom() - captured.zoom) <= 1e-6);
 }
 void v2SavingFittedLayoutKeepsViewportAndRepeatedHomeClean() {
   QTemporaryDir project; QVERIFY(project.isValid());
   MainWindow w; configure(w); w.resize(1440, 840); w.show(); w.activateWindow();
   QVERIFY(v2Open(w, v2GenerationProject(project), v2GenerationFixture("trust.json")));
   QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 20000);
   auto *view = w.v2View();
   auto *graphics = view->graphicsView();
   auto *save = w.findChild<QPushButton *>("v2SaveLayoutButton");
   QVERIFY(graphics && save && save->isEnabled());
   view->setViewportState(QPointF(-3000, 4000), 2.0);
   view->fitView();
   QCoreApplication::processEvents();
   const auto size = graphics->viewport()->size();
   const auto fitted = view->exportLayout();
   save->click();
   QCoreApplication::processEvents();
   QVERIFY(!w.isV2LayoutModified());
   QCOMPARE(graphics->viewport()->size(), size);
   graphics->setFocus();
   QTest::keyClick(graphics, Qt::Key_Home);
   QCoreApplication::processEvents();
   QCOMPARE(view->viewportZoom(), fitted.zoom);
   QVERIFY(v2PointsNear(view->viewportCenter(), fitted.center));
   QVERIFY(!w.isV2LayoutModified());
   QVERIFY(!w.isV2SemanticModified());
 }
 void v2LayoutExternalArrivalFailsClosedUntilReopen() {
   QTemporaryDir project; QVERIFY(project.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
   w.openV2Project(project.path());
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 20000); QVERIFY(loaded[0][0].toBool());
   BlueprintV2View *view = w.v2View(); QVERIFY(view);
   QGraphicsView *graphics = view->graphicsView(); QVERIFY(graphics);
   QCoreApplication::processEvents();

   QGraphicsItem *node = v2NodeForIndex(graphics->scene(), 0); QVERIFY(node);
   graphics->centerOn(node->sceneBoundingRect().center()); QCoreApplication::processEvents();
   const QPoint press = graphics->mapFromScene(node->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, press);
   v2SendHeldMouseMove(graphics, press + QPoint(60, 40), Qt::LeftButton);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, press + QPoint(60, 40));
   QVERIFY(w.isV2LayoutModified());

   // A layout file arrives externally after open, so the store's CAS baseline no longer matches.
   const QString layoutPath = v2LayoutFilePathFor(project.filePath("blueprint.json"));
   QVERIFY(QDir().mkpath(QFileInfo(layoutPath).absolutePath()));
   QJsonObject position; position.insert(QStringLiteral("id"), QStringLiteral("source"));
   position.insert(QStringLiteral("x"), 5.0); position.insert(QStringLiteral("y"), 6.0);
   QJsonObject center; center.insert(QStringLiteral("x"), 10.0); center.insert(QStringLiteral("y"), 20.0);
   QJsonObject root; root.insert(QStringLiteral("schemaVersion"), 1);
   root.insert(QStringLiteral("center"), center); root.insert(QStringLiteral("zoom"), 1.0);
   root.insert(QStringLiteral("positions"), QJsonArray{position});
   write(layoutPath, QJsonDocument(root).toJson());

   QAction *action = w.findChild<QAction *>(QStringLiteral("saveV2LayoutAction")); QVERIFY(action);
   QSignalSpy layoutSaved(&w, &MainWindow::v2LayoutSaveFinished);
   action->trigger();
   QTRY_COMPARE_WITH_TIMEOUT(layoutSaved.size(), 1, 5000);
   QVERIFY2(!layoutSaved[0][0].toBool(), "an externally arrived layout must not be overwritten");
   QCOMPARE(read(project.filePath("blueprint.json")), original);
   // The GUI intentionally disables the layout action after an external conflict; a second
   // trigger is inert (no new signal), and neither the arrived layout nor B2 bytes are touched.
   QVERIFY2(!action->isEnabled(), "the layout save action is disabled after an external conflict");
   const int signalsAfterConflict = layoutSaved.size();
   action->trigger();
   QCoreApplication::processEvents();
   QCOMPARE(layoutSaved.size(), signalsAfterConflict);
   QCOMPARE(read(layoutPath), QJsonDocument(root).toJson());
   QCOMPARE(read(project.filePath("blueprint.json")), original);

   // Explicit reopen adopts the arrived layout and re-enables saving. The in-session layout is
   // still dirty and the store was closed by the conflict, so a layout prompt is expected;
   // discard the stale session layout so the arrived file is adopted.
   PromptSequence reopenPrompts({QMessageBox::DestructiveRole});
   w.openV2Project(project.path());
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 20000); QVERIFY(loaded[1][0].toBool());
   BlueprintV2View *reopened = w.v2View(); QVERIFY(reopened);
   QVERIFY(v2PointsNear(reopened->nodePosition(0), QPointF(5.0, 6.0), 1.0));
   QCOMPARE(read(project.filePath("blueprint.json")), original);
 }
 void v2LayoutRubberBandGroupMovePreservesOffsetsUnderSnap() {
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(QStringLiteral(V2_FIXTURE_DIR), QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}});
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000); QVERIFY(done[0][1].toString().isEmpty());
   const QJsonObject readResult = done[0][0].toJsonObject().value(QStringLiteral("readResult")).toObject();
   QVERIFY(!readResult.isEmpty());

   BlueprintV2View view; view.resize(1200, 800); view.show(); QCoreApplication::processEvents();
   BlueprintV2Layout saved;
   saved.positions.insert(QStringLiteral("source"), QPointF(10.3, 20.7));
   saved.positions.insert(QStringLiteral("consumer"), QPointF(400.1, 60.9));
   saved.positions.insert(QStringLiteral("archive-consumer"), QPointF(10.2, 400.4));
   saved.center = QPointF(250.0, 150.0); saved.zoom = 1.0;
   view.openDocument(readResult, &saved);
   QGraphicsView *graphics = view.graphicsView(); QVERIFY(graphics);
   QGraphicsItem *first = v2NodeForIndex(graphics->scene(), 0); QVERIFY(first);
   QGraphicsItem *second = v2NodeForIndex(graphics->scene(), 1); QVERIFY(second);

   // Separate non-grid-aligned initial positions with different grid phases.
   QVERIFY(!v2OnGrid(first->pos().x()) || !v2OnGrid(first->pos().y()));
   QVERIFY(!v2OnGrid(second->pos().x()) || !v2OnGrid(second->pos().y()));
   QVERIFY(qAbs(v2GridFraction(first->pos().x()) - v2GridFraction(second->pos().x())) > 1.0
           || qAbs(v2GridFraction(first->pos().y()) - v2GridFraction(second->pos().y())) > 1.0);

   // Real rubber-band selection (Ctrl + left drag over empty canvas) of nodes 0 and 1 only.
   const QRectF band = first->sceneBoundingRect().united(second->sceneBoundingRect());
   graphics->fitInView(band.adjusted(-80.0, -80.0, 80.0, 80.0), Qt::KeepAspectRatio);
   QCoreApplication::processEvents();
   graphics->scene()->clearSelection();
   const QPoint bandStart = graphics->mapFromScene(band.topLeft() - QPointF(30.0, 30.0));
   const QPoint bandEnd = graphics->mapFromScene(band.bottomRight() + QPointF(30.0, 30.0));
   QVERIFY(graphics->viewport()->rect().contains(bandStart));
   QVERIFY(graphics->viewport()->rect().contains(bandEnd));
   // The band must start on empty canvas (no node), so the press opens a rubber band, not a node grab.
   const QPointF bandStartScene = graphics->mapToScene(bandStart);
   QVERIFY(!first->sceneBoundingRect().contains(bandStartScene));
   QVERIFY(!second->sceneBoundingRect().contains(bandStartScene));
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::ControlModifier, bandStart);
   v2SendHeldMouseMove(graphics, bandEnd, Qt::LeftButton, Qt::ControlModifier);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::ControlModifier, bandEnd);
   const QVector<int> bandSelection = view.selectedSourceIndices();
   const QVector<int> expectedSelection{0, 1};
   QCOMPARE(bandSelection, expectedSelection);

   view.setGridSnapEnabled(true);
   QVERIFY(view.isGridSnapEnabled());

   const QPointF before0 = first->pos();
   const QPointF before1 = second->pos();
   const QPoint grab = graphics->mapFromScene(first->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, grab);
   v2SendHeldMouseMove(graphics, grab + QPoint(60, 60), Qt::LeftButton);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, grab + QPoint(60, 60));
   const QPointF delta0 = first->pos() - before0;
   const QPointF delta1 = second->pos() - before1;
   QVERIFY(delta0.manhattanLength() > 1.0);
   QVERIFY(delta1.manhattanLength() > 1.0);
   QVERIFY2(v2PointsNear(delta0, delta1, 1e-6),
            qPrintable(QStringLiteral("grid snap must move the selection rigidly: node0 delta (%1, %2), node1 delta (%3, %4)")
                           .arg(delta0.x()).arg(delta0.y()).arg(delta1.x()).arg(delta1.y())));

   // Snap remains active for a single-node drag (grid-aligned result).
   QGraphicsItem *third = v2NodeForIndex(graphics->scene(), 2); QVERIFY(third);
   graphics->centerOn(third->sceneBoundingRect().center()); QCoreApplication::processEvents();
   const QPoint single = graphics->mapFromScene(third->sceneBoundingRect().center());
   QTest::mousePress(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, single);
   v2SendHeldMouseMove(graphics, single + QPoint(40, 40), Qt::LeftButton);
   QTest::mouseRelease(graphics->viewport(), Qt::LeftButton, Qt::NoModifier, single + QPoint(40, 40));
   QVERIFY(v2OnGrid(third->pos().x()));
   QVERIFY(v2OnGrid(third->pos().y()));
 }
 void v2LayoutSameDocumentRefreshPreservesMultiSelectionAndViewport() {
   BlueprintV2Reader reader;
   reader.setConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
   QSignalSpy done(&reader, &BlueprintV2Reader::finished);
   reader.load(QStringLiteral(V2_FIXTURE_DIR), QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}});
   QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000); QVERIFY(done[0][1].toString().isEmpty());
   const QJsonObject readResult = done[0][0].toJsonObject().value(QStringLiteral("readResult")).toObject();
   QVERIFY(!readResult.isEmpty());

   BlueprintV2View view; view.resize(1200, 800); view.show(); QCoreApplication::processEvents();
   view.openDocument(readResult);
   QGraphicsView *graphics = view.graphicsView(); QVERIFY(graphics);
   QGraphicsItem *first = v2NodeForIndex(graphics->scene(), 0); QVERIFY(first);
   QGraphicsItem *third = v2NodeForIndex(graphics->scene(), 2); QVERIFY(third);

   graphics->centerOn(first->sceneBoundingRect().center()); QCoreApplication::processEvents();
   QTest::mouseClick(graphics->viewport(), Qt::LeftButton, Qt::NoModifier,
                     graphics->mapFromScene(first->sceneBoundingRect().center()));
   graphics->centerOn(third->sceneBoundingRect().center()); QCoreApplication::processEvents();
   QTest::mouseClick(graphics->viewport(), Qt::LeftButton, Qt::ControlModifier,
                     graphics->mapFromScene(third->sceneBoundingRect().center()));
   const QVector<int> expectedSelection{0, 2};
   QCOMPARE(view.selectedSourceIndices(), expectedSelection);

   view.setViewportState(QPointF(220.0, 160.0), 1.5);
   QCoreApplication::processEvents();
   const QPointF center = view.viewportCenter();
   const double zoom = view.viewportZoom();
   const QPointF pos0 = view.nodePosition(0);
   const QPointF pos2 = view.nodePosition(2);

   view.setReply(readResult); // same-document refresh
   QCoreApplication::processEvents();

   QCOMPARE(view.selectedSourceIndices(), expectedSelection);
   QVERIFY2(v2PointsNear(view.nodePosition(0), pos0), "same-document refresh must preserve node positions");
   QVERIFY2(v2PointsNear(view.nodePosition(2), pos2), "same-document refresh must preserve node positions");
   QVERIFY2(v2PointsNear(view.viewportCenter(), center, 2.0),
            qPrintable(QStringLiteral("viewport center (%1, %2) vs (%3, %4)")
                           .arg(view.viewportCenter().x()).arg(view.viewportCenter().y())
                           .arg(center.x()).arg(center.y())));
   QVERIFY(qAbs(view.viewportZoom() - zoom) <= 1e-6);
 }
 void v2LayoutNodeOnlyClose_data() {
   QTest::addColumn<int>("role");
   QTest::newRow("save") << int(QMessageBox::AcceptRole);
   QTest::newRow("discard") << int(QMessageBox::DestructiveRole);
   QTest::newRow("cancel") << int(QMessageBox::RejectRole);
 }
 void v2LayoutNodeOnlyClose() {
   QFETCH(int, role);
   QTemporaryDir project; QVERIFY(project.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);

   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path()));
   BlueprintV2View *view = w.v2View(); QVERIFY(view);
   const QPointF before = view->nodePosition(0);
   QVERIFY(v2DragNode(w, 0, QPoint(70, 40)));
   const QPointF moved = view->nodePosition(0);
   QVERIFY(!v2PointsNear(moved, before));
   QVERIFY(w.isV2LayoutModified());
   QVERIFY(!w.isV2SemanticModified());
   QCOMPARE(read(blueprintFile), original);

   PromptSequence prompts({QMessageBox::ButtonRole(role)});
   w.close();
   QCOMPARE(prompts.seen, 1);
   QCOMPARE(prompts.chosen.size(), 1);
   QCOMPARE(int(prompts.chosen.at(0)), int(QMessageBox::ButtonRole(role)));
   if (role == int(QMessageBox::AcceptRole)) {
     QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
     bool found = false;
     const QPointF saved = v2LayoutPosition(layoutPath, QStringLiteral("source"), &found);
     QVERIFY(found);
     QVERIFY(v2PointsNear(saved, moved));
   } else if (role == int(QMessageBox::DestructiveRole)) {
     QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
     QVERIFY(!QFileInfo::exists(layoutPath));
   } else {
     QVERIFY(w.isVisible());
     QVERIFY(w.isV2LayoutModified());
     QVERIFY(!w.isV2SemanticModified());
     QVERIFY(v2PointsNear(view->nodePosition(0), moved));
   }
   QCOMPARE(read(blueprintFile), original);
 }
 void v2LayoutZoomPanOnlyClose_data() {
   QTest::addColumn<int>("role");
   QTest::newRow("save") << int(QMessageBox::AcceptRole);
   QTest::newRow("discard") << int(QMessageBox::DestructiveRole);
 }
 void v2LayoutZoomPanOnlyClose() {
   QFETCH(int, role);
   QTemporaryDir project; QVERIFY(project.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);

   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path()));
   BlueprintV2View *view = w.v2View(); QVERIFY(view);
   QGraphicsView *graphics = view->graphicsView(); QVERIFY(graphics);
   const QPointF positionBefore = view->nodePosition(0);
   v2SendWheel(graphics, 120);
   const QPoint anchor = graphics->viewport()->rect().center();
   QTest::mousePress(graphics->viewport(), Qt::MiddleButton, Qt::NoModifier, anchor);
   v2SendHeldMouseMove(graphics, anchor + QPoint(90, 60), Qt::MiddleButton);
   QTest::mouseRelease(graphics->viewport(), Qt::MiddleButton, Qt::NoModifier, anchor + QPoint(90, 60));
   QVERIFY(w.isV2LayoutModified());
   QVERIFY(!w.isV2SemanticModified());
   QVERIFY(v2PointsNear(view->nodePosition(0), positionBefore)); // only the viewport moved
   const QPointF center = view->viewportCenter();
   const double zoom = view->viewportZoom();
   QCOMPARE(read(blueprintFile), original);

   PromptSequence prompts({QMessageBox::ButtonRole(role)});
   w.close();
   QCOMPARE(prompts.seen, 1);
   QCOMPARE(prompts.chosen.size(), 1);
   QCOMPARE(int(prompts.chosen.at(0)), int(QMessageBox::ButtonRole(role)));
   QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
   if (role == int(QMessageBox::AcceptRole)) {
     const QJsonObject root = QJsonDocument::fromJson(read(layoutPath)).object();
     const QJsonObject savedCenter = root.value(QStringLiteral("center")).toObject();
     QVERIFY(v2PointsNear(QPointF(savedCenter.value(QStringLiteral("x")).toDouble(),
                                   savedCenter.value(QStringLiteral("y")).toDouble()), center, 2.0));
     QVERIFY(qAbs(root.value(QStringLiteral("zoom")).toDouble() - zoom) <= 1e-6);
     QCOMPARE(read(blueprintFile), original);
   } else {
     QVERIFY(!QFileInfo::exists(layoutPath));
   }
 }
 void v2LayoutOnlyTransition_data() {
   QTest::addColumn<QString>("kind");
   QTest::addColumn<int>("role");
   for (const QString kind : {QStringLiteral("openV2"),QStringLiteral("create")})
     for (auto role : {QMessageBox::AcceptRole, QMessageBox::DestructiveRole, QMessageBox::RejectRole})
       QTest::newRow(qPrintable(kind + QString::number(int(role)))) << kind << int(role);
 }
 void v2LayoutOnlyTransition() {
   QFETCH(QString, kind);
   QFETCH(int, role);
   QTemporaryDir project, target, other;
   QVERIFY(project.isValid() && target.isValid() && other.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   QJsonObject otherDoc = QJsonDocument::fromJson(original).object();
   otherDoc.insert(QStringLiteral("projectName"), QStringLiteral("OtherProject"));
   write(other.filePath("blueprint.json"), QJsonDocument(otherDoc).toJson());
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);

   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path()));
   BlueprintV2View *view = w.v2View(); QVERIFY(view);
   view->selectAllNodes();
   const QVector<int> selection = view->selectedSourceIndices();
   QCOMPARE(selection.size(), 3);
   const QPointF before = view->nodePosition(0);
   QVERIFY(v2DragNode(w, 0, QPoint(60, 30)));
   QVERIFY(!v2PointsNear(view->nodePosition(0), before));
   view->setViewportState(QPointF(200.0, 150.0), 1.25);
   QCoreApplication::processEvents();
   const QPointF center = view->viewportCenter();
   const double zoom = view->viewportZoom();
   QVector<QPointF> positions;
   for (int i = 0; i < 3; ++i) positions << view->nodePosition(i);
   QVERIFY(w.isV2LayoutModified());
   QVERIFY(!w.isV2SemanticModified());
   QCOMPARE(read(blueprintFile), original);

   QSignalSpy loads(&w, &MainWindow::v2LoadFinished);
   QSignalSpy created(&w, &MainWindow::v2CreateFinished);
   PromptSequence prompts({QMessageBox::ButtonRole(role)});
   if (kind == QLatin1String("openV2")) w.openV2Project(other.path());
   else createBlank(w,target.path());

   const bool save = role == int(QMessageBox::AcceptRole);
   const bool cancel = role == int(QMessageBox::RejectRole);
   if (cancel) {
     if (kind == QLatin1String("openV2")) QVERIFY(v2WaitFor([&] { return !loads.isEmpty(); }));
     else { QVERIFY(v2WaitFor([&] {return !created.isEmpty();})); QVERIFY(!created.first().first().toBool()); }
     QVERIFY(w.isV2Mode());
     QVERIFY(w.isV2LayoutModified());
     QVERIFY(!w.isV2SemanticModified());
     QCOMPARE(view->selectedSourceIndices(), selection);
     for (int i = 0; i < 3; ++i) QVERIFY(v2PointsNear(view->nodePosition(i), positions.at(i)));
     QVERIFY(v2PointsNear(view->viewportCenter(), center, 2.0));
     QVERIFY(qAbs(view->viewportZoom() - zoom) <= 1e-6);
     if (kind == QLatin1String("openV2")) QVERIFY(!loads.constFirst().at(0).toBool());
   } else {
     if (kind == QLatin1String("openV2")) {
       QVERIFY(v2WaitFor([&] { return !loads.isEmpty() && loads.constFirst().at(0).toBool(); }));
       QVERIFY(w.windowTitle().contains(QStringLiteral("OtherProject")));
     } else {
       QVERIFY(v2WaitFor([&] {return !created.isEmpty() && created.first().first().toBool();}));
       QCOMPARE(w.projectDirectory(),target.path());
     }
     if (save) {
       bool found = false;
       const QPointF saved = v2LayoutPosition(layoutPath, QStringLiteral("source"), &found);
       QVERIFY(found);
       QVERIFY(v2PointsNear(saved, positions.at(0)));
     } else {
       QVERIFY(!QFileInfo::exists(layoutPath));
     }
   }
   QCOMPARE(prompts.seen, 1);
   QCOMPARE(prompts.chosen.size(), 1);
   QCOMPARE(int(prompts.chosen.at(0)), int(QMessageBox::ButtonRole(role)));
   QCOMPARE(read(blueprintFile), original);
 }
 void v2LayoutMixedClose_data() {
   QTest::addColumn<int>("role");
   QTest::newRow("save") << int(QMessageBox::AcceptRole);
   QTest::newRow("discard") << int(QMessageBox::DestructiveRole);
   QTest::newRow("cancel") << int(QMessageBox::RejectRole);
 }
 void v2LayoutMixedClose() {
   QFETCH(int, role);
   QTemporaryDir project, trust;
   QVERIFY(project.isValid() && trust.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);
   const QString bundlePath = bundle(trust);
   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path(), bundlePath));
   editProjectName(w, QStringLiteral("draft"));
   QVERIFY(w.isModified());
   QVERIFY(v2DragNode(w, 0, QPoint(60, 40)));
   const QPointF moved = w.v2View()->nodePosition(0);
   QVERIFY(w.isV2LayoutModified());
   QCOMPARE(read(blueprintFile), original);

   PromptSequence prompts({QMessageBox::ButtonRole(role)});
   w.close();
   QCOMPARE(prompts.seen, 1);
   QCOMPARE(prompts.chosen.size(), 1);
   QCOMPARE(int(prompts.chosen.at(0)), int(QMessageBox::ButtonRole(role)));
   if (role == int(QMessageBox::RejectRole)) {
     QVERIFY(w.isVisible());
     QVERIFY(w.isModified());
     QVERIFY(w.isV2SemanticModified());
     QVERIFY(w.isV2LayoutModified());
     QCOMPARE(read(blueprintFile), original);
     QVERIFY(!QFileInfo::exists(layoutPath));
   } else if (role == int(QMessageBox::AcceptRole)) {
     QVERIFY(v2WaitFor([&] { return !w.isVisible(); }, 30000));
     QVERIFY(QByteArray(read(blueprintFile)).contains("draft"));
     bool found = false;
     const QPointF saved = v2LayoutPosition(layoutPath, QStringLiteral("source"), &found);
     QVERIFY(found);
     QVERIFY(v2PointsNear(saved, moved));
   } else {
     QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
     QCOMPARE(read(blueprintFile), original);
     QVERIFY(!QFileInfo::exists(layoutPath));
   }
 }
 void v2LayoutTransitionSaveFailureRetriesAsDiscard() {
   QTemporaryDir project; QVERIFY(project.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);
   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path()));
   QVERIFY(v2DragNode(w, 0, QPoint(50, 30)));
   QVERIFY(w.isV2LayoutModified());

   QJsonObject external;
   external.insert(QStringLiteral("schemaVersion"), 1);
   external.insert(QStringLiteral("center"), QJsonObject{{"x", 0.0}, {"y", 0.0}});
   external.insert(QStringLiteral("zoom"), 1.0);
   external.insert(QStringLiteral("positions"), QJsonArray{});
   const QByteArray externalBytes = QJsonDocument(external).toJson();
   QVERIFY(QDir().mkpath(QFileInfo(layoutPath).absolutePath()));
   QFile::remove(layoutPath);
   write(layoutPath, externalBytes);

   {
     PromptSequence first({QMessageBox::AcceptRole});
     w.close();
     QVERIFY(v2WaitFor([&] { return first.seen >= 1; }));
     QTest::qWait(200);
     QVERIFY(w.isV2Mode());
     QVERIFY(w.isV2LayoutModified());
     QVERIFY(!w.isV2SemanticModified());
     QVERIFY(w.isModified());
     QCOMPARE(first.seen, 1);
     QCOMPARE(int(first.chosen.at(0)), int(QMessageBox::AcceptRole));
     QCOMPARE(read(layoutPath), externalBytes);
     QCOMPARE(read(blueprintFile), original);
   }
   // Saving is disabled after the conflict; discarding the stale layout completes the transition.
   PromptSequence retry({QMessageBox::DestructiveRole});
   w.close();
   QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
   QCOMPARE(retry.chosen.size(), 1);
   QCOMPARE(int(retry.chosen.at(0)), int(QMessageBox::DestructiveRole));
   QCOMPARE(read(layoutPath), externalBytes);
   QCOMPARE(read(blueprintFile), original);
 }
 void v2LayoutMixedB2SaveFailureRetries() {
   QTemporaryDir project, trust;
   QVERIFY(project.isValid() && trust.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);
   const QString bundlePath = bundle(trust);
   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path(), bundlePath));
   editProjectName(w, QStringLiteral("draft"));
   QVERIFY(w.isModified());
   QVERIFY(v2DragNode(w, 0, QPoint(50, 30)));
   const QPointF moved = w.v2View()->nodePosition(0);
   QVERIFY(w.isV2LayoutModified());

   // An external blueprint edit after open makes the B2 save conflict.
   const QByteArray conflicted = original + "\n";
   write(blueprintFile, conflicted);
   {
     QSignalSpy saves(&w, &MainWindow::v2SaveFinished);
     PromptSequence first({QMessageBox::AcceptRole});
     w.close();
     QVERIFY(v2WaitFor([&] { return !saves.isEmpty(); }, 30000));
     QVERIFY(!saves.constFirst().at(0).toBool());
     QVERIFY(w.isV2Mode());
     QVERIFY(w.isModified());
     QVERIFY(w.isV2SemanticModified());
     QVERIFY(!w.isV2LayoutModified()); // the layout was written first and is clean
     bool layoutSaved = false;
     const QPointF written = v2LayoutPosition(layoutPath, QStringLiteral("source"), &layoutSaved);
     QVERIFY(layoutSaved);
     QVERIFY(v2PointsNear(written, moved));
     QCOMPARE(first.seen, 1);
     QCOMPARE(int(first.chosen.at(0)), int(QMessageBox::AcceptRole));
     QCOMPARE(read(blueprintFile), conflicted);
   }
   // Restore the semantic baseline and retry the remaining save.
   write(blueprintFile, original);
   PromptSequence retry({QMessageBox::AcceptRole});
   w.close();
   QVERIFY(v2WaitFor([&] { return !w.isVisible(); }, 30000));
   QCOMPARE(retry.chosen.size(), 1);
   QCOMPARE(int(retry.chosen.at(0)), int(QMessageBox::AcceptRole));
   QVERIFY(QByteArray(read(blueprintFile)).contains("draft"));
   bool found = false;
   const QPointF saved = v2LayoutPosition(layoutPath, QStringLiteral("source"), &found);
   QVERIFY(found);
   QVERIFY(v2PointsNear(saved, moved));
 }
 void v2LayoutMixedLayoutSaveFailureKeepsBothDirty() {
   QTemporaryDir project, trust;
   QVERIFY(project.isValid() && trust.isValid());
   const QByteArray original = read(fixture("blueprint.json"));
   write(project.filePath("blueprint.json"), original);
   const QString blueprintFile = project.filePath("blueprint.json");
   const QString layoutPath = v2LayoutFilePathFor(blueprintFile);
   QFile::remove(layoutPath);
   const QString bundlePath = bundle(trust);
   MainWindow w; configure(w); w.resize(1100, 700); w.show(); QCoreApplication::processEvents();
   QVERIFY(v2Open(w, project.path(), bundlePath));
   editProjectName(w, QStringLiteral("draft"));
   QVERIFY(w.isV2SemanticModified());
   QVERIFY(v2DragNode(w, 0, QPoint(50, 30)));
   QVERIFY(w.isV2LayoutModified());

   // External layout edit after open makes the layout save conflict; layout saves first.
   QJsonObject external;
   external.insert(QStringLiteral("schemaVersion"), 1);
   external.insert(QStringLiteral("center"), QJsonObject{{"x", 0.0}, {"y", 0.0}});
   external.insert(QStringLiteral("zoom"), 1.0);
   external.insert(QStringLiteral("positions"), QJsonArray{});
   const QByteArray externalBytes = QJsonDocument(external).toJson();
   QVERIFY(QDir().mkpath(QFileInfo(layoutPath).absolutePath()));
   QFile::remove(layoutPath);
   write(layoutPath, externalBytes);

   {
     PromptSequence first({QMessageBox::AcceptRole});
     w.close();
     QVERIFY(v2WaitFor([&] { return first.seen >= 1; }));
     QTest::qWait(200);
     QVERIFY(w.isV2Mode());
     QVERIFY(w.isV2SemanticModified()); // semantic is untouched because layout saves first
     QVERIFY(w.isV2LayoutModified());
     QVERIFY(w.isModified());
     QCOMPARE(int(first.chosen.at(0)), int(QMessageBox::AcceptRole));
     QCOMPARE(read(layoutPath), externalBytes);
     QCOMPARE(read(blueprintFile), original);
   }
   // Save is disabled after the conflict; discarding both completes the transition.
   PromptSequence retry({QMessageBox::DestructiveRole});
   w.close();
   QVERIFY(v2WaitFor([&] { return !w.isVisible(); }));
   QCOMPARE(retry.chosen.size(), 1);
   QCOMPARE(int(retry.chosen.at(0)), int(QMessageBox::DestructiveRole));
   QCOMPARE(read(layoutPath), externalBytes);
   QCOMPARE(read(blueprintFile), original);
 }
 void generationPlanCreatesStartToEndWithoutProvider() {
   QTemporaryDir project, workspace;
   int requests = 0;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       ++requests;
       return new V2CandidateClient(parent);
   });
   configure(w);
   auto source = QJsonDocument::fromJson(read(v2GenerationFixture("blueprint.json"))).object();
   const auto nodes = source.value("nodes").toArray();
   const auto edges = source.value("edges").toArray();
   source["nodes"] = QJsonArray{nodes.first(), nodes.last()};
   auto flow = edges.first().toObject();
   flow["target"] = edges.at(2).toObject().value("target");
   source["edges"] = QJsonArray{flow};
   write(project.filePath("blueprint.json"), QJsonDocument(source).toJson());
   QVERIFY(v2Open(w, project.path(), v2GenerationFixture("trust.json")));
   w.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   QTRY_VERIFY_WITH_TIMEOUT(w.isV2GenerationAvailable(), 30000);
   auto *plan = w.findChild<QAction *>("generationPlanAction");
   QVERIFY(plan && plan->isEnabled());
   {
       Answers cancel({QMessageBox::RejectRole});
       plan->trigger();
       QCOMPARE(cancel.count, 1);
       QVERIFY(QDir(workspace.path()).isEmpty());
   }
   {
       Answers confirmed({QMessageBox::YesRole});
       QTimer::singleShot(0, &w, [&] { write(workspace.filePath("unrelated.txt"), "keep"); });
       plan->trigger();
       QCOMPARE(confirmed.count, 1);
       QCOMPARE(read(workspace.filePath("unrelated.txt")), QByteArray("keep"));
       QVERIFY(!QFileInfo::exists(workspace.filePath("generation-manifest.json")));
       QVERIFY(!QDir(workspace.filePath("generated-project")).exists());
       QVERIFY(QFile::remove(workspace.filePath("unrelated.txt")));
   }
   {
       Answers create({QMessageBox::YesRole});
       plan->trigger();
       QCOMPARE(create.count, 1);
   }
   QCOMPARE(requests, 0);
   QVERIFY2(QFileInfo::exists(workspace.filePath("generated-project/CMakeLists.txt")),
            qPrintable(w.findChild<QLabel *>("v2OperationStatus")->text()));
   QVERIFY(QFileInfo::exists(workspace.filePath("generation-manifest.json")));
 }

 void generationPlanPreviewAndSingleSelection() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   const auto before = files(workspace.path());
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       QCOMPARE(ui.nodes->item(0)->data(Qt::UserRole).toString(), QStringLiteral("compute"));
       QCOMPARE(ui.nodes->item(1)->data(Qt::UserRole).toString(), QStringLiteral("result"));
       QCOMPARE(ui.nodes->item(0)->checkState(), Qt::Checked);
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       QVERIFY(ui.count->text().contains('2'));
       QVERIFY(ui.start->isEnabled() && !ui.resume->isEnabled());
       // Leave without starting.
   }));
   QCoreApplication::processEvents();
   QVERIFY(requests.isEmpty());
   QCOMPARE(files(workspace.path()), before);

   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       ui.nodes->item(0)->setCheckState(Qt::Unchecked);
       ui.nodes->item(1)->setCheckState(Qt::Unchecked);
       QVERIFY(ui.count->text().contains('0') && !ui.start->isEnabled());
       ui.nodes->item(1)->setCheckState(Qt::Checked);
       QVERIFY(ui.count->text().contains('1') && ui.start->isEnabled());
       ui.start->click();
   }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList{"result"});
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList{"result"});
   QVERIFY(QFileInfo::exists(workspace.filePath("generated-project/src/modules/result/implementation/result.cpp")));
   QVERIFY(!QFileInfo::exists(workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp")));
 }

 void generationPlanReusesWorkspaceAfterAChangedRequirement() {
   QTemporaryDir project, workspace;
   QStringList requests;
   const auto clients = [&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   };
   {
       MainWindow initial(clients);
       QVERIFY(prepareGeneration(initial, project, workspace.path()));
       QVERIFY(v2UseGenerationPlan(initial, [](const PlanControls &ui) { ui.start->click(); }));
       QTRY_VERIFY(initial.findChild<CandidateReviewDialog *>());
       QPointer<CandidateReviewDialog> first = initial.findChild<CandidateReviewDialog *>();
       QVERIFY(v2AcceptAllCandidates(initial));
       QTRY_VERIFY(first.isNull() && initial.findChild<CandidateReviewDialog *>());
       QVERIFY(v2AcceptAllCandidates(initial));
       QTRY_VERIFY(!initial.findChild<CandidateReviewDialog *>());
       QCOMPARE(requests, QStringList({"compute", "result"}));
   }

   const auto source = project.filePath("blueprint.json");
   auto edited = read(source);
   edited.replace("Produce the runtime values", "Produce the runtime values every second");
   write(source, edited);
   const auto other = workspace.filePath("generated-project/src/modules/result/implementation/result.cpp");
   const auto extension = read(other) + "// keep this local extension\n";
   write(other, extension);
   const auto timestamp = QFileInfo(other).lastModified();
   const auto manifest = workspace.filePath("generation-manifest.json");
   const auto before = read(manifest);
   MainWindow revised(clients);
   configure(revised);
   QVERIFY(v2Open(revised, project.path(), v2GenerationFixture("trust.json")));
   QTRY_VERIFY_WITH_TIMEOUT(revised.isV2GenerationAvailable(), 20000);
   revised.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   v2SelectSourceIndex(revised, 2);
   QVERIFY(v2UseGenerationPlan(revised, [](const PlanControls &ui) {
       QCOMPARE(ui.nodes->item(0)->checkState(), Qt::Unchecked);
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       QCOMPARE(ui.nodes->currentRow(), 1);
   }, "generateSelectedNodeAction"));
   QVERIFY(v2UseGenerationPlan(revised, [](const PlanControls &ui) {
       QCOMPARE(ui.nodes->item(0)->checkState(), Qt::Checked);
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Unchecked);
       QVERIFY(ui.start->isEnabled());
   }));
   QCOMPARE(requests.size(), 2);
   QCOMPARE(read(manifest), before);
   QVERIFY(v2UseGenerationPlan(revised, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(revised.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList({"compute", "result", "compute"}));
   QVERIFY(read(manifest) != before);
   QVERIFY(v2AcceptAllCandidates(revised));
   QTRY_VERIFY(!revised.findChild<CandidateReviewDialog *>());
   QVERIFY(v2UseGenerationPlan(revised, [](const PlanControls &ui) {
       QVERIFY(!ui.start->isEnabled() && !ui.resume->isEnabled());
   }));
   QCOMPARE(read(other), extension);
   QCOMPARE(QFileInfo(other).lastModified(), timestamp);
   QCOMPARE(read(source), edited);

   QTemporaryDir renamed;
   write(renamed.filePath("blueprint.json"), edited.replace("\"compute\"", "\"calculate\""));
   MainWindow changedId(clients);
   configure(changedId);
   QVERIFY(v2Open(changedId, renamed.path(), v2GenerationFixture("trust.json")));
   QTRY_VERIFY_WITH_TIMEOUT(changedId.isV2GenerationAvailable(), 20000);
   changedId.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   changedId.findChild<QAction *>("generationPlanAction")->trigger();
   auto *warning = changedId.findChild<QMessageBox *>("generationPlanRemovedModules");
   QVERIFY(warning && warning->text().contains("compute") && warning->text().contains("calculate"));
   warning->close();
   QCOMPARE(requests.size(), 3);
   QCOMPARE(read(other), extension);
 }

 void generationPlanWaitsForAcceptanceAndReviewClose() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   auto *plan = w.findChild<QAction *>("generationPlanAction");
   QVERIFY(plan);
   const auto compute = workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp");
   const auto result = workspace.filePath("generated-project/src/modules/result/implementation/result.cpp");
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QPointer<CandidateReviewDialog> first = w.findChild<CandidateReviewDialog *>();
   QCOMPARE(requests, QStringList{"compute"});
   QVERIFY(!plan->isEnabled());
   QVERIFY(!QFileInfo::exists(compute) && !QFileInfo::exists(result));
   QVERIFY(v2AcceptAllCandidates(w, /*closeReview=*/false));
   QCoreApplication::processEvents();
   QVERIFY(first && first->isVisible());
   QVERIFY(QFileInfo::exists(compute));
   QCOMPARE(requests, QStringList{"compute"});
   first->close();

   QTRY_VERIFY(first.isNull() && w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList({"compute", "result"}));
   QVERIFY(!w.findChild<QPushButton *>("stopFollowingGenerationButton")->isVisible());
   QVERIFY(!QFileInfo::exists(result));
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>() && plan->isEnabled());
   QVERIFY(QFileInfo::exists(result));
   QCOMPARE(requests.size(), 2);
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       QVERIFY(!ui.start->isEnabled() && !ui.resume->isEnabled());
       for (int row = 0; row < ui.nodes->count(); ++row)
           QVERIFY(!ui.nodes->item(row)->flags().testFlag(Qt::ItemIsUserCheckable));
   }));
 }

 void generationPlanStopFollowingKeepsCurrentReview_data() {
   QTest::addColumn<bool>("acceptFirst");
   QTest::newRow("stop-before-accept") << false;
   QTest::newRow("stop-after-accept") << true;
 }
 void generationPlanStopFollowingKeepsCurrentReview() {
   QFETCH(bool, acceptFirst);
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   auto *review = w.findChild<CandidateReviewDialog *>();
   auto *stop = review->findChild<QPushButton *>("stopFollowingGenerationButton");
   const auto compute = workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp");
   const auto manifest = workspace.filePath("generation-manifest.json");
   if (acceptFirst) QVERIFY(v2AcceptAllCandidates(w, false));
   QCOMPARE(QFileInfo::exists(compute), acceptFirst);
   const auto before = read(manifest);
   QVERIFY(!before.isEmpty());
   QVERIFY(stop && stop->isVisible() && stop->isEnabled());
   stop->click();
   QVERIFY(review->isVisible());
   QVERIFY(!stop->isEnabled());
   QCOMPARE(read(manifest), before);
   if (!acceptFirst) QVERIFY(v2AcceptAllCandidates(w, false));
   review->close();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   QCoreApplication::processEvents();
   QCOMPARE(requests, QStringList{"compute"});
   QCOMPARE(read(compute), read(v2GenerationFixture("candidates/compute.cpp")));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       QVERIFY(!ui.nodes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       ui.start->click();
   }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, (QStringList{"compute", "result"}));
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
 }

 void generationPlanStopsAtPendingReviewAndResumesWithoutNewRequest() {
   QTemporaryDir project, workspace;
   int clients = 0;
   QPointer<V2DeferredClient> client;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       ++clients;
       client = new V2DeferredClient(parent);
       return client.data();
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   auto *plan = w.findChild<QAction *>("generationPlanAction");
   QVERIFY(plan);
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(client && !client->request.requestId.isNull());
   QCOMPARE(clients, 1);
   QVERIFY(!plan->isEnabled() && !w.findChild<CandidateReviewDialog *>());
   client->replyWithFixture();
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   w.findChild<CandidateReviewDialog *>()->close();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>() && plan->isEnabled());
   const auto compute = workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp");
   QVERIFY(!QFileInfo::exists(compute));
   QCOMPARE(clients, 1);

   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       auto *pending = ui.nodes->item(0);
       QCOMPARE(pending->data(Qt::UserRole).toString(), QStringLiteral("compute"));
       QVERIFY(!pending->flags().testFlag(Qt::ItemIsUserCheckable));
       QCOMPARE(pending->checkState(), Qt::Unchecked);
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       QVERIFY(ui.count->text().contains('1'));
       ui.nodes->setCurrentRow(1);
       QVERIFY(!ui.resume->isEnabled());
       ui.nodes->setCurrentRow(0);
       QVERIFY(ui.resume->isEnabled());
       ui.resume->click();
   }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QCOMPARE(clients, 1);
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>() && plan->isEnabled());
   QVERIFY(QFileInfo::exists(compute));
   QCOMPARE(clients, 1);
 }

 void generationPlanProviderChangeRequiresReconfirmation_data() {
   QTest::addColumn<bool>("resumed");
   QTest::addColumn<bool>("directRetry");
   QTest::newRow("different-model-in-queue") << false << false;
   QTest::newRow("different-endpoint-after-resume") << true << false;
   QTest::newRow("retry-from-ai-menu") << false << true;
 }
 void generationPlanProviderChangeRequiresReconfirmation() {
   QFETCH(bool, resumed);
   QFETCH(bool, directRetry);
   QTemporaryDir project, workspace;
   QStringList requests;
   AiProviderSettings lastProvider;
   MainWindow w([&](const AiProviderSettings &provider, QObject *parent) {
       lastProvider = provider;
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   const auto resumeFirst = [](const PlanControls &ui) {
       ui.nodes->setCurrentRow(0);
       QVERIFY(ui.resume->isEnabled());
       ui.resume->click();
   };
   if (resumed) {
       w.findChild<CandidateReviewDialog *>()->close();
       QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
       QVERIFY(v2UseGenerationPlan(w, resumeFirst));
   }

   auto *review = w.findChild<CandidateReviewDialog *>();
   QVERIFY(review);
   auto *stop = review->findChild<QPushButton *>("stopFollowingGenerationButton");
   auto *status = w.findChild<QLabel *>("generationStatus");
   auto *cancel = w.findChild<QAction *>("cancelGenerationAction");
   QVERIFY(stop && status && cancel);
   QCOMPARE(stop->isVisible() && stop->isEnabled(), !resumed);
   QCOMPARE(cancel->isEnabled(), !resumed);
   const auto before = status->text();
   const auto manifest = workspace.filePath("generation-manifest.json");
   const auto original = read(manifest);
   QVERIFY(!original.isEmpty());
   auto *comment = review->findChild<QPlainTextEdit *>("commentTextEdit");
   auto *add = review->findChild<QPushButton *>("addCommentButton");
   auto *submit = review->findChild<QPushButton *>("submitReviewButton");
   QVERIFY(comment && add && submit);
   comment->setPlainText("Explain the returned values.");
   add->click();
   QVERIFY(submit->isEnabled());
   // Simulate another editor changing the provider while this review is open.
   if (resumed) QSettings().setValue("ai/endpoint", "https://other.example.invalid/chat");
   else QSettings().setValue("ai/model", "different-model");
   submit->click();
   QCOMPARE(requests, QStringList{"compute"});
   auto *error = review->findChild<QLabel *>("reviewStatus");
   QVERIFY(error && error->text().contains("AI settings changed"));
   QVERIFY(!review->isRegenerating() && !cancel->isEnabled());
   QVERIFY(!stop->isVisible() || !stop->isEnabled());
   if (!resumed) QVERIFY(status->text() != before);
   QCOMPARE(read(manifest), original);
   review->close();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());

   // The AI menu does not show the plan. Confirm the destination in the
   // review itself before allowing it to retry an existing submission.
   if (directRetry) {
       QSettings().setValue("ai/endpoint", "https://next.example.invalid:8443/private/chat");
       v2SelectSourceIndex(w, 1);
       w.findChild<QAction *>("resumeReviewAction")->trigger();
       QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
       auto *summary = w.findChild<QLabel *>("reviewProviderSummary");
       auto *confirm = w.findChild<QCheckBox *>("reviewProviderConfirmation");
       auto *retry = w.findChild<QPushButton *>("retryRegenerationButton");
       QVERIFY(summary && summary->isVisible() && confirm && confirm->isVisible());
       QVERIFY(summary->text().contains("https://next.example.invalid:8443"));
       QVERIFY(summary->text().contains("different-model"));
       QVERIFY(!summary->text().contains("private"));
       QVERIFY(!confirm->isChecked() && retry && !retry->isEnabled());
       retry->click();
       QCOMPARE(requests, QStringList{"compute"});
       QCOMPARE(read(manifest), original);
       confirm->click();
   } else {
       QVERIFY(v2UseGenerationPlan(w, resumeFirst));
   }
   QCOMPARE(requests, QStringList{"compute"});
   auto *retry = w.findChild<QPushButton *>("retryRegenerationButton");
   QVERIFY(retry && retry->isVisible() && retry->isEnabled());
   QPointer<QComboBox> versions = w.findChild<QComboBox *>("reviewVersionCombo");
   QVERIFY(versions && versions->count() == 1);
   if (resumed)
       QCOMPARE(QSettings().value("ai/endpoint").toString(), QStringLiteral("https://other.example.invalid/chat"));
   retry->click();
   QCOMPARE(requests, (QStringList{"compute", "compute"}));
   if (resumed) QCOMPARE(lastProvider.endpoint.host(), QStringLiteral("other.example.invalid"));
   else QCOMPARE(lastProvider.model, QStringLiteral("different-model"));
   if (directRetry)
       QCOMPARE(lastProvider.endpoint, QUrl("https://next.example.invalid:8443/private/chat"));
   QTRY_VERIFY(versions && versions->count() == 2);
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests.size(), 2);
 }

 void directResumeConfirmsBeforeSubmittingNewFeedback() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   w.findChild<QAction *>("generateSelectedNodeAction")->trigger();
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   w.findChild<CandidateReviewDialog *>()->close();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   QVERIFY(w.setLanguage("zh_CN"));
   v2SelectSourceIndex(w, 1);
   w.findChild<QAction *>("resumeReviewAction")->trigger();
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   auto *review = w.findChild<CandidateReviewDialog *>();
   auto *comment = review->findChild<QPlainTextEdit *>("commentTextEdit");
   auto *submit = review->findChild<QPushButton *>("submitReviewButton");
   auto *confirm = review->findChild<QCheckBox *>("reviewProviderConfirmation");
   auto *accept = review->findChild<QPushButton *>("acceptCandidateButton");
   QVERIFY(comment && submit && confirm && accept);
   QVERIFY(!confirm->isVisible() && accept->isEnabled());
   comment->setPlainText("Add a comment explaining the output.");
   review->findChild<QPushButton *>("addCommentButton")->click();
   QVERIFY(confirm->isVisible() && !confirm->isChecked() && !submit->isEnabled());
   QVERIFY(confirm->text().contains(QStringLiteral("返工")));
   submit->click();
   confirm->click();
   QVERIFY(submit->isEnabled());
   QCOMPARE(requests, QStringList{"compute"});
   confirm->click();
   QVERIFY(!submit->isEnabled());
   confirm->click();
   submit->click();
   QCOMPARE(requests, (QStringList{"compute", "compute"}));
   QTRY_COMPARE(review->findChild<QComboBox *>("reviewVersionCombo")->count(), 2);
   review->close();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
 }

 void generationPlanCancelledReviewRequiresManualRetry() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   auto *cancel = w.findChild<QPushButton *>("cancelRemainingButton");
   QVERIFY(cancel && cancel->isEnabled());
   cancel->click();
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList{"compute"});
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       auto *retry = ui.nodes->item(0);
       QCOMPARE(retry->data(Qt::UserRole).toString(), QStringLiteral("compute"));
       QVERIFY(retry->flags().testFlag(Qt::ItemIsUserCheckable));
       QCOMPARE(retry->checkState(), Qt::Unchecked);
       ui.nodes->item(1)->setCheckState(Qt::Unchecked);
       QVERIFY(!ui.start->isEnabled());
       retry->setCheckState(Qt::Checked);
       QVERIFY(ui.start->isEnabled());
       ui.start->click();
   }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, (QStringList{"compute", "compute"}));
   QVERIFY(v2AcceptAllCandidates(w));
   QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
 }

 void generationPlanStopsWhenAnotherWindowAcceptsCurrentReview_data() {
   QTest::addColumn<QString>("closeAction");
   QTest::newRow("escape-with-local-files-pending") << QStringLiteral("escape");
   QTest::newRow("cancel-remaining-then-close") << QStringLiteral("cancel");
   QTest::newRow("destroy-without-finished") << QStringLiteral("destroy");
 }
 void generationPlanStopsWhenAnotherWindowAcceptsCurrentReview() {
   QFETCH(QString, closeAction);
   QTemporaryDir project, workspace;
   QStringList requests;
   const auto factory = [&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   };
   MainWindow first(factory), other(factory);
   QVERIFY(prepareGeneration(first, project, workspace.path()));
   configure(other);
   QVERIFY(v2Open(other, project.path(), v2GenerationFixture("trust.json")));
   other.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   QTRY_VERIFY_WITH_TIMEOUT(other.isV2GenerationAvailable(), 20000);
   v2SelectSourceIndex(other, 1);
   QVERIFY(v2UseGenerationPlan(first, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(first.findChild<CandidateReviewDialog *>());
   QPointer<CandidateReviewDialog> review = first.findChild<CandidateReviewDialog *>();
   auto *accept = review->findChild<QPushButton *>("acceptCandidateButton");
   auto *plan = first.findChild<QAction *>("generationPlanAction");
   QVERIFY(accept && accept->isEnabled() && plan && !plan->isEnabled());

   auto *resume = other.findChild<QAction *>("resumeReviewAction");
   QVERIFY(resume && resume->isEnabled());
   resume->trigger();
   QTRY_VERIFY(other.findChild<CandidateReviewDialog *>());
   QVERIFY(v2AcceptAllCandidates(other));
   QTRY_VERIFY(!other.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, QStringList{"compute"});
   const auto compute = workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp");
   QCOMPARE(read(compute), read(v2GenerationFixture("candidates/compute.cpp")));
   const auto accepted = files(workspace.path());
   QVERIFY(review && review->isVisible());
   if (closeAction == "cancel") {
       auto *cancel = review->findChild<QPushButton *>("cancelRemainingButton");
       QVERIFY(cancel && cancel->isEnabled());
       cancel->click();
       QVERIFY(review && review->isVisible() && !accept->isEnabled());
       review->close();
   } else if (closeAction == "escape") {
       QVERIFY(accept->isEnabled());
       QTest::keyClick(review.data(), Qt::Key_Escape);
   } else {
       review->deleteLater();
   }
   QTRY_VERIFY(review.isNull() && (plan->isEnabled() || requests.size() > 1));
   QCOMPARE(requests, QStringList{"compute"});
   QVERIFY(plan->isEnabled());
   QCOMPARE(files(workspace.path()), accepted);

   // The accepted file is preserved. Only a fresh plan may start the next module.
   QVERIFY(v2UseGenerationPlan(first, [](const PlanControls &ui) {
       QVERIFY(!ui.nodes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       ui.start->click();
   }));
   QTRY_VERIFY(first.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, (QStringList{"compute", "result"}));
   QVERIFY(v2AcceptAllCandidates(first));
   QTRY_VERIFY(!first.findChild<CandidateReviewDialog *>());
 }

 void generationPlanRequiresFreshConsentAfterAnotherWindowCancels_data() {
   QTest::addColumn<bool>("retry");
   QTest::addColumn<bool>("duringPreview");
   QTest::addColumn<bool>("sameBatch");
   QTest::newRow("new-then-cancelled") << false << false << false;
   QTest::newRow("retry-then-cancelled-again") << true << false << false;
   QTest::newRow("cancelled-during-preview") << false << true << false;
   QTest::newRow("rejected-batch-then-cancelled") << true << false << true;
 }
 void generationPlanRequiresFreshConsentAfterAnotherWindowCancels() {
   QFETCH(bool, retry);
   QFETCH(bool, duringPreview);
   QFETCH(bool, sameBatch);
   QTemporaryDir project, workspace;
   QStringList requests, otherRequests;
   const auto factory = [](QStringList &calls) {
       return [&calls](const AiProviderSettings &, QObject *parent) {
           auto *client = new V2CandidateClient(parent);
           client->requestedNodes = &calls;
           return client;
       };
   };
   MainWindow first(factory(requests)), other(factory(otherRequests));
   QVERIFY(prepareGeneration(first, project, workspace.path()));
   configure(other);
   QVERIFY(v2Open(other, project.path(), v2GenerationFixture("trust.json")));
   other.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   QTRY_VERIFY_WITH_TIMEOUT(other.isV2GenerationAvailable(), 20000);
   v2SelectSourceIndex(other, 2);
   const auto resolveResult = [&](bool rejectOnly = false) {
       auto *generate = other.findChild<QAction *>("generateSelectedNodeAction");
       if (!generate->isEnabled()) return false;
       generate->trigger();
       if (!v2WaitFor([&] { return other.findChild<CandidateReviewDialog *>(); })) return false;
       auto *dialog = other.findChild<CandidateReviewDialog *>();
       dialog->findChild<QListWidget *>("candidateFiles")->setCurrentRow(0);
       auto *button = dialog->findChild<QPushButton *>(rejectOnly ? "rejectCandidateButton" : "cancelRemainingButton");
       if (!button || !button->isEnabled()) return false;
       button->click();
       if (rejectOnly) dialog->close();
       return v2WaitFor([&] { return !other.findChild<CandidateReviewDialog *>(); });
   };
   if (retry) QVERIFY(resolveResult(sameBatch));
   QVERIFY(v2UseGenerationPlan(first, [&](const PlanControls &ui) {
       auto *result = ui.nodes->item(1);
       QCOMPARE(result->checkState(), retry ? Qt::Unchecked : Qt::Checked);
       if (retry) result->setCheckState(Qt::Checked);
       if (duringPreview) QVERIFY(resolveResult());
       ui.start->click();
   }));
   QTRY_VERIFY(first.findChild<CandidateReviewDialog *>());
   if (sameBatch) {
       // A second reviewer can cancel the batch without changing the review revision.
       const auto review = ReviewStore::loadLatest(workspace.path(), "result");
       QVERIFY(review && !review->versions.isEmpty());
       QVERIFY(GenerationService::cancelCandidate(workspace.path(), review->versions.last().generationId, "result"));
   } else if (!duringPreview) {
       QVERIFY(resolveResult());
   }
   QCOMPARE(otherRequests, QStringList(retry && !sameBatch ? 2 : 1, QStringLiteral("result")));
   const auto cancelled = read(workspace.filePath("reviews/result.json"));
   QVERIFY(!cancelled.isEmpty());
   QVERIFY(v2AcceptAllCandidates(first));
   auto *plan = first.findChild<QAction *>("generationPlanAction");
   QTRY_VERIFY(plan->isEnabled() || requests.size() > 1);
   QCOMPARE(requests, QStringList{"compute"});
   QCOMPARE(read(workspace.filePath("reviews/result.json")), cancelled);

   // Only a fresh plan can authorize a retry of the replacement review.
   QVERIFY(v2UseGenerationPlan(first, [](const PlanControls &ui) {
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Unchecked);
       QVERIFY(!ui.start->isEnabled());
       ui.nodes->setCurrentRow(1);
       QTest::keyClick(ui.nodes, Qt::Key_Space);
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       QVERIFY(ui.start->isEnabled());
       ui.start->click();
   }));
   QTRY_VERIFY(first.findChild<CandidateReviewDialog *>());
   QCOMPARE(requests, (QStringList{"compute", "result"}));
   QVERIFY(v2AcceptAllCandidates(first));
   QTRY_VERIFY(!first.findChild<CandidateReviewDialog *>());
 }

 void generationPlanDiscardsLateReplyAfterAnotherWindowCancels() {
   QTemporaryDir project, workspace;
   QPointer<V2DeferredClient> client;
   MainWindow first([&](const AiProviderSettings &, QObject *parent) {
       client = new V2DeferredClient(parent);
       return client.data();
   });
   MainWindow other([](const AiProviderSettings &, QObject *parent) { return new V2CandidateClient(parent); });
   QVERIFY(prepareGeneration(first, project, workspace.path()));
   configure(other);
   QVERIFY(v2Open(other, project.path(), v2GenerationFixture("trust.json")));
   other.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
   QTRY_VERIFY_WITH_TIMEOUT(other.isV2GenerationAvailable(), 20000);
   v2SelectSourceIndex(other, 1);
   QVERIFY(v2UseGenerationPlan(first, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(client && !client->request.requestId.isNull());
   other.findChild<QAction *>("generateSelectedNodeAction")->trigger();
   QTRY_VERIFY(other.findChild<CandidateReviewDialog *>());
   other.findChild<QPushButton *>("cancelRemainingButton")->click();
   QTRY_VERIFY(!other.findChild<CandidateReviewDialog *>());
   const auto cancelled = files(workspace.path());
   QVERIFY(client);
   client->replyWithFixture();
   auto *plan = first.findChild<QAction *>("generationPlanAction");
   QTRY_VERIFY(plan->isEnabled() || first.findChild<CandidateReviewDialog *>());
   QVERIFY(!first.findChild<CandidateReviewDialog *>());
   QCOMPARE(files(workspace.path()), cancelled);
 }

 void generationPlanChecksHistoryBeforeSending() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   auto *generate = w.findChild<QAction *>("generateSelectedNodeAction");
   for (int i = 0; i < 16; ++i) {
       QVERIFY(generate->isEnabled());
       generate->trigger();
       QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
       if (i == 15) {
           // A full history still permits resuming the pending final review.
           w.findChild<CandidateReviewDialog *>()->close();
           QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
           QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
               ui.nodes->setCurrentRow(0);
               QVERIFY(ui.resume->isEnabled());
               ui.resume->click();
           }));
           QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
       }
       w.findChild<QPushButton *>("cancelRemainingButton")->click();
       QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
   }
   QCOMPARE(requests.size(), 16);
   const auto before = files(workspace.path());
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       auto *full = ui.nodes->item(0);
       QVERIFY(!full->flags().testFlag(Qt::ItemIsUserCheckable));
       QVERIFY(full->text().contains(GenerationPlanDialog::tr("Review history full. Use a new workspace.")));
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
       ui.nodes->item(1)->setCheckState(Qt::Unchecked);
       QVERIFY(!ui.start->isEnabled());
   }));
   generate->trigger();
   QCoreApplication::processEvents();
   QCOMPARE(requests.size(), 16);
   QCOMPARE(files(workspace.path()), before);
 }

 void generationPlanStopsOnModifiedAcceptanceAndMissingReview() {
   QTemporaryDir project, workspace;
   QStringList requests;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       auto *client = new V2CandidateClient(parent);
       client->requestedNodes = &requests;
       return client;
   });
   QVERIFY(prepareGeneration(w, project, workspace.path()));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) { ui.start->click(); }));
   QTRY_VERIFY(w.findChild<CandidateReviewDialog *>());
   QVERIFY(v2AcceptAllCandidates(w, false));
   QVERIFY(!w.findChild<QAction *>("toolbarBuildAction")->isEnabled());
   const auto path = workspace.filePath("generated-project/src/modules/compute/implementation/compute.cpp");
   write(path, read(path) + "// changed\n");
   w.findChild<CandidateReviewDialog *>()->close();
   QTRY_VERIFY(w.findChild<QAction *>("generationPlanAction")->isEnabled());
   QCOMPARE(requests, QStringList{"compute"});
   QVERIFY(QFile::rename(workspace.filePath("reviews/compute.json"), workspace.filePath("review-backup.json")));
   QVERIFY(v2UseGenerationPlan(w, [](const PlanControls &ui) {
       QVERIFY(!ui.nodes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
       QCOMPARE(ui.nodes->item(1)->checkState(), Qt::Checked);
   }));
   QCOMPARE(requests.size(), 1);
 }

 void v2GenerationCompilesReviewsBuildsAndExports() {
   QTemporaryDir project, workspace, buildRoot;
   QVERIFY(project.isValid() && workspace.isValid() && buildRoot.isValid());
   const QString projectDir = v2GenerationProject(project);
   const QByteArray original = read(project.filePath(QStringLiteral("blueprint.json")));
   MainWindow w([&](const AiProviderSettings &, QObject *parent) { return new V2CandidateClient(parent); });
   configure(w);
   QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
   QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
   w.openV2Project(projectDir, v2GenerationFixture(QStringLiteral("trust.json")));
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
   w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(workspace.path());
   QVERIFY(loaded.constFirst().at(0).toBool());
   QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
   QVERIFY2(compiled.constFirst().at(0).toBool(), qPrintable(w.v2CompileError()));
   QVERIFY(w.isV2GenerationAvailable());
   QCOMPARE(read(project.filePath(QStringLiteral("blueprint.json"))), original);
   QCOMPARE(read(project.filePath(QStringLiteral("layout.json"))), QByteArray());

   const auto generateNode = [&](int sourceIndex, const QString &expectedPath, bool accept = true) {
     v2SelectSourceIndex(w, sourceIndex);
     auto *action = w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"));
     QVERIFY2(action->isEnabled(), qPrintable(w.findChild<QLabel *>(QStringLiteral("generationStatus"))->text()));
     action->trigger();
     QVERIFY(v2WaitFor([&] { return w.findChild<CandidateReviewDialog *>() != nullptr; }, 30000));
     const QString generated = workspace.filePath(QStringLiteral("generated-project/") + expectedPath);
     QVERIFY(!QFileInfo::exists(generated));
     if (accept) {
       QVERIFY(v2AcceptAllCandidates(w));
     } else {
       auto *dialog = w.findChild<CandidateReviewDialog *>();
       dialog->findChild<QListWidget *>(QStringLiteral("candidateFiles"))->setCurrentRow(0);
       auto *reject = dialog->findChild<QPushButton *>(QStringLiteral("rejectCandidateButton"));
       QVERIFY(reject && reject->isEnabled());
       reject->click();
       dialog->close();
     }
     QVERIFY(v2WaitFor([&] { return w.findChild<CandidateReviewDialog *>() == nullptr; }));
     QCOMPARE(QFileInfo::exists(generated), accept);
   };
   generateNode(1, QStringLiteral("src/modules/compute/implementation/compute.cpp"), false);
   generateNode(1, QStringLiteral("src/modules/compute/implementation/compute.cpp"));
   generateNode(2, QStringLiteral("src/modules/result/implementation/result.cpp"));
   const QByteArray controller = read(workspace.filePath(QStringLiteral("generated-project/src/runtime/workflow_controller.cpp")));
   QVERIFY(controller.contains("createModule_b04a12f6483ea24a"));
   QVERIFY(controller.contains("createModule_f6a214f7a5fcda0c"));
   QCOMPARE(read(project.filePath(QStringLiteral("blueprint.json"))), original);

   const QString snapshot = workspace.filePath(QStringLiteral("generated-project/src/contracts/source-blueprint.json"));
   const QByteArray snapshotBytes = read(snapshot);
   QVERIFY(!snapshotBytes.isEmpty());
   write(snapshot, snapshotBytes + "\n");
   const QString rejectedBuild = buildRoot.filePath(QStringLiteral("stale-build"));
   const QString rejectedExport = buildRoot.filePath(QStringLiteral("stale-export"));
   QVERIFY(QDir().mkpath(rejectedExport));
   w.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"))->setText(rejectedBuild);
   w.findChild<QLineEdit *>(QStringLiteral("exportTargetEdit"))->setText(rejectedExport);
   auto *buildLog = w.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));
   w.findChild<QAction *>(QStringLiteral("toolbarBuildAction"))->trigger();
   QVERIFY(buildLog->toPlainText().contains(QStringLiteral("Build request rejected: Generated workspace")));
   QVERIFY(!w.findChild<BuildService *>()->isRunning());
   QVERIFY(!QFileInfo::exists(rejectedBuild));
   w.findChild<QAction *>(QStringLiteral("toolbarExportAction"))->trigger();
   QVERIFY(buildLog->toPlainText().contains(QStringLiteral("Export failed: Generated workspace")));
   QVERIFY(QDir(rejectedExport).isEmpty());
   QCOMPARE(read(snapshot), snapshotBytes + "\n");
   write(snapshot, snapshotBytes);

   QString buildError;
   if (!v2BuildAndExport(w, buildRoot, &buildError)) {
     if (buildError.contains(QStringLiteral("unavailable"))) QSKIP(qPrintable(buildError));
     QFAIL(qPrintable(buildError));
   }
   if (QStringLiteral(RUNTIME_CMAKE_GENERATOR) == "Ninja") {
       auto *run = w.findChild<QAction *>("runGeneratedAction");
       auto *stop = w.findChild<QAction *>("stopGeneratedAction");
       auto *launcher = w.findChild<RuntimeLauncher *>();
       QVERIFY(run && stop && launcher);
       QVERIFY2(run->isEnabled(), qPrintable(buildLog->toPlainText().right(500)));
       QSignalSpy exited(launcher, &RuntimeLauncher::finished);
       {
           Answers cancel({QMessageBox::RejectRole});
           run->trigger();
           QCOMPARE(cancel.count, 1);
           QVERIFY(!launcher->isRunning());
       }
       {
           Answers confirm({QMessageBox::YesRole});
           run->trigger();
           QCOMPARE(confirm.count, 1);
       }
       QTRY_VERIFY(launcher->isRunning() && stop->isVisible());
       auto *status = w.findChild<QLabel *>("generationStatus");
       QVERIFY(status && status->text().contains("application running"));
       QVERIFY(!w.findChild<QAction *>("toolbarBuildAction")->isEnabled());
       QVERIFY(!w.findChild<QAction *>("openV2ProjectAction")->isEnabled());
       QVERIFY(!w.findChild<QAction *>("saveProjectAsAction")->isEnabled());
       QVERIFY(!w.close());
       QVERIFY(launcher->isRunning());
       auto *process = launcher->findChild<QProcess *>();
       QVERIFY(process);
       QTRY_COMPARE(process->state(), QProcess::Running);
       stop->trigger();
       QTRY_COMPARE_WITH_TIMEOUT(exited.size(), 1, 15000);
       QVERIFY(exited.first().at(2).toBool());
       QVERIFY(!status->text().contains("application running"));
       QVERIFY(!status->text().contains("review candidates"));
       QVERIFY(run->isEnabled());
       w.findChild<QLineEdit *>("buildDirectoryEdit")->setText(buildRoot.filePath("different"));
       QVERIFY(!run->isEnabled());
   }
 }
 void v2SourceChangeAndForgedCompileReplyInvalidateGeneration() {
   {
     QTemporaryDir project;
     QVERIFY(project.isValid());
     const QString projectDir = v2GenerationProject(project);
     MainWindow w; configure(w);
     QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
     QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
     w.openV2Project(projectDir, v2GenerationFixture(QStringLiteral("trust.json")));
     QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
     QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
     QVERIFY(compiled.constFirst().at(0).toBool());
     QVERIFY(w.isV2GenerationAvailable());
     write(project.filePath(QStringLiteral("blueprint.json")), read(project.filePath(QStringLiteral("blueprint.json"))) + "\n");
     QSignalSpy recompiled(&w, &MainWindow::v2CompileFinished);
     w.recompileV2Project();
     QTRY_COMPARE_WITH_TIMEOUT(recompiled.size(), 1, 30000);
     QVERIFY(!recompiled.constFirst().at(0).toBool());
     QVERIFY(!w.isV2GenerationAvailable());
     QVERIFY2(w.v2CompileError().contains(QStringLiteral("changed")), qPrintable(w.v2CompileError()));
     QVERIFY(!w.findChild<CandidateReviewDialog *>());
   }
   {
     QTemporaryDir project, runtime;
     QVERIFY(project.isValid() && runtime.isValid());
     const QString projectDir = v2GenerationProject(project);
     const QByteArray original = read(project.filePath(QStringLiteral("blueprint.json")));
     const auto protocol = QUrl::fromLocalFile(
         QFileInfo(QStringLiteral(V2_READER_ENTRY)).dir().filePath(QStringLiteral("blueprint-document-protocol.js")))
                               .toString();
     write(runtime.filePath(QStringLiteral("forged.cjs")),
           ("let s='';process.stdin.on('data',d=>s+=d);process.stdin.on('end',async()=>{const r=JSON.parse(s);"
            "if(r.operation!=='compile'){const api=await import('" + protocol + "');"
            "process.stdout.write(JSON.stringify(await api.handleBlueprintDocumentRequest(r)));return;}"
            "process.stdout.write(JSON.stringify({protocolVersion:2,requestId:r.requestId,operation:'compile',canGenerate:true,"
            "result:{status:'compiled',documentSha256:r.expectedSha256,coreIrSha256:'a'.repeat(64),unitIrSha256:'b'.repeat(64),"
            "projectId:'forged',projectName:'forged',targetIR:{}}}));});").toUtf8());
     MainWindow w;
     w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), runtime.filePath(QStringLiteral("forged.cjs")));
     QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
     QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
     w.openV2Project(projectDir, v2GenerationFixture(QStringLiteral("trust.json")));
     QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
     QVERIFY(loaded.constFirst().at(0).toBool());
     QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
     QVERIFY(!compiled.constFirst().at(0).toBool());
     QVERIFY(!w.isV2GenerationAvailable());
     QVERIFY(!w.v2CompileError().isEmpty());
     QVERIFY(!w.findChild<CandidateReviewDialog *>());
     QCOMPARE(read(project.filePath(QStringLiteral("blueprint.json"))), original);
   }
 }
 void v2UnsupportedGraphAndCancelledGenerationStayClosed() {
   {
     QTemporaryDir project, trust;
     QVERIFY(project.isValid() && trust.isValid());
     QJsonObject document = QJsonDocument::fromJson(read(v2GenerationFixture(QStringLiteral("blueprint.json")))).object();
     QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
     QJsonObject clone = nodes.at(1).toObject();
     clone.insert(QStringLiteral("id"), QStringLiteral("compute2"));
     nodes.append(clone);
     document.insert(QStringLiteral("nodes"), nodes);
     QJsonArray edges = document.value(QStringLiteral("edges")).toArray();
     edges.append(QJsonObject{{"id", "branch"}, {"kind", "control"},
                              {"source", QJsonObject{{"nodeId", "start"}, {"portId", "flow-out"}}},
                              {"target", QJsonObject{{"nodeId", "compute2"}, {"portId", "flow-in"}}}});
     document.insert(QStringLiteral("edges"), edges);
     write(project.filePath(QStringLiteral("blueprint.json")), QJsonDocument(document).toJson());
     MainWindow w; configure(w);
     QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
     QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
     w.openV2Project(project.path(), v2GenerationFixture(QStringLiteral("trust.json")));
     QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
     QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
     QVERIFY(!compiled.constFirst().at(0).toBool());
     QVERIFY(w.v2CompileError().contains(QStringLiteral("QT_CONTROL_FLOW_NOT_LINEAR")));
     QVERIFY(!w.isV2GenerationAvailable());
   }
   {
     QTemporaryDir project, workspace;
     QVERIFY(project.isValid() && workspace.isValid());
     const QString projectDir = v2GenerationProject(project);
     V2DeferredClient *client = nullptr;
     MainWindow w([&](const AiProviderSettings &, QObject *parent) {
       client = new V2DeferredClient(parent);
       return client;
     });
     configure(w);
     QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
     QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
     w.openV2Project(projectDir, v2GenerationFixture(QStringLiteral("trust.json")));
     QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
     w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(workspace.path());
     QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
     QVERIFY(compiled.constFirst().at(0).toBool());
     v2SelectSourceIndex(w, 1);
     auto *generate = w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"));
     QVERIFY(generate->isEnabled());
     generate->trigger();
     QVERIFY(client);
     QVERIFY(QFileInfo::exists(workspace.filePath(QStringLiteral("generated-project/src/runtime/workflow_controller.cpp"))));
     auto *cancel = w.findChild<QAction *>(QStringLiteral("cancelGenerationAction"));
     QVERIFY(cancel->isEnabled());
     cancel->trigger();
     QTest::qWait(300);
     QVERIFY(!w.findChild<CandidateReviewDialog *>());
     QVERIFY(!QFileInfo::exists(workspace.filePath(QStringLiteral("candidates"))));
   }
 }
 void v2LateGenerationReplyCannotCrossProjectSwitch() {
   QTemporaryDir firstProject, secondProject, workspace;
   QVERIFY(firstProject.isValid() && secondProject.isValid() && workspace.isValid());
   const QString firstDir = v2GenerationProject(firstProject);
   const QString secondDir = v2GenerationProject(secondProject);
   V2DeferredClient *client = nullptr;
   MainWindow w([&](const AiProviderSettings &, QObject *parent) {
     client = new V2DeferredClient(parent);
     return client;
   });
   configure(w);
   QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
   QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
   w.openV2Project(firstDir, v2GenerationFixture(QStringLiteral("trust.json")));
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
   w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(workspace.path());
   QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
   QVERIFY(compiled.constFirst().at(0).toBool());
   v2SelectSourceIndex(w, 1);
   QVERIFY(w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"))->isEnabled());
   w.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"))->trigger();
   QVERIFY(client);
   QPointer<V2DeferredClient> retained = client;
   w.openV2Project(secondDir, v2GenerationFixture(QStringLiteral("trust.json")));
   QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 2, 30000);
   QVERIFY(loaded.constLast().at(0).toBool());
   QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 2, 30000);
   QVERIFY(compiled.constLast().at(0).toBool());
   QCOMPARE(w.projectDirectory(), secondDir);
   if (retained) retained->replyWithFixture();
   QTest::qWait(300);
   QVERIFY(!w.findChild<CandidateReviewDialog *>());
   QVERIFY(!QFileInfo::exists(workspace.filePath(QStringLiteral("candidates"))));
   QVERIFY(w.isV2GenerationAvailable());
 }
};
QTEST_MAIN(BlueprintV2GuiTest)
#include "tst_blueprint_v2_gui.moc"
