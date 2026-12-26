#include "app/candidate_review_dialog.h"
#include "app/generation_controller.h"
#include "app/review_diff_model.h"
#include "app/review_diff_widget.h"
#include "generation/project_scaffolder.h"
#include "generation/workspace_io.h"
#include "ui/theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStyle>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {
QString formatLineRange(int firstLine, int lastLine)
{
    if (firstLine <= 0 || lastLine <= 0) {
        return {};
    }
    if (firstLine == lastLine) {
        return QStringLiteral("L%1").arg(firstLine);
    }
    return QStringLiteral("L%1\u2013L%2").arg(firstLine).arg(lastLine);
}
} // namespace

struct CandidateReviewDialog::Impl {
    enum class Status {
        None,
        PreviewError,
        RefreshError,
        Refreshed,
        ConsistencyError,
        BeforeApplyError,
        AcceptError,
        Accepted,
        RejectError,
        Rejected,
        CancelError,
    };

    enum class ReviewStatusKind {
        None,
        CandidateReadError,
        CommentEmpty,
        CommentLineRangeInvalid,
        CommentSaved,
        CommentSaveError,
        CommentDeleted,
        CommentDeleteError,
        SubmitError,
        VerifySubmissionError,
        Regenerating,
        Regenerated,
        RegenerationFailed,
        RegenerationCancelled,
        ReloadError,
    };

    struct File {
        QString path;
        QString draft;
        std::optional<CandidatePreview> preview;
        bool finished = false;
        bool accepted = false;
        Status status = Status::None;
        QString error;
        // Review-enabled fields
        QString candidateSha256;
        QString originalCandidateText;
        QString leftText;
        bool candidateLoaded = false;
    };

    CandidateReviewDialog *q = nullptr;
    BlueprintDocument snapshot;
    QString workspace;
    QString generation;
    QString node;
    ProjectScaffolder::Mode mode = ProjectScaffolder::Mode::ModulesOnly;
    CandidateReviewDialog::ContextGuard contextGuard;
    CandidateReviewDialog::ContextGuard beforeApply;
    QString invalidReason;
    QVector<File> files;
    int row = -1;
    bool valid = true;

    // Common widgets
    QLabel *summary = nullptr;
    QListWidget *list = nullptr;
    ReviewCodeEdit *current = nullptr;
    ReviewCodeEdit *candidate = nullptr;
    QLabel *currentLabel = nullptr;
    QLabel *candidateLabel = nullptr;
    QLabel *status = nullptr;
    QLabel *conflict = nullptr;
    QPushButton *accept = nullptr;
    QPushButton *editAccept = nullptr;
    QPushButton *reject = nullptr;
    QPushButton *cancel = nullptr;
    QPushButton *stopFollowing = nullptr;
    QPushButton *refresh = nullptr;
    QPushButton *nextPending = nullptr;
    QPushButton *finishReview = nullptr;
    QPushButton *highlighted = nullptr;
    bool loadingCandidate = false;

    // Only edits that have not been applied or explicitly abandoned. Versions
    // can share paths, and an intentionally empty draft is still an edit.
    using DraftKey = QPair<QString, QString>; // generation, relative path
    QMap<DraftKey, QString> codeDrafts;
    QMap<DraftKey, QString> acceptedEdits;
    QString trackedGeneration;
    QSet<QString> needsLocalAcceptance;

    // Review-enabled state & widgets (null/unused in legacy mode)
    bool reviewEnabled = false;
    ReviewSession session;
    CandidateReviewDialog::RegenerateHandler regenerateHandler;
    CandidateReviewDialog::CancelRegenerateHandler cancelRegenerateHandler;
    int selectedVersionIndex = -1;
    int diffMode = 0; // 0 = Current vs Candidate, 1 = Previous vs Selected Candidate
    bool regenerating = false;
    bool regenCancelled = false;
    QString lastRegenFailure;
    bool canApplyLatest = false;
    QString canApplyError;
    QString reviewLoadError;
    QString editingCommentId;
    std::optional<ReviewAnchor> composerAnchor;
    ReviewStatusKind reviewStatusKind = ReviewStatusKind::None;
    QString reviewStatusDetail;

    QLabel *versionLabel = nullptr;
    QComboBox *versionCombo = nullptr;
    QLabel *diffModeLabel = nullptr;
    QComboBox *diffModeCombo = nullptr;
    QLabel *reviewBanner = nullptr;
    QTabWidget *viewTabs = nullptr;
    ReviewDiffWidget *reviewDiffView = nullptr;
    QWidget *commentsPanel = nullptr;
    QLabel *commentsHeaderLabel = nullptr;
    QLabel *reviewAnchorLabel = nullptr;
    QLabel *commentStartLineLabel = nullptr;
    QSpinBox *commentStartLineSpin = nullptr;
    QLabel *commentEndLineLabel = nullptr;
    QSpinBox *commentEndLineSpin = nullptr;
    QListWidget *reviewCommentsList = nullptr;
    QPlainTextEdit *commentTextEdit = nullptr;
    QPushButton *addCommentButton = nullptr;
    QPushButton *editCommentButton = nullptr;
    QPushButton *deleteCommentButton = nullptr;
    QPushButton *cancelCommentEditButton = nullptr;
    QString providerModel;
    QString providerOrigin;
    QLabel *providerSummary = nullptr;
    QCheckBox *providerConfirmation = nullptr;
    QPushButton *submitReviewButton = nullptr;
    QPushButton *retryRegenerationButton = nullptr;
    QPushButton *cancelRegenerationButton = nullptr;

    QString latestGenerationId() const
    {
        if (!reviewEnabled || session.versions.isEmpty()) {
            return {};
        }
        return session.versions.last().generationId;
    }

    bool isLatestVersion() const
    {
        if (!reviewEnabled) {
            return true;
        }
        return !session.versions.isEmpty()
            && selectedVersionIndex == static_cast<int>(session.versions.size()) - 1;
    }

    int versionIndexForGeneration(const QString &genId) const
    {
        for (int i = 0; i < session.versions.size(); ++i) {
            if (session.versions[i].generationId == genId) {
                return i;
            }
        }
        return -1;
    }

    int previousVersionIndex(int versionIdx) const
    {
        if (!reviewEnabled || versionIdx < 0 || versionIdx >= session.versions.size()) {
            return -1;
        }
        const QString &parentId = session.versions[versionIdx].parentGenerationId;
        if (!parentId.isEmpty()) {
            for (int i = 0; i < session.versions.size(); ++i) {
                if (i != versionIdx && session.versions[i].generationId == parentId) {
                    return i;
                }
            }
        }
        return versionIdx > 0 ? (versionIdx - 1) : -1;
    }

    QString pendingSubmissionId() const
    {
        if (!reviewEnabled || session.versions.isEmpty()) {
            return {};
        }
        return session.versions.last().submissionId;
    }

    bool isCurrentAnchorComment(const ReviewComment &c) const
    {
        if (!reviewEnabled || session.versions.isEmpty()) {
            return false;
        }
        return c.anchor.generationId == latestGenerationId()
            && ReviewStore::isCurrentAnchor(workspace, session, c.anchor);
    }

    // Regeneration requires every predecessor file to remain pending.
    bool wholeBatchPending() const
    {
        if (!isLatestVersion() || files.isEmpty()) return false;
        for (const auto &file : files)
            if (file.finished) return false;
        return true;
    }

    bool hasComposerText() const
    {
        return commentTextEdit && !commentTextEdit->toPlainText().trimmed().isEmpty();
    }

    void composerChanged()
    {
        // The view can navigate independently of the unsaved comment.
        if (!hasComposerText() && editingCommentId.isEmpty()) {
            composerAnchor.reset();
        } else if (!composerAnchor && wholeBatchPending() && row >= 0 && row < files.size()
                   && reviewDiffView->candidateLineCount() > 0) {
            const auto &file = session.versions.last().files[row];
            composerAnchor = ReviewAnchor{generation, file.relativePath, file.candidateSha256,
                                          commentStartLineSpin->value(), commentEndLineSpin->value()};
        }
        update();
    }

    bool feedbackInProgress() const
    {
        if (!pendingSubmissionId().isEmpty() || composerAnchor || hasComposerText()) return true;
        for (const auto &comment : session.comments)
            if (comment.submissionId.isEmpty() && comment.anchor.generationId == generation) return true;
        return false;
    }

    bool verifyPendingBatch()
    {
        if (!wholeBatchPending()) return false;
        QString error;
        for (const auto &file : files) {
            if (!GenerationService::previewCandidate(workspace, generation, node, file.path, &error)) {
                setReviewStatus(pendingSubmissionId().isEmpty() ? ReviewStatusKind::SubmitError
                                                               : ReviewStatusKind::VerifySubmissionError, error);
                update();
                return false;
            }
        }
        return true;
    }

    bool hasCurrentDraftComments() const
    {
        if (!reviewEnabled || session.versions.isEmpty()) {
            return false;
        }
        for (const auto &c : session.comments) {
            if (c.submissionId.isEmpty() && isCurrentAnchorComment(c)) {
                return true;
            }
        }
        return false;
    }

    const ReviewComment *findComment(const QString &commentId) const
    {
        if (commentId.isEmpty()) {
            return nullptr;
        }
        for (const auto &c : session.comments) {
            if (c.id == commentId) {
                return &c;
            }
        }
        return nullptr;
    }

    QString selectedCommentId() const
    {
        if (!reviewCommentsList) {
            return {};
        }
        if (auto *item = reviewCommentsList->currentItem()) {
            return item->data(Qt::UserRole).toString();
        }
        return {};
    }

    void refreshCanApply()
    {
        if (!reviewEnabled) {
            return;
        }
        canApplyLatest = false;
        canApplyError.clear();
        if (session.versions.isEmpty()) {
            return;
        }
        canApplyLatest = ReviewStore::canApply(workspace, node, latestGenerationId(), &canApplyError);
    }

    bool verifyContext()
    {
        if (!valid) {
            return false;
        }
        if (!contextGuard) {
            return true;
        }
        QString reason;
        const QPointer<CandidateReviewDialog> guard(q);
        const bool ok = contextGuard(&reason);
        if (!guard) {
            return false;
        }
        if (!ok) {
            valid = false;
            invalidReason = reason;
            update();
            return false;
        }
        return true;
    }

