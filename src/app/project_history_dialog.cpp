#include "app/project_history_dialog.h"

#include "app/review_diff_widget.h"
#include "ui/theme.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QLabel *label(const QString &text = {})
{
    auto *result = new QLabel(text);
    result->setTextFormat(Qt::PlainText);
    result->setWordWrap(true);
    result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return result;
}

QPushButton *button(const QString &text, const QString &name)
{
    auto *result = new QPushButton(text);
    result->setObjectName(name);
    result->setAutoDefault(false);
    return result;
}

QDialogButtonBox *dialogActions(QDialog &dialog, const QString &accept, const QString &object)
{
    auto *box = new QDialogButtonBox;
    auto *cancel = box->addButton(ProjectHistoryDialog::tr("Cancel"), QDialogButtonBox::RejectRole);
    cancel->setDefault(true);
    auto *ok = box->addButton(accept, QDialogButtonBox::AcceptRole);
    ok->setObjectName(object);
    ok->setAutoDefault(false);
    QObject::connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    return box;
}

QString diffExcerpt(const QByteArray &text, bool &limited)
{
    constexpr int bytes = 128 * 1024;
    int end = text.indexOf('\n');
    for (int i = 1; i < 2000 && end >= 0 && end < bytes; ++i)
        end = text.indexOf('\n', end + 1);
    const auto count = end >= 0 ? std::min(end + 1, bytes) : bytes;
    limited |= text.size() > count;
    return QString::fromUtf8(text.left(count));
}
}

ProjectHistoryDialog::ProjectHistoryDialog(const QString &blueprint, const QString &workspace,
                                           const QString &hash, std::function<bool()> current,
                                           QWidget *parent)
    : QDialog(parent), m_store(blueprint, workspace, hash),
      m_blueprint(blueprint), m_current(std::move(current))
{
    setObjectName("projectHistoryDialog");
    setWindowTitle(tr("Project history"));
    resize(1050, 655);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    auto *header = new QHBoxLayout;
    auto *create = button(tr("Save version..."), "saveVersionButton");
    create->setIcon(EditorTheme::icon(EditorTheme::Icon::Plus));
    header->addWidget(create);
    auto *refresh = button(tr("Refresh"), "refreshHistoryButton");
    header->addWidget(refresh);
    m_usage = label();
    m_usage->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    header->addWidget(m_usage, 1);
    layout->addLayout(header);
    layout->addWidget(label(tr("Versions preserve the saved blueprint and workspace across restarts. Undo affects the current canvas only.")));
    if (workspace.isEmpty()) {
        layout->addWidget(label(tr("No workspace selected. New versions will contain just the blueprint.")));
    } else {
        const auto path = QDir::toNativeSeparators(workspace);
        const auto folder = QFileInfo(QDir::cleanPath(workspace));
        const auto shortPath = QDir::toNativeSeparators(folder.dir().dirName() + '/' + folder.fileName());
        auto *workspaceLabel = label(tr("Workspace  %1").arg(path.size() > 58 ? shortPath : path));
        workspaceLabel->setToolTip("<qt>" + path.toHtmlEscaped() + "</qt>");
        workspaceLabel->setObjectName("historyWorkspace");
        layout->addWidget(workspaceLabel);
    }

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    m_versions = new QListWidget;
    m_versions->setObjectName("historyVersions");
    m_versions->setAccessibleName(tr("Versions"));
    m_versions->setTextElideMode(Qt::ElideRight);
    m_versions->setMinimumWidth(165);
    m_versions->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    splitter->addWidget(m_versions);
    auto *right = new QWidget;
    auto *changes = new QVBoxLayout(right);
    changes->setContentsMargins(10, 0, 0, 0);
    m_note = label();
    m_note->setObjectName("versionNote");
    changes->addWidget(m_note);
    m_structure = new QPlainTextEdit;
    m_structure->setObjectName("historyStructure");
    m_structure->setReadOnly(true);
    m_structure->setAccessibleName(tr("Blueprint changes"));
    m_structure->setFixedHeight(fontMetrics().lineSpacing() * 4 + 16);
    changes->addWidget(m_structure);
    m_files = new QComboBox;
    m_files->setObjectName("historyFiles");
    m_files->setAccessibleName(tr("Changed files"));
    m_files->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    changes->addWidget(m_files);
    m_diff = new ReviewDiffWidget;
    m_diff->setObjectName("historyDiff");
    m_diff->setHeaders(tr("Current files"), tr("Selected version"));
    changes->addWidget(m_diff, 1);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({265, 730});
    layout->addWidget(splitter, 1);

    m_status = label();
    m_status->setObjectName("historyStatus");
    layout->addWidget(m_status);
    auto *footer = new QHBoxLayout;
    m_delete = button(tr("Delete version..."), "deleteVersionButton");
    footer->addWidget(m_delete);
    footer->addStretch();
    auto *close = button(tr("Close"), "closeHistoryButton");
    footer->addWidget(close);
    m_restore = button(tr("Restore as copy..."), "restoreVersionButton");
    m_restore->setProperty("role", "primary");
    footer->addWidget(m_restore);
    layout->addLayout(footer);

    connect(create, &QPushButton::clicked, this, &ProjectHistoryDialog::saveVersion);
    connect(refresh, &QPushButton::clicked, this, [this] { reload(m_preview.id); });
    connect(m_delete, &QPushButton::clicked, this, &ProjectHistoryDialog::deleteVersion);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_restore, &QPushButton::clicked, this, &ProjectHistoryDialog::restoreVersion);
    connect(m_versions, &QListWidget::currentRowChanged, this, &ProjectHistoryDialog::selectVersion);
    connect(m_files, &QComboBox::currentIndexChanged, this, &ProjectHistoryDialog::showFile);
    reload();
}

