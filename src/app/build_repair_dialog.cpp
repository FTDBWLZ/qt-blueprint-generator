#include "app/build_repair_dialog.h"
#include "app/review_diff_widget.h"
#include "ai/ai_credential_store.h"
#include "ui/theme.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <utility>

namespace {
QLabel *plainLabel(QWidget *parent)
{
    auto *label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QPushButton *button(QWidget *parent, const char *name, const QString &text)
{
    auto *result = new QPushButton(text, parent);
    result->setObjectName(name);
    result->setAutoDefault(false);
    return result;
}
} // namespace

BuildRepairDialog::BuildRepairDialog(BuildRepair::Report report, Context context, QWidget *parent)
    : QDialog(parent), m_report(std::move(report)), m_context(std::move(context))
{
    setObjectName("buildRepairDialog");
    setWindowTitle(tr("Diagnose build failure"));
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(EditorTheme::SpaceMedium);
    m_issues = new QComboBox(this);
    m_issues->setObjectName("buildRepairErrors");
    m_issues->setAccessibleName(tr("Build errors"));
    m_issues->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    for (const auto &entry : std::as_const(m_report.issues)) m_issues->addItem(entry.title());
    layout->addWidget(m_issues);
    m_explanation = plainLabel(this);
    m_explanation->setObjectName("buildRepairExplanation");
    layout->addWidget(m_explanation);
    m_diagnostic = plainLabel(this);
    m_diagnostic->setObjectName("buildRepairDiagnostic");
    m_diagnostic->setFont(EditorTheme::codeFont());
    layout->addWidget(m_diagnostic);

    m_review = new QWidget(this);
    auto *reviewLayout = new QVBoxLayout(m_review);
    reviewLayout->setContentsMargins(0, 0, 0, 0);
    m_diff = new ReviewDiffWidget(m_review);
    m_diff->setObjectName("buildRepairDiff");
    m_diff->setHeaders(tr("Current file"), tr("Proposed repair"));
    reviewLayout->addWidget(m_diff, 3);
    auto *tools = new QHBoxLayout;
    auto *label = new QLabel(tr("Replace line"), m_review);
    m_line = new QSpinBox(m_review);
    m_line->setObjectName("buildRepairLine");
    m_line->setKeyboardTracking(false);
    label->setBuddy(m_line);
    tools->addWidget(label);
    tools->addWidget(m_line);
    tools->addStretch();
    m_ask = button(m_review, "buildRepairAsk", tr("Preview AI request…"));
    m_stop = button(m_review, "buildRepairStop", tr("Stop request"));
    m_discard = button(m_review, "buildRepairDiscard", tr("Reject changes"));
    tools->addWidget(m_ask);
    tools->addWidget(m_stop);
    tools->addWidget(m_discard);
    reviewLayout->addLayout(tools);
    m_editor = new ReviewCodeEdit(m_review);
    m_editor->setObjectName("buildRepairEditor");
    m_editor->setAccessibleName(tr("Replacement code"));
    m_editor->setMinimumHeight(55);
    m_editor->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    reviewLayout->addWidget(m_editor, 1);
    layout->addWidget(m_review, 1);
    m_status = plainLabel(this);
    m_status->setObjectName("buildRepairStatus");
    layout->addWidget(m_status);
    auto *actions = new QHBoxLayout;
    m_rebuild = new QCheckBox(tr("Rebuild once after applying"), this);
    m_rebuild->setObjectName("buildRepairRebuild");
    actions->addWidget(m_rebuild);
    actions->addStretch();
    m_apply = button(this, "buildRepairApply", tr("Apply reviewed change…"));
    m_apply->setProperty("role", "primary");
    actions->addWidget(m_apply);
    auto *close = button(this, "buildRepairClose", tr("Close"));
    actions->addWidget(close);
    layout->addLayout(actions);

    m_refresh = new QTimer(this);
    m_refresh->setSingleShot(true);
    connect(m_refresh, &QTimer::timeout, this, &BuildRepairDialog::refreshDiff);
    connect(m_issues, &QComboBox::currentIndexChanged, this, &BuildRepairDialog::selectIssue);
    connect(m_line, &QSpinBox::valueChanged, this, &BuildRepairDialog::resetDraft);
    connect(m_diff, &ReviewDiffWidget::selectedCandidateLinesChanged, this, [this](int first, int last) {
        if (!m_source || m_session || hasChanges() || m_refresh->isActive()
            || first < 1 || first > m_line->maximum() || first != last || first == m_line->value()) return;
        // A selection inside the current diff must not rebuild its table mid-click.
        const QSignalBlocker blocker(m_line);
        m_line->setValue(first);
        loadLine();
        updateControls();
    });
    connect(m_editor, &QPlainTextEdit::textChanged, this, [this] {
        m_refresh->start(160);
        updateControls();
    });
    connect(m_ask, &QPushButton::clicked, this, &BuildRepairDialog::ask);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        finishRequest(tr("Request stopped. No files were changed."), true);
        m_line->setFocus(Qt::OtherFocusReason);
    });
    connect(m_discard, &QPushButton::clicked, this, [this] {
        resetDraft();
        m_line->setFocus(Qt::OtherFocusReason);
    });
    connect(m_apply, &QPushButton::clicked, this, &BuildRepairDialog::confirmApply);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::finished, this, [this] {
        if (m_session) finishRequest({}, true);
    });
    selectIssue(m_issues->currentIndex());
    resize(m_report.files.isEmpty() ? QSize(680, 220) : QSize(940, 600));
}