    void renderStatus()
    {
        QString message;
        if (!valid) {
            message = invalidReason.isEmpty()
                ? CandidateReviewDialog::tr("The blueprint or workspace changed. Acceptance is disabled.")
                : invalidReason;
        } else if (reviewEnabled && reviewStatusKind != ReviewStatusKind::None) {
            switch (reviewStatusKind) {
            case ReviewStatusKind::None:
                break;
            case ReviewStatusKind::CandidateReadError:
                message = CandidateReviewDialog::tr("Cannot read candidate file: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::CommentEmpty:
                message = CandidateReviewDialog::tr("Enter a review comment before saving.");
                break;
            case ReviewStatusKind::CommentLineRangeInvalid:
                message = CandidateReviewDialog::tr("Select a valid 1-based candidate line range before adding a comment.");
                break;
            case ReviewStatusKind::CommentSaved:
                message = CandidateReviewDialog::tr("Review comment saved.");
                break;
            case ReviewStatusKind::CommentSaveError:
                message = CandidateReviewDialog::tr("Cannot save review comment: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::CommentDeleted:
                message = CandidateReviewDialog::tr("Review comment deleted.");
                break;
            case ReviewStatusKind::CommentDeleteError:
                message = CandidateReviewDialog::tr("Cannot delete review comment: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::SubmitError:
                message = CandidateReviewDialog::tr("Cannot submit review feedback: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::VerifySubmissionError:
                message = CandidateReviewDialog::tr("Cannot retry regeneration: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::Regenerating:
                message = CandidateReviewDialog::tr("Regenerating candidate from submitted review feedback...");
                break;
            case ReviewStatusKind::Regenerated:
                message = CandidateReviewDialog::tr("Regenerated version %1 is ready for review.").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::RegenerationFailed:
                message = CandidateReviewDialog::tr("Regeneration failed: %1").arg(reviewStatusDetail);
                break;
            case ReviewStatusKind::RegenerationCancelled:
                message = CandidateReviewDialog::tr("Regeneration was cancelled. Retry regeneration or review the previous version.");
                break;
            case ReviewStatusKind::ReloadError:
                message = CandidateReviewDialog::tr("Cannot reload review session: %1").arg(reviewStatusDetail);
                break;
            }
        } else if (row >= 0 && row < files.size()) {
            const auto &f = files[row];
            switch (f.status) {
            case Status::None:
                break;
            case Status::PreviewError:
                message = CandidateReviewDialog::tr("Cannot preview candidate: %1").arg(f.error);
                break;
            case Status::RefreshError:
                message = CandidateReviewDialog::tr("Cannot refresh preview: %1").arg(f.error);
                break;
            case Status::Refreshed:
                message = CandidateReviewDialog::tr("Preview refreshed. Review the files before accepting.");
                break;
            case Status::ConsistencyError:
                message = CandidateReviewDialog::tr("Project consistency check failed: %1").arg(f.error);
                break;
            case Status::BeforeApplyError:
                message = CandidateReviewDialog::tr("Cannot accept candidate: %1").arg(f.error);
                break;
            case Status::AcceptError:
                message = CandidateReviewDialog::tr("Cannot accept candidate: %1. Refresh the preview if files have changed.").arg(f.error);
                break;
            case Status::Accepted:
                message = CandidateReviewDialog::tr("File accepted.");
                break;
            case Status::RejectError:
                message = CandidateReviewDialog::tr("Cannot reject candidate: %1").arg(f.error);
                break;
            case Status::Rejected:
                message = CandidateReviewDialog::tr("File rejected.");
                break;
            case Status::CancelError:
                message = CandidateReviewDialog::tr("Cannot cancel remaining candidates: %1").arg(f.error);
                break;
            }
        }
        status->setText(message);
    }

    void setStatus(Status value, const QString &error = {})
    {
        reviewStatusKind = ReviewStatusKind::None;
        reviewStatusDetail.clear();
        if (row >= 0 && row < files.size()) {
            files[row].status = value;
            files[row].error = error;
        }
        renderStatus();
    }

    void setReviewStatus(ReviewStatusKind kind, const QString &detail = {})
    {
        reviewStatusKind = kind;
        reviewStatusDetail = detail;
        renderStatus();
    }

    void updateBannerStyle()
    {
        if (!reviewBanner) {
            return;
        }
        const auto &c = EditorTheme::colors();
        reviewBanner->setStyleSheet(QStringLiteral(
            "background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 6px 10px;")
                .arg(c.nodeHeader.name(), c.nodeHeaderText.name(), c.border.name()));
    }

    void updateBanner()
    {
        if (!reviewBanner) {
            return;
        }
        const auto hasCodeDraft = [this](const QString &versionId) {
            // Draft keys are ordered by generation, then file path.
            const auto first = std::as_const(codeDrafts).lowerBound({versionId, QString()});
            return first != codeDrafts.cend() && first.key().first == versionId;
        };
        QString text;
        if (!valid && !codeDrafts.isEmpty()) {
            // The status below already explains why the review was disabled.
            text = CandidateReviewDialog::tr("Copy your unsaved changes from the Draft Editor before closing this window.");
        } else if (!valid) {
            text = invalidReason.isEmpty()
                ? CandidateReviewDialog::tr("The blueprint or workspace changed. Review actions and acceptance are disabled.")
                : invalidReason;
        } else if (!reviewLoadError.isEmpty()) {
            text = CandidateReviewDialog::tr("Review metadata error: %1").arg(reviewLoadError);
        } else if (regenerating) {
            text = CandidateReviewDialog::tr("Regenerating a new candidate version from submitted review feedback. Applying older versions is locked until regeneration finishes.");
        } else if (isLatestVersion() && pending() && ReviewStore::atVersionLimit(session)) {
            text = feedbackInProgress()
                ? CandidateReviewDialog::tr("Review version limit reached. Keep this workspace and use a new workspace to generate again.")
                : CandidateReviewDialog::tr("Review version limit reached. You can still accept or reject pending files.");
        } else if (!lastRegenFailure.isEmpty()) {
            text = CandidateReviewDialog::tr("Regeneration failed: %1. Use Retry regeneration to submit the same review again.").arg(lastRegenFailure);
        } else if (regenCancelled) {
            text = CandidateReviewDialog::tr("Regeneration was cancelled. Use Retry regeneration to continue, or inspect the previous version.");
        } else if (!session.versions.isEmpty() && !isLatestVersion()) {
            text = CandidateReviewDialog::tr("Viewing historical version %1 (read-only). Switch to the latest version to comment, regenerate, or apply.")
                       .arg(selectedVersionIndex + 1);
        } else if (!pendingSubmissionId().isEmpty()) {
            text = CandidateReviewDialog::tr("Submitted review feedback is pending regeneration. Apply is disabled until regeneration completes; use Retry regeneration to continue.");
        } else if (composerAnchor || hasComposerText()) {
            text = CandidateReviewDialog::tr("Save or discard the current comment before submitting the review.");
        } else if (!canApplyLatest && pending() && !canApplyError.isEmpty()) {
            text = CandidateReviewDialog::tr("Apply is disabled: %1").arg(canApplyError);
        } else if (feedbackInProgress()) {
            // updateCommentButtons already checked the anchors. Submission may just
            // be waiting for the user to confirm the regeneration provider.
            const bool canSubmit = submitReviewButton->isEnabled()
                || (providerConfirmation && !providerConfirmation->isHidden());
            text = canSubmit
                ? CandidateReviewDialog::tr("Unsubmitted comments block accepting or rejecting files. Choose Submit review to regenerate, or delete all unsubmitted comments.")
                : CandidateReviewDialog::tr("Delete all unsubmitted comments before accepting or rejecting files.");
            if (canSubmit && hasCodeDraft(generation)) {
                text += QLatin1Char('\n') + CandidateReviewDialog::tr("Local code edits stay in v%1 in this window and will not carry over to the new version.").arg(selectedVersionIndex + 1);
            }
        }
        if (valid && reviewLoadError.isEmpty() && !regenerating && isLatestVersion() && !codeDrafts.isEmpty()) {
            QStringList earlierVersions;
            for (int i = 0; i < selectedVersionIndex; ++i) {
                if (hasCodeDraft(session.versions.at(i).generationId))
                    earlierVersions << QStringLiteral("v%1").arg(i + 1);
            }
            if (!earlierVersions.isEmpty()) {
                if (!text.isEmpty()) text += QLatin1Char('\n');
                text += CandidateReviewDialog::tr("Unapplied code drafts in %1. Switch to the version, select a file marked Unapplied draft and open the Draft Editor to copy your edits.")
                            .arg(earlierVersions.join(QStringLiteral(", ")));
            }
        }
        reviewBanner->setText(text);
        reviewBanner->setVisible(!text.isEmpty());
    }

    void updateDiffModeComboAvailability()
    {
        if (!diffModeCombo) {
            return;
        }
        const bool hasPrev = previousVersionIndex(selectedVersionIndex) >= 0;
        if (auto *model = qobject_cast<QStandardItemModel *>(diffModeCombo->model())) {
            if (auto *item = model->item(1)) {
                item->setEnabled(hasPrev);
            }
        }
        if (!hasPrev && diffMode == 1) {
            diffMode = 0;
            const QSignalBlocker blocker(diffModeCombo);
            diffModeCombo->setCurrentIndex(0);
        }
    }

    void updateDiffHeaders()
    {
        if (!reviewDiffView) {
            return;
        }
        const QString rightTitle = (selectedVersionIndex >= 0)
            ? CandidateReviewDialog::tr("Candidate v%1").arg(selectedVersionIndex + 1)
            : CandidateReviewDialog::tr("Candidate");
        QString leftTitle;
        if (diffMode == 1) {
            const int prevIdx = previousVersionIndex(selectedVersionIndex);
            leftTitle = (prevIdx >= 0)
                ? CandidateReviewDialog::tr("Candidate v%1").arg(prevIdx + 1)
                : CandidateReviewDialog::tr("Previous candidate");
        } else {
            leftTitle = CandidateReviewDialog::tr("Current file");
        }
        reviewDiffView->setHeaders(leftTitle, rightTitle);
    }

    void rebuildVersionCombo()
    {
        if (!versionCombo) {
            return;
        }
        const QSignalBlocker blocker(versionCombo);
        const int keepIdx = selectedVersionIndex;
        versionCombo->clear();
        const int count = static_cast<int>(session.versions.size());
        for (int i = 0; i < count; ++i) {
            const auto &ver = session.versions[i];
            const bool latest = (i == count - 1);
            const QString label = latest
                ? CandidateReviewDialog::tr("Version %1 (%2) — Latest").arg(i + 1).arg(ver.generationId)
                : CandidateReviewDialog::tr("Version %1 (%2) — Historical (Read-only)").arg(i + 1).arg(ver.generationId);
            versionCombo->addItem(label, ver.generationId);
        }
        if (keepIdx >= 0 && keepIdx < count) {
            versionCombo->setCurrentIndex(keepIdx);
        } else if (count > 0) {
            versionCombo->setCurrentIndex(count - 1);
        }
    }

    void updateAnchorLabel(bool selectionChanged = true)
    {
        // Do not resurrect a cleared draft at a different selection via Undo.
        if (selectionChanged && commentTextEdit && !composerAnchor && !hasComposerText())
            commentTextEdit->document()->clearUndoRedoStacks();
        if (!reviewAnchorLabel) {
            return;
        }
        if (composerAnchor) {
            reviewAnchorLabel->setText(CandidateReviewDialog::tr("Draft anchor: v%1 · %2 (%3)")
                .arg(versionIndexForGeneration(composerAnchor->generationId) + 1)
                .arg(composerAnchor->relativePath, formatLineRange(composerAnchor->firstLine, composerAnchor->lastLine)));
            return;
        }
        if (row < 0 || row >= files.size() || !reviewDiffView || reviewDiffView->candidateLineCount() <= 0) {
            reviewAnchorLabel->setText(
                CandidateReviewDialog::tr("Select a candidate file and lines in the diff view to anchor a comment."));
            return;
        }
        int firstLine = commentStartLineSpin ? commentStartLineSpin->value() : 0;
        int lastLine = commentEndLineSpin ? commentEndLineSpin->value() : 0;
        if (firstLine > lastLine) {
            std::swap(firstLine, lastLine);
        }
        const QString range = formatLineRange(firstLine, lastLine);
        reviewAnchorLabel->setText(
            CandidateReviewDialog::tr("Anchor: %1 (%2)").arg(files[row].path, range));
    }

    void rebuildLineCommentCounts()
    {
        if (!reviewDiffView) {
            return;
        }
        QMap<int, int> counts;
        if (selectedVersionIndex >= 0 && selectedVersionIndex < session.versions.size()
            && row >= 0 && row < files.size()) {
            const auto &ver = session.versions[selectedVersionIndex];
            const auto &rf = ver.files[row];
            const int maxLine = reviewDiffView->candidateLineCount();
            for (const auto &c : session.comments) {
                if (c.anchor.generationId == ver.generationId
                    && c.anchor.relativePath == rf.relativePath
                    && c.anchor.candidateSha256 == rf.candidateSha256) {
                    const int lo = std::max(1, c.anchor.firstLine);
                    const int hi = std::min(maxLine, c.anchor.lastLine);
                    for (int line = lo; line <= hi; ++line) {
                        counts[line] += 1;
                    }
                }
            }
        }
        reviewDiffView->setLineCommentCounts(counts);
    }

    void rebuildCommentsList()
    {
        if (!reviewCommentsList) {
            return;
        }
        const QString keepId = selectedCommentId();
        const QSignalBlocker blocker(reviewCommentsList);
        reviewCommentsList->clear();

        int restoreRow = -1;
        for (int i = 0; i < session.comments.size(); ++i) {
            const auto &c = session.comments[i];
            const int vIdx = versionIndexForGeneration(c.anchor.generationId);
            const QString versionNum = (vIdx >= 0) ? QString::number(vIdx + 1) : c.anchor.generationId;
            const bool currentAnchor = isCurrentAnchorComment(c);

            QString badge;
            if (!currentAnchor) {
                badge = !c.submissionId.isEmpty()
                    ? CandidateReviewDialog::tr("[Outdated · Submitted · v%1]").arg(versionNum)
                    : CandidateReviewDialog::tr("[Outdated · v%1]").arg(versionNum);
            } else if (!c.submissionId.isEmpty()) {
                badge = CandidateReviewDialog::tr("[Submitted · v%1]").arg(versionNum);
            } else {
                badge = CandidateReviewDialog::tr("[Draft · v%1]").arg(versionNum);
            }

            const QString linesText = formatLineRange(c.anchor.firstLine, c.anchor.lastLine);
            const QString itemText = QStringLiteral("%1 %2:%3\n%4")
                                         .arg(badge, c.anchor.relativePath, linesText, c.text);
            auto *item = new QListWidgetItem(itemText, reviewCommentsList);
            item->setData(Qt::UserRole, c.id);
            if (!keepId.isEmpty() && c.id == keepId) {
                restoreRow = i;
            }
        }

        if (restoreRow >= 0) {
            reviewCommentsList->setCurrentRow(restoreRow);
        }
    }

    bool providerConfirmed() const
    {
        return !providerConfirmation || providerConfirmation->isChecked();
    }

    void updateCommentButtons()
    {
        if (!reviewEnabled) {
            return;
        }
        const bool latest = wholeBatchPending();
        const QString pendingSub = pendingSubmissionId();
        const bool noPendingSub = pendingSub.isEmpty();
        const bool hasCandidateLines = (row >= 0 && row < files.size()
                                        && reviewDiffView && reviewDiffView->candidateLineCount() > 0);
        const bool composing = composerAnchor.has_value() || hasComposerText();
        const bool canRegenerate = valid && latest && !regenerating && !ReviewStore::atVersionLimit(session);
        const bool canCompose = canRegenerate && noPendingSub;

        if (commentStartLineSpin) {
            commentStartLineSpin->setEnabled(hasCandidateLines && !regenerating);
        }
        if (commentEndLineSpin) {
            commentEndLineSpin->setEnabled(hasCandidateLines && !regenerating);
        }
        if (commentTextEdit) {
            commentTextEdit->setReadOnly(!canCompose || (!hasCandidateLines && !composerAnchor));
        }

        if (addCommentButton) {
            addCommentButton->setText(editingCommentId.isEmpty()
                ? CandidateReviewDialog::tr("Add comment")
                : CandidateReviewDialog::tr("Save comment"));
            addCommentButton->setEnabled(canCompose && (hasCandidateLines || composerAnchor));
        }
        if (cancelCommentEditButton) {
            cancelCommentEditButton->setVisible(composing);
            cancelCommentEditButton->setText(editingCommentId.isEmpty()
                ? CandidateReviewDialog::tr("Discard comment") : CandidateReviewDialog::tr("Cancel edit"));
            cancelCommentEditButton->setEnabled(!regenerating);
        }

        const ReviewComment *selected = findComment(selectedCommentId());
        const bool isDraft = selected && selected->submissionId.isEmpty();
        const bool isCurrentDraft = isDraft && isCurrentAnchorComment(*selected);

        if (editCommentButton) {
            editCommentButton->setEnabled(canCompose && !composing && isCurrentDraft);
        }
        if (deleteCommentButton) {
            deleteCommentButton->setEnabled(valid && isLatestVersion() && !composing && !regenerating && noPendingSub && isDraft);
        }

        const bool canSubmit = canCompose && !composing && hasCurrentDraftComments() && regenerateHandler;
        const bool canRetry = canRegenerate && !noPendingSub && regenerateHandler;
        if (providerConfirmation) {
            providerSummary->setVisible(canSubmit || canRetry);
            providerConfirmation->setVisible(canSubmit || canRetry);
        }
        if (submitReviewButton) {
            submitReviewButton->setEnabled(canSubmit && providerConfirmed());
        }
        if (retryRegenerationButton) {
            retryRegenerationButton->setVisible(!noPendingSub && !ReviewStore::atVersionLimit(session));
            retryRegenerationButton->setEnabled(canRetry && providerConfirmed());
        }
        if (cancelRegenerationButton) {
            cancelRegenerationButton->setVisible(regenerating);
            cancelRegenerationButton->setEnabled(regenerating && static_cast<bool>(cancelRegenerateHandler));
        }

        updateAnchorLabel(false);
    }

    void translateQueueAction()
    {
        if (!stopFollowing) return;
        const bool pending = stopFollowing->isEnabled();
        stopFollowing->setText(pending ? CandidateReviewDialog::tr("Stop further generation")
                                       : CandidateReviewDialog::tr("Further generation stopped"));
        stopFollowing->setToolTip(pending
            ? CandidateReviewDialog::tr("Skip all later modules. Keep accepted files and continue this review.")
            : CandidateReviewDialog::tr("No later modules will be requested. You can finish this review."));
    }

    void translate()
    {
        q->setWindowTitle(CandidateReviewDialog::tr("Review generated candidates"));
        currentLabel->setText(CandidateReviewDialog::tr("Current file"));
        candidateLabel->setText(CandidateReviewDialog::tr("Candidate / edited draft"));
        accept->setText(CandidateReviewDialog::tr("Accept original"));
        accept->setToolTip(CandidateReviewDialog::tr("Write the original candidate to the workspace without your draft edits."));
        editAccept->setToolTip(CandidateReviewDialog::tr("Write the edited draft to the workspace."));
        cancel->setToolTip(reviewEnabled
            ? CandidateReviewDialog::tr("Reject all remaining files in this batch. Close the window to resume later.")
            : CandidateReviewDialog::tr("Cancel remaining"));
        editAccept->setText(CandidateReviewDialog::tr("Accept edited draft"));
        reject->setText(CandidateReviewDialog::tr("Reject file"));
        cancel->setText(CandidateReviewDialog::tr("Cancel remaining"));
        translateQueueAction();
        refresh->setText(CandidateReviewDialog::tr("Refresh preview"));
        conflict->setText(CandidateReviewDialog::tr("Conflict: this file contains manual or newer changes. Accepting requires overwrite confirmation."));

        if (reviewEnabled) {
            if (versionLabel) {
                versionLabel->setText(CandidateReviewDialog::tr("Version"));
            }
            if (diffModeLabel) {
                diffModeLabel->setText(CandidateReviewDialog::tr("Diff"));
            }
            rebuildVersionCombo();
            if (diffModeCombo) {
                const QSignalBlocker blocker(diffModeCombo);
                if (diffModeCombo->count() >= 2) {
                    diffModeCombo->setItemText(0, CandidateReviewDialog::tr("Current vs Candidate"));
                    diffModeCombo->setItemText(1, CandidateReviewDialog::tr("Previous vs Selected Candidate"));
                }
                diffModeCombo->setCurrentIndex(diffMode);
            }
            updateDiffModeComboAvailability();
            if (viewTabs) {
                viewTabs->setTabText(0, CandidateReviewDialog::tr("Diff & Line Review"));
                viewTabs->setTabText(1, CandidateReviewDialog::tr("Draft Editor"));
            }
            updateDiffHeaders();
            if (commentsHeaderLabel) {
                commentsHeaderLabel->setText(CandidateReviewDialog::tr("Line Review & Comments"));
            }
            if (commentStartLineLabel) {
                commentStartLineLabel->setText(CandidateReviewDialog::tr("From line"));
            }
            if (commentEndLineLabel) {
                commentEndLineLabel->setText(CandidateReviewDialog::tr("To line"));
            }
            if (commentTextEdit) {
                commentTextEdit->setPlaceholderText(
                    CandidateReviewDialog::tr("Write feedback for the selected candidate lines..."));
            }
            if (editCommentButton) {
                editCommentButton->setText(CandidateReviewDialog::tr("Edit comment"));
            }
            if (deleteCommentButton) {
                deleteCommentButton->setText(CandidateReviewDialog::tr("Delete comment"));
            }
            if (providerConfirmation) {
                providerSummary->setText(CandidateReviewDialog::tr("Model %1 on %2").arg(providerModel, providerOrigin));
                providerConfirmation->setText(CandidateReviewDialog::tr("Allow AI regeneration"));
                providerConfirmation->setAccessibleDescription(providerSummary->text());
            }
            if (submitReviewButton) {
                submitReviewButton->setText(CandidateReviewDialog::tr("Submit review"));
            }
            if (retryRegenerationButton) {
                retryRegenerationButton->setText(CandidateReviewDialog::tr("Retry regeneration"));
            }
            if (cancelRegenerationButton) {
                cancelRegenerationButton->setText(CandidateReviewDialog::tr("Cancel regeneration"));
            }
            rebuildCommentsList();
            updateCommentButtons();
            updateBanner();
        }
        renderStatus();
    }

    void updateFileLabel(int index)
    {
        auto *item = list->item(index);
        if (!item) return;
        const auto &file = files[index];
        QString label = file.path + (file.finished
            ? (file.accepted ? CandidateReviewDialog::tr(" — Accepted") : CandidateReviewDialog::tr(" — Rejected"))
            : CandidateReviewDialog::tr(" — Pending"));
        if (codeDrafts.contains({generation, file.path}))
            label += CandidateReviewDialog::tr(" — Unapplied draft");
        item->setText(label);
        item->setToolTip(label);
    }

    void setCandidateText(const QString &text)
    {
        // Keep blockCountChanged and updateRequest flowing to the line numbers.
        const QScopedValueRollback<bool> loading(loadingCandidate, true);
        candidate->setSourceText(text);
    }

    void candidateEdited()
    {
        if (loadingCandidate) return;
        if (row >= 0 && row < files.size()) {
            auto &file = files[row];
            file.draft = candidate->sourceText();
            const DraftKey key{generation, file.path};
            // The draft uses LF for CRLF and CR, preserving literal U+2029.
            auto original = file.originalCandidateText;
            original.replace("\r\n", "\n").replace('\r', '\n');
            if (file.draft == original) codeDrafts.remove(key);
            else codeDrafts.insert(key, file.draft);
            updateFileLabel(row);
            highlightNextStep();
        }
        diff();
    }

    // The step that moves this review forward. Outdated, historical and
    // regenerating reviews can only be read, so they suggest nothing.
    QPushButton *nextStep() const
    {
        if (!valid || regenerating || !isLatestVersion() || row < 0 || row >= files.size()) return nullptr;
        const auto &file = files[row];
        auto *button = file.finished ? (pending() ? nextPending : finishReview)
            : (codeDrafts.contains({generation, file.path}) ? editAccept : accept);
        return button && button->isEnabled() ? button : nullptr;
    }

    // Guidance only. The highlight never moves focus, becomes the default
    // button or triggers the action it points at.
    void highlightNextStep()
    {
        auto *previous = std::exchange(highlighted, nextStep());
        if (highlighted == previous) return;
        for (auto *button : {previous, highlighted}) {
            if (!button) continue;
            button->setProperty("role", button == highlighted ? QVariant("primary") : QVariant());
            // The stylesheet reads the property only while polishing.
            button->style()->unpolish(button);
            button->style()->polish(button);
        }
    }

    void updateNavigation()
    {
        if (!nextPending) return;
        const bool latest = isLatestVersion() && !files.isEmpty() && !regenerating;
        const auto count = std::count_if(files.cbegin(), files.cend(), [](const File &file) { return !file.finished; });
        const bool currentPending = row >= 0 && row < files.size() && !files[row].finished;
        nextPending->setText(isLatestVersion() ? CandidateReviewDialog::tr("Next pending (%1)").arg(count)
                                               : CandidateReviewDialog::tr("Next pending"));
        nextPending->setEnabled(latest && count > (currentPending ? 1 : 0));
        const bool done = latest && count == 0;
        const bool continues = done && stopFollowing->isEnabled() && q->canContinueGeneration();
        finishReview->setEnabled(done);
        finishReview->setText(continues ? CandidateReviewDialog::tr("Close and continue generation")
                                        : CandidateReviewDialog::tr("Finish review"));
    }

    void update()
    {
        if (reviewEnabled) {
            int pending = 0;
            for (const auto &file : files)
                if (!file.finished) ++pending;
            q->setWindowTitle(CandidateReviewDialog::tr("Review generated candidates")
                + (isLatestVersion() ? CandidateReviewDialog::tr(" · %1 files pending").arg(pending)
                                     : CandidateReviewDialog::tr(" · Read-only history")));
        }
        auto *focusedAction = qobject_cast<QPushButton *>(q->focusWidget());
        if (!reviewEnabled) {
            const bool isPending = row >= 0 && row < files.size() && !files[row].finished;
            const bool ready = isPending && valid && files[row].preview.has_value();
            accept->setEnabled(ready);
            editAccept->setEnabled(ready);
            reject->setEnabled(isPending && (!contextGuard || valid));
            refresh->setEnabled(isPending && valid);
            candidate->setReadOnly(!ready);
            conflict->setVisible(isPending && files[row].preview && files[row].preview->conflict);
        } else {
            const bool latest = isLatestVersion();
            const bool canDecide = valid && latest && !regenerating && !feedbackInProgress();
            const bool isPending = row >= 0 && row < files.size() && !files[row].finished;
            const bool latestPending = latest && !regenerating && isPending;
            const bool canAcceptFile = isPending && canDecide && files[row].preview.has_value() && canApplyLatest;
            accept->setEnabled(canAcceptFile);
            editAccept->setEnabled(canAcceptFile);
            reject->setEnabled(canDecide && isPending);
            refresh->setEnabled(latestPending && valid);
            cancel->setEnabled(canDecide && pending());
            candidate->setReadOnly(!canAcceptFile);
            conflict->setVisible(latest && isPending && files[row].preview && files[row].preview->conflict);

            updateDiffModeComboAvailability();
            updateCommentButtons();
            updateBanner();
            updateNavigation();
        }

        renderStatus();
        for (int i = 0; i < files.size(); ++i) updateFileLabel(i);
        highlightNextStep();
        // Qt transfers focus when a button disappears or is disabled. A second
        // Space must not accept a file, cancel the rest or stop the queue.
        if (focusedAction && (!focusedAction->isEnabled() || focusedAction->isHidden()))
            list->setFocus(Qt::OtherFocusReason);
    }

    void diff()
    {
        const auto &colors = EditorTheme::colors();
        const ReviewDiffResult result = computeReviewDiff(current->sourceText(), candidate->sourceText());
        QList<QTextEdit::ExtraSelection> leftSelections;
        QList<QTextEdit::ExtraSelection> rightSelections;
        // Each LF-delimited source line can span several Qt blocks.
        auto markLine = [](QTextBlock &block, const QString &text, bool changed,
                           const QColor &color, QList<QTextEdit::ExtraSelection> &selections) {
            const auto blocks = 1 + std::count_if(text.cbegin(), text.cend(), ReviewCodeEdit::isLiteralBoundary);
            for (qsizetype i = 0; i < blocks && block.isValid(); ++i, block = block.next()) {
                if (!changed) continue;
                QTextEdit::ExtraSelection selection;
                selection.cursor = QTextCursor(block);
                selection.format.setBackground(color);
                selection.format.setProperty(QTextFormat::FullWidthSelection, true);
                selections.append(selection);
            }
        };
        QTextBlock left = current->document()->begin();
        QTextBlock right = candidate->document()->begin();
        for (const ReviewDiffRow &row : result.rows) {
            const bool changed = row.kind != ReviewDiffRowKind::Context;
            if (row.leftLine) markLine(left, row.leftText, changed, colors.diffRemoved, leftSelections);
            if (row.rightLine) markLine(right, row.rightText, changed, colors.diffAdded, rightSelections);
        }

        current->setExtraSelections(leftSelections);
        candidate->setExtraSelections(rightSelections);
    }

    QString currentFileText(const File &file) const
    {
        if (file.preview)
            return QString::fromUtf8(file.preview->currentContent.value_or(QByteArray()));
        std::optional<QByteArray> bytes;
        if (WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + file.path, bytes, nullptr) && bytes)
            return QString::fromUtf8(*bytes);
        return {};
    }

    QString loadLeftTextForFile(const ReviewFile &rf, const QString &currentText)
    {
        if (diffMode == 1) {
            const int prevIdx = previousVersionIndex(selectedVersionIndex);
            if (prevIdx >= 0 && prevIdx < session.versions.size()) {
                const auto &prevVer = session.versions[prevIdx];
                for (const auto &prevFile : prevVer.files) {
                    if (prevFile.relativePath == rf.relativePath) {
                        QString readErr;
                        if (const auto bytes = ReviewStore::readCandidate(workspace, node, prevVer.generationId, prevFile, &readErr)) {
                            return QString::fromUtf8(*bytes);
                        }
                        if (!readErr.isEmpty()) {
                            setReviewStatus(ReviewStatusKind::CandidateReadError, readErr);
                        }
                        return {};
                    }
                }
            }
            return {};
        }

        return currentText;
    }

    void applyReviewDiffForSelectedFile(bool preserveLineSelection)
    {
        if (!reviewEnabled || !reviewDiffView) {
            return;
        }
        int savedStart = 1;
        int savedEnd = 1;
        bool hadSelection = false;
        if (preserveLineSelection && commentStartLineSpin && commentEndLineSpin) {
            savedStart = commentStartLineSpin->value();
            savedEnd = commentEndLineSpin->value();
            const auto sel = reviewDiffView->selectedCandidateLines();
            hadSelection = (sel.first > 0 && sel.second > 0);
        }

        if (row < 0 || row >= files.size() || selectedVersionIndex < 0
            || selectedVersionIndex >= session.versions.size()) {
            updateDiffHeaders();
            reviewDiffView->setDiff({}, {});
            reviewDiffView->setLineCommentCounts({});
            if (commentStartLineSpin && commentEndLineSpin) {
                const QSignalBlocker b1(commentStartLineSpin);
                const QSignalBlocker b2(commentEndLineSpin);
                commentStartLineSpin->setRange(1, 1);
                commentEndLineSpin->setRange(1, 1);
                commentStartLineSpin->setValue(1);
                commentEndLineSpin->setValue(1);
            }
            updateAnchorLabel();
            return;
        }

        auto &f = files[row];
        const auto &ver = session.versions[selectedVersionIndex];
        const auto &rf = ver.files[row];
        // A read failure belongs to one comparison, not the whole session.
        if (f.candidateLoaded && reviewStatusKind == ReviewStatusKind::CandidateReadError)
            setReviewStatus(ReviewStatusKind::None);
        const auto currentText = currentFileText(f);
        f.leftText = loadLeftTextForFile(rf, currentText);

        updateDiffHeaders();
        // Right pane ALWAYS shows the immutable original candidate so line anchors never rebind.
        reviewDiffView->setDiff(f.leftText, f.originalCandidateText);
        rebuildLineCommentCounts();

        const int lineCount = reviewDiffView->candidateLineCount();
        const int maxSpin = std::max(1, lineCount);
        const int nextStart = preserveLineSelection ? std::clamp(savedStart, 1, maxSpin) : 1;
        const int nextEnd = preserveLineSelection ? std::clamp(std::max(savedStart, savedEnd), 1, maxSpin) : 1;

        if (commentStartLineSpin && commentEndLineSpin) {
            const QSignalBlocker b1(commentStartLineSpin);
            const QSignalBlocker b2(commentEndLineSpin);
            commentStartLineSpin->setRange(1, maxSpin);
            commentEndLineSpin->setRange(1, maxSpin);
            commentStartLineSpin->setValue(nextStart);
            commentEndLineSpin->setValue(nextEnd);
        }

        if (preserveLineSelection && hadSelection && lineCount > 0) {
            const QSignalBlocker diffBlocker(reviewDiffView);
            reviewDiffView->selectCandidateLines(nextStart, nextEnd);
        }

        current->setSourceText(currentText);
        diff();
        updateAnchorLabel();
    }

    bool loadPreview(File &file, Status failure)
    {
        const bool retry = file.status == Status::PreviewError || file.status == Status::RefreshError;
        const bool needsDraft = !file.preview;
        QString error;
        // A failed reload invalidates the comparison, never the user's local draft.
        file.preview = GenerationService::previewCandidate(workspace, generation, node, file.path, &error);
        if (file.preview) {
            file.originalCandidateText = QString::fromUtf8(file.preview->candidateContent);
            file.candidateLoaded = true;
            if (needsDraft)
                file.draft = codeDrafts.value({generation, file.path}, file.originalCandidateText);
            if (retry) {
                file.status = Status::None;
                file.error.clear();
            }
        } else {
            setStatus(failure, error);
        }
        if (reviewEnabled && (retry || failure == Status::RefreshError)) {
            refreshCanApply();
            rebuildCommentsList();
        }
        return file.preview.has_value();
    }

    void select(int selected)
    {
        row = selected;
        if (row < 0 || row >= files.size()) {
            row = -1;
            current->clear();
            setCandidateText({});
            if (reviewEnabled) {
                applyReviewDiffForSelectedFile(false);
            } else {
                diff();
            }
            update();
            return;
        }

        auto &f = files[row];
        if (!reviewEnabled) {
            if (!f.preview && !f.finished) loadPreview(f, Status::PreviewError);
            current->setSourceText(currentFileText(f));
            setCandidateText(f.draft);
            diff();
            update();
            return;
        }

        if (selectedVersionIndex < 0 || selectedVersionIndex >= session.versions.size()) {
            current->clear();
            setCandidateText({});
            applyReviewDiffForSelectedFile(false);
            update();
            return;
        }

        const auto &ver = session.versions[selectedVersionIndex];
        const auto &rf = ver.files[row];

        if (isLatestVersion() && !f.finished) {
            if (!f.preview && !loadPreview(f, Status::PreviewError)) {
                QString readErr;
                if (const auto bytes = ReviewStore::readCandidate(workspace, node, ver.generationId, rf, &readErr)) {
                    f.originalCandidateText = QString::fromUtf8(*bytes);
                    f.candidateLoaded = true;
                }
            }
        } else if (!f.candidateLoaded) {
            QString readErr;
            if (const auto bytes = ReviewStore::readCandidate(workspace, node, ver.generationId, rf, &readErr)) {
                f.originalCandidateText = QString::fromUtf8(*bytes);
                f.candidateLoaded = true;
            } else {
                f.originalCandidateText.clear();
                setReviewStatus(ReviewStatusKind::CandidateReadError, readErr);
            }
        }

        const DraftKey key{ver.generationId, rf.relativePath};
        // A decision made in another window must not hide our local edit.
        f.draft = codeDrafts.value(key, acceptedEdits.value(key, f.originalCandidateText));

        setCandidateText(f.draft);
        applyReviewDiffForSelectedFile(false);
        update();
    }

    void loadVersion(int versionIdx, const QString &preferPath = {})
    {
        if (!reviewEnabled) {
            return;
        }
        if (session.versions.isEmpty()) {
            selectedVersionIndex = -1;
            generation.clear();
            files.clear();
            row = -1;
            if (summary) {
                summary->clear();
                summary->setVisible(false);
            }
            {
                const QSignalBlocker blocker(list);
                list->clear();
            }
            select(-1);
            refreshCanApply();
            update();
            return;
        }

        versionIdx = std::clamp(versionIdx, 0, static_cast<int>(session.versions.size()) - 1);
        selectedVersionIndex = versionIdx;

        const auto &ver = session.versions[versionIdx];
        generation = ver.generationId;
        if (summary) {
            summary->setText(ver.summary);
            summary->setVisible(!ver.summary.isEmpty());
        }

        updateDiffModeComboAvailability();

        QJsonObject manifest;
        WorkspaceIo::loadManifest(workspace, manifest, nullptr);
        const QJsonObject batchObj = manifest.value(QStringLiteral("batches")).toObject()
                                         .value(ver.generationId).toObject();
        const bool batchActive = (batchObj.value(QStringLiteral("state")).toString() == QStringLiteral("active"));
        const QJsonObject batchFiles = batchObj.value(QStringLiteral("files")).toObject();

        files.clear();
        files.reserve(ver.files.size());
        int targetRow = -1;
        {
            const QSignalBlocker blocker(list);
            list->clear();
            for (int i = 0; i < ver.files.size(); ++i) {
                const auto &rf = ver.files[i];
                File entry;
                entry.path = rf.relativePath;
                entry.candidateSha256 = rf.candidateSha256;

                const QString fileState = batchFiles.value(rf.relativePath).toObject()
                                              .value(QStringLiteral("state")).toString();
                if (fileState == QStringLiteral("accepted")) {
                    entry.finished = true;
                    entry.accepted = true;
                } else if (fileState == QStringLiteral("rejected")) {
                    entry.finished = true;
                    entry.accepted = false;
                } else if (fileState == QStringLiteral("pending")) {
                    entry.finished = !batchActive;
                    entry.accepted = false;
                } else {
                    entry.finished = !batchActive;
                    entry.accepted = false;
                }

                files.append(std::move(entry));
                list->addItem(rf.relativePath);
                if (!preferPath.isEmpty() && rf.relativePath == preferPath) {
                    targetRow = i;
                }
            }
            if (targetRow < 0 && !files.isEmpty()) {
                targetRow = 0;
                if (isLatestVersion()) {
                    const auto first = std::find_if(files.cbegin(), files.cend(),
                                                    [](const File &file) { return !file.finished; });
                    if (first != files.cend()) targetRow = static_cast<int>(first - files.cbegin());
                }
            }
            if (targetRow >= 0) {
                list->setCurrentRow(targetRow);
            }
        }

        // Keep decisions that predate this review. Reloading a version later
        // cannot turn another window's decisions into permission to continue.
        if (isLatestVersion() && trackedGeneration != generation) {
            trackedGeneration = generation;
            needsLocalAcceptance.clear();
            for (const auto &file : std::as_const(files))
                if (!file.accepted) needsLocalAcceptance.insert(file.path);
        }
        refreshCanApply();
        select(targetRow);
        rebuildCommentsList();
        update();
    }

    void navigateToComment(const QString &commentId)
    {
        if (!reviewEnabled) {
            return;
        }
        const ReviewComment *c = findComment(commentId);
        if (!c) {
            updateCommentButtons();
            return;
        }

        const QString targetGen = c->anchor.generationId;
        const QString targetPath = c->anchor.relativePath;
        const int targetFirst = c->anchor.firstLine;
        const int targetLast = c->anchor.lastLine;

        const int vIdx = versionIndexForGeneration(targetGen);
        if (vIdx >= 0) {
            if (vIdx != selectedVersionIndex) {
                if (versionCombo) {
                    const QSignalBlocker blocker(versionCombo);
                    versionCombo->setCurrentIndex(vIdx);
                }
                loadVersion(vIdx, targetPath);
            } else {
                int fRow = -1;
                for (int i = 0; i < files.size(); ++i) {
                    if (files[i].path == targetPath) {
                        fRow = i;
                        break;
                    }
                }
                if (fRow >= 0 && fRow != row) {
                    {
                        const QSignalBlocker blocker(list);
                        list->setCurrentRow(fRow);
                    }
                    select(fRow);
                }
            }

            if (viewTabs) {
                viewTabs->setCurrentIndex(0);
            }

            if (row >= 0 && row < files.size() && files[row].path == targetPath
                && reviewDiffView && reviewDiffView->candidateLineCount() > 0) {
                const int maxLine = reviewDiffView->candidateLineCount();
                const int lo = std::clamp(std::min(targetFirst, targetLast), 1, maxLine);
                const int hi = std::clamp(std::max(targetFirst, targetLast), 1, maxLine);
                {
                    const QSignalBlocker diffBlocker(reviewDiffView);
                    reviewDiffView->setHighlightedCandidateRange(lo, hi);
                }
                if (commentStartLineSpin && commentEndLineSpin) {
                    const QSignalBlocker b1(commentStartLineSpin);
                    const QSignalBlocker b2(commentEndLineSpin);
                    commentStartLineSpin->setValue(lo);
                    commentEndLineSpin->setValue(hi);
                }
                updateAnchorLabel();
            }
        }
        updateCommentButtons();
    }

    bool saveCommentFromComposer()
    {
        if (!reviewEnabled || !verifyContext() || regenerating || !pendingSubmissionId().isEmpty())
            return false;
        const QString trimmed = commentTextEdit->toPlainText().trimmed();
        if (trimmed.isEmpty()) {
            setReviewStatus(ReviewStatusKind::CommentEmpty);
            return false;
        }
        if (!composerAnchor || composerAnchor->generationId != latestGenerationId()) {
            setReviewStatus(ReviewStatusKind::CommentLineRangeInvalid);
            return false;
        }
        const auto anchor = *composerAnchor;
        QString error;
        if (!ReviewStore::saveComment(workspace, session, anchor, trimmed, editingCommentId, &error)) {
            setReviewStatus(ReviewStatusKind::CommentSaveError, error);
            refreshCanApply();
            update();
            return false;
        }

        editingCommentId.clear();
        if (commentTextEdit) {
            commentTextEdit->clear();
        }
        refreshCanApply();
        rebuildLineCommentCounts();
        rebuildCommentsList();
        setReviewStatus(ReviewStatusKind::CommentSaved);
        update();
        return true;
    }

    void beginEditSelectedComment()
    {
        if (!reviewEnabled || !valid || regenerating || composerAnchor || hasComposerText()
            || !pendingSubmissionId().isEmpty()) {
            return;
        }
        const ReviewComment *selected = findComment(selectedCommentId());
        if (!selected || !selected->submissionId.isEmpty() || !isCurrentAnchorComment(*selected)) {
            return;
        }
        const QString id = selected->id;
        const QString text = selected->text;
        composerAnchor = selected->anchor;
        navigateToComment(id);
        editingCommentId = id;
        if (commentTextEdit) {
            commentTextEdit->setPlainText(text);
            commentTextEdit->setFocus();
        }
        update();
    }

    void cancelEditComment()
    {
        if (!reviewEnabled) {
            return;
        }
        editingCommentId.clear();
        composerAnchor.reset();
        if (commentTextEdit) {
            commentTextEdit->clear();
        }
        update();
    }

    void deleteSelectedComment()
    {
        if (!reviewEnabled || !verifyContext() || regenerating || !pendingSubmissionId().isEmpty()) {
            return;
        }
        const ReviewComment *selected = findComment(selectedCommentId());
        if (!selected || !selected->submissionId.isEmpty()) {
            return;
        }
        const QString idToDelete = selected->id;
        QString error;
        if (!ReviewStore::deleteComment(workspace, session, idToDelete, &error)) {
            setReviewStatus(ReviewStatusKind::CommentDeleteError, error);
            refreshCanApply();
            update();
            return;
        }

        if (editingCommentId == idToDelete) {
            editingCommentId.clear();
            if (commentTextEdit) {
                commentTextEdit->clear();
            }
        }
        refreshCanApply();
        rebuildLineCommentCounts();
        rebuildCommentsList();
        setReviewStatus(ReviewStatusKind::CommentDeleted);
        update();
    }

    void startRegenerationInvocation()
    {
        regenerating = true;
        regenCancelled = false;
        lastRegenFailure.clear();
        setReviewStatus(ReviewStatusKind::Regenerating);
        update();

        const QPointer<CandidateReviewDialog> guard(q);
        QString regenError;
        const bool started = regenerateHandler ? regenerateHandler(session, &regenError) : false;
        if (!guard) {
            return;
        }
        if (!started && regenerating) {
            q->handleRegenerationFailed(regenError.isEmpty()
                ? CandidateReviewDialog::tr("Could not start regeneration.")
                : regenError);
        }
    }

    void submitReview()
    {
        if (!reviewEnabled || regenerating || !providerConfirmed() || !isLatestVersion() || !pendingSubmissionId().isEmpty()
            || composerAnchor || hasComposerText() || !hasCurrentDraftComments() || !regenerateHandler) {
            return;
        }
        if (!verifyContext() || !verifyPendingBatch()) {
            return;
        }

        QString error;
        if (!ReviewStore::submit(workspace, session, &error)) {
            setReviewStatus(ReviewStatusKind::SubmitError, error);
            refreshCanApply();
            update();
            return;
        }

        editingCommentId.clear();
        refreshCanApply();
        rebuildCommentsList();
        startRegenerationInvocation();
    }

    void retryRegeneration()
    {
        if (!reviewEnabled || regenerating || !providerConfirmed() || pendingSubmissionId().isEmpty()
            || !regenerateHandler || ReviewStore::atVersionLimit(session)) {
            return;
        }
        if (!verifyContext() || !verifyPendingBatch()) {
            return;
        }

        QString error;
        if (!ReviewStore::verifySubmission(workspace, session, &error)) {
            setReviewStatus(ReviewStatusKind::VerifySubmissionError, error);
            refreshCanApply();
            update();
            return;
        }

        refreshCanApply();
        startRegenerationInvocation();
    }

    void cancelRegeneration()
    {
        if (!reviewEnabled || !regenerating || !cancelRegenerateHandler) {
            return;
        }
        const QPointer<CandidateReviewDialog> guard(q);
        cancelRegenerateHandler();
        if (!guard) {
            return;
        }
    }

    void refreshFile()
    {
        if (!verifyContext() || row < 0 || row >= files.size() || files[row].finished) {
            return;
        }
        if (reviewEnabled && (!isLatestVersion() || regenerating)) {
            return;
        }
        const int targetRow = row;
        const QString targetGen = generation;
        const QPointer<CandidateReviewDialog> guard(q);
        if (QMessageBox::question(q, CandidateReviewDialog::tr("Refresh preview"),
                CandidateReviewDialog::tr("Load the current files again? Review the updated comparison before accepting."),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes
            || !guard || !verifyContext()) {
            return;
        }
        if (reviewEnabled && (!isLatestVersion() || regenerating)) {
            return;
        }
        if (row != targetRow || generation != targetGen || row < 0 || row >= files.size() || files[row].finished) {
            return;
        }
        auto &file = files[row];
        const bool firstLoad = !file.preview;
        if (!loadPreview(file, Status::RefreshError)) {
            update();
            return;
        }
        if (firstLoad) {
            // The editor stayed empty while the candidate was unreadable.
            // Accepting that as an edited draft would write an empty file.
            setCandidateText(file.draft);
        }
        if (reviewEnabled) {
            applyReviewDiffForSelectedFile(true);
        } else {
            current->setSourceText(currentFileText(file));
            diff();
        }
        setStatus(Status::Refreshed);
        update();
    }

    bool batchAlreadyResolved() const
    {
        QJsonObject manifest;
        if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)) return false;
        const auto batch = manifest.value("batches").toObject().value(generation).toObject();
        if (batch.value("state") != "active") return true;
        const auto entries = batch.value("files").toObject();
        return std::none_of(entries.constBegin(), entries.constEnd(), [](const QJsonValue &entry) {
            return entry.toObject().value("state") == "pending";
        });
    }

    void markReviewChanged()
    {
        // Keep the user's preview and any edits available for copying. Loading
        // a new session here would attribute them to a different review.
        valid = false;
        invalidReason = CandidateReviewDialog::tr("Review changed. Close this window and resume the latest review.");
        update();
    }

    bool verifyDecisionReview()
    {
        if (!reviewEnabled) return true;
        if (!valid) return false;
        if (ReviewStore::canApply(workspace, node, generation, nullptr, &session)) return true;
        markReviewChanged();
        return false;
    }

    void returnToDraft(const DraftKey &key)
    {
        if (reviewEnabled && key.first != generation) {
            const int version = versionIndexForGeneration(key.first);
            if (version < 0) return;
            const QSignalBlocker blocker(versionCombo);
            versionCombo->setCurrentIndex(version);
            loadVersion(version, key.second);
        }
        for (int i = 0; i < files.size(); ++i) {
            if (files[i].path != key.second) continue;
            list->setCurrentRow(i);
            if (viewTabs) viewTabs->setCurrentIndex(1);
            candidate->setFocus();
            return;
        }
    }

    enum class DraftAction { AcceptOriginal, RejectFile, CancelRemaining, Close };

    bool confirmUnusedDrafts(DraftAction action)
    {
        if (codeDrafts.isEmpty()) return true;
        const bool oneFile = action == DraftAction::AcceptOriginal || action == DraftAction::RejectFile;
        const int targetRow = row;
        const DraftKey currentKey{generation, row >= 0 && row < files.size() ? files[row].path : QString()};
        if (oneFile && !codeDrafts.contains(currentKey)) return true;
        if (action != DraftAction::Close && !verifyDecisionReview()) return false;

        const auto drafts = codeDrafts;
        const auto focus = drafts.contains(currentKey) ? currentKey : drafts.firstKey();
        const bool wasValid = valid;
        const bool wasRegenerating = regenerating;
        QString question, discard;
        switch (action) {
        case DraftAction::AcceptOriginal:
            question = CandidateReviewDialog::tr("Accept the original candidate and discard your edits to this file?");
            discard = CandidateReviewDialog::tr("Discard edits and accept original");
            break;
        case DraftAction::RejectFile:
            question = CandidateReviewDialog::tr("Reject this file and discard your edits?");
            discard = CandidateReviewDialog::tr("Discard edits and reject file");
            break;
        case DraftAction::CancelRemaining:
            question = CandidateReviewDialog::tr("Reject all remaining files and discard these code drafts?");
            discard = CandidateReviewDialog::tr("Discard edits and reject remaining files");
            break;
        case DraftAction::Close:
            question = CandidateReviewDialog::tr("Close and discard these code drafts?");
            discard = CandidateReviewDialog::tr("Discard edits and close");
            break;
        }
        const auto describe = [this](const DraftKey &key) {
            return reviewEnabled ? CandidateReviewDialog::tr("Version %1 · %2")
                .arg(versionIndexForGeneration(key.first) + 1).arg(key.second) : key.second;
        };
        QStringList affected{describe(focus)};
        if (!oneFile) {
            for (auto it = drafts.cbegin(); it != drafts.cend() && affected.size() < 4; ++it)
                if (it.key() != focus) affected.append(describe(it.key()));
            if (drafts.size() > affected.size())
                affected.append(QStringLiteral("… +%1").arg(drafts.size() - affected.size()));
        }
        const QPointer<CandidateReviewDialog> guard(q);
        QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning,
            CandidateReviewDialog::tr("Unapplied code drafts"), question, QMessageBox::Yes | QMessageBox::No, q);
        box->setTextFormat(Qt::PlainText);
        box->setInformativeText(affected.join('\n'));
        box->button(QMessageBox::Yes)->setText(discard);
        box->button(QMessageBox::No)->setText(CandidateReviewDialog::tr("Return to draft"));
        box->setDefaultButton(QMessageBox::No);
        box->setEscapeButton(QMessageBox::No);
        const auto result = box->exec();
        if (box) box->deleteLater();
        if (!guard) return false;
        if (result != QMessageBox::Yes) {
            if (codeDrafts.contains(focus)) returnToDraft(focus);
            return false;
        }
        // A modal question runs a nested event loop. Never extend confirmation
        // to a replacement draft or a different review.
        if (action != DraftAction::Close && !verifyContext()) return false;
        if (drafts != codeDrafts || generation != currentKey.first || row != targetRow
            || valid != wasValid || regenerating != wasRegenerating) return false;
        return action == DraftAction::Close || !reviewEnabled
            || (isLatestVersion() && !regenerating && !feedbackInProgress());
    }

    void showFileDecision(bool accepted, bool edited)
    {
        auto &file = files[row];
        file.finished = true;
        file.accepted = accepted;
        if (accepted) needsLocalAcceptance.remove(file.path);
        file.preview.reset(); // Its current content predates the decision.
        const DraftKey key{generation, file.path};
        codeDrafts.remove(key);
        if (edited) {
            // Preserve the approved edit in the read-only editor. Line anchors
            // in the review diff always refer to the original candidate.
            acceptedEdits.insert(key, file.draft);
        } else {
            file.draft = file.originalCandidateText;
            setCandidateText(file.draft);
        }
        if (reviewEnabled) {
            refreshCanApply();
            applyReviewDiffForSelectedFile(true);
        } else {
            current->setSourceText(currentFileText(file));
            diff();
        }
        setStatus(accepted ? Status::Accepted : Status::Rejected);
        update();
    }

    void acceptFile(bool edited)
    {
        if (!verifyContext() || row < 0 || row >= files.size() || files[row].finished || !files[row].preview) {
            return;
        }
        if (reviewEnabled && (!isLatestVersion() || regenerating || feedbackInProgress())) {
            return;
        }
        QString error;
        if (!verifyDecisionReview()) return;
        const auto scaffold = mode == ProjectScaffolder::Mode::LinearRuntime
            ? &ProjectScaffolder::createRuntime : &ProjectScaffolder::create;
        if (!scaffold(snapshot, workspace, &error)) {
            setStatus(Status::ConsistencyError, error);
            return;
        }
        // Preserve the exact hashes the user inspected across the confirmation dialog.
        const auto preview = *files[row].preview;
        const int targetRow = row;
        const QString targetGen = generation;
        const QString inspectedDraft = files[row].draft;
        if (!edited && !confirmUnusedDrafts(DraftAction::AcceptOriginal)) return;
        bool confirmed = false;
        if (preview.conflict) {
            const QPointer<CandidateReviewDialog> guard(q);
            confirmed = QMessageBox::question(q, CandidateReviewDialog::tr("Confirm overwrite"),
                CandidateReviewDialog::tr("This file contains manual or newer changes. Overwrite it with the reviewed candidate?"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
            if (!guard || !confirmed) {
                return;
            }
        }
        if (!verifyContext()) {
            return;
        }
        if (reviewEnabled && (!isLatestVersion() || regenerating || feedbackInProgress())) {
            return;
        }
        if (row != targetRow || generation != targetGen || row < 0 || row >= files.size() || files[row].finished
            || files[row].draft != inspectedDraft) {
            return;
        }
        if (!verifyDecisionReview()) return;
        if (!scaffold(snapshot, workspace, &error)) {
            setStatus(Status::ConsistencyError, error);
            return;
        }
        auto content = edited ? std::optional<QByteArray>(files[row].draft.toUtf8()) : std::nullopt;
        if (beforeApply && !beforeApply(&error)) {
            setStatus(Status::BeforeApplyError, error);
            return;
        }
        if (!GenerationService::acceptCandidate(workspace, preview, confirmed, content, &error,
                                                reviewEnabled ? &session : nullptr)) {
            if (verifyDecisionReview()) setStatus(Status::AcceptError, error);
            return;
        }
        showFileDecision(true, edited);
    }

    void rejectFile()
    {
        if (row < 0 || row >= files.size() || files[row].finished) {
            return;
        }
        if (reviewEnabled && (!isLatestVersion() || regenerating || feedbackInProgress())) {
            return;
        }
        if (contextGuard && !verifyContext()) {
            return;
        }
        QString error;
        if (!confirmUnusedDrafts(DraftAction::RejectFile)) return;
        if (!GenerationService::rejectCandidate(workspace, generation, node, files[row].path, &error,
                                                reviewEnabled ? &session : nullptr)) {
            if (verifyDecisionReview()) setStatus(Status::RejectError, error);
            return;
        }
        showFileDecision(false, false);
    }

    bool pending() const
    {
        for (const auto &f : files) {
            if (!f.finished) {
                return true;
            }
        }
        return false;
    }

    bool cancelAll()
    {
        if (reviewEnabled && (!isLatestVersion() || regenerating || feedbackInProgress())) {
            return false;
        }
        if (!pending()) {
            return true;
        }
        if (contextGuard && !verifyContext()) {
            return false;
        }
        QString error;
        if (!confirmUnusedDrafts(DraftAction::CancelRemaining)) return false;
        if (!GenerationService::cancelCandidate(workspace, generation, node, &error,
                                                reviewEnabled ? &session : nullptr)) {
            if (reviewEnabled && batchAlreadyResolved()) markReviewChanged();
            else if (verifyDecisionReview()) setStatus(Status::CancelError, error);
            return false;
        }
        for (auto &f : files) {
            if (!f.finished) {
                f.finished = true;
                f.status = Status::Rejected;
            }
        }
        if (reviewEnabled) {
            refreshCanApply();
        }
        update();
        return true;
    }
};

CandidateReviewDialog::CandidateReviewDialog(const BlueprintDocument &snapshot, const QString &workspace,
    const QString &generationId, const GenerationResult &result, QWidget *parent, ProjectScaffolder::Mode mode,
    ContextGuard contextGuard)
    : QDialog(parent), d(std::make_unique<Impl>())
{
    d->q = this;
    d->snapshot = snapshot;
    d->workspace = workspace;
    d->generation = generationId;
    d->node = result.nodeId;
    d->mode = mode;
    d->contextGuard = std::move(contextGuard);
    d->reviewEnabled = false;

    resize(1000, 650);
    auto *layout = new QVBoxLayout(this);
    d->summary = new QLabel(result.summary, this);
    d->summary->setTextFormat(Qt::PlainText);
    d->summary->setWordWrap(true);
    layout->addWidget(d->summary);
    layout->setContentsMargins(EditorTheme::SpaceLarge, EditorTheme::SpaceLarge,
                               EditorTheme::SpaceLarge, EditorTheme::SpaceLarge);
    layout->setSpacing(EditorTheme::SpaceMedium);

    d->list = new QListWidget(this);
    d->list->setObjectName("candidateFiles");
    d->list->setTextElideMode(Qt::ElideMiddle);
    d->list->setMaximumHeight(112);
    layout->addWidget(d->list, 1);

    auto *splitter = new QSplitter(this);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter, 3);
    auto addEditor = [splitter](QLabel *&label, ReviewCodeEdit *&editor, const char *name) {
        auto *panel = new QWidget(splitter);
        auto *column = new QVBoxLayout(panel);
        label = new QLabel(panel);
        column->addWidget(label);
        editor = new ReviewCodeEdit(panel);
        editor->setObjectName(name);
        column->addWidget(editor);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(EditorTheme::SpaceMedium);
    };
    addEditor(d->currentLabel, d->current, "currentEditor");
    addEditor(d->candidateLabel, d->candidate, "candidateEditor");
    d->current->setReadOnly(true);

    d->conflict = new QLabel(this);
    d->conflict->setObjectName("conflictIndicator");
    d->conflict->setTextFormat(Qt::PlainText);
    d->conflict->setWordWrap(true);
    layout->addWidget(d->conflict);

    d->status = new QLabel(this);
    d->status->setObjectName("reviewStatus");
    d->status->setTextFormat(Qt::PlainText);
    d->status->setWordWrap(true);
    layout->addWidget(d->status);

    auto *buttons = new QGridLayout;
    layout->addLayout(buttons);
    auto addButton = [this, buttons, index = 0](const char *name) mutable {
        auto *b = new QPushButton(this);
        b->setObjectName(name);
        b->setAutoDefault(false);
        buttons->addWidget(b, index / 3, index % 3);
        ++index;
        return b;
    };
    d->accept = addButton("acceptCandidateButton");
    d->editAccept = addButton("editAcceptCandidateButton");
    d->reject = addButton("rejectCandidateButton");
    d->refresh = addButton("refreshPreviewButton");
    d->cancel = addButton("cancelRemainingButton");

    for (const auto &file : result.files) {
        Impl::File entry;
        entry.path = file.relativePath;
        d->files.append(std::move(entry));
        d->list->addItem(file.relativePath);
    }

    connect(d->list, &QListWidget::currentRowChanged, this, [this](int row) { d->select(row); });
    connect(d->candidate, &QPlainTextEdit::textChanged, this, [this] { d->candidateEdited(); });
    connect(d->accept, &QPushButton::clicked, this, [this] { d->acceptFile(false); });
    connect(d->editAccept, &QPushButton::clicked, this, [this] { d->acceptFile(true); });
    connect(d->reject, &QPushButton::clicked, this, [this] { d->rejectFile(); });
    connect(d->refresh, &QPushButton::clicked, this, [this] { d->refreshFile(); });
    connect(d->cancel, &QPushButton::clicked, this, [this] {
        if (d->contextGuard && !d->valid) {
            reject();
            return;
        }
        if (d->cancelAll()) {
            QDialog::reject();
        }
    });

    d->translate();
    if (!d->files.isEmpty()) {
        d->list->setCurrentRow(0);
    }
    d->update();
}

CandidateReviewDialog::CandidateReviewDialog(const BlueprintDocument &snapshot, const QString &workspace,
    ReviewIntegration review, QWidget *parent, ProjectScaffolder::Mode mode,
    ContextGuard contextGuard)
    : QDialog(parent), d(std::make_unique<Impl>())
{
    d->q = this;
    d->snapshot = snapshot;
    d->workspace = workspace;
    d->node = review.session.nodeId;
    d->mode = mode;
    d->contextGuard = std::move(contextGuard);
    d->reviewEnabled = true;
    d->session = std::move(review.session);
    d->beforeApply = std::move(review.beforeApply);
    d->regenerateHandler = std::move(review.regenerate);
    d->cancelRegenerateHandler = std::move(review.cancelRegenerate);

    resize(1180, 740);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(EditorTheme::SpaceLarge, EditorTheme::SpaceLarge,
                               EditorTheme::SpaceLarge, EditorTheme::SpaceLarge);
    layout->setSpacing(EditorTheme::SpaceMedium);

    // Top bar: Version selector + Diff mode selector
    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(EditorTheme::SpaceMedium);
    d->versionLabel = new QLabel(this);
    d->versionCombo = new QComboBox(this);
    d->versionCombo->setObjectName("reviewVersionCombo");
    d->diffModeLabel = new QLabel(this);
    d->diffModeCombo = new QComboBox(this);
    d->diffModeCombo->setObjectName("diffModeCombo");
    d->diffModeCombo->addItem(QString());
    d->diffModeCombo->addItem(QString());
    topBar->addWidget(d->versionLabel);
    topBar->addWidget(d->versionCombo, 1);
    topBar->addWidget(d->diffModeLabel);
    topBar->addWidget(d->diffModeCombo);
    layout->addLayout(topBar);

    d->summary = new QLabel(this);
    d->summary->setTextFormat(Qt::PlainText);
    d->summary->setWordWrap(true);
    layout->addWidget(d->summary);

    d->reviewBanner = new QLabel(this);
    d->reviewBanner->setObjectName("reviewBanner");
    d->reviewBanner->setTextFormat(Qt::PlainText);
    d->reviewBanner->setWordWrap(true);
    d->reviewBanner->setVisible(false);
    d->updateBannerStyle();
    layout->addWidget(d->reviewBanner);

    d->list = new QListWidget(this);
    d->list->setObjectName("candidateFiles");
    d->list->setTextElideMode(Qt::ElideMiddle);
    d->list->setMaximumHeight(112);
    auto *fileRow = new QHBoxLayout;
    fileRow->addWidget(d->list, 1);
    auto *navigation = new QVBoxLayout;
    fileRow->addLayout(navigation);
    layout->addLayout(fileRow, 1);
    // Stable, separate positions keep a double click on Accept from advancing
    // to the next file or continuing a paid generation plan.
    d->nextPending = new QPushButton(this);
    d->nextPending->setObjectName("nextPendingCandidateButton");
    d->finishReview = new QPushButton(this);
    d->finishReview->setObjectName("finishReviewButton");
    for (auto *button : {d->nextPending, d->finishReview}) {
        button->setAutoDefault(false);
        navigation->addWidget(button);
    }
    connect(d->nextPending, &QPushButton::clicked, this, [this] {
        if (!d->isLatestVersion() || d->regenerating) return;
        const int count = static_cast<int>(d->files.size());
        for (int offset = 1; offset <= count; ++offset) {
            const int target = (d->row + offset) % count;
            if (!d->files[target].finished) {
                d->list->setCurrentRow(target);
                return;
            }
        }
    });
    connect(d->finishReview, &QPushButton::clicked, this, [this] {
        if (d->isLatestVersion() && !d->files.isEmpty() && !d->regenerating && !d->pending())
            reject(); // Normal close handling rechecks the queue in MainWindow.
    });

    // Center horizontal splitter: Diff/Editor tabs on left, Comments panel on right
    auto *centerSplitter = new QSplitter(Qt::Horizontal, this);
    centerSplitter->setChildrenCollapsible(false);
    layout->addWidget(centerSplitter, 3);

    d->viewTabs = new QTabWidget(centerSplitter);
    d->viewTabs->setObjectName("reviewViewTabs");

    d->reviewDiffView = new ReviewDiffWidget(d->viewTabs);
    d->reviewDiffView->setObjectName("reviewDiffView");
    d->viewTabs->addTab(d->reviewDiffView, QString());

    auto *draftSplitter = new QSplitter(Qt::Horizontal, d->viewTabs);
    draftSplitter->setChildrenCollapsible(false);
    auto addEditor = [draftSplitter](QLabel *&label, ReviewCodeEdit *&editor, const char *name) {
        auto *panel = new QWidget(draftSplitter);
        auto *column = new QVBoxLayout(panel);
        label = new QLabel(panel);
        column->addWidget(label);
        editor = new ReviewCodeEdit(panel);
        editor->setObjectName(name);
        column->addWidget(editor);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(EditorTheme::SpaceMedium);
    };
    addEditor(d->currentLabel, d->current, "currentEditor");
    addEditor(d->candidateLabel, d->candidate, "candidateEditor");
    d->current->setReadOnly(true);
    d->viewTabs->addTab(draftSplitter, QString());

    // Right comments panel
    d->commentsPanel = new QWidget(centerSplitter);
    d->commentsPanel->setObjectName("reviewCommentsPanel");
    auto *commentsLayout = new QVBoxLayout(d->commentsPanel);
    commentsLayout->setContentsMargins(0, 0, 0, 0);
    commentsLayout->setSpacing(EditorTheme::SpaceSmall);

    d->commentsHeaderLabel = new QLabel(d->commentsPanel);
    commentsLayout->addWidget(d->commentsHeaderLabel);

    d->reviewAnchorLabel = new QLabel(d->commentsPanel);
    d->reviewAnchorLabel->setObjectName("reviewAnchorLabel");
    d->reviewAnchorLabel->setTextFormat(Qt::PlainText);
    d->reviewAnchorLabel->setWordWrap(true);
    commentsLayout->addWidget(d->reviewAnchorLabel);

    auto *rangeRow = new QHBoxLayout;
    rangeRow->setSpacing(EditorTheme::SpaceSmall);
    d->commentStartLineLabel = new QLabel(d->commentsPanel);
    d->commentStartLineSpin = new QSpinBox(d->commentsPanel);
    d->commentStartLineSpin->setObjectName("commentStartLineSpin");
    d->commentStartLineSpin->setRange(1, 1);
    d->commentEndLineLabel = new QLabel(d->commentsPanel);
    d->commentEndLineSpin = new QSpinBox(d->commentsPanel);
    d->commentEndLineSpin->setObjectName("commentEndLineSpin");
    d->commentEndLineSpin->setRange(1, 1);
    rangeRow->addWidget(d->commentStartLineLabel);
    rangeRow->addWidget(d->commentStartLineSpin);
    rangeRow->addWidget(d->commentEndLineLabel);
    rangeRow->addWidget(d->commentEndLineSpin);
    rangeRow->addStretch(1);
    commentsLayout->addLayout(rangeRow);

    d->reviewCommentsList = new QListWidget(d->commentsPanel);
    d->reviewCommentsList->setObjectName("reviewCommentsList");
    d->reviewCommentsList->setWordWrap(true);
    commentsLayout->addWidget(d->reviewCommentsList, 1);

    d->commentTextEdit = new QPlainTextEdit(d->commentsPanel);
    d->commentTextEdit->setObjectName("commentTextEdit");
    d->commentTextEdit->setFixedHeight(76);
    commentsLayout->addWidget(d->commentTextEdit);

    auto *commentButtons = new QGridLayout;
    commentButtons->setSpacing(EditorTheme::SpaceSmall);
    auto makePanelButton = [panel = d->commentsPanel](const char *name) {
        auto *b = new QPushButton(panel);
        b->setObjectName(name);
        b->setAutoDefault(false);
        return b;
    };
    d->addCommentButton = makePanelButton("addCommentButton");
    d->editCommentButton = makePanelButton("editCommentButton");
    d->deleteCommentButton = makePanelButton("deleteCommentButton");
    d->cancelCommentEditButton = makePanelButton("cancelCommentEditButton");
    d->cancelCommentEditButton->setVisible(false);
    commentButtons->addWidget(d->addCommentButton, 0, 0);
    commentButtons->addWidget(d->editCommentButton, 0, 1);
    commentButtons->addWidget(d->deleteCommentButton, 1, 0);
    commentButtons->addWidget(d->cancelCommentEditButton, 1, 1);
    commentsLayout->addLayout(commentButtons);

    auto *regenButtons = new QVBoxLayout;
    regenButtons->setSpacing(EditorTheme::SpaceSmall);
    if (review.requireProviderConfirmation && review.allowComments && d->regenerateHandler) {
        d->providerModel = std::move(review.providerModel);
        d->providerOrigin = std::move(review.providerOrigin);
        d->providerSummary = new QLabel(d->commentsPanel);
        d->providerSummary->setObjectName("reviewProviderSummary");
        d->providerSummary->setTextFormat(Qt::PlainText);
        d->providerSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        d->providerSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        d->providerSummary->setWordWrap(true);
        d->providerConfirmation = new QCheckBox(d->commentsPanel);
        d->providerConfirmation->setObjectName("reviewProviderConfirmation");
        connect(d->providerConfirmation, &QCheckBox::toggled, this, [this] { d->updateCommentButtons(); });
        regenButtons->addWidget(d->providerSummary);
        regenButtons->addWidget(d->providerConfirmation);
    }
    d->submitReviewButton = makePanelButton("submitReviewButton");
    d->retryRegenerationButton = makePanelButton("retryRegenerationButton");
    d->cancelRegenerationButton = makePanelButton("cancelRegenerationButton");
    // Keep Cancel out of the previous Submit/Retry hit area on a second click.
    if (d->cancelRegenerateHandler) {
        auto policy = d->cancelRegenerationButton->sizePolicy();
        policy.setRetainSizeWhenHidden(true);
        d->cancelRegenerationButton->setSizePolicy(policy);
    }
    d->retryRegenerationButton->setVisible(false);
    d->cancelRegenerationButton->setVisible(false);
    regenButtons->addWidget(d->submitReviewButton);
    regenButtons->addWidget(d->retryRegenerationButton);
    regenButtons->addWidget(d->cancelRegenerationButton);
    commentsLayout->addLayout(regenButtons);

    centerSplitter->setStretchFactor(0, 3);
    centerSplitter->setStretchFactor(1, 1);
    centerSplitter->setSizes({760, 360});
    if (!review.allowComments) {
        d->commentsPanel->setEnabled(false);
        d->commentsPanel->hide();
    }

    d->conflict = new QLabel(this);
    d->conflict->setObjectName("conflictIndicator");
    d->conflict->setTextFormat(Qt::PlainText);
    d->conflict->setWordWrap(true);
    layout->addWidget(d->conflict);

    d->status = new QLabel(this);
    d->status->setObjectName("reviewStatus");
    d->status->setTextFormat(Qt::PlainText);
    d->status->setWordWrap(true);
    layout->addWidget(d->status);

    auto *buttons = new QGridLayout;
    layout->addLayout(buttons);
    auto addButton = [this, buttons, index = 0](const char *name) mutable {
        auto *b = new QPushButton(this);
        b->setObjectName(name);
        b->setAutoDefault(false);
        buttons->addWidget(b, index / 3, index % 3);
        ++index;
        return b;
    };
    d->accept = addButton("acceptCandidateButton");
    d->editAccept = addButton("editAcceptCandidateButton");
    d->reject = addButton("rejectCandidateButton");
    d->refresh = addButton("refreshPreviewButton");
    d->cancel = addButton("cancelRemainingButton");
    d->stopFollowing = addButton("stopFollowingGenerationButton");
    d->stopFollowing->setEnabled(false);
    d->stopFollowing->hide();
    connect(d->stopFollowing, &QPushButton::clicked, this,
            &CandidateReviewDialog::stopFollowingGenerationRequested);

    // Signal connections
    connect(d->versionCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || index >= d->session.versions.size() || index == d->selectedVersionIndex) {
            return;
        }
        const QString currentPath = (d->row >= 0 && d->row < d->files.size()) ? d->files[d->row].path : QString();
        d->loadVersion(index, currentPath);
    });
    connect(d->diffModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index == 1 && d->previousVersionIndex(d->selectedVersionIndex) < 0) {
            const QSignalBlocker blocker(d->diffModeCombo);
            d->diffModeCombo->setCurrentIndex(0);
            d->diffMode = 0;
            return;
        }
        d->diffMode = (index == 1) ? 1 : 0;
        d->applyReviewDiffForSelectedFile(true);
    });
    connect(d->list, &QListWidget::currentRowChanged, this, [this](int row) { d->select(row); });
    connect(d->candidate, &QPlainTextEdit::textChanged, this, [this] { d->candidateEdited(); });
    connect(d->reviewDiffView, &ReviewDiffWidget::selectedCandidateLinesChanged, this,
            [this](int firstLine, int lastLine) {
        if (firstLine > 0 && lastLine > 0) {
            const QSignalBlocker b1(d->commentStartLineSpin);
            const QSignalBlocker b2(d->commentEndLineSpin);
            d->commentStartLineSpin->setValue(firstLine);
            d->commentEndLineSpin->setValue(lastLine);
        }
        d->updateAnchorLabel();
    });
    connect(d->commentStartLineSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
        if (val > d->commentEndLineSpin->value()) {
            const QSignalBlocker b(d->commentEndLineSpin);
            d->commentEndLineSpin->setValue(val);
        }
        if (d->reviewDiffView && d->reviewDiffView->candidateLineCount() > 0) {
            const QSignalBlocker diffBlocker(d->reviewDiffView);
            d->reviewDiffView->selectCandidateLines(d->commentStartLineSpin->value(),
                                                    d->commentEndLineSpin->value());
        }
        d->updateAnchorLabel();
    });
    connect(d->commentEndLineSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
        if (val < d->commentStartLineSpin->value()) {
            const QSignalBlocker b(d->commentStartLineSpin);
            d->commentStartLineSpin->setValue(val);
        }
        if (d->reviewDiffView && d->reviewDiffView->candidateLineCount() > 0) {
            const QSignalBlocker diffBlocker(d->reviewDiffView);
            d->reviewDiffView->selectCandidateLines(d->commentStartLineSpin->value(),
                                                    d->commentEndLineSpin->value());
        }
        d->updateAnchorLabel();
    });
    connect(d->reviewCommentsList, &QListWidget::currentRowChanged, this, [this](int commentRow) {
        if (commentRow < 0) {
            d->updateCommentButtons();
            return;
        }
        if (auto *item = d->reviewCommentsList->item(commentRow)) {
            d->navigateToComment(item->data(Qt::UserRole).toString());
        }
    });
    connect(d->reviewCommentsList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (item) {
            d->navigateToComment(item->data(Qt::UserRole).toString());
        }
    });
    connect(d->commentTextEdit, &QPlainTextEdit::textChanged, this, [this] { d->composerChanged(); });
    connect(d->addCommentButton, &QPushButton::clicked, this, [this] { d->saveCommentFromComposer(); });
    connect(d->editCommentButton, &QPushButton::clicked, this, [this] { d->beginEditSelectedComment(); });
    connect(d->deleteCommentButton, &QPushButton::clicked, this, [this] { d->deleteSelectedComment(); });
    connect(d->cancelCommentEditButton, &QPushButton::clicked, this, [this] { d->cancelEditComment(); });
    connect(d->submitReviewButton, &QPushButton::clicked, this, [this] { d->submitReview(); });
    connect(d->retryRegenerationButton, &QPushButton::clicked, this, [this] { d->retryRegeneration(); });
    connect(d->cancelRegenerationButton, &QPushButton::clicked, this, [this] { d->cancelRegeneration(); });

    connect(d->accept, &QPushButton::clicked, this, [this] { d->acceptFile(false); });
    connect(d->editAccept, &QPushButton::clicked, this, [this] { d->acceptFile(true); });
    connect(d->reject, &QPushButton::clicked, this, [this] { d->rejectFile(); });
    connect(d->refresh, &QPushButton::clicked, this, [this] { d->refreshFile(); });
    connect(d->cancel, &QPushButton::clicked, this, [this] {
        if (d->regenerating || !d->isLatestVersion()) {
            return;
        }
        if (d->contextGuard && !d->valid) {
            reject();
            return;
        }
        if (d->cancelAll()) {
            QDialog::reject();
        }
    });

    d->translate();
    if (!d->session.versions.isEmpty()) {
        const int latestIdx = static_cast<int>(d->session.versions.size()) - 1;
        {
            const QSignalBlocker blocker(d->versionCombo);
            d->versionCombo->setCurrentIndex(latestIdx);
        }
        d->loadVersion(latestIdx);
    } else {
        d->loadVersion(-1);
    }
    d->update();
}

