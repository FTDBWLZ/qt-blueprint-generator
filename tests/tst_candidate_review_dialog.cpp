#include "app/candidate_review_dialog.h"
#include "app/generation_controller.h"
#include "app/review_diff_widget.h"
#include "generation/project_scaffolder.h"
#include "ui/theme.h"

#include <QFile>
#include <QAbstractButton>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QLabel>
#include <QTranslator>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QtTest>
#include <memory>

namespace {
class ReviewTranslator final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *source, const char *, int) const override {
        return QByteArray(context) == "CandidateReviewDialog" ? QString("translated: ") + QString::fromUtf8(source) : QString();
    }
};
BlueprintDocument blueprint()
{
    BlueprintDocument d;
    d.projectId = "review-project";
    d.projectName = "Review";
    d.target = "qt6-widgets-cpp17-cmake";
    d.nodes = {{"start", NodeType::Start, "Start"},
               {"logic", NodeType::LogicModule, "Logic", "Compute a result"},
               {"end", NodeType::End, "End"}};
    d.edges = {{"a", "start", "logic", {}}, {"b", "logic", "end", {}}};
    return d;
}
const QString path = "src/modules/logic/implementation/worker.cpp";
const QString secondPath = "tests/logic/worker.cpp";
GenerationResult candidate()
{
    return {"logic", "A candidate summary", {{path, {}, "// candidate\n"},
                                             {secondPath, {}, "int main() { return 0; }\n"}}};
}
QByteArray read(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}
bool write(const QString &path, const QByteArray &content)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(content) == content.size();
}
bool prepare(const QString &workspace)
{
    return ProjectScaffolder::create(blueprint(), workspace)
        && GenerationService::persistCandidate(workspace, "review", candidate(), "fake", "prompt");
}
QString currentPath(const QString &workspace) { return workspace + "/generated-project/" + path; }
QString state(const QString &workspace, const QString &file = path)
{
    return QJsonDocument::fromJson(read(workspace + "/generation-manifest.json")).object()
        .value("batches").toObject().value("review").toObject().value("files").toObject()
        .value(file).toObject().value("state").toString();
}
void answerNextQuestion(QMessageBox::StandardButton answer)
{
    QTimer::singleShot(0, [answer] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (box && box->button(answer)) box->button(answer)->click();
    });
}
std::unique_ptr<CandidateReviewDialog> openDialog(const QString &workspace, bool withSession,
                                                  CandidateReviewDialog::ContextGuard guard = {})
{
    if (!withSession)
        return std::make_unique<CandidateReviewDialog>(blueprint(), workspace, "review", candidate(), nullptr,
            ProjectScaffolder::Mode::ModulesOnly, std::move(guard));
    auto session = ReviewStore::loadLatest(workspace, "logic"); // Resume when files were already decided.
    if (!session) session = ReviewStore::openInitial(workspace, "review", candidate(), "identity");
    if (!session) return nullptr;
    CandidateReviewDialog::ReviewIntegration review;
    review.session = *session;
    return std::make_unique<CandidateReviewDialog>(blueprint(), workspace, review, nullptr,
        ProjectScaffolder::Mode::ModulesOnly, std::move(guard));
}
// Object names of the buttons a user sees highlighted. Comparing the whole list
// with one name also proves that no second button competes for attention.
QString highlighted(const QWidget &dialog)
{
    QStringList names;
    const auto buttons = dialog.findChildren<QPushButton *>();
    for (const auto *button : buttons)
        if (button->isEnabled() && button->property("role").toString() == "primary") names << button->objectName();
    return names.join(' ');
}
class PolishCounter final : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;
    using QProxyStyle::polish;
    void polish(QWidget *widget) override
    {
        if (qobject_cast<QPushButton *>(widget)) ++buttons;
        QProxyStyle::polish(widget);
    }
    int buttons = 0;
};
}

