#include "app/project_paths.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "ui/theme.h"
#include "workspace/workspace_file_policy.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QResource>
#include <QScrollArea>
#include <QStyle>
#include <QStringDecoder>
#include <QTimer>
#include <QUuid>

namespace {
QString suggestProjectId(const QString &name, const QString &suffix) {
    if (name.trimmed().isEmpty()) return {};
    static const QRegularExpression separators(QStringLiteral("[^a-z0-9]+"));
    QString stem = name.toLower().split(separators, Qt::SkipEmptyParts).join(QLatin1Char('-')).left(32);
    if (stem.endsWith(QLatin1Char('-'))) stem.chop(1);
    if (stem.isEmpty()) stem = QStringLiteral("project");
    return stem + QLatin1Char('-') + suffix;
}

QJsonObject emptyRegistry() {
    return QJsonObject{{QStringLiteral("descriptors"), QJsonArray()}, {QStringLiteral("trustedLocks"), QJsonArray()}};
}

bool readUtf8(const QString &path, qsizetype limit, QString &text) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
    const QByteArray bytes = file.read(limit + 1);
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    text = decoder.decode(bytes);
    return file.error() == QFileDevice::NoError && bytes.size() <= limit && !decoder.hasError();
}

QString failureDetail(const QJsonObject &reply, const QString &error) {
    QString text = error;
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (result.contains(QStringLiteral("code"))) {
        const auto message = result.value(QStringLiteral("message")).toString();
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += result.value(QStringLiteral("code")).toString();
        if (!message.isEmpty()) text += QStringLiteral(": ") + message;
    }
    for (const auto &value : result.value(QStringLiteral("diagnostics")).toArray()) {
        const auto diagnostic = value.toObject();
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += diagnostic.value(QStringLiteral("path")).toString() + QLatin1Char(' ') +
                diagnostic.value(QStringLiteral("code")).toString() + QStringLiteral(": ") +
                diagnostic.value(QStringLiteral("message")).toString();
    }
    return text.trimmed();
}
}

QString BlueprintV2ProjectDialog::builtInBundlePath() {
    static const bool initialized = [] {
        Q_INIT_RESOURCE(qt_editor_catalog);
        return true;
    }();
    Q_UNUSED(initialized)
    return QStringLiteral(":/qt-editor-catalog/trust.json");
}

QString BlueprintV2ProjectDialog::pipelineBundlePath()
{
    builtInBundlePath(); // Initialize the resource even before the first project is opened.
    return QStringLiteral(":/qt-editor-catalog/pipeline.json");
}

QString BlueprintV2ProjectDialog::builtInBundleFor(const QJsonArray &locks)
{
    // Only after the user opts into the built-in library. Project data can
    // select one of two embedded resources, never an arbitrary trust source.
    QFile file(pipelineBundlePath());
    if (file.open(QIODevice::ReadOnly)) {
        const auto pins = QJsonDocument::fromJson(file.readAll()).object()["trustedLocks"].toArray();
        for (const auto &pin : pins) {
            if (pin.toObject()["pluginId"] == "org.blueprint.qt" && locks.contains(pin))
                return pipelineBundlePath();
        }
    }
    return builtInBundlePath();
}