bool BuildRepairDialog::rebuildRequested() const
{
    return m_rebuild->isChecked();
}

const BuildRepair::Issue &BuildRepairDialog::issue() const
{
    return m_report.issues.at(m_issues->currentIndex());
}

void BuildRepairDialog::selectIssue(int index)
{
    m_source = nullptr;
    if (index >= 0) {
        m_issues->setToolTip(issue().title());
        m_diagnostic->setText(issue().diagnostic);
        m_explanation->setText(issue().advice());
        auto file = m_report.files.constFind(issue().file);
        if (!issue().node.isEmpty() && file != m_report.files.cend()
            && issue().line > 0 && issue().line <= file->lineCount())
            m_source = &file.value();
    }
    m_review->setVisible(m_source);
    m_apply->setVisible(m_source);
    m_rebuild->setVisible(m_source);
    m_rebuild->setChecked(false);
    if (!m_source) {
        m_status->setText(index >= 0 && issue().kind == BuildRepair::Issue::Kind::Source
            ? tr("Read-only. Check the reported file and finish any pending reviews. Only verified, accepted module files in the active project can be repaired.")
            : tr("Use the local build settings or check dependencies, then rebuild. No AI request is needed."));
        return;
    }
    const QSignalBlocker blocker(m_line);
    m_line->setRange(1, m_source->lineCount());
    m_line->setValue(issue().line);
    resetDraft();
}

void BuildRepairDialog::loadLine()
{
    m_invalid = false;
    m_editor->setFirstLineNumber(m_line->value());
    m_editor->setSourceText(m_source->lineText(m_line->value()));
    m_refresh->stop();
    m_status->setText(m_source->manuallyEdited()
        ? tr("This file has local edits. Compare them carefully. You can edit the selected line without AI.")
        : tr("Edit the selected line locally or preview one AI request. Nothing is saved until you apply a change."));
}

void BuildRepairDialog::resetDraft()
{
    if (!m_source || m_session) return;
    loadLine();
    refreshDiff();
}

bool BuildRepairDialog::hasChanges() const
{
    return m_source && m_editor->sourceText() != m_source->lineText(m_line->value());
}

void BuildRepairDialog::refreshDiff()
{
    m_refresh->stop();
    if (!m_source) return;
    const QSignalBlocker blocker(m_diff);
    const auto original = m_source->text();
    auto lines = original.split('\n');
    m_reviewed = m_editor->sourceText();
    const bool wasInvalid = m_invalid;
    m_invalid = m_reviewed.size() > 8192 || !BuildRepair::Source::displayable(m_reviewed);
    if (m_invalid) {
        m_status->setText(m_reviewed.size() > 8192
            ? tr("The replacement is too long. Shorten it to at most 8192 characters.")
            : tr("Remove invisible control characters or paragraph separators to review this change."));
        m_diff->setDiff(original, original);
    } else {
        if (wasInvalid) m_status->setText(tr("Compare the current file and proposed repair before applying."));
        lines[m_line->value() - 1] = m_reviewed;
        m_diff->setDiff(original, lines.join('\n'));
    }
    m_diff->selectCandidateLines(m_line->value(), m_line->value());
    // Keep the row centered but reveal the removed / added colors during review.
    if (!m_invalid && hasChanges()) m_diff->selectCandidateLines(0, 0);
    updateControls();
}