CandidateReviewDialog::~CandidateReviewDialog() = default;

void CandidateReviewDialog::invalidateContext()
{
    d->valid = false;
    d->update();
}

void CandidateReviewDialog::handleRegenerationSucceeded(const CandidateBatch &batch)
{
    if (!d->reviewEnabled) {
        return;
    }
    Q_UNUSED(batch);
    d->regenerating = false;
    d->regenCancelled = false;
    d->lastRegenFailure.clear();
    d->reviewLoadError.clear();

    QString error;
    auto loaded = ReviewStore::loadLatest(d->workspace, d->node, &error);
    if (!loaded || loaded->versions.isEmpty()) {
        d->valid = false;
        d->reviewLoadError = error.isEmpty()
            ? tr("Updated review session could not be loaded.")
            : error;
        d->invalidReason = d->reviewLoadError;
        d->setReviewStatus(Impl::ReviewStatusKind::ReloadError, d->reviewLoadError);
        d->refreshCanApply();
        d->update();
        return;
    }

    const QString previousPath = (d->row >= 0 && d->row < d->files.size())
        ? d->files[d->row].path
        : QString();

    d->session = std::move(*loaded);
    d->editingCommentId.clear();
    d->rebuildVersionCombo();
    const int latestIdx = static_cast<int>(d->session.versions.size()) - 1;
    {
        const QSignalBlocker blocker(d->versionCombo);
        d->versionCombo->setCurrentIndex(latestIdx);
    }
    d->loadVersion(latestIdx, previousPath);
    d->setReviewStatus(Impl::ReviewStatusKind::Regenerated,
                       QString::number(d->session.versions.size()));
    d->update();
}