bool ProjectHistoryDialog::current()
{
    if (m_current()) return true;
    m_status->setText(tr("The editor changed. Close history, save your work and reopen history."));
    return false;
}

void ProjectHistoryDialog::reload(const QString &preferred)
{
    QString error;
    const QSignalBlocker block(m_versions);
    m_versions->clear();
    m_store.list(m_catalog, &error);
    int selected = 0;
    for (const auto &entry : m_catalog.versions) {
        const auto kind = entry.manual ? tr("Manual") : tr("Automatic");
        const auto time = entry.created.toLocalTime().toString("yyyy-MM-dd HH:mm:ss");
        const QString title = entry.name + '\n' + time + "  ·  " + kind;
        auto *item = new QListWidgetItem(title, m_versions);
        item->setSizeHint(QSize(0, fontMetrics().lineSpacing() * 2 + 22));
        if (entry.id == preferred) selected = m_versions->count() - 1;
    }
    m_usage->setText(tr("%1 / %2 versions   ·   %3 / %4 MiB")
        .arg(m_versions->count()).arg(ProjectHistory::MaxVersions)
        .arg(m_catalog.bytes / 1048576., 0, 'f', 2).arg(ProjectHistory::MaxArchiveBytes / 1048576));
    m_versions->setCurrentRow(selected);
    selectVersion(m_versions->currentRow());
    if (!error.isEmpty()) m_status->setText(error);
}

void ProjectHistoryDialog::selectVersion(int row)
{
    m_preview = {};
    m_delete->setEnabled(row >= 0);
    m_restore->setEnabled(false);
    m_structure->clear();
    m_files->clear();
    m_diff->setDiff({}, {});
    m_note->clear();
    if (row < 0) {
        m_status->setText(tr("No versions yet. Save a named version or start generation to create one automatically."));
        return;
    }
    const auto &version = m_catalog.versions.at(row);
    const auto note = version.notes.simplified().left(160) + (version.notes.size() > 160 ? "…" : "");
    m_note->setText(note.isEmpty() ? version.name : version.name + "  ·  " + note);
    m_note->setToolTip("<qt>" + version.notes.toHtmlEscaped() + "</qt>");
    QString error;
    if (!m_store.preview(version.id, m_preview, &error)) {
        m_status->setText(error);
        return;
    }
    m_restore->setEnabled(true);
    m_structure->setPlainText(m_preview.structure);
    if (m_preview.changed.isEmpty()) {
        m_status->setText(tr("No differences from the saved project."));
        return;
    }
    const QSignalBlocker block(m_files);
    for (const auto &path : m_preview.changed) {
        const auto change = !m_preview.saved.contains(path) ? tr("Removed")
            : !m_preview.current.contains(path) ? tr("Added") : tr("Modified");
        m_files->addItem(change + "   " + path, path);
    }
    showFile(0);
}

void ProjectHistoryDialog::showFile(int index)
{
    if (index < 0) return;
    const auto path = m_files->itemData(index).toString();
    bool limited = false;
    m_diff->setDiff(diffExcerpt(m_preview.current.value(path), limited),
                    diffExcerpt(m_preview.saved.value(path), limited));
    m_files->setToolTip(path);
    m_status->setText(limited
        ? tr("Showing an excerpt of this large file. Restore uses the complete saved bytes.")
        : tr("%1 changed files. The preview compares your saved project with the selected version.")
            .arg(m_files->count()));
}