void BuildRepairDialog::updateControls()
{
    const bool dirty = hasChanges();
    m_issues->setEnabled(!m_session && !dirty);
    m_line->setEnabled(!m_session && !dirty);
    m_stop->setVisible(m_session);
    m_ask->setVisible(!m_session);
    m_ask->setEnabled(!dirty && m_context.clientFactory);
    m_discard->setEnabled(!m_session && dirty);
    m_editor->setReadOnly(m_session);
    m_apply->setEnabled(!m_session && dirty && !m_refresh->isActive() && !m_invalid);
}

bool BuildRepairDialog::isCurrent() const
{
    return isVisible() && m_source && m_context.current && m_context.current() && m_source->current();
}

void BuildRepairDialog::ask()
{
    if (m_session || hasChanges() || !m_source || !m_context.clientFactory) return;
    if (!isCurrent()) {
        m_status->setText(tr("The project or file changed. Build again before requesting a repair."));
        return;
    }
    const auto line = m_line->value();
    const auto issueIndex = m_issues->currentIndex();
    auto suggestion = BuildRepair::Suggestion::prepare(issue().cause, m_source->lineText(line));
    if (suggestion.prompt.isEmpty()) {
        m_status->setText(tr("This line cannot be safely anonymized. Choose another line or edit it locally."));
        return;
    }
    suggestion.prompt += "\n" + tr("Write the explanation in English.");
    const auto provider = AiProviderSettings::load(QSettings());
    if (!provider.validate() || !provider.credentialAvailable()) {
        m_status->setText(tr("Check the provider and key in AI settings, or edit locally. No request was sent."));
        return;
    }
    auto *preview = new QDialog(this);
    preview->setAttribute(Qt::WA_DeleteOnClose);
    preview->setObjectName("buildRepairConfirmation");
    preview->setWindowTitle(tr("Confirm one AI repair request"));
    auto *layout = new QVBoxLayout(preview);
    auto *description = plainLabel(preview);
    description->setText(tr("Send this prompt once to %1 using %2? Charges may apply. Only the error category and masked line are included. Check the text below before sending.")
                         .arg(provider.displayOrigin(), provider.model));
    layout->addWidget(description);
    auto *prompt = new QPlainTextEdit(suggestion.prompt, preview);
    prompt->setReadOnly(true);
    prompt->setObjectName("buildRepairPrompt");
    prompt->setFont(EditorTheme::codeFont());
    layout->addWidget(prompt);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, preview);
    auto *send = buttons->addButton(tr("Send once"), QDialogButtonBox::AcceptRole);
    send->setObjectName("buildRepairSend");
    send->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons, &QDialogButtonBox::rejected, preview, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, preview, &QDialog::accept);
    connect(preview, &QDialog::rejected, this, [this] { m_line->setFocus(Qt::OtherFocusReason); });
    connect(preview, &QDialog::accepted, this, [this, provider, suggestion, line, issueIndex] {
        if (m_session || hasChanges() || m_line->value() != line || m_issues->currentIndex() != issueIndex)
            return;
        dispatch(provider, suggestion);
    });
    layout->addWidget(buttons);
    preview->resize(640, 330);
    preview->open();
}

void BuildRepairDialog::dispatch(const AiProviderSettings &provider, BuildRepair::Suggestion suggestion)
{
    const auto sendAllowed = [this, &provider, &suggestion] {
        auto active = AiProviderSettings::load(QSettings());
        if (active.endpoint != provider.endpoint || active.model != provider.model
            || active.providerId != provider.providerId || active.credentialSource != provider.credentialSource)
            return false;
        const auto key = AiCredentialStore::instance().key(provider.credentialSource, provider.endpoint);
        return !key.isEmpty() && !suggestion.prompt.toUtf8().contains(key)
            && !provider.model.toUtf8().contains(key) && isCurrent();
    };
    if (!sendAllowed()) {
        m_status->setText(tr("The request, provider or file is no longer valid. Nothing was sent."));
        return;
    }
    m_session = new QObject(this);
    m_request = QUuid::createUuid();
    const QUuid requestId = m_request;
    m_status->setText(tr("Waiting for one suggestion. You can stop the request."));
    updateControls();
    QPointer<BuildRepairDialog> guard(this);
    auto *client = m_context.clientFactory(provider, m_session);
    if (!guard || requestId != m_request) return;
    if (!client || !sendAllowed()) {
        finishRequest(tr("The request, provider or file is no longer valid. Nothing was sent."));
        return;
    }
    client->setParent(m_session);
    m_client = client;
    connect(client, &IAiClient::responseReady, this,
        [this, requestId, suggestion](const QUuid &id, const QByteArray &response) {
        if (id != requestId || m_request != requestId) return;
        if (!isCurrent()) {
            finishRequest(tr("The file changed while waiting. The suggestion was discarded. Build again."));
            return;
        }
        QString reason, replacement;
        if (!suggestion.decode(response, reason, replacement)) {
            finishRequest(tr("The reply was not a safe one-line proposal. Review the line locally."));
            return;
        }
        if (replacement == m_source->lineText(m_line->value())) {
            finishRequest(tr("The model proposed no change. Review the line locally."));
            return;
        }
        m_editor->setSourceText(replacement);
        finishRequest(tr("AI suggestion · %1").arg(reason));
        refreshDiff();
    }, Qt::QueuedConnection);
    connect(client, &IAiClient::requestFailed, this,
        [this, requestId](const QUuid &id, const AiClientError &error) {
        if (id != requestId || m_request != requestId) return;
        finishRequest(error.kind == AiErrorKind::Timeout
            ? tr("The request timed out. No retry was sent. You can edit locally.")
            : tr("AI repair failed. Check the provider or edit locally. No retry was sent."));
    }, Qt::QueuedConnection);
    AiRequest request;
    request.requestId = requestId;
    request.prompt = suggestion.prompt;
    request.maxTokens = 1200;
    request.maxWireResponseBytes = 128 * 1024;
    client->generate(request);
}