void CandidateReviewDialog::handleRegenerationFailed(const QString &errorMessage)
{
    if (!d->reviewEnabled) {
        return;
    }
    d->regenerating = false;
    d->regenCancelled = false;
    d->lastRegenFailure = errorMessage;

    // Keep the version and the files the user was actually looking at together.
    if (d->valid && !ReviewStore::canRegenerate(d->workspace, d->session)) {
        d->valid = false;
        d->invalidReason = tr("Review changed. Close this window and resume the latest review.");
    }

    d->refreshCanApply();
    d->rebuildCommentsList();
    d->setReviewStatus(Impl::ReviewStatusKind::RegenerationFailed, errorMessage);
    d->update();
}

void CandidateReviewDialog::handleRegenerationCancelled()
{
    if (!d->reviewEnabled) {
        return;
    }
    d->regenerating = false;
    d->regenCancelled = true;
    d->lastRegenFailure.clear();
    d->refreshCanApply();
    d->setReviewStatus(Impl::ReviewStatusKind::RegenerationCancelled);
    d->update();
}

void CandidateReviewDialog::setFollowingGenerationPending(bool pending)
{
    if (!d->stopFollowing) return;
    // Standalone reviews never show a queue control. Keep the stopped state
    // visible on the current review even after all files have been accepted.
    if (pending) d->stopFollowing->show();
    d->stopFollowing->setEnabled(pending);
    d->translateQueueAction();
    d->updateNavigation();
}

