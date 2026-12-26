#include "ai/ai_client.h"
#include "app/blueprint_suggestion_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "ai/ai_provider_settings.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_view.h"
#include "app/main_window.h"

#include <QAction>
#include <QComboBox>
#include <QFile>
#include <QGraphicsView>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QStatusBar>
#include <QTableWidget>
#include <QToolButton>
#include <QtTest>

namespace {
QByteArray bytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct Provider {
    int created = 0;
    int requests = 0;
    QByteArray response;
    QString sent;
    bool timeout = false;
};

class FakeClient : public IAiClient
{
public:
    FakeClient(Provider &provider, QObject *parent) : IAiClient(parent), state(provider) { ++state.created; }
    void generate(const AiRequest &request) override
    {
        ++state.requests;
        state.sent = request.prompt;
        if (state.timeout) emit requestFailed(request.requestId, {AiErrorKind::Timeout, 0, "private server text"});
        else emit responseReady(request.requestId, state.response);
    }
private:
    Provider &state;
};

struct Project {
    QTemporaryDir dir;
    Provider provider;
    MainWindow window{[this](const AiProviderSettings &, QObject *owner) {
        return new FakeClient(provider, owner);
    }};
    QAction *action = window.findChild<QAction *>("suggestBlueprintAction");

    QString file() const { return dir.filePath("blueprint.json"); }
    Project()
    {
        window.setV2ReaderConfiguration(V2_NODE_EXECUTABLE, V2_READER_ENTRY);
        window.resize(1100, 700);
        window.show();
    }
    bool create(const QString &bundle = V2_EDITOR_TRUST_FILE)
    {
        QSignalSpy created(&window, &MainWindow::v2CreateFinished);
        window.createV2Project(dir.path(), "counter", "Counter", "org.blueprint.qt/widgets",
            QJsonDocument::fromJson(bytes(bundle)).object());
        return (created.count() || created.wait(20000)) && created.first().first().toBool() && action && action->isEnabled();
    }
    BlueprintSuggestionDialog *open()
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (!action || !action->isEnabled()) return nullptr;
        action->trigger();
        return window.findChild<BlueprintSuggestionDialog *>();
    }
};

QPushButton *button(QDialog *d, const char *name) { return d->findChild<QPushButton *>(name); }
QPlainTextEdit *text(QDialog *d, const char *name) { return d->findChild<QPlainTextEdit *>(name); }
QString status(QDialog *d) { return d->findChild<QLabel *>("suggestionStatus")->text(); }
void local(QDialog *d, const QString &prompt)
{
    text(d, "suggestionPrompt")->setPlainText(prompt);
    button(d, "suggestionLocal")->click();
}
bool capture(QWidget *window, const QString &file)
{
    const QString path = qEnvironmentVariable("BLUEPRINT_P2F4_SCREENSHOTS");
    if (path.isEmpty()) return true;
    QCoreApplication::processEvents();
    return QDir().mkpath(path) && window->grab().save(QDir(path).filePath(file));
}
void answer(QDialog *d, QMessageBox::StandardButton choice)
{
    bool answered = false;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, d, [d, choice, &answered] {
        auto *box = d->findChild<QMessageBox *>("suggestionSendConfirmation");
        if (box && box->isVisible() && !answered) {
            answered = true;
            box->button(choice)->click();
        }
    });
    poll.start(10);
    button(d, "suggestionOnline")->click();
    QTRY_VERIFY_WITH_TIMEOUT(answered || !text(d, "suggestionPrompt")->isReadOnly(), 20000);
}
}