BlueprintV2ProjectDialog::BlueprintV2ProjectDialog(QWidget *parent)
    : QDialog(parent), m_reader(new BlueprintV2Reader(this)), m_registry(emptyRegistry()) {
    setObjectName(QStringLiteral("v2ProjectDialog"));
    setWindowTitle(tr("New Blueprint project"));
    auto *form = new QFormLayout(this);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setContentsMargins(EditorTheme::SpaceLarge, EditorTheme::SpaceLarge,
                             EditorTheme::SpaceLarge, EditorTheme::SpaceLarge);
    form->setSpacing(EditorTheme::SpaceMedium);
    auto *guide = new QLabel(tr("Choose a name and a parent folder. The editor creates a new folder for your project and manages build output separately."), this);
    guide->setWordWrap(true);
    guide->setProperty("role", "hint");
    form->addRow(guide);

    m_projectName = new QLineEdit(this);
    m_projectName->setObjectName(QStringLiteral("v2ProjectNameEdit"));
    m_projectName->setPlaceholderText(tr("Example: Button counter"));
    form->addRow(tr("Project name"), m_projectName);

    m_projectId = new QLineEdit(this);
    m_projectId->setObjectName(QStringLiteral("v2ProjectIdEdit"));
    m_projectId->setPlaceholderText(tr("Suggested from the project name"));

    auto *directoryRow = new QWidget(this);
    auto *directoryLayout = new QHBoxLayout(directoryRow);
    directoryLayout->setContentsMargins(0, 0, 0, 0);
    m_directory = new QLineEdit(directoryRow);
    m_directory->setObjectName(QStringLiteral("v2ProjectDirectoryEdit"));
    m_directory->setPlaceholderText(tr("Choose a parent folder"));
    auto *directoryBrowse = new QPushButton(tr("Browse..."), directoryRow);
    directoryBrowse->setObjectName(QStringLiteral("v2ProjectDirectoryBrowseButton"));
    directoryBrowse->setIcon(EditorTheme::icon(EditorTheme::Icon::Open));
    directoryLayout->addWidget(m_directory);
    directoryLayout->addWidget(directoryBrowse);
    form->addRow(tr("Parent folder"), directoryRow);
    m_directoryHint = new QLabel(this);
    m_directoryHint->setObjectName("v2ProjectLocation");
    m_directoryHint->setTextFormat(Qt::PlainText);
    m_directoryHint->setWordWrap(true);
    m_directoryHint->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(m_directoryHint);

    auto *advanced = new QPushButton(tr("Advanced settings"), this);
    advanced->setObjectName("v2ProjectAdvanced");
    advanced->setIcon(EditorTheme::icon(EditorTheme::Icon::Settings));
    advanced->setCheckable(true);
    advanced->setAutoDefault(false);
    form->addRow(advanced);
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName("v2AdvancedOptionsScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumHeight(180);
    scroll->setMaximumHeight(280);
    auto *options = new QWidget(scroll);
    auto *details = new QFormLayout(options);
    details->setRowWrapPolicy(QFormLayout::WrapLongRows);
    details->setSpacing(EditorTheme::SpaceMedium);
    scroll->setWidget(options);
    form->addRow(scroll);
    scroll->hide();
    connect(advanced, &QPushButton::toggled, scroll, &QWidget::setVisible);
    connect(advanced, &QPushButton::toggled, this, [this] { adjustSize(); });
    m_folder = new QLineEdit(options);
    m_folder->setObjectName("v2ProjectFolderEdit");
    details->addRow(tr("Folder name"), m_folder);
    details->addRow(tr("Project ID"), m_projectId);

    m_librarySource = new QComboBox(this);
    m_librarySource->setObjectName(QStringLiteral("v2ProjectLibrarySource"));
    m_librarySource->addItem(tr("Built-in Qt Widgets (typed workflows)"), QStringLiteral("builtin"));
    m_librarySource->addItem(tr("Built-in Qt Widgets 0.1 (original library)"), QStringLiteral("original"));
    m_librarySource->addItem(tr("External JSON file"), QStringLiteral("external"));
    m_librarySource->addItem(tr("No plugins"), QStringLiteral("none"));
    details->addRow(tr("Node library"), m_librarySource);

    auto *bundleRow = new QWidget(this);
    auto *bundleLayout = new QHBoxLayout(bundleRow);
    bundleLayout->setContentsMargins(0, 0, 0, 0);
    m_bundle = new QLineEdit(bundleRow);
    m_bundle->setObjectName(QStringLiteral("v2TrustedBundleEdit"));
    m_bundle->setPlaceholderText(tr("Choose a trusted JSON file outside the project folder"));
    auto *bundleBrowse = new QPushButton(tr("Browse..."), bundleRow);
    bundleBrowse->setObjectName(QStringLiteral("v2ProjectTrustBundleBrowseButton"));
    bundleLayout->addWidget(m_bundle);
    bundleLayout->addWidget(bundleBrowse);
    details->addRow(tr("Trusted declaration bundle"), bundleRow);

    auto *note = new QLabel(tr("No plugins are installed or executed. Choose the same library when reopening the project."), this);
    note->setWordWrap(true);
    details->addRow(note);

    m_targets = new QComboBox(this);
    m_targets->setObjectName(QStringLiteral("v2ProjectTargetCombo"));
    details->addRow(tr("Target"), m_targets);

    m_nodes = new QListWidget(this);
    m_nodes->setObjectName(QStringLiteral("v2ProjectCatalogNodes"));
    m_nodes->setSelectionMode(QAbstractItemView::NoSelection);
    m_nodes->setMaximumHeight(150);
    details->addRow(tr("Available node types"), m_nodes);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("v2ProjectCatalogStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->setProperty("role", "hint");
    form->addRow(tr("Node library"), m_status);

    auto *buttons = new QDialogButtonBox(this);
    m_accept = buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
    m_accept->setObjectName(QStringLiteral("v2ProjectDialogAcceptButton"));
    m_accept->setProperty("role", "primary");
    m_accept->setIcon(EditorTheme::icon(EditorTheme::Icon::New, true));
    m_accept->setDefault(true);
    auto *cancel = buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    cancel->setObjectName(QStringLiteral("v2ProjectDialogCancelButton"));
    form->addRow(buttons);

    m_catalogTimer = new QTimer(this);
    m_catalogTimer->setSingleShot(true);
    m_catalogTimer->setInterval(0);
    connect(m_catalogTimer, &QTimer::timeout, this, &BlueprintV2ProjectDialog::refreshCatalog);
    connect(m_reader, &BlueprintV2Reader::finished, this, &BlueprintV2ProjectDialog::handleReaderFinished);
    connect(directoryBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, tr("Parent folder"), directory());
        if (!path.isEmpty() && path != directory()) m_directory->setText(path);
        else updateAcceptState(); // The proposed subfolder may have appeared or disappeared.
    });
    connect(bundleBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Trusted declaration bundle"), {}, QStringLiteral("JSON (*.json)"));
        if (!path.isEmpty()) m_bundle->setText(path);
    });
    connect(m_directory, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::updateAcceptState);
    connect(m_folder, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::updateAcceptState);
    // Keep the suffix stable while typing, including for names with no ASCII letters.
    const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(12);
    connect(m_projectName, &QLineEdit::textChanged, this, [this, suffix](const QString &name) {
        if (!m_folder->isModified()) m_folder->setText(name);
        if (m_projectId->text().isEmpty() || m_projectId->text() == m_suggestedId) {
            m_suggestedId = suggestProjectId(name, suffix);
            m_projectId->setText(m_suggestedId);
        }
        updateAcceptState();
    });
    connect(m_projectId, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::updateAcceptState);
    connect(m_targets, qOverload<int>(&QComboBox::currentIndexChanged), this, &BlueprintV2ProjectDialog::updateAcceptState);
    const auto updateLibrary = [this, details, bundleRow] {
        const bool external = m_librarySource->currentData().toString() == QStringLiteral("external");
        details->labelForField(bundleRow)->setVisible(external);
        bundleRow->setVisible(external);
        scheduleCatalog();
    };
    connect(m_librarySource, &QComboBox::currentIndexChanged, this, updateLibrary);
    connect(m_bundle, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::scheduleCatalog);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { accept(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    setMinimumWidth(480);
    updateLibrary();
}

QString BlueprintV2ProjectDialog::directory() const { return m_directory->text(); }
void BlueprintV2ProjectDialog::setDirectory(const QString &directory) { m_directory->setText(directory); }
QString BlueprintV2ProjectDialog::folderName() const { return m_folder->text(); }
void BlueprintV2ProjectDialog::showCreationError(const QString &error) {
    updateAcceptState();
    m_pendingCreationError = error;
    showLocation(error, true);
}

void BlueprintV2ProjectDialog::showLocation(const QString &message, bool invalid) {
    m_directoryHint->setText(message);
    if (m_directoryHint->property("invalid").toBool() == invalid) return;
    m_directoryHint->setProperty("invalid", invalid);
    m_directoryHint->style()->unpolish(m_directoryHint);
    m_directoryHint->style()->polish(m_directoryHint);
}
QString BlueprintV2ProjectDialog::projectId() const { return m_projectId->text(); }
QString BlueprintV2ProjectDialog::projectName() const { return m_projectName->text(); }
QJsonObject BlueprintV2ProjectDialog::registry() const { return m_registry; }

QString BlueprintV2ProjectDialog::targetId() const {
    if (!m_targets || m_targets->currentIndex() < 0) return {};
    return m_targets->currentData().toString();
}

void BlueprintV2ProjectDialog::setConfiguration(const QString &node, const QString &entry) {
    m_reader->setConfiguration(node, entry);
    scheduleCatalog();
}

bool BlueprintV2ProjectDialog::event(QEvent *event) {
    if (event->type() == QEvent::WindowActivate && m_accept) {
        // A failed creation reopens this dialog. Keep the failure visible on that first activation.
        const auto error = m_pendingCreationError;
        updateAcceptState();
        if (!error.isEmpty()) showLocation(error, true);
    }
    return QDialog::event(event);
}

void BlueprintV2ProjectDialog::accept() {
    updateAcceptState();
    if (!m_accept->isEnabled()) return;
    QDialog::accept();
}

void BlueprintV2ProjectDialog::scheduleCatalog() {
    // Invalidate the old selection synchronously, even before the next event loop turn.
    m_reader->cancel();
    m_catalogPending = true;
    m_registry = emptyRegistry();
    m_targets->clear();
    m_nodes->clear();
    updateAcceptState();
    m_catalogTimer->start();
}

bool BlueprintV2ProjectDialog::readBundle(QString *error) {
    const auto source = m_librarySource->currentData().toString();
    QString path;
    if (source == QStringLiteral("builtin")) path = pipelineBundlePath();
    else if (source == QStringLiteral("original")) path = builtInBundlePath();
    else if (source == QStringLiteral("external")) path = m_bundle->text();
    if (path.isEmpty()) {
        m_registry = emptyRegistry();
        return true;
    }
    if (!WorkspaceFilePolicy::validatePathSpelling(path, error)) return false;
    QString text;
    if (!readUtf8(path, 16 * 1024 * 1024, text)) {
        if (error) {
            *error = source == QStringLiteral("external")
                ? tr("Cannot read the external JSON file. Check the full path, including leading and trailing spaces.")
                : tr("Cannot read the trusted declaration bundle.");
        }
        return false;
    }
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(text.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = tr("Invalid trusted declaration bundle JSON.");
        return false;
    }
    const auto bundle = document.object();
    if (!bundle.contains(QStringLiteral("descriptors")) || !bundle.contains(QStringLiteral("trustedLocks"))) {
        if (error) *error = tr("Invalid trusted declaration bundle: descriptors and trustedLocks are required.");
        return false;
    }
    m_registry = bundle;
    return true;
}

void BlueprintV2ProjectDialog::refreshCatalog() {
    QString error;
    if (!readBundle(&error)) {
        m_reader->cancel();
        m_bundleValid = false;
        m_catalogPending = false;
        m_registry = emptyRegistry();
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(error));
        updateAcceptState();
        return;
    }
    m_bundleValid = true;
    m_catalogPending = true;
    m_targets->clear();
    m_nodes->clear();
    m_status->setText(tr("Loading catalog…"));
    updateAcceptState();
    m_reader->catalog(m_registry);
}