bool CandidateReviewDialog::isRegenerating() const
{
    return d->regenerating;
}

bool CandidateReviewDialog::canContinueGeneration() const
{
    return d->reviewEnabled && d->valid && !d->regenerating
        && d->isLatestVersion() && d->generation == d->latestGenerationId()
        && d->trackedGeneration == d->generation && d->needsLocalAcceptance.isEmpty()
        && d->canApplyLatest && !d->feedbackInProgress() && !d->files.isEmpty()
        && std::all_of(d->files.cbegin(), d->files.cend(),
                       [](const Impl::File &file) { return file.finished && file.accepted; });
}

QString CandidateReviewDialog::reviewNodeId() const
{
    return d->node;
}

QString CandidateReviewDialog::reviewWorkspace() const
{
    return d->workspace;
}

void CandidateReviewDialog::reject()
{
    if (d->reviewEnabled) {
        if (!d->confirmUnusedDrafts(Impl::DraftAction::Close)) return;
        const QPointer<CandidateReviewDialog> guard(this);
        if (d->regenerating) {
            if (d->valid && d->cancelRegenerateHandler) {
                d->cancelRegenerateHandler();
                if (!guard) {
                    return;
                }
            }
            d->regenerating = false;
        }
        if ((d->hasComposerText() || d->composerAnchor) && !d->saveCommentFromComposer()) {
            // Keep the dialog and its original anchor alive for retry or explicit discard.
            if (guard) d->commentTextEdit->setFocus();
            return;
        }
        if (guard) {
            QDialog::reject();
        }
        return;
    }

    if (d->contextGuard && (!d->valid || !d->verifyContext())) {
        if (d->confirmUnusedDrafts(Impl::DraftAction::Close)) QDialog::reject();
        return;
    }
    if (d->pending() && d->codeDrafts.isEmpty()) {
        const QPointer<CandidateReviewDialog> guard(this);
        if (QMessageBox::question(this, tr("Close candidate review"),
            tr("Reject all remaining candidates and close? Accepted files will be retained."),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || !guard) {
            return;
        }
    }
    if (d->cancelAll()) {
        QDialog::reject();
    }
}

void CandidateReviewDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        d->translate();
        d->update();
    } else if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        // The diff highlights are theme colours captured when the comparison was built, so an open
        // dialog has to rebuild them when the theme changes.
        d->diff();
        if (d->reviewEnabled) {
            d->updateBannerStyle();
        }
    }
}
