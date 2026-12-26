#include "ai/ai_client.h"
#include "app/blueprint_suggestion_dialog.h"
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
    bool create()
    {
        QSignalSpy created(&window, &MainWindow::v2CreateFinished);
        window.createV2Project(dir.path(), "counter", "Counter", "org.blueprint.qt/widgets",
            QJsonDocument::fromJson(bytes(V2_EDITOR_TRUST_FILE)).object());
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
void answer(QDialog *d, QMessageBox::StandardButton choice)
{
    QTimer::singleShot(0, d, [d,choice] {
        auto *box = d->findChild<QMessageBox *>("suggestionSendConfirmation");
        if (box) box->button(choice)->click();
    });
    button(d, "suggestionOnline")->click();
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