void ProjectHistoryDialog::saveVersion()
{
    if (!current()) return;
    QDialog dialog(this);
    dialog.setObjectName("newVersionDialog");
    dialog.setWindowTitle(tr("Save version"));
    dialog.resize(455, 260);
    auto *form = new QFormLayout(&dialog);
    auto *name = new QLineEdit;
    name->setObjectName("versionName");
    name->setMaxLength(80);
    form->addRow(tr("Name"), name);
    auto *notes = new QPlainTextEdit;
    notes->setObjectName("versionNotes");
    notes->setPlaceholderText(tr("Optional, up to 500 characters"));
    form->addRow(tr("Notes"), notes);
    form->addRow(label(tr("Do not include credentials. Up to 22 named versions (30 MiB) are kept until you delete them. Older automatic versions expire first.")));
    auto *warning = label();
    form->addRow(warning);
    form->addRow(dialogActions(dialog, tr("Save version"), "confirmVersionButton"));
    while (dialog.exec() == QDialog::Accepted && current()) {
        QString error;
        if (m_store.save(name->text(), notes->toPlainText(), true, &error)) {
            reload();
            return;
        }
        warning->setText(error);
    }
}

void ProjectHistoryDialog::deleteVersion()
{
    const int row = m_versions->currentRow();
    if (row < 0 || !current()) return;
    const auto version = m_catalog.versions.at(row);
    QMessageBox question(QMessageBox::Warning, tr("Delete version"),
        tr("Permanently remove “%1” from history? The project files will be kept.").arg(version.name),
        QMessageBox::NoButton, this);
    question.setTextFormat(Qt::PlainText);
    question.setObjectName("deleteVersionDialog");
    question.setDefaultButton(question.addButton(tr("Cancel"), QMessageBox::RejectRole));
    auto *remove = question.addButton(tr("Delete version"), QMessageBox::DestructiveRole);
    question.exec();
    if (question.clickedButton() != remove || !current()) return;
    QString error;
    if (!m_store.remove(version.id, &error)) m_status->setText(error);
    else reload();
}

void ProjectHistoryDialog::restoreVersion()
{
    if (m_preview.id.isEmpty() || !current()) return;
    const auto preview = m_preview;
    const auto row = m_versions->currentRow();
    if (row < 0 || m_catalog.versions.at(row).id != preview.id) return;
    QDialog dialog(this);
    dialog.setObjectName("restoreVersionDialog");
    dialog.setWindowTitle(tr("Restore as copy"));
    dialog.resize(545, 310);
    auto *form = new QFormLayout(&dialog);
    form->addRow(label(tr("Restore “%1” into a new project with %2 files? %3 files differ from the current project.")
        .arg(m_catalog.versions.at(row).name).arg(preview.saved.size()).arg(preview.changed.size())));
    const QFileInfo source(m_blueprint);
    const auto parentPath = source.fileName() == "blueprint"
        ? QFileInfo(source.absolutePath()).absolutePath() : source.absolutePath();
    auto *parent = new QLineEdit(QDir::toNativeSeparators(parentPath));
    parent->setObjectName("restoreParent");
    parent->setCursorPosition(0);
    auto *browse = button(tr("Browse..."), "browseRestoreParent");
    auto *location = new QHBoxLayout;
    location->addWidget(parent);
    location->addWidget(browse);
    form->addRow(tr("Location"), location);
    connect(browse, &QPushButton::clicked, &dialog, [parent, &dialog] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Choose a location"), parent->text());
        if (!path.isEmpty()) parent->setText(path);
    });
    auto *folder = new QLineEdit("restored-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
    folder->setObjectName("restoreFolder");
    form->addRow(tr("New folder"), folder);
    form->addRow(label(tr("A safety version will be saved before the copy opens. To return to the original history, open this project again:\n%1")
        .arg(QDir::toNativeSeparators(m_blueprint))));
    form->addRow(label(tr("Build caches, external files, credentials and canvas layout are excluded. Nothing in the original project will be overwritten.")));
    auto *warning = label();
    warning->setObjectName("restoreWarning");
    form->addRow(warning);
    form->addRow(dialogActions(dialog, tr("Restore and open"), "confirmRestoreButton"));
    while (dialog.exec() == QDialog::Accepted && current()) {
        QString error;
        if (m_store.restore(preview, QDir::fromNativeSeparators(parent->text()), folder->text(),
                            m_restored, &error)) {
            accept();
            return;
        }
        warning->setText(error);
    }
}