class CandidateReviewDialogTest final : public QObject
{
    Q_OBJECT
private slots:
    void codeDraftRequiresExplicitDiscard_data()
    {
        QTest::addColumn<QByteArray>("action");
        for (const auto *name : {"acceptCandidateButton", "rejectCandidateButton", "cancelRemainingButton", "close"})
            QTest::newRow(name) << QByteArray(name);
    }
    void codeDraftRequiresExplicitDiscard()
    {
        QFETCH(QByteArray, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *tabs = dialog.findChild<QTabWidget *>("reviewViewTabs");
        auto *button = dialog.findChild<QPushButton *>(action.constData());
        QVERIFY(files && editor && tabs && (button || action == "close"));
        tabs->setCurrentIndex(1);
        editor->setPlainText("// keep this draft");
        if (action == "cancelRemainingButton" || action == "close") files->setCurrentRow(1);
        tabs->setCurrentIndex(0);
        const auto before = read(dir.filePath("generation-manifest.json"));
        const auto metadata = read(dir.filePath("reviews/logic.json"));
        const auto act = [&] {
            if (action == "close") QTest::keyClick(&dialog, Qt::Key_Escape);
            else button->click();
        };
        bool safeChoice = false;
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                safeChoice = box->button(QMessageBox::No) && box->defaultButton() == box->button(QMessageBox::No)
                    && box->button(QMessageBox::No)->text().contains("draft", Qt::CaseInsensitive)
                    && box->button(QMessageBox::Yes)->text().contains("Discard")
                    && (box->text() + box->informativeText()).contains(path);
                box->reject();
            }
        });
        act();
        QVERIFY(safeChoice);
        QVERIFY(dialog.isVisible());
        QCOMPARE(files->currentRow(), 0);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(editor->toPlainText(), QString("// keep this draft"));
        QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
        QCOMPARE(read(dir.filePath("reviews/logic.json")), metadata);
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        answerNextQuestion(QMessageBox::Yes);
        act();
        if (action == "close") {
            QVERIFY(!dialog.isVisible());
            QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
        } else {
            const bool accept = action == "acceptCandidateButton";
            QCOMPARE(state(dir.path()), accept ? QString("accepted") : QString("rejected"));
            QCOMPARE(state(dir.path(), secondPath), action == "cancelRemainingButton" ? QString("rejected") : QString("pending"));
            QCOMPARE(read(currentPath(dir.path())), accept ? QByteArray("// candidate\n") : QByteArray());
        }
    }

    void codeDraftFollowsFileAndVersion()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files && versions && editor);
        files->setCurrentRow(1);
        editor->clear(); // A deliberate deletion is also a draft.
        files->setCurrentRow(0);
        versions->setCurrentIndex(0);
        answerNextQuestion(QMessageBox::No);
        QVERIFY(!dialog.close());
        QCOMPARE(versions->currentIndex(), 1);
        QCOMPARE(files->currentRow(), 1);
        QVERIFY(editor->toPlainText().isEmpty());
        QVERIFY(files->currentItem()->text().contains("draft", Qt::CaseInsensitive));
        QVERIFY(!QFile::exists(dir.filePath("generated-project/" + secondPath)));
    }

    void switchingFilesUpdatesDraftLineNumbersWithoutCreatingEdits()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[0].content = QStringLiteral("// line\n").repeated(100);
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        auto session = ReviewStore::openInitial(dir.path(), "review", result, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        auto *tabs = dialog.findChild<QTabWidget *>("reviewViewTabs");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog.findChild<ReviewCodeEdit *>("candidateEditor");
        QVERIFY(tabs && files && editor);
        auto *gutter = editor->findChild<QWidget *>("reviewCodeLineNumbers");
        QVERIFY(gutter);
        tabs->setCurrentIndex(1);
        dialog.show();
        QCOMPARE(editor->blockCount(), 101);
        QTRY_COMPARE(gutter->width(), editor->lineNumberAreaWidth());
        const int wide = gutter->width();

        QSignalSpy counts(editor, &QPlainTextEdit::blockCountChanged);
        QSignalSpy updates(editor, &QPlainTextEdit::updateRequest);
        files->setCurrentRow(1);
        QCOMPARE(editor->blockCount(), 2);
        QVERIFY(!counts.isEmpty() && !updates.isEmpty());
        QTRY_VERIFY(gutter->width() < wide);
        QCOMPARE(gutter->width(), editor->lineNumberAreaWidth());
        files->setCurrentRow(0);
        QTRY_COMPARE(gutter->width(), wide);
        for (int row = 0; row < files->count(); ++row)
            QVERIFY(!files->item(row)->text().contains("draft", Qt::CaseInsensitive));
    }

    void restoredOrAppliedDraftNeedsNoPrompt()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[1].content = "int main() { return 0; }\r\n";
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        auto session = ReviewStore::openInitial(dir.path(), "review", result, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files && editor);
        bool prompted = false;
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                prompted = true;
                box->reject();
            }
        });
        editor->setPlainText("// edited");
        files->setCurrentRow(1);
        const auto original = editor->toPlainText();
        editor->clear();
        editor->setPlainText(original);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));
        QCOMPARE(read(dir.filePath("generated-project/" + secondPath)), result.files[1].content.toUtf8());
        files->setCurrentRow(0);
        dialog.findChild<QPushButton *>("editAcceptCandidateButton")->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// edited"));
        QVERIFY(dialog.close());
        QVERIFY(!prompted);
    }

    void failedHistorySnapshotKeepsCandidateForRetry()
    {
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        int attempts = 0;
        review.beforeApply = [&](QString *error) {
            if (++attempts > 1) return true;
            *error = QStringLiteral("Could not save an automatic project version.");
            return false;
        };
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        QVERIFY(accept && status && accept->isEnabled());
        accept->click();
        QCOMPARE(attempts, 1);
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(!QFileInfo::exists(currentPath(dir.path())));
        QVERIFY(accept->isEnabled());
        QCOMPARE(status->text(), QStringLiteral("Cannot accept candidate: Could not save an automatic project version."));
        accept->click();
        QCOMPARE(attempts, 2);
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
    }

    void draftChangedWhileConfirmingOriginal()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        editor->setPlainText("// first edit");
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                editor->setPlainText("// replacement");
                box->button(QMessageBox::Yes)->click();
            }
        });
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(editor->toPlainText(), QString("// replacement"));
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));

        // An invalidated review can still return to the read-only draft for copying.
        dialog.invalidateContext();
        QTimer::singleShot(0, &dialog, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                QTest::keyClick(box, Qt::Key_Escape);
        });
        QVERIFY(!dialog.close());
        QVERIFY(editor->isVisible() && editor->isReadOnly());
        editor->selectAll();
        QCOMPARE(editor->textCursor().selectedText(), QString("// replacement"));
        answerNextQuestion(QMessageBox::Yes);
        QVERIFY(dialog.close());
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }

    void resolvedEditorsMatchDecision_data()
    {
        QTest::addColumn<QByteArray>("action");
        for (const auto *name : {"editAcceptCandidateButton", "acceptCandidateButton", "rejectCandidateButton"})
            QTest::newRow(name) << QByteArray(name);
    }

    void resolvedEditorsMatchDecision()
    {
        QFETCH(QByteArray, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *diff = dialog.findChild<ReviewDiffWidget *>("reviewDiffView");
        auto *button = dialog.findChild<QPushButton *>(action.constData());
        QVERIFY(files && current && editor && diff && button);
        const auto original = editor->toPlainText();
        const auto anchorLines = diff->candidateLineCount();
        const QString edited = "// local edit\n// extra lines\n// stay local\n";
        editor->setPlainText(edited);
        const bool applyEdit = action == "editAcceptCandidateButton";
        const bool rejected = action == "rejectCandidateButton";
        if (!applyEdit) answerNextQuestion(QMessageBox::Yes);
        button->click();
        const auto resolved = applyEdit ? edited : original;
        const auto formal = rejected ? QString() : resolved;
        QCOMPARE(read(currentPath(dir.path())), formal.toUtf8());
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) {
                files->setCurrentRow(1);
                files->setCurrentRow(0);
            }
            QVERIFY(current->isReadOnly() && editor->isReadOnly());
            QCOMPARE(current->toPlainText(), formal);
            QCOMPARE(editor->toPlainText(), resolved);
            QCOMPARE(diff->candidateLineCount(), anchorLines);
            QVERIFY(!files->currentItem()->text().contains("draft", Qt::CaseInsensitive));
        }
        QCOMPARE(read(dir.filePath("candidates/review/logic/" + path)), original.toUtf8());
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
    }

    void externalAcceptanceCannotContinueAfterVersionSwitch()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog first(blueprint(), dir.path(), review);
        CandidateReviewDialog second(blueprint(), dir.path(), review);
        first.setFollowingGenerationPending(true);
        first.show();
        auto *editor = first.findChild<QPlainTextEdit *>("candidateEditor");
        auto *current = first.findChild<QPlainTextEdit *>("currentEditor");
        auto *versions = first.findChild<QComboBox *>("reviewVersionCombo");
        auto *finish = first.findChild<QPushButton *>("finishReviewButton");
        QVERIFY(editor && current && versions && finish);
        editor->setPlainText("// first window only");
        auto *accept = second.findChild<QPushButton *>("acceptCandidateButton");
        accept->click();
        second.findChild<QPushButton *>("nextPendingCandidateButton")->click();
        accept->click();
        QVERIFY(second.canContinueGeneration());
        QVERIFY(!first.canContinueGeneration());

        // Reloading file states from disk must not count as a local decision.
        versions->setCurrentIndex(0);
        versions->setCurrentIndex(1);
        QVERIFY(finish->isEnabled());
        QVERIFY(!first.canContinueGeneration());
        QVERIFY(!finish->text().contains("continue", Qt::CaseInsensitive));
        QCOMPARE(current->toPlainText(), QString("// candidate\n"));
        answerNextQuestion(QMessageBox::No);
        finish->click();
        QVERIFY(first.isVisible() && editor->isVisible() && editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), QString("// first window only"));
        answerNextQuestion(QMessageBox::Yes);
        finish->click();
        QVERIFY(!first.isVisible());
        QVERIFY(!first.canContinueGeneration());
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
    }

    void pendingFileNavigationAndFinish()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        {
            CandidateReviewDialog dialog(blueprint(), dir.path(), review);
            dialog.show();
            auto *files = dialog.findChild<QListWidget *>("candidateFiles");
            auto *next = dialog.findChild<QPushButton *>("nextPendingCandidateButton");
            auto *finish = dialog.findChild<QPushButton *>("finishReviewButton");
            auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
            QVERIFY(files && next && finish && accept);
            QVERIFY(next->isEnabled() && !finish->isEnabled());
            QVERIFY(!next->autoDefault() && !finish->autoDefault());
            const auto before = read(dir.filePath("generation-manifest.json"));
            next->click();
            QCOMPARE(files->currentRow(), 1);
            next->click();
            QCOMPARE(files->currentRow(), 0);
            QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
            accept->click();
            accept->click();
            QCOMPARE(files->currentRow(), 0);
            QCOMPARE(state(dir.path(), secondPath), QString("pending"));
            QVERIFY(next->isEnabled() && !finish->isEnabled());
            QVERIFY(dialog.close());
        }
        CandidateReviewDialog resumed(blueprint(), dir.path(), review);
        resumed.show();
        auto *files = resumed.findChild<QListWidget *>("candidateFiles");
        auto *next = resumed.findChild<QPushButton *>("nextPendingCandidateButton");
        auto *finish = resumed.findChild<QPushButton *>("finishReviewButton");
        QCOMPARE(files->currentRow(), 1);
        QVERIFY(!next->isEnabled() && !finish->isEnabled());
        resumed.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(!next->isEnabled() && finish->isEnabled());
        QVERIFY(resumed.canContinueGeneration()); // The previous decision predated this window.
        QTest::keyClick(&resumed, Qt::Key_Return);
        QVERIFY(resumed.isVisible());
        finish->click();
        QVERIFY(!resumed.isVisible());
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));
    }

    void queueFinishRespectsDecisions_data()
    {
        QTest::addColumn<bool>("rejectOne");
        QTest::newRow("all accepted") << false;
        QTest::newRow("one rejected") << true;
    }

    void queueFinishRespectsDecisions()
    {
        QFETCH(bool, rejectOne);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.setFollowingGenerationPending(true);
        dialog.show();
        auto *next = dialog.findChild<QPushButton *>("nextPendingCandidateButton");
        auto *finish = dialog.findChild<QPushButton *>("finishReviewButton");
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
        auto *stop = dialog.findChild<QPushButton *>("stopFollowingGenerationButton");
        QVERIFY(next && finish && accept && stop);
        dialog.findChild<QPushButton *>(rejectOne ? "rejectCandidateButton" : "acceptCandidateButton")->click();
        next->click();
        QVERIFY(!finish->isEnabled());
        QVERIFY(!dialog.canContinueGeneration());
        accept->click();
        QVERIFY(dialog.isVisible() && finish->isEnabled());
        QCOMPARE(dialog.canContinueGeneration(), !rejectOne);
        QCOMPARE(finish->text().contains("continue", Qt::CaseInsensitive), !rejectOne);
        const auto before = read(dir.filePath("generation-manifest.json"));
        connect(&dialog, &CandidateReviewDialog::stopFollowingGenerationRequested, &dialog,
                [&] { dialog.setFollowingGenerationPending(false); });
        stop->click();
        QVERIFY(!finish->text().contains("continue", Qt::CaseInsensitive));
        dialog.invalidateContext();
        QVERIFY(!dialog.canContinueGeneration());
        finish->click();
        QVERIFY(!dialog.isVisible());
        QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
    }

    void highlightFollowsDraftAndFile_data()
    {
        QTest::addColumn<bool>("withSession");
        QTest::newRow("review session") << true;
        QTest::newRow("single batch") << false;
    }

    void highlightFollowsDraftAndFile()
    {
        QFETCH(bool, withSession);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto dialog = openDialog(dir.path(), withSession);
        QVERIFY(dialog);
        dialog->show();
        if (auto *tabs = dialog->findChild<QTabWidget *>("reviewViewTabs")) tabs->setCurrentIndex(1);
        auto *files = dialog->findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog->findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files && editor);
        const QString original = "acceptCandidateButton", edited = "editAcceptCandidateButton";
        const auto before = read(dir.filePath("generation-manifest.json"));
        QCOMPARE(highlighted(*dialog), original);

        editor->setFocus();
        QTest::keyClicks(editor, "//");
        QCOMPARE(highlighted(*dialog), edited);
        QVERIFY(dialog->focusWidget() == editor);
        while (editor->document()->isUndoAvailable()) editor->undo();
        QCOMPARE(highlighted(*dialog), original);
        editor->clear(); // An intentionally empty file is still an edit.
        QCOMPARE(highlighted(*dialog), edited);

        files->setCurrentRow(1);
        QCOMPARE(highlighted(*dialog), original);
        files->setCurrentRow(0);
        QCOMPARE(highlighted(*dialog), edited);

        // The highlight is guidance. Return must not press it, and nothing may
        // be written until the user clicks.
        QTest::keyClick(dialog.get(), Qt::Key_Return);
        QVERIFY(dialog->isVisible());
        QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
        QVERIFY(!QFile::exists(currentPath(dir.path())));

        editor->setPlainText("// candidate\n");
        QCOMPARE(highlighted(*dialog), original);
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        // Without a review session there is no button that opens the next file.
        QCOMPARE(highlighted(*dialog), withSession ? QString("nextPendingCandidateButton") : QString());
        files->setCurrentRow(1);
        QCOMPARE(highlighted(*dialog), original);
    }

    void highlightAdvancesWithDecisions_data()
    {
        QTest::addColumn<QByteArray>("decision");
        QTest::addColumn<bool>("queued");
        QTest::addColumn<bool>("continues");
        QTest::newRow("accept original") << QByteArray("acceptCandidateButton") << false << false;
        QTest::newRow("accept edit in queue") << QByteArray("editAcceptCandidateButton") << true << true;
        QTest::newRow("reject in queue") << QByteArray("rejectCandidateButton") << true << false;
    }

    void highlightAdvancesWithDecisions()
    {
        QFETCH(QByteArray, decision);
        QFETCH(bool, queued);
        QFETCH(bool, continues);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto dialog = openDialog(dir.path(), true);
        QVERIFY(dialog);
        dialog->setFollowingGenerationPending(queued);
        dialog->show();
        auto *files = dialog->findChild<QListWidget *>("candidateFiles");
        auto *next = dialog->findChild<QPushButton *>("nextPendingCandidateButton");
        auto *finish = dialog->findChild<QPushButton *>("finishReviewButton");
        QVERIFY(files && next && finish);
        if (decision == "editAcceptCandidateButton")
            dialog->findChild<QPlainTextEdit *>("candidateEditor")->setPlainText("// edited\n");
        dialog->findChild<QPushButton *>(decision.constData())->click();
        QCOMPARE(highlighted(*dialog), next->objectName());
        QCOMPARE(files->currentRow(), 0); // Opening the next file stays a separate click.
        next->click();
        QCOMPARE(files->currentRow(), 1);
        QCOMPARE(highlighted(*dialog), QString("acceptCandidateButton"));
        files->setCurrentRow(0);
        QCOMPARE(highlighted(*dialog), next->objectName());
        files->setCurrentRow(1);
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();

        for (int row = 0; row < files->count(); ++row) {
            files->setCurrentRow(row);
            QCOMPARE(highlighted(*dialog), finish->objectName());
        }
        QCOMPARE(finish->text().contains("continue", Qt::CaseInsensitive), continues);
        QTest::keyClick(dialog.get(), Qt::Key_Return);
        QVERIFY(dialog->isVisible());
        dialog->setFollowingGenerationPending(false);
        QCOMPARE(highlighted(*dialog), finish->objectName());
        QVERIFY(!finish->text().contains("continue", Qt::CaseInsensitive));
    }

    void highlightOnResumedReview()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        for (const auto *expected : {"nextPendingCandidateButton", "finishReviewButton"}) {
            const auto dialog = openDialog(dir.path(), true);
            QVERIFY(dialog);
            dialog->show();
            QCOMPARE(highlighted(*dialog), QString("acceptCandidateButton"));
            dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
            QCOMPARE(highlighted(*dialog), QString(expected));
            QVERIFY(dialog->close());
        }
        const auto resolved = openDialog(dir.path(), true);
        QVERIFY(resolved);
        resolved->show();
        QCOMPARE(highlighted(*resolved), QString("finishReviewButton"));
    }

    void highlightPausesForHistoryAndFeedback()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        int requests = 0;
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        review.regenerate = [&](const ReviewSession &, QString *) { ++requests; return true; };
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *comment = dialog.findChild<QPlainTextEdit *>("commentTextEdit");
        QVERIFY(versions && editor && comment);
        const QString edited = "editAcceptCandidateButton";
        editor->setPlainText("// draft in the latest version");
        QCOMPARE(highlighted(dialog), edited);
        versions->setCurrentIndex(0);
        QCOMPARE(highlighted(dialog), QString());
        versions->setCurrentIndex(1);
        QCOMPARE(highlighted(dialog), edited);

        // Applying is locked while feedback is open, so nothing replaces it.
        comment->setPlainText("Please revise");
        QCOMPARE(highlighted(dialog), QString());
        dialog.findChild<QPushButton *>("cancelCommentEditButton")->click();
        QCOMPARE(highlighted(dialog), edited);
        comment->setPlainText("Please revise");
        dialog.findChild<QPushButton *>("addCommentButton")->click();
        QCOMPARE(highlighted(dialog), QString());
        QCOMPARE(requests, 0);

        dialog.findChild<QPushButton *>("submitReviewButton")->click();
        QVERIFY(dialog.isRegenerating());
        QCOMPARE(highlighted(dialog), QString());
        dialog.handleRegenerationFailed("provider timeout");
        QCOMPARE(highlighted(dialog), QString());
        dialog.findChild<QPushButton *>("retryRegenerationButton")->click();
        QVERIFY(dialog.isRegenerating());
        dialog.handleRegenerationCancelled();
        QCOMPARE(highlighted(dialog), QString());
        QCOMPARE(requests, 2);

        session = ReviewStore::loadLatest(dir.path(), "logic");
        QVERIFY(session);
        QVERIFY(GenerationService::persistCandidate(dir.path(), "third", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "third", candidate()));
        dialog.handleRegenerationSucceeded(CandidateBatch{"third", dir.path(), candidate(),
                                                          ProjectScaffolder::Mode::ModulesOnly});
        QCOMPARE(versions->currentIndex(), 2);
        QCOMPARE(highlighted(dialog), QString("acceptCandidateButton"));
        versions->setCurrentIndex(1); // The older draft is only kept for copying.
        QCOMPARE(editor->toPlainText(), QString("// draft in the latest version"));
        QCOMPARE(highlighted(dialog), QString());
    }

    void highlightClearsWhenReviewExpires_data() { highlightFollowsDraftAndFile_data(); }
    void highlightClearsWhenReviewExpires()
    {
        QFETCH(bool, withSession);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        bool current = true;
        const auto guard = [&current](QString *) { return current; };
        for (const bool resolved : {false, true}) {
            const auto dialog = openDialog(dir.path(), withSession, guard);
            QVERIFY(dialog);
            dialog->show();
            auto *files = dialog->findChild<QListWidget *>("candidateFiles");
            auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
            QVERIFY(files && accept);
            current = true;
            if (resolved) {
                for (int row = 0; row < files->count(); ++row) {
                    files->setCurrentRow(row);
                    accept->click();
                }
                QCOMPARE(state(dir.path(), secondPath), QString("accepted"));
                QCOMPARE(highlighted(*dialog), withSession ? QString("finishReviewButton") : QString());
                dialog->invalidateContext();
            } else {
                dialog->findChild<QPlainTextEdit *>("candidateEditor")->setPlainText("// draft");
                QCOMPARE(highlighted(*dialog), QString("editAcceptCandidateButton"));
                current = false; // The click itself discovers that the window is outdated.
                dialog->findChild<QPushButton *>("editAcceptCandidateButton")->click();
                QCOMPARE(state(dir.path()), QString("pending"));
            }
            for (int row = files->count() - 1; row >= 0; --row) {
                files->setCurrentRow(row);
                QCOMPARE(highlighted(*dialog), QString());
            }
        }
    }

    void highlightIsPaintedAndRefreshedOnlyOnChange()
    {
        const auto palette = qApp->palette();
        const auto font = qApp->font();
        const auto styleName = qApp->style()->name();
        const auto restore = qScopeGuard([&] {
            qApp->setStyleSheet({});
            qApp->setStyle(styleName);
            qApp->setPalette(palette);
            qApp->setFont(font);
        });
        EditorTheme::apply(*qApp);
        auto *style = new PolishCounter(QStringLiteral("Fusion"));
        qApp->setStyle(style); // The application owns it and keeps its stylesheet on top.
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto dialog = openDialog(dir.path(), true);
        QVERIFY(dialog);
        dialog->findChild<QTabWidget *>("reviewViewTabs")->setCurrentIndex(1);
        dialog->show();
        auto *files = dialog->findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog->findChild<QPlainTextEdit *>("candidateEditor");
        const auto fill = [&dialog](const char *name) {
            const auto image = dialog->findChild<QPushButton *>(name)->grab().toImage();
            return image.pixelColor(image.width() / 12, image.height() / 2); // Left of the centered label.
        };
        const auto &colors = EditorTheme::colors();
        QCOMPARE(fill("acceptCandidateButton"), colors.accent);
        QCOMPARE(fill("editAcceptCandidateButton"), colors.surface);

        style->buttons = 0;
        QTest::keyClicks(editor, "/");
        QCOMPARE(fill("acceptCandidateButton"), colors.surface);
        QCOMPARE(fill("editAcceptCandidateButton"), colors.accent);
        const int refreshed = style->buttons;
        QVERIFY(refreshed > 0);
        QTest::keyClicks(editor, "/ more typing");
        QCOMPARE(style->buttons, refreshed);

        while (editor->document()->isUndoAvailable()) editor->undo();
        QCOMPARE(fill("acceptCandidateButton"), colors.accent);
        QCOMPARE(fill("editAcceptCandidateButton"), colors.surface);
        style->buttons = 0;
        files->setCurrentRow(1); // The next file starts at the same step.
        QCOMPARE(style->buttons, 0);
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(fill("nextPendingCandidateButton"), colors.accent);
        QCOMPARE(fill("acceptCandidateButton"), colors.disabledSurface);
    }

    void decisionsKeepFocusAwayFromUnconfirmedActions_data()
    {
        QTest::addColumn<bool>("withSession");
        QTest::addColumn<QByteArray>("decision");
        for (const bool withSession : {true, false}) {
            for (const auto *name : {"acceptCandidateButton", "editAcceptCandidateButton", "rejectCandidateButton"}) {
                const QByteArray label = QByteArray(name) + (withSession ? ", review session" : ", single batch");
                QTest::newRow(label.constData()) << withSession << QByteArray(name);
            }
        }
    }

    void decisionsKeepFocusAwayFromUnconfirmedActions()
    {
        QFETCH(bool, withSession);
        QFETCH(QByteArray, decision);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        const auto dialog = openDialog(dir.path(), withSession);
        QVERIFY(dialog);
        dialog->show();
        dialog->setFollowingGenerationPending(true);
        QSignalSpy stopped(dialog.get(), &CandidateReviewDialog::stopFollowingGenerationRequested);
        auto *files = dialog->findChild<QListWidget *>("candidateFiles");
        auto *button = dialog->findChild<QPushButton *>(decision.constData());

        // A repeated Space must not reject the next file, close the review or stop the queue.
        button->setFocus();
        QTest::keyClick(button, Qt::Key_Space);
        QVERIFY(dialog->focusWidget() == files);
        QTest::keyClick(dialog->focusWidget(), Qt::Key_Space);
        QVERIFY(dialog->isVisible());
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));

        files->setCurrentRow(1);
        button->setFocus();
        QTest::keyClick(button, Qt::Key_Space);
        QVERIFY(dialog->focusWidget() == files);
        QTest::keyClick(dialog->focusWidget(), Qt::Key_Space);
        QVERIFY(dialog->isVisible());
        QCOMPARE(stopped.count(), 0);
    }

    void feedbackActionsDoNotRepeatIntoAnotherButton_data()
    {
        QTest::addColumn<QByteArray>("action");
        QTest::addColumn<bool>("mouse");
        for (const auto *button : {"cancelCommentEditButton", "cancelExistingEdit", "deleteCommentButton",
                                   "submitReviewButton", "retryRegenerationButton"}) {
            for (const bool mouse : {false, true}) {
                const auto label = QByteArray(button) + (mouse ? "-click" : "-space");
                QTest::newRow(label.constData()) << QByteArray(button) << mouse;
            }
        }
    }

    void feedbackActionsDoNotRepeatIntoAnotherButton()
    {
        QFETCH(QByteArray, action);
        QFETCH(bool, mouse);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        int requests = 0;
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        review.regenerate = [&](const ReviewSession &, QString *) { ++requests; return true; };
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.setFollowingGenerationPending(true);
        dialog.show();
        QCoreApplication::processEvents();
        QSignalSpy stopped(&dialog, &CandidateReviewDialog::stopFollowingGenerationRequested);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *comments = dialog.findChild<QListWidget *>("reviewCommentsList");
        auto *composer = dialog.findChild<QPlainTextEdit *>("commentTextEdit");
        auto *add = dialog.findChild<QPushButton *>("addCommentButton");
        const bool edit = action == "cancelExistingEdit";
        const bool retry = action == "retryRegenerationButton";
        auto *button = dialog.findChild<QPushButton *>(edit ? "cancelCommentEditButton" : action.constData());
        QVERIFY(files && comments && composer && add && button);
        composer->setFocus();
        composer->setPlainText("Please check the input range");
        QCOMPARE(dialog.focusWidget(), composer);
        if (action != "cancelCommentEditButton") {
            add->click();
            QCOMPARE(comments->count(), 1);
            comments->setCurrentRow(0);
            if (edit) {
                dialog.findChild<QPushButton *>("editCommentButton")->click();
                QCOMPARE(dialog.focusWidget(), composer);
                composer->setPlainText("Unsaved change");
            } else if (retry) {
                dialog.findChild<QPushButton *>("submitReviewButton")->click();
                QCOMPARE(requests, 1);
                dialog.handleRegenerationFailed("Try again");
            }
        }
        QVERIFY(button->isEnabled() && button->isVisible());
        button->setFocus();
        if (mouse) QTest::mouseClick(button, Qt::LeftButton);
        else QTest::keyClick(button, Qt::Key_Space);
        // Check before the second press so a regression cannot open a modal dialog.
        QCOMPARE(dialog.focusWidget(), files);
        QTest::keyClick(dialog.focusWidget(), Qt::Key_Space);
        QVERIFY(dialog.isVisible());
        QCOMPARE(stopped.size(), 0);
        const bool submitted = retry || action == "submitReviewButton";
        QCOMPARE(requests, retry ? 2 : int(submitted));
        QCOMPARE(state(dir.path()), QString("pending"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        QVERIFY(!QFileInfo::exists(currentPath(dir.path())));
        QCOMPARE(dialog.focusWidget(), files);
        QCOMPARE(files->currentRow(), 0);
        QCOMPARE(comments->count(), (submitted || edit) ? 1 : 0);
        QVERIFY(composer->toPlainText().isEmpty());
    }

    void refreshLoadsCandidateThatWasUnreadable_data()
    {
        QTest::addColumn<bool>("withSession");
        QTest::newRow("review session") << true;
        QTest::newRow("single batch") << false;
    }

    void refreshLoadsCandidateThatWasUnreadable()
    {
        QFETCH(bool, withSession);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        if (withSession) QVERIFY(ReviewStore::openInitial(dir.path(), "review", candidate(), "identity"));
        const QString stored = dir.filePath("candidates/review/logic/" + path);
        QVERIFY(QFile::rename(stored, stored + ".away"));
        const auto dialog = openDialog(dir.path(), withSession);
        QVERIFY(dialog);
        auto *editor = dialog->findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(editor->isReadOnly());

        QVERIFY(QFile::rename(stored + ".away", stored));
        answerNextQuestion(QMessageBox::Yes);
        dialog->findChild<QPushButton *>("refreshPreviewButton")->click();
        QCOMPARE(editor->toPlainText(), QString("// candidate\n"));
        QVERIFY(!editor->isReadOnly());

        dialog->findChild<QPushButton *>("editAcceptCandidateButton")->click();
        QCOMPARE(read(dir.filePath("generated-project/" + path)), QByteArray("// candidate\n"));
        QCOMPARE(state(dir.path(), path), QString("accepted"));
    }

    void unreadableHistoryDoesNotLeaveAnErrorOnTheLatestVersion()
    {
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        const auto dialog = openDialog(dir.path(), true);
        QVERIFY(dialog);
        auto *versions = dialog->findChild<QComboBox *>("reviewVersionCombo");
        auto *status = dialog->findChild<QLabel *>("reviewStatus");
        QVERIFY(versions && status);
        const QString stored = dir.filePath("candidates/review/logic/" + path);
        QVERIFY(QFile::rename(stored, stored + ".away"));
        versions->setCurrentIndex(0);
        QVERIFY(status->text().contains("Cannot read candidate file"));
        QCOMPARE(highlighted(*dialog), QString());
        versions->setCurrentIndex(1);
        QVERIFY(status->text().isEmpty());
        QCOMPARE(highlighted(*dialog), QString("acceptCandidateButton"));
    }

    void failedRefreshBlocksAcceptanceAndPreservesDraft_data()
    {
        QTest::addColumn<bool>("withSession");
        QTest::addColumn<bool>("reselect");
        QTest::newRow("session-refresh") << true << false;
        QTest::newRow("session-reselect") << true << true;
        QTest::newRow("batch-refresh") << false << false;
        QTest::newRow("batch-reselect") << false << true;
    }

    void failedRefreshBlocksAcceptanceAndPreservesDraft()
    {
        QFETCH(bool, withSession);
        QFETCH(bool, reselect);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        const auto dialog = openDialog(dir.path(), withSession);
        QVERIFY(dialog);
        auto *editor = dialog->findChild<QPlainTextEdit *>("candidateEditor");
        auto *refresh = dialog->findChild<QPushButton *>("refreshPreviewButton");
        auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
        auto *apply = dialog->findChild<QPushButton *>("editAcceptCandidateButton");
        auto *status = dialog->findChild<QLabel *>("reviewStatus");
        auto *files = dialog->findChild<QListWidget *>("candidateFiles");
        QVERIFY(editor && refresh && accept && apply && status && files);
        const QString draft = "// Keep this edit\n";
        editor->setPlainText(draft);
        const QString stored = dir.filePath("candidates/review/logic/" + path);
        QVERIFY(QFile::rename(stored, stored + ".away"));
        answerNextQuestion(QMessageBox::Yes);
        refresh->click();
        QVERIFY(!accept->isEnabled());
        QVERIFY(!apply->isEnabled());
        QVERIFY(apply->property("role").toString() != "primary");
        QVERIFY(editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), draft);
        const auto error = status->text();
        QVERIFY(!error.isEmpty());
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(QFile::rename(stored + ".away", stored));
        if (reselect) {
            files->setCurrentRow(1);
            files->setCurrentRow(0);
        } else {
            answerNextQuestion(QMessageBox::Yes);
            refresh->click();
        }
        QVERIFY(status->text() != error);
        QCOMPARE(editor->toPlainText(), draft);
        QVERIFY(!editor->isReadOnly());
        QCOMPARE(apply->property("role").toString(), QString("primary"));
        apply->click();
        QCOMPARE(read(currentPath(dir.path())), draft.toUtf8());
        QCOMPARE(state(dir.path()), QString("accepted"));
    }

    void conflictIndicatorPersistsAndTranslates()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.show();
        auto *indicator = dialog.findChild<QLabel *>("conflictIndicator");
        QVERIFY(indicator); QVERIFY(indicator->isVisible());
        const QString original = indicator->text();
        QVERIFY(original.contains("Conflict"));
        answerNextQuestion(QMessageBox::No);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(indicator->isVisible());
        ReviewTranslator translator; QApplication::installTranslator(&translator);
        QEvent event(QEvent::LanguageChange); QApplication::sendEvent(&dialog, &event);
        QCOMPARE(indicator->text(), "translated: " + original);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        files->setCurrentRow(1); QVERIFY(!indicator->isVisible());
        files->setCurrentRow(0); QVERIFY(indicator->isVisible());
    }
    void statusRetranslatesWithoutLosingReviewState_data()
    {
        QTest::addColumn<QString>("action");
        for (const auto &action : {"accepted", "rejected", "invalidated", "refreshed", "error"})
            QTest::newRow(action) << QString(action);
    }
    void statusRetranslatesWithoutLosingReviewState()
    {
        QFETCH(QString, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        editor->setPlainText("// preserved draft\n");
        if (action == "accepted" || action == "rejected" || action == "error")
            answerNextQuestion(QMessageBox::Yes);
        if (action == "accepted") dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        if (action == "rejected") dialog.findChild<QPushButton *>("rejectCandidateButton")->click();
        if (action == "invalidated") dialog.invalidateContext();
        if (action == "refreshed") {
            answerNextQuestion(QMessageBox::Yes);
            dialog.findChild<QPushButton *>("refreshPreviewButton")->click();
        }
        if (action == "error") {
            QVERIFY(write(currentPath(dir.path()), "// changed\n"));
            dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        }
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        const auto original = status->text(); QVERIFY(!original.isEmpty());
        const auto expected = action == "accepted" || action == "rejected"
            ? QString("// candidate\n") : QString("// preserved draft\n");
        QCOMPARE(editor->toPlainText(), expected);
        const auto manifestBefore = read(dir.path() + "/generation-manifest.json");
        ReviewTranslator translator; QApplication::installTranslator(&translator);
        QEvent event(QEvent::LanguageChange); QApplication::sendEvent(&dialog, &event);
        QCOMPARE(status->text(), "translated: " + original);
        QCOMPARE(editor->toPlainText(), expected);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        files->setCurrentRow(1); files->setCurrentRow(0);
        QCOMPARE(status->text(), "translated: " + original);
        QCOMPARE(read(dir.path() + "/generation-manifest.json"), manifestBefore);
        if (action == "invalidated" || action == "accepted" || action == "rejected")
            QVERIFY(!dialog.findChild<QPushButton *>("acceptCandidateButton")->isEnabled());
    }
    void showsFilesAndEditableDiff()
    {
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor");
        auto *next = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files); QVERIFY(current); QVERIFY(next);
        QCOMPARE(files->count(), 2);
        QVERIFY(files->item(0)->text().contains(path));
        QVERIFY(current->isReadOnly()); QVERIFY(!next->isReadOnly());
        QCOMPARE(current->toPlainText(), QString("// manual\n"));
        QCOMPARE(next->toPlainText(), QString("// candidate\n"));
        QVERIFY(!current->extraSelections().isEmpty());
        QVERIFY(!next->extraSelections().isEmpty());
    }
    void acceptsOnlySelectedFile()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *button = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(button);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
    }
    void preservesDraftAcrossSelectionAndLanguageChange()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles"); QVERIFY(files);
        editor->setPlainText("// draft\n");
        files->setCurrentRow(1); files->setCurrentRow(0);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &languageChange);
        QCOMPARE(editor->toPlainText(), QString("// draft\n"));
        answerNextQuestion(QMessageBox::Yes);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(editor->toPlainText(), QString("// candidate\n"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        dialog.findChild<QPushButton *>("cancelRemainingButton")->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QVERIFY(QFile::exists(dir.path() + "/candidates/review/logic/" + path));
    }
    void editThenAcceptRetainsOriginalCandidate()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        editor->setPlainText("// edited\n");
        auto *button = dialog.findChild<QPushButton *>("editAcceptCandidateButton"); QVERIFY(button);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// edited\n"));
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), QByteArray("// candidate\n"));
    }
    void keyboardEditPreservesUnicodeAndOriginalCandidate_data()
    {
        QTest::addColumn<QChar>("character");
        QTest::addColumn<bool>("acceptEdited");
        QTest::newRow("nbsp-edited") << QChar(0x00a0) << true;
        QTest::newRow("line-separator-edited") << QChar(0x2028) << true;
        QTest::newRow("paragraph-separator-edited") << QChar(0x2029) << true;
        QTest::newRow("frame-start-edited") << QChar(0xfdd0) << true;
        QTest::newRow("frame-end-edited") << QChar(0xfdd1) << true;
        QTest::newRow("nbsp-original") << QChar(0x00a0) << false;
        QTest::newRow("line-separator-original") << QChar(0x2028) << false;
        QTest::newRow("paragraph-separator-original") << QChar(0x2029) << false;
        QTest::newRow("frame-start-original") << QChar(0xfdd0) << false;
        QTest::newRow("frame-end-original") << QChar(0xfdd1) << false;
    }
    void keyboardEditPreservesUnicodeAndOriginalCandidate()
    {
        QFETCH(QChar, character);
        QFETCH(bool, acceptEdited);
        const auto original = (QStringLiteral("const char *s = \"a") + character
            + QStringLiteral("b\";\n")).toUtf8();
        auto result = candidate();
        result.files[0].content = QString::fromUtf8(original);
        QTemporaryDir dir;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        dialog.show();
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles"); QVERIFY(files);
        editor->setFocus();
        editor->moveCursor(QTextCursor::End);
        QTest::keyClicks(editor, "//x");
        QTest::keyClick(editor, Qt::Key_Return, Qt::ShiftModifier); // A line break, not U+2028.
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        ReviewTranslator translator;
        QApplication::installTranslator(&translator);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &languageChange);
        auto *button = dialog.findChild<QPushButton *>(acceptEdited
            ? "editAcceptCandidateButton" : "acceptCandidateButton"); QVERIFY(button);
        if (!acceptEdited) answerNextQuestion(QMessageBox::Yes);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), acceptEdited ? original + "//x\n" : original);
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original);
    }
    void reviewDraftKeepsParagraphSeparatorsAcrossUndoAndFileSwitch()
    {
        QTemporaryDir dir;
        auto result = candidate();
        const auto original = QStringLiteral("\u2029\none\u2029two\u2028\u00a0\nthree\u2029");
        result.files[0].content = original;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        const auto session = ReviewStore::openInitial(dir.path(), "review", result, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *accept = dialog.findChild<QPushButton *>("editAcceptCandidateButton");
        QVERIFY(editor && files && accept);
        QCOMPARE(files->currentRow(), 0);
        const auto label = files->item(0)->text();
        QVERIFY(label.contains(path));
        QVERIFY(!editor->document()->isModified());
        QVERIFY(!editor->document()->isUndoAvailable());

        editor->selectAll();
        editor->insertPlainText("replacement");
        editor->undo();
        QCOMPARE(files->item(0)->text(), label);
        QVERIFY(!editor->document()->isModified());

        // A new paragraph next to a literal U+2029 must still become a real LF.
        auto cursor = editor->textCursor();
        cursor.setPosition(1);
        cursor.insertBlock();
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        // An input method can report the entire block as changed during preedit.
        editor->moveCursor(QTextCursor::Start);
        QInputMethodEvent preedit(QStringLiteral("ni"), {});
        QApplication::sendEvent(editor, &preedit);
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("\u4f60"));
        QApplication::sendEvent(editor, &commit);
        // New U+2028 characters on either side of a U+2029 stay distinct.
        editor->insertPlainText(QStringLiteral("\u2028"));
        editor->moveCursor(QTextCursor::End);
        editor->insertPlainText(QStringLiteral("\u2028//x"));
        QVERIFY(accept->isEnabled());
        accept->click();
        auto expected = original;
        expected.insert(1, '\n');
        expected.prepend(QStringLiteral("\u4f60\u2028"));
        expected.append(QStringLiteral("\u2028//x"));
        QCOMPARE(read(currentPath(dir.path())), expected.toUtf8());
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original.toUtf8());
    }
    void insertedParagraphSeparatorSurvivesUndoRedoAndFileSwitch_data()
    {
        QTest::addColumn<bool>("inputMethod");
        QTest::addColumn<QString>("inserted");
        const auto paragraph = QStringLiteral("x\u2029y\n");
        const auto mixed = QStringLiteral("x\ufdd1\u2029\ufdd0y\n\ufdd1");
        QTest::newRow("plain-text-mime") << false << paragraph;
        QTest::newRow("input-method") << true << paragraph;
        QTest::newRow("mixed-plain-text-mime") << false << mixed;
        QTest::newRow("mixed-input-method") << true << mixed;
    }
    void insertedParagraphSeparatorSurvivesUndoRedoAndFileSwitch()
    {
        QFETCH(bool, inputMethod);
        QFETCH(QString, inserted);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *accept = dialog.findChild<QPushButton *>("editAcceptCandidateButton");
        QVERIFY(editor && files && accept);
        if (inputMethod) {
            QInputMethodEvent event;
            event.setCommitString(inserted);
            QApplication::sendEvent(editor, &event);
        } else {
            // Exercise plain-text MIME insertion without touching the system clipboard.
            QMimeData mime;
            mime.setText(inserted);
            const QPoint point = editor->cursorRect().center();
            QDragEnterEvent enter(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(editor->viewport(), &enter);
            QDropEvent drop(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(editor->viewport(), &drop);
            QVERIFY(drop.isAccepted());
        }
        editor->undo();
        QCOMPARE(editor->toPlainText(), candidate().files.first().content);
        editor->redo();
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        editor->moveCursor(QTextCursor::End);
        editor->insertPlainText("//x");
        accept->click();
        const auto original = candidate().files.first().content.toUtf8();
        QCOMPARE(read(currentPath(dir.path())), inserted.toUtf8() + original + "//x");
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original);
    }
    void diffHighlightsSourceLineAfterParagraphSeparator()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[0].content = QStringLiteral("a\u2029b\nnew");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        QVERIFY(write(currentPath(dir.path()), QStringLiteral("a\u2029b\nold").toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        for (const char *name : {"currentEditor", "candidateEditor"}) {
            auto *editor = dialog.findChild<ReviewCodeEdit *>(name);
            QVERIFY(editor);
            QCOMPARE(editor->extraSelections().size(), 1);
            QCOMPARE(editor->extraSelections().first().cursor.position(), 4);
            auto block = editor->document()->begin();
            QCOMPARE(editor->lineNumberForBlock(block), 1);
            QCOMPARE(editor->lineNumberForBlock(block.next()), 0);
            QCOMPARE(editor->lineNumberForBlock(block.next().next()), 2);
        }
    }
    void diffHighlightsEveryBlockOfChangedSourceLine()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[0].content = QStringLiteral("a\u2029new\u2029text\nsame");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        QVERIFY(write(currentPath(dir.path()), QStringLiteral("a\u2029old\nsame").toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        const auto positions = [&dialog](const char *name) {
            QList<int> starts;
            if (auto *editor = dialog.findChild<QPlainTextEdit *>(name)) {
                for (const auto &item : editor->extraSelections()) starts.append(item.cursor.position());
            }
            return starts;
        };
        QCOMPARE(positions("currentEditor"), QList<int>({0, 2}));
        QCOMPARE(positions("candidateEditor"), QList<int>({0, 2, 6}));
    }
    void repeatedEnterPreservesLiteralBoundaries_data()
    {
        QTest::addColumn<QChar>("literal");
        QTest::newRow("paragraph-separator") << QChar(0x2029);
        QTest::newRow("frame-start") << QChar(0xfdd0);
        QTest::newRow("frame-end") << QChar(0xfdd1);
    }
    void repeatedEnterPreservesLiteralBoundaries()
    {
        QFETCH(QChar, literal);
        const auto original = QStringLiteral("a") + literal + "b";
        ReviewCodeEdit editor;
        for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
            for (auto modifier : {Qt::NoModifier, Qt::ShiftModifier, Qt::KeypadModifier}) {
                // Insert before the literal, replace its neighbour, or replace the literal itself.
                for (auto range : {qMakePair(1, 1), qMakePair(0, 1), qMakePair(1, 2)}) {
                    editor.setSourceText(original);
                    auto cursor = editor.textCursor();
                    cursor.setPosition(range.first);
                    cursor.setPosition(range.second, QTextCursor::KeepAnchor);
                    editor.setTextCursor(cursor);
                    auto once = original;
                    once.replace(range.first, range.second - range.first, "\n");
                    auto twice = once;
                    twice.insert(range.first + 1, '\n');
                    QTest::keyClick(&editor, key, modifier);
                    QCOMPARE(editor.sourceText(), once);
                    QTest::keyClick(&editor, key, modifier);
                    QCOMPARE(editor.sourceText(), twice);
                    editor.undo();
                    QCOMPARE(editor.sourceText(), once);
                    editor.undo();
                    QCOMPARE(editor.sourceText(), original);
                    editor.redo();
                    QCOMPARE(editor.sourceText(), once);
                    editor.redo();
                    QCOMPARE(editor.sourceText(), twice);
                }
            }
        }
    }
    void copySelectionPreservesSourceCharacters_data()
    {
        QTest::addColumn<QString>("selection");
        QTest::newRow("ordinary-newlines") << QStringLiteral("first\r\nsecond\n");
        QTest::newRow("space-and-line-separator") << QStringLiteral("x\u00a0y\u2028z");
        QTest::newRow("mixed-boundaries") << QStringLiteral("\ufdd1A\u00a0\u2028B\u2029\r\nC\n\ufdd0");
    }
    void copySelectionPreservesSourceCharacters()
    {
        QFETCH(QString, selection);
        struct Editor : ReviewCodeEdit {
            using ReviewCodeEdit::createMimeDataFromSelection;
            using ReviewCodeEdit::insertFromMimeData;
        };
        const QString source = "head\r\n" + selection + "tail";
        selection.replace("\r\n", "\n");
        const QString original = "head\n" + selection + "tail";
        for (bool backwards : {false, true}) {
            Editor editor;
            editor.setSourceText(source);
            auto cursor = editor.textCursor();
            const int first = 5; // CRLF occupies one document position.
            const int last = first + static_cast<int>(selection.size());
            cursor.setPosition(backwards ? last : first);
            cursor.setPosition(backwards ? first : last, QTextCursor::KeepAnchor);
            editor.setTextCursor(cursor);
            const std::unique_ptr<QMimeData> mime(editor.createMimeDataFromSelection());
            QVERIFY(mime);
            QCOMPARE(mime->text(), selection);
            QCOMPARE(mime->formats(), QStringList{QStringLiteral("text/plain")});
            editor.moveCursor(QTextCursor::End);
            editor.insertFromMimeData(mime.get());
            QCOMPARE(editor.sourceText(), original + selection);
            editor.undo();
            QCOMPARE(editor.sourceText(), original);
            editor.redo();
            QCOMPARE(editor.sourceText(), original + selection);
        }
    }
    void mixedFrameDelimitersKeepSourceLinesAndHighlighting()
    {
        QTemporaryDir dir;
        auto result = candidate();
        const auto prefix = QStringLiteral("a\ufdd1b\u2029c\ufdd0d\r\n");
        result.files[0].content = prefix + QStringLiteral("x\ufdd0y\ufdd1z\nsame");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        const auto current = prefix + QStringLiteral("x\ufdd1y\ufdd0z\nsame");
        QVERIFY(write(currentPath(dir.path()), current.toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        for (const char *name : {"currentEditor", "candidateEditor"}) {
            auto *editor = dialog.findChild<ReviewCodeEdit *>(name);
            QVERIFY(editor);
            QList<int> lines;
            for (auto block = editor->document()->begin(); block.isValid(); block = block.next())
                lines.append(editor->lineNumberForBlock(block));
            QCOMPARE(lines, QList<int>({1, 0, 0, 0, 2, 0, 0, 3}));
            QList<int> positions;
            for (const auto &item : editor->extraSelections()) positions.append(item.cursor.position());
            QCOMPARE(positions, QList<int>({8, 10, 12}));
        }
        auto *editor = dialog.findChild<ReviewCodeEdit *>("candidateEditor");
        editor->selectAll();
        editor->insertPlainText("replacement");
        editor->undo();
        auto expected = result.files.first().content;
        QCOMPARE(editor->sourceText(), expected.replace("\r\n", "\n"));
    }
    void diffHighlightsUnicodeDifferences_data()
    {
        QTest::addColumn<QChar>("character");
        QTest::addColumn<QChar>("replacement");
        QTest::newRow("nbsp-versus-space") << QChar(0x00a0) << QChar(' ');
        QTest::newRow("line-separator-versus-newline") << QChar(0x2028) << QChar('\n');
        QTest::newRow("paragraph-separator-versus-newline") << QChar(0x2029) << QChar('\n');
    }
    void diffHighlightsUnicodeDifferences()
    {
        QFETCH(QChar, character);
        QFETCH(QChar, replacement);
        const auto source = QStringLiteral("const char *s = \"a") + character
            + QStringLiteral("b\";\n");
        auto result = candidate();
        result.files[0].content = source;
        QTemporaryDir dir;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        auto currentSource = source;
        currentSource.replace(character, replacement);
        QVERIFY(write(currentPath(dir.path()), currentSource.toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor"); QVERIFY(current);
        auto *next = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(next);
        QVERIFY(!current->extraSelections().isEmpty());
        QVERIFY(!next->extraSelections().isEmpty());
    }
    void rejectsAndCancelsWithoutWritingProject()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *reject = dialog.findChild<QPushButton *>("rejectCandidateButton"); QVERIFY(reject);
        reject->click();
        QCOMPARE(state(dir.path()), QString("rejected"));
        auto *cancel = dialog.findChild<QPushButton *>("cancelRemainingButton"); QVERIFY(cancel);
        cancel->click();
        QCOMPARE(state(dir.path(), secondPath), QString("rejected"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }
    void staleWindowCannotResolveAnotherReviewersFeedback_data()
    {
        QTest::addColumn<QByteArray>("buttonName");
        QTest::addColumn<bool>("submitted");
        for (const auto *name : {"acceptCandidateButton", "editAcceptCandidateButton",
                                 "rejectCandidateButton", "cancelRemainingButton"}) {
            QTest::addRow("draft-%s", name) << QByteArray(name) << false;
            QTest::addRow("submitted-%s", name) << QByteArray(name) << true;
        }
    }

    void staleWindowCannotResolveAnotherReviewersFeedback()
    {
        QFETCH(QByteArray, buttonName);
        QFETCH(bool, submitted);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto other = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(other);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *other;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        auto *button = dialog.findChild<QPushButton *>(buttonName.constData());
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(button && button->isEnabled() && status && editor);
        editor->setPlainText("// unfinished local edit");

        // A second reviewer saves a comment while the first window still shows
        // its original preview. The generation and file hashes are unchanged.
        const auto file = other->versions.constLast().files.constLast();
        const ReviewAnchor anchor{"review", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY(ReviewStore::saveComment(dir.path(), *other, anchor, "Please revise this"));
        if (submitted) QVERIFY(ReviewStore::submit(dir.path(), *other));
        const auto manifest = read(dir.filePath("generation-manifest.json"));
        const auto metadata = read(dir.filePath("reviews/logic.json"));
        QVERIFY(!manifest.isEmpty() && !metadata.isEmpty());
        button->click();
        QCOMPARE(read(dir.filePath("generation-manifest.json")), manifest);
        QCOMPARE(read(dir.filePath("reviews/logic.json")), metadata);
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        QVERIFY(!QFile::exists(dir.filePath("generated-project/" + secondPath)));
        QVERIFY2(status->text().contains("resume the latest review"), qPrintable(status->text()));
        auto *banner = dialog.findChild<QLabel *>("reviewBanner");
        QVERIFY(banner && !banner->isHidden());
        QVERIFY2(banner->text().contains("Copy") && banner->text().contains("Draft Editor"),
                 qPrintable(banner->text()));
        QVERIFY(!button->isEnabled());
        QVERIFY(editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), QStringLiteral("// unfinished local edit"));
        if (!submitted) QVERIFY(ReviewStore::submit(dir.path(), *other));
        QVERIFY(ReviewStore::verifySubmission(dir.path(), *other));
    }

    void deletedDraftStillRequiresReopeningTheReview()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto other = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(other);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *other;
        CandidateReviewDialog stale(blueprint(), dir.path(), review);
        auto *reject = stale.findChild<QPushButton *>("rejectCandidateButton");
        QVERIFY(reject && reject->isEnabled());

        // The comment list returns to its original state, but the revision changed.
        const auto file = other->versions.constLast().files.constFirst();
        const ReviewAnchor anchor{"review", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY(ReviewStore::saveComment(dir.path(), *other, anchor, "Temporary comment"));
        QCOMPARE(other->comments.size(), 1);
        const QString commentId = other->comments.constFirst().id;
        QVERIFY(ReviewStore::deleteComment(dir.path(), *other, commentId));
        QVERIFY(other->comments.isEmpty());
        QVERIFY(other->revision > review.session.revision);

        reject->click();
        QVERIFY(!reject->isEnabled());
        QCOMPARE(state(dir.path()), QString("pending"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        stale.close();

        const auto latest = ReviewStore::loadLatest(dir.path(), "logic");
        QVERIFY(latest);
        review.session = *latest;
        CandidateReviewDialog reopened(blueprint(), dir.path(), review);
        auto *accept = reopened.findChild<QPushButton *>("acceptCandidateButton");
        auto *cancel = reopened.findChild<QPushButton *>("cancelRemainingButton");
        QVERIFY(accept && accept->isEnabled() && cancel);
        accept->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        QVERIFY(cancel->isEnabled());
        cancel->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("rejected"));
    }

    void staleWindowCannotCancelFullyAcceptedBatch()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog stale(blueprint(), dir.path(), review);
        CandidateReviewDialog other(blueprint(), dir.path(), review);
        auto *cancel = stale.findChild<QPushButton *>("cancelRemainingButton");
        auto *status = stale.findChild<QLabel *>("reviewStatus");
        auto *accept = other.findChild<QPushButton *>("acceptCandidateButton");
        auto *files = other.findChild<QListWidget *>("candidateFiles");
        QVERIFY(cancel && status && accept && files);
        QCOMPARE(files->count(), 2);
        for (int row = 0; row < files->count(); ++row) {
            files->setCurrentRow(row);
            QVERIFY(accept->isEnabled());
            accept->click();
        }
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));

        // Accepting files updates the manifest without advancing the review revision.
        const auto manifest = read(dir.filePath("generation-manifest.json"));
        const auto batch = QJsonDocument::fromJson(manifest).object()
            .value("batches").toObject().value("review").toObject();
        QCOMPARE(batch.value("state").toString(), QString("active"));
        QVERIFY(cancel->isEnabled());
        cancel->click();
        QCOMPARE(read(dir.filePath("generation-manifest.json")), manifest);
        QVERIFY(!cancel->isEnabled());
        QVERIFY2(status->text().contains("Review changed"), qPrintable(status->text()));
    }

    void conflictRequiresExplicitConfirmation()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        answerNextQuestion(QMessageBox::No); accept->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// manual\n"));
        QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); accept->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
    }
    void changedAfterPreviewRequiresRefreshAndNewAcceptance()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        QVERIFY(write(currentPath(dir.path()), "// changed after preview\n"));
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        accept->click();
        QCOMPARE(state(dir.path()), QString("pending"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// changed after preview\n"));
        auto *refresh = dialog.findChild<QPushButton *>("refreshPreviewButton"); QVERIFY(refresh);
        answerNextQuestion(QMessageBox::No); refresh->click();
        QCOMPARE(dialog.findChild<QPlainTextEdit *>("currentEditor")->toPlainText(), QString());
        answerNextQuestion(QMessageBox::Yes); refresh->click();
        QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); accept->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
    }
    void invalidationBlocksAccept()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.invalidateContext();
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        QVERIFY(!accept->isEnabled()); accept->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }
    void blueprintMismatchAndProtectedEditsBlockAccept()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto changed = blueprint(); changed.projectName = "Changed";
        CandidateReviewDialog dialog(changed, dir.path(), "review", candidate());
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        accept->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        CandidateReviewDialog second(blueprint(), dir.path(), "review", candidate());
        const auto protectedFile = dir.path() + "/generated-project/src/main.cpp";
        QVERIFY(write(protectedFile, "// manual protected file"));
        second.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        QCOMPARE(read(protectedFile), QByteArray("// manual protected file"));
    }
    void closingAsksBeforeCancellingRemaining()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.show();
        answerNextQuestion(QMessageBox::No); dialog.reject();
        QVERIFY(dialog.isVisible()); QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); dialog.reject();
        QVERIFY(!dialog.isVisible()); QCOMPARE(state(dir.path()), QString("rejected"));
    }
};
QTEST_MAIN(CandidateReviewDialogTest)
#include "tst_candidate_review_dialog.moc"