void BlueprintV2ProjectDialog::handleReaderFinished(const QJsonObject &reply, const QString &error) {
    if (error.isEmpty() && reply.value(QStringLiteral("operation")).toString() != QStringLiteral("catalog")) return;
    m_catalogPending = false;
    if (!error.isEmpty()) {
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(error));
        updateAcceptState();
        return;
    }
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (result.value(QStringLiteral("status")).toString() != QStringLiteral("catalog")) {
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(failureDetail(reply, error)));
        updateAcceptState();
        return;
    }
    const QString previous = m_targets->currentData().toString();
    m_targets->blockSignals(true);
    m_targets->clear();
    const auto targets = result.value(QStringLiteral("targets")).toArray();
    for (const auto &value : targets) {
        const auto target = value.toObject();
        const auto targetId = target.value(QStringLiteral("targetId")).toString();
        m_targets->addItem(targetId, targetId);
        m_targets->setItemData(m_targets->count() - 1, target.value(QStringLiteral("pluginId")).toString(), Qt::ToolTipRole);
    }
    int selected = m_targets->findData(previous);
    if (selected < 0 && m_targets->count() > 0) selected = 0;
    if (selected >= 0) m_targets->setCurrentIndex(selected);
    m_targets->blockSignals(false);

    m_nodes->clear();
    const auto nodes = result.value(QStringLiteral("nodes")).toArray();
    for (const auto &value : nodes) {
        const auto node = value.toObject();
        QStringList supported;
        for (const auto &target : node.value(QStringLiteral("supportedTargets")).toArray()) supported << target.toString();
        auto *item = new QListWidgetItem(QStringLiteral("%1 — %2 (%3) [%4]").arg(
            node.value(QStringLiteral("displayName")).toString(),
            node.value(QStringLiteral("category")).toString(),
            node.value(QStringLiteral("typeId")).toString(),
            node.value(QStringLiteral("pluginId")).toString()), m_nodes);
        item->setToolTip(tr("Supported targets: %1").arg(supported.join(QStringLiteral(", "))));
        item->setData(Qt::UserRole, node.value(QStringLiteral("typeId")).toString());
        item->setData(Qt::UserRole + 1, node.value(QStringLiteral("category")).toString());
        item->setData(Qt::UserRole + 2, node.value(QStringLiteral("pluginId")).toString());
        item->setData(Qt::UserRole + 3, supported);
    }
    if (targets.isEmpty()) {
        m_status->setText(tr("No trusted targets are available. Select the built-in Qt library or a trusted external JSON file."));
    } else {
        m_status->setText(tr("%1 target(s), %2 node type(s) available.").arg(targets.size()).arg(nodes.size()));
    }
    updateAcceptState();
}

void BlueprintV2ProjectDialog::updateAcceptState() {
    m_pendingCreationError.clear();
    m_targets->setEnabled(m_targets->count() > 0 && !m_catalogPending);
    QString issue;
    if (projectName().trimmed().isEmpty()) issue = tr("Enter a project name.");
    else if (projectId().trimmed().isEmpty()) issue = tr("Enter a project ID in Advanced settings.");
    else issue = ProjectPaths::check(directory(), folderName());
    const bool validDirectory = issue.isEmpty();
    showLocation(validDirectory
        ? tr("Project location: %1").arg(QDir::toNativeSeparators(QDir(directory()).filePath(folderName())))
        : issue, !validDirectory);
    const bool ready = m_bundleValid && !m_catalogPending && validDirectory &&
        !projectId().trimmed().isEmpty() && !projectName().trimmed().isEmpty() &&
        !targetId().trimmed().isEmpty();
    m_accept->setEnabled(ready);
}