class BlueprintSuggestionTest : public QObject
{
    Q_OBJECT
    QTemporaryDir settings;
private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName("QtBlueprintSuggestionsTest");
        QCoreApplication::setApplicationName("QtBlueprintSuggestionsTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        QVERIFY(QFile::exists(V2_READER_ENTRY));
        QVERIFY(QFile::exists(V2_NODE_EXECUTABLE));
    }
    void init() { QSettings().clear(); }
    void emptyCanvasShowsGuidanceUntilAnExplicitCheck()
    {
        Project p;
        QSignalSpy checked(&p.window, &MainWindow::v2CompileFinished);
        QVERIFY(p.create());
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 30000);
        QVERIFY(!checked.first().first().toBool());
        QVERIFY(p.window.v2View()->operationStatus().isEmpty());
        QVERIFY(!p.window.findChild<QAction *>("toolbarBuildAction")->isEnabled());
        auto *guide = p.window.findChild<QLabel *>("v2EmptyCanvasGuide");
        QVERIFY(guide);
        p.window.resize(1024, 640);
        for (const auto *locale : {"zh_CN", "en"}) {
            QVERIFY(p.window.setLanguage(locale));
            QTRY_VERIFY(guide->isVisible() && guide->width() > 0);
            QTRY_VERIFY(guide->height() >= guide->heightForWidth(guide->width()));
            QCOMPARE(p.window.statusBar()->currentMessage(),
                     MainWindow::tr("Keep one Start and one End node, connect the steps and press F5."));
            QVERIFY(p.window.v2View()->operationStatus().isEmpty());
        }
        auto *check = p.window.findChild<QAction *>("saveAndCheckAction");
        QVERIFY(check && check->isEnabled());
        check->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 2, 30000);
        QVERIFY(!checked.last().first().toBool());
        QVERIFY(p.window.v2View()->operationStatus().contains("F5"));
    }

    void counterIsOneUndoableDraftAndPreservesUserEdits()
    {
        Project p;
        QVERIFY(p.create());
        const auto original = bytes(p.file());
        auto *start = p.window.findChild<QToolButton *>("v2EmptyDraft");
        QVERIFY(start && start->defaultAction() == p.action);
        QTRY_VERIFY(start->isVisible() && start->isEnabled());
        auto *guide = p.window.findChild<QLabel *>("v2EmptyCanvasGuide");
        QVERIFY(guide && guide->isVisible());
        QVERIFY(guide->text().contains("AI"));
        QTest::mouseClick(start, Qt::LeftButton);
        auto *d = p.window.findChild<BlueprintSuggestionDialog *>();
        QVERIFY(d);
        auto *prompt = text(d, "suggestionPrompt");
        prompt->setPlainText(QStringLiteral("做一个按钮计数器，每点击一次加一"));
        prompt->setFocus();
        QTRY_VERIFY(prompt->hasFocus());
        const auto description = prompt->toPlainText();
        QTest::keyClick(prompt, Qt::Key_Return);
        QVERIFY(prompt->toPlainText().contains(QLatin1Char('\n')));
        prompt->setPlainText(description);
        QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(prompt->toPlainText(), description);
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(bytes(p.file()), original);
        QCOMPARE(d->findChild<QTableWidget *>("suggestionChanges")->rowCount(), 9);
        d->findChild<QTabWidget *>("suggestionTabs")->setCurrentIndex(1);
        QVERIFY(!d->findChild<QGraphicsView *>("suggestionCanvas")->scene()->items().isEmpty());
        // Apply a manual name through the same validation pipeline as generated edits.
        auto *details = text(d, "suggestionDetails");
        auto edits = QJsonDocument::fromJson(details->toPlainText().toUtf8()).array();
        auto page = edits.at(2).toObject();
        auto props = page["properties"].toObject();
        props["name"] = "My handmade panel";
        page["properties"] = props;
        edits.replace(2, page);
        details->setPlainText(QString::fromUtf8(QJsonDocument(edits).toJson()));
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        button(d, "suggestionValidate")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        button(d, "suggestionApply")->click();
        QVERIFY(p.window.isV2SemanticModified());
        QVERIFY(!start->isVisible());
        const QString before = p.window.v2AcceptedSourceText();
        QVERIFY(before.contains("My handmade panel"));
        QVERIFY(before.contains("increment by 1"));
        QCOMPARE(bytes(p.file()), original);
        p.window.undoV2();
        QTRY_VERIFY(start->isVisible());
        QCOMPARE(p.window.v2AcceptedSourceText().toUtf8(), original);
        p.window.redoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), before);
        const auto layout = p.window.v2View()->exportLayout().positions;
        QVERIFY(!layout.isEmpty());
        d = p.open();
        QVERIFY(d);
        prompt = text(d, "suggestionPrompt");
        prompt->setPlainText("Change the step to 2");
        prompt->setFocus();
        QTest::keyClick(prompt, Qt::Key_Enter, Qt::ControlModifier | Qt::KeypadModifier);
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        auto *changes = d->findChild<QTableWidget *>("suggestionChanges");
        QCOMPARE(changes->rowCount(), 1);
        QVERIFY(changes->item(0, 0)->text().contains("increment by 2"));
        QVERIFY(changes->rowHeight(0) > changes->fontMetrics().height() * 2);
        button(d, "suggestionApply")->click();
        auto expected = before;
        expected.replace("increment by 1", "increment by 2");
        QCOMPARE(p.window.v2AcceptedSourceText(), expected);
        QCOMPARE(p.window.v2View()->exportLayout().positions, layout);
        p.window.undoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), before);
        p.window.redoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), expected);
        QSignalSpy saved(&p.window, &MainWindow::v2SaveFinished);
        QVERIFY(p.window.saveProject());
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 20000);
        QVERIFY(saved.first().first().toBool());
        QCOMPARE(bytes(p.file()), expected.toUtf8());
        QTRY_VERIFY_WITH_TIMEOUT(p.window.isV2GenerationAvailable(), 20000);
        QCOMPARE(p.provider.created, 0);

        // The same scalar edit in reverse collapses to the existing disk baseline.
        d = p.open();
        QVERIFY(d);
        local(d, "Change the step to 1");
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        button(d, "suggestionApply")->click();
        QCOMPARE(p.window.v2AcceptedSourceText(), before);
        d = p.open();
        QVERIFY(d);
        local(d, "Change the step to 2");
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        button(d, "suggestionApply")->click();
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(p.window.v2AcceptedSourceText(), expected);
        p.window.undoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), before);
        p.window.redoV2();
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(bytes(p.file()), expected.toUtf8());
    }

    void cancelledInvalidAndStalePreviewsDoNotCommit()
    {
        Project p;
        QVERIFY(p.create());
        const auto original = bytes(p.file());
        auto *d = p.open();
        QVERIFY(d);
        local(d, "Button counter");
        d->reject();
        d = p.open();
        QVERIFY(d);
        local(d, "Button counter");
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        auto *edge = d->findChild<QComboBox *>("suggestionEdge");
        auto *to = d->findChild<QComboBox *>("suggestionTo");
        QCOMPARE(edge->count(), 5);
        edge->setCurrentIndex(4);
        const auto wrong = to->findText("page.message-in", Qt::MatchStartsWith);
        QVERIFY(wrong >= 0);
        to->setCurrentIndex(wrong);
        emit to->activated(wrong);
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        button(d, "suggestionValidate")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!text(d, "suggestionPrompt")->isReadOnly(), 20000);
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(bytes(p.file()), original);
        const auto right = to->findText("page.count-in", Qt::MatchStartsWith);
        QVERIFY(right >= 0);
        to->setCurrentIndex(right);
        emit to->activated(right);
        button(d, "suggestionValidate")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        QFile changed(p.file());
        QVERIFY(changed.open(QIODevice::WriteOnly | QIODevice::Append));
        QCOMPARE(changed.write(" "), 1);
        changed.close();
        button(d, "suggestionApply")->click();
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(bytes(p.file()), original + " ");
        QCOMPARE(p.provider.created, 0);
    }

    void offlineExampleDoesNotCreateAnOnlineClient()
    {
        Project p;
        QSignalSpy loaded(&p.window, &MainWindow::v2LoadFinished);
        p.window.openOfflineExample(p.dir.path());
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 30000);
        QVERIFY(loaded.first().first().toBool());
        QTRY_VERIFY_WITH_TIMEOUT(p.action && p.action->isEnabled(), 20000);
        auto *d = p.open();
        QVERIFY(d);
        auto *online = button(d, "suggestionOnline");
        QVERIFY(online->isHidden());
        text(d, "suggestionPrompt")->setPlainText("Connect all compatible ports");
        QVERIFY(!online->isEnabled());
        online->click();
        d->reject();
        QCOMPARE(p.provider.created, 0);
    }

    void providerDoesNotReceivePrivateProjectData_data()
    {
        QTest::addColumn<bool>("nested");
        QTest::newRow("private-extension") << false;
        QTest::newRow("malformed-description") << true;
    }

    void providerDoesNotReceivePrivateProjectData()
    {
        QFETCH(bool, nested);
        Project p;
        QVERIFY(p.create());
        auto *d = p.open();
        QVERIFY(d);
        local(d, "Make a button counter");
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        button(d, "suggestionApply")->click();
        auto doc = QJsonDocument::fromJson(p.window.v2AcceptedSourceText().toUtf8()).object();
        const QJsonObject secret{{"private", "LOCAL_ONLY_MARKER"}};
        doc["extensions"] = QJsonObject{{"org.example", secret}};
        if (nested) {
            auto nodes = doc["nodes"].toArray();
            auto node = nodes.at(1).toObject();
            auto properties = node["properties"].toObject();
            properties["description"] = secret;
            node["properties"] = properties;
            nodes.replace(1, node);
            doc["nodes"] = nodes;
        }
        Project other;
        QFile file(other.file());
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(QJsonDocument(doc).toJson()) > 0);
        file.close();
        QSignalSpy loaded(&other.window, &MainWindow::v2LoadFinished);
        other.window.openV2Project(other.dir.path(), V2_EDITOR_TRUST_FILE);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 30000);
        QVERIFY(loaded.first().first().toBool());
        d = other.open();
        QVERIFY(d);
        text(d, "suggestionPrompt")->setPlainText("Change the step to 2");
        answer(d, QMessageBox::Yes);
        QCOMPARE(other.provider.requests, nested ? 0 : 1);
        QVERIFY(!other.provider.sent.contains("LOCAL_ONLY_MARKER"));
        if (!nested) QVERIFY(other.provider.sent.contains("count-out"));
        QVERIFY(!other.window.isV2SemanticModified());
        d->reject();
    }

    void typedWorkflowClarifiesThenAppliesAndCompiles()
    {
        Project p;
        QVERIFY(p.window.setLanguage("zh_CN"));
        QVERIFY(p.create(BlueprintV2ProjectDialog::pipelineBundlePath()));
        const auto original = bytes(p.file());
        auto *d = p.open();
        QVERIFY(d);
        auto *prompt = text(d, "suggestionPrompt");
        auto *apply = button(d, "suggestionApply");
        local(d, QStringLiteral("读入观测站列表，按名称或者按海拔排序"));
        QTRY_VERIFY_WITH_TIMEOUT(!prompt->isReadOnly(), 30000);
        QVERIFY2(status(d).contains(QStringLiteral("选项")), qPrintable(status(d)));
        QTRY_VERIFY(prompt->hasFocus());
        QVERIFY(!apply->isEnabled());
        QVERIFY(!p.window.isV2SemanticModified());
        QCOMPARE(p.provider.requests, 0);
        QVERIFY(capture(d, "clarify.png"));

        prompt->setPlainText(QStringLiteral("读入观测站列表，去重，按海拔排序，显示结果"));
        QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        auto *source = d->findChild<QLabel *>("suggestionOrigin");
        QVERIFY(source && source->text().contains(QStringLiteral("离线规则")));
        QCOMPARE(d->findChild<QTabWidget *>("suggestionTabs")->currentIndex(), 1);
        auto *canvas = d->findChild<QGraphicsView *>("suggestionCanvas");
        QTRY_VERIFY(canvas->isVisible());
        QTRY_VERIFY(canvas->viewport()->rect().contains(canvas->mapFromScene(canvas->scene()->itemsBoundingRect()).boundingRect()));
        QVERIFY(capture(d, "workflow.png"));
        auto *zoom = d->findChild<QToolButton *>("suggestionZoomIn");
        auto *fit = d->findChild<QToolButton *>("suggestionFit");
        QVERIFY(zoom && zoom->isVisible() && fit && fit->isVisible());
        const auto whole = canvas->transform().m11();
        QTest::mouseClick(zoom, Qt::LeftButton);
        QVERIFY(canvas->transform().m11() > whole);
        QTest::mouseClick(fit, Qt::LeftButton);
        QVERIFY(qAbs(canvas->transform().m11() - whole) < 0.01);
        QCOMPARE(bytes(p.file()), original);
        QTest::mouseClick(apply, Qt::LeftButton);
        QVERIFY(p.window.isV2SemanticModified());
        const auto draft = p.window.v2AcceptedSourceText();
        QVERIFY(draft.contains("org.blueprint.qt/list-transform"));
        auto *view = p.window.v2View();
        const auto positions = view->exportLayout().positions;
        QCOMPARE(positions.size(), 6);
        const auto graph = view->graphicsView();
        for (const auto &position : positions)
            QTRY_VERIFY(graph->viewport()->rect().contains(graph->mapFromScene(position + QPointF(130, 60))));
        p.window.undoV2();
        QCOMPARE(p.window.v2AcceptedSourceText().toUtf8(), original);
        p.window.redoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), draft);

        d = p.open();
        QVERIFY(d);
        local(d, QStringLiteral("再添加过滤无效记录"));
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        QVERIFY(capture(d, "follow-up.png"));
        button(d, "suggestionApply")->click();
        const auto updated = p.window.v2AcceptedSourceText();
        QVERIFY(updated.contains(QStringLiteral("过滤无效记录")));
        const auto inserted = view->exportLayout().positions;
        QCOMPARE(inserted.size(), 7);
        for (auto it = positions.cbegin(); it != positions.cend(); ++it)
            QCOMPARE(inserted.value(it.key()), it.value());
        p.window.undoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), draft);
        p.window.redoV2();
        QCOMPARE(p.window.v2AcceptedSourceText(), updated);
        QCOMPARE(bytes(p.file()), original);
        QSignalSpy saved(&p.window, &MainWindow::v2SaveFinished);
        QVERIFY(p.window.saveProject());
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 30000);
        QVERIFY(saved.first().first().toBool());
        QCOMPARE(bytes(p.file()), updated.toUtf8());
        QTRY_VERIFY_WITH_TIMEOUT(p.window.isV2GenerationAvailable(), 30000);
        QCOMPARE(p.provider.created, 0);
    }

    void aiCanClarifyOrProposeTypedEditsWithSeparateConsent()
    {
        Project p;
        QVERIFY(p.window.setLanguage("en"));
        QVERIFY(p.create(BlueprintV2ProjectDialog::pipelineBundlePath()));
        auto *d = p.open();
        QVERIFY(d);
        local(d, "Read a binary file, verify the frame length and display it");
        auto *apply = button(d, "suggestionApply");
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        const auto valid = text(d, "suggestionDetails")->toPlainText().toUtf8();
        QVERIFY(valid.contains("bytes-transform"));
        auto *source = d->findChild<QLabel *>("suggestionOrigin");
        QVERIFY(source && source->text().contains("Offline"));
        p.provider.response = R"({"clarify":"input"})";
        answer(d, QMessageBox::Cancel);
        QCOMPARE(p.provider.created, 0);
        QVERIFY(apply->isEnabled());
        answer(d, QMessageBox::Yes);
        QVERIFY(status(d).contains("input"));
        QVERIFY(!apply->isEnabled());
        QVERIFY(!button(d, "suggestionValidate")->isEnabled());
        QVERIFY(p.provider.sent.contains("QByteArray"));
        QVERIFY(!p.provider.sent.contains("trustedLocks"));
        QVERIFY(!p.provider.sent.contains(p.dir.path()));
        p.provider.response = R"({"clarify":"<b>provider text</b>"})";
        answer(d, QMessageBox::Yes);
        QVERIFY(!status(d).contains("provider text"));
        QVERIFY(!apply->isEnabled());
        p.provider.response = valid;
        answer(d, QMessageBox::Yes);
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        QCOMPARE(p.provider.requests, 3);
        QVERIFY(source->text().contains("AI model"));
        text(d, "suggestionDetails")->appendPlainText(" ");
        button(d, "suggestionValidate")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        QVERIFY(source->text().contains("Edited proposal"));
        QCOMPARE(p.provider.requests, 3);
        d->reject();
        QVERIFY(!p.window.canUndoV2());
    }

    void preflightKeepsAnOfflineProposalAndNeverDispatchesKnownInvalidRequests()
    {
        Project p;
        QVERIFY(p.window.setLanguage("en"));
        QVERIFY(p.create(BlueprintV2ProjectDialog::pipelineBundlePath()));
        auto *d = p.open();
        QVERIFY(d);
        local(d, "Load the invoice, ask for approval, then send it by email");
        auto *apply = button(d, "suggestionApply");
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        const auto proposal = text(d, "suggestionDetails")->toPlainText();
        answer(d, QMessageBox::Yes);
        QCOMPARE(p.provider.created, 0);
        QVERIFY(status(d).contains("approval") || status(d).contains("confirmation"));
        QVERIFY(apply->isEnabled());
        QCOMPARE(text(d, "suggestionDetails")->toPlainText(), proposal);
        text(d, "suggestionDetails")->appendPlainText(" ");
        button(d, "suggestionValidate")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(apply->isEnabled(), qPrintable(status(d)), 30000);
        text(d, "suggestionPrompt")->setPlainText("Move data between two independent windows");
        answer(d, QMessageBox::Yes);
        QCOMPARE(p.provider.created, 0);
        QVERIFY(!apply->isEnabled());
        QVERIFY(status(d).contains("window"));
        QVERIFY(!p.window.canUndoV2());
        d->reject();
    }

    void delayedPreflightCannotOutliveConsent_data()
    {
        QTest::addColumn<QString>("scenario");
        for (const auto *scenario : {"closed", "changed-on-disk", "changed-before-send",
                                     "changed-model", "repeated-clicks", "malformed-check"})
            QTest::newRow(scenario) << QString::fromLatin1(scenario);
    }

    void delayedPreflightCannotOutliveConsent()
    {
        QFETCH(QString, scenario);
        Project p;
        QVERIFY(p.window.setLanguage("en"));
        QVERIFY(p.create());
        QPointer<BlueprintSuggestionDialog> d = p.open();
        QVERIFY(d);
        QTemporaryDir dir;
        QFile script(dir.filePath("slow.cjs"));
        QVERIFY(script.open(QIODevice::WriteOnly));
        const QByteArray body = R"JS(
const req = JSON.parse(require("node:fs").readFileSync(0, "utf8"));
if (req.preflight !== true || req.edits !== undefined) process.exit(1);
const reply = { protocolVersion: 2, operation: "suggest", requestId: req.requestId, canGenerate: false,
  result: { status: "eligible", canGenerate: false, writeState: "not-written" } };
if (req.prompt === "bad reply") reply.result.edits = [];
setTimeout(() => process.stdout.write(JSON.stringify(reply)), 250);
)JS";
        QCOMPARE(script.write(body), body.size());
        script.close();
        auto *reader = d->findChild<BlueprintV2Reader *>();
        QVERIFY(reader);
        reader->setConfiguration(V2_NODE_EXECUTABLE, script.fileName());
        QSignalSpy replies(reader, &BlueprintV2Reader::finished);
        auto *prompt = text(d, "suggestionPrompt");
        prompt->setPlainText(scenario == "malformed-check" ? "bad reply" : "Make a counter");
        auto *online = button(d, "suggestionOnline");
        online->click();
        QVERIFY(prompt->isReadOnly());
        QVERIFY(!online->isEnabled());
        online->click();
        QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(p.provider.created, 0);
        if (scenario == "closed") {
            d->reject();
            QTRY_VERIFY(!d);
            QTest::qWait(400);
            QCOMPARE(replies.size(), 0);
            QCOMPARE(p.provider.created, 0);
            return;
        }
        const auto touch = [&] {
            QFile file(p.file());
            return file.open(QIODevice::WriteOnly | QIODevice::Append) && file.write(" ") == 1 && file.flush();
        };
        if (scenario == "changed-on-disk") QVERIFY(touch());
        QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 1, 20000);
        QCOMPARE(p.provider.created, 0);
        auto *confirm = d->findChild<QMessageBox *>("suggestionSendConfirmation");
        if (scenario == "changed-on-disk" || scenario == "malformed-check") {
            QVERIFY(!confirm);
            QVERIFY(!prompt->isReadOnly());
            QVERIFY(!status(d).isEmpty());
        } else {
            QVERIFY(confirm);
            QCOMPARE(confirm->defaultButton(), confirm->button(QMessageBox::Cancel));
            QVERIFY(confirm->text().contains("charge"));
            if (scenario == "changed-before-send") QVERIFY(touch());
            const auto previous = AiProviderSettings::load(QSettings());
            QSettings settings;
            if (scenario == "changed-model") {
                auto modified = previous;
                modified.model = "updated-model";
                QVERIFY(modified.save(settings));
            }
            p.provider.response = R"({"clarify":"order"})";
            confirm->button(QMessageBox::Yes)->click();
            if (scenario == "changed-model") QVERIFY(previous.save(settings));
        }
        QCOMPARE(p.provider.requests, scenario == "repeated-clicks" ? 1 : 0);
        QCOMPARE(p.provider.created, p.provider.requests);
        QVERIFY(!p.window.canUndoV2());
        d->reject();
    }

    void providerIsOptInAndUsesTheSameValidation()
    {
        Project p;
        QVERIFY(p.create());
        auto *d = p.open();
        QVERIFY(d);
        local(d, "Make a button counter");
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        const auto valid = text(d, "suggestionDetails")->toPlainText().toUtf8();
        text(d, "suggestionPrompt")->setPlainText("Create a counter with a button");
        QCOMPARE(text(d, "suggestionDetails")->toPlainText().toUtf8(), valid);
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        answer(d, QMessageBox::Cancel);
        QCOMPARE(p.provider.created, 0);
        p.provider.timeout = true;
        answer(d, QMessageBox::Yes);
        QVERIFY(status(d).contains("timed out"));
        QVERIFY(!status(d).contains("private server text"));
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        p.provider.timeout = false;
        p.provider.response = R"([{"kind":"remove-node","nodeId":"start","edgeIds":[]}])";
        answer(d, QMessageBox::Yes);
        QTRY_VERIFY_WITH_TIMEOUT(!text(d, "suggestionPrompt")->isReadOnly(), 20000);
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        p.provider.response = valid;
        answer(d, QMessageBox::Yes);
        QTRY_VERIFY2_WITH_TIMEOUT(button(d, "suggestionApply")->isEnabled(), qPrintable(status(d)), 30000);
        QCOMPARE(p.provider.requests, 3);
        QVERIFY(!p.provider.sent.contains(p.dir.path()));
        QVERIFY(!p.provider.sent.contains("pluginLocks"));
        QVERIFY(!p.window.isV2SemanticModified());
        d->reject();
        QVERIFY(!p.window.canUndoV2());
    }
};

QTEST_MAIN(BlueprintSuggestionTest)
#include "tst_blueprint_suggestions.moc"