void BuildRepairDialog::finishRequest(const QString &message, bool cancel)
{
    if (!m_session) return;
    m_request = QUuid();
    if (m_client) {
        disconnect(m_client, nullptr, this, nullptr);
        // Destroy the network client before its manager so outstanding replies
        // are aborted immediately even if the dialog itself remains open.
        if (cancel) delete m_client.data();
        m_client = nullptr;
    }
    m_session->deleteLater();
    m_session = nullptr;
    m_status->setText(message);
    updateControls();
}

void BuildRepairDialog::confirmApply()
{
    if (m_session || !hasChanges() || !m_apply->isEnabled() || m_editor->sourceText() != m_reviewed)
        return;
    if (!isCurrent()) {
        m_status->setText(tr("The project, review or file changed. Build again to refresh the location."));
        return;
    }
    const auto line = m_line->value();
    const auto issueIndex = m_issues->currentIndex();
    const auto reviewed = m_reviewed;
    QString message = tr("Replace line %1 in %2 with the reviewed change? The repair will count as a local edit.")
                        .arg(line).arg(issue().file);
    if (m_source->manuallyEdited()) message += "\n\n" + tr("This file already contains local edits. The selected line will be replaced.");
    if (rebuildRequested()) message += "\n\n" + tr("The project will be rebuilt once. No AI request will be sent.");
    auto *confirm = new QMessageBox(QMessageBox::Warning, tr("Apply reviewed repair"), message,
                                    QMessageBox::Yes | QMessageBox::Cancel, this);
    confirm->setAttribute(Qt::WA_DeleteOnClose);
    confirm->setObjectName("buildRepairApplyConfirmation");
    confirm->setTextFormat(Qt::PlainText);
    confirm->button(QMessageBox::Cancel)->setText(tr("Cancel"));
    confirm->button(QMessageBox::Yes)->setText(tr("Apply change"));
    confirm->setDefaultButton(QMessageBox::Cancel);
    connect(confirm, &QMessageBox::finished, this, [this, line, issueIndex, reviewed, rebuild = rebuildRequested()](int result) {
        if (result != QMessageBox::Yes || !m_source) return;
        // A history hook may show its own dialog. Keep the immutable source
        // alive and recheck the exact approval after that interaction.
        QPointer<BuildRepairDialog> guard(this);
        const auto approved = [guard, line, issueIndex, reviewed, rebuild] {
            return guard && guard->isVisible() && !guard->m_session
                && guard->m_issues->currentIndex() == issueIndex && guard->m_line->value() == line
                && guard->m_editor->sourceText() == reviewed && guard->rebuildRequested() == rebuild
                && guard->m_context.current && guard->m_context.current();
        };
        const auto source = *m_source;
        const auto beforeApply = m_context.beforeApply;
        QString error;
        const bool applied = source.apply(line, reviewed, approved, beforeApply, &error);
        if (!guard) return;
        if (!applied) {
            m_status->setText(error.isEmpty() ? tr("The file changed. No repair was applied. Build again.") : error);
            return;
        }
        QDialog::accept();
        if (guard) emit repairApplied(rebuild);
    });
    confirm->open();
}
