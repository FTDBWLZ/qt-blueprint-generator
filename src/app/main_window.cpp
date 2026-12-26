#include "app/project_paths.h"
#include "app/project_history_dialog.h"
#include <QClipboard>
#include <QUuid>
#include "app/main_window.h"
#include "app/workspace_browser_widget.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_view.h"
#include "app/blueprint_welcome_panel.h"
#include "app/blueprint_v2_edit_dialog.h"
#include "app/editor_example.h"
#include "workspace/runtime_launcher.h"
#include "ui/theme.h"
#include "app/editor_chrome.h"

#include "app/ai_settings_dialog.h"
#include "app/candidate_review_dialog.h"
#include "app/validation_diagnostics_dialog.h"
#include "blueprint/blueprint_serializer.h"

#include "generation/blueprint_v2_runtime.h"
#include "generation/generation_service.h"
#include "generation/workspace_io.h"
#include "workspace/build_service.h"
#include "workspace/project_exporter.h"
#include "workspace/workspace_file_policy.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QGraphicsView>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSet>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>
#include <QToolButton>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSettings>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QStatusBar>
#include <QToolBar>
#include <QUrl>
#include <QMouseEvent>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

QString normalizedProjectDirectory(const QString &directory)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(directory));
}

#ifdef Q_OS_WIN
QString windowsFinalPath(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),
                                FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    QString result;
    const DWORD required = GetFinalPathNameByHandleW(handle, nullptr, 0,
                                                     FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (required != 0) {
        std::vector<wchar_t> buffer(static_cast<size_t>(required));
        const DWORD written = GetFinalPathNameByHandleW(handle, buffer.data(), required,
                                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written != 0 && written < required)
            result = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(written));
    }
    CloseHandle(handle);
    if (result.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
        result = QStringLiteral("//") + result.mid(8);
    else if (result.startsWith(QStringLiteral("\\\\?\\")))
        result = result.mid(4);
    result.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return QDir::cleanPath(result);
}

bool windowsIsReparsePoint(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(native.utf16()), &data);
    if (handle != INVALID_HANDLE_VALUE) {
        FindClose(handle);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            return true;
    }
    return false;
}
#endif

QString resolveCanonicalPath(const QString &path)
{
    if (path.trimmed().isEmpty())
        return {};
    QString existing = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
    QString suffix;
    for (;;) {
        const QFileInfo info(existing);
        if (info.exists()) {
            QString canonical = info.canonicalFilePath();
#ifdef Q_OS_WIN
            const QString finalPath = windowsFinalPath(existing);
            if (!finalPath.isEmpty())
                canonical = finalPath;
#endif
            if (canonical.isEmpty())
                canonical = info.absoluteFilePath();
            canonical = QDir::cleanPath(QDir::fromNativeSeparators(canonical));
            return suffix.isEmpty() ? canonical : QDir::cleanPath(QDir(canonical).filePath(suffix));
        }
        const QString name = info.fileName();
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (name.isEmpty() || parent == existing)
            return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
        suffix = suffix.isEmpty() ? name : QDir(name).filePath(suffix);
        existing = parent;
    }
}

bool pathsOverlap(const QString &first, const QString &second)
{
    if (first.isEmpty() || second.isEmpty())
        return false;
    auto normalize = [](QString value) {
        value = QDir::cleanPath(QDir::fromNativeSeparators(value));
#ifdef Q_OS_WIN
        value = value.toCaseFolded();
#endif
        while (value.size() > 1 && value.endsWith(QLatin1Char('/'))) {
            if (value.size() == 3 && value.at(1) == QLatin1Char(':'))
                break;
            value.chop(1);
        }
        return value;
    };
    auto isInsideOrEqual = [](const QString &child, const QString &parent) {
        if (child == parent)
            return true;
        if (parent.endsWith(QLatin1Char('/')))
            return child.startsWith(parent);
        return child.startsWith(parent + QLatin1Char('/'));
    };
    const QString a = normalize(first);
    const QString b = normalize(second);
    return isInsideOrEqual(a, b) || isInsideOrEqual(b, a);
}

bool isSafeAbsoluteDirectory(const QString &path, bool mustExist, const QString &roleLabel, QString *error)
{
    if (!WorkspaceFilePolicy::validatePathSpelling(path, error)) return false;
    if (path.isEmpty() || !QDir::isAbsolutePath(path)) {
        if (error) *error = MainWindow::tr("%1 must be an absolute directory path.").arg(roleLabel);
        return false;
    }
    const QString requested = QDir::cleanPath(QDir::fromNativeSeparators(path));
    QString cursor = requested;
    while (true) {
        const QFileInfo info(cursor);
        bool link = info.isSymbolicLink();
#ifdef Q_OS_WIN
        link = link || windowsIsReparsePoint(cursor);
#endif
        if (link) {
            if (error) *error = MainWindow::tr("%1 must not contain links or reparse points: %2").arg(roleLabel, cursor);
            return false;
        }
        if (info.exists()) {
            if (!info.isDir()) {
                if (error) {
                    *error = cursor == requested
                        ? MainWindow::tr("%1 must be a directory.").arg(roleLabel)
                        : MainWindow::tr("A %1 ancestor is not a directory: %2").arg(roleLabel, cursor);
                }
                return false;
            }
            const QDir parent(info.absolutePath());
            for (const QString &entry : parent.entryList(QDir::AllEntries | QDir::Hidden
                                                          | QDir::System | QDir::NoDotAndDotDot)) {
                if (entry.compare(info.fileName(), Qt::CaseInsensitive) == 0 && entry != info.fileName()) {
                    if (error) *error = MainWindow::tr("%1 path case alias is forbidden: %2").arg(roleLabel, cursor);
                    return false;
                }
            }
        } else {
            const QDir parent(info.absolutePath());
            if (parent.exists()) {
                for (const QString &entry : parent.entryList(QDir::AllEntries | QDir::Hidden
                                                              | QDir::System | QDir::NoDotAndDotDot)) {
                    if (entry.compare(info.fileName(), Qt::CaseInsensitive) == 0) {
                        if (error) *error = MainWindow::tr("%1 path case alias is forbidden: %2").arg(roleLabel, cursor);
                        return false;
                    }
                }
            }
        }
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (parent == cursor)
            break;
        cursor = parent;
    }
    if (mustExist && !QFileInfo(requested).isDir()) {
        if (error) *error = MainWindow::tr("%1 must be an existing directory.").arg(roleLabel);
        return false;
    }
    return true;
}

QSet<QString> collectAncestorIdentities(const QString &path)
{
    QSet<QString> ids;
    QString cursor = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
    while (!cursor.isEmpty()) {
        const QFileInfo info(cursor);
        if (info.exists()) {
            const QString id = WorkspaceFilePolicy::entryIdentity(cursor);
            if (!id.isEmpty())
                ids.insert(id);
        }
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (parent == cursor)
            break;
        cursor = parent;
    }
    return ids;
}

bool overlapsByFileIdentity(const QString &candidatePath, const QString &blueprintDir)
{
    if (candidatePath.isEmpty() || blueprintDir.isEmpty())
        return false;
    const QString bpId = WorkspaceFilePolicy::entryIdentity(blueprintDir);
    const QSet<QString> candidateAncestors = collectAncestorIdentities(candidatePath);
    if (!bpId.isEmpty() && candidateAncestors.contains(bpId))
        return true;
    if (QFileInfo::exists(candidatePath)) {
        const QString candidateId = WorkspaceFilePolicy::entryIdentity(candidatePath);
        if (!candidateId.isEmpty() && collectAncestorIdentities(blueprintDir).contains(candidateId))
            return true;
    }
    return false;
}

bool outputFoldersOverlap(const QString &build, const QString &output)
{
    if (!QDir::isAbsolutePath(build) || !QDir::isAbsolutePath(output)) return false;
    return pathsOverlap(build, output)
        || overlapsByFileIdentity(QDir::cleanPath(build), QDir::cleanPath(output));
}

bool validateV2OutputPath(const QString &candidatePath,
                          bool mustExist,
                          const QString &blueprintDir,
                          const QString &canonicalBlueprintDir,
                          const QString &roleLabel,
                          QString *error)
{
    if (!isSafeAbsoluteDirectory(candidatePath, mustExist, roleLabel, error))
        return false;
    const QString cleanCandidate = QDir::cleanPath(QDir::fromNativeSeparators(candidatePath));
    const QString canonicalCandidate = resolveCanonicalPath(cleanCandidate);
    const QString cleanBlueprint = QDir::cleanPath(QDir::fromNativeSeparators(blueprintDir));
    const QString liveCanonicalBlueprint = resolveCanonicalPath(cleanBlueprint);

    const QStringList bpVariants{cleanBlueprint, canonicalBlueprintDir, liveCanonicalBlueprint};
    const QStringList candVariants{cleanCandidate, canonicalCandidate};
    for (const QString &bp : bpVariants) {
        if (bp.isEmpty())
            continue;
        for (const QString &cand : candVariants) {
            if (cand.isEmpty())
                continue;
            if (pathsOverlap(bp, cand)) {
                if (error) {
                    *error = MainWindow::tr("%1 must be disjoint from the blueprint project directory.")
                                 .arg(roleLabel);
                }
                return false;
            }
        }
        if (overlapsByFileIdentity(cleanCandidate, bp)
            || (!canonicalCandidate.isEmpty() && overlapsByFileIdentity(canonicalCandidate, bp))) {
            if (error) {
                *error = MainWindow::tr("%1 must be disjoint from the blueprint project directory.")
                             .arg(roleLabel);
            }
            return false;
        }
    }
    return true;
}

bool verifyV2GeneratedWorkspace(const QString &workspace, BlueprintDocument document, QString *error,
                                QJsonObject *verifiedManifest = nullptr)
{
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, error))
        return false;

    const QString snapshotPath = QStringLiteral("src/contracts/source-blueprint.json");
    std::optional<QByteArray> snapshot;
    if (!WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + snapshotPath, snapshot, error))
        return false;

    // The scaffolder orders the native source snapshot by node and edge ID.
    std::sort(document.nodes.begin(), document.nodes.end(), [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(), [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    const auto source = BlueprintSerializer::toJson(document);
    const auto digest = WorkspaceIo::sha256(source);
    if (manifest.value("version") != 2 || !snapshot || *snapshot != source
        || manifest.value("blueprintSha256").toString() != digest
        || manifest.value("protectedFiles").toObject().value(snapshotPath).toString() != digest) {
        return WorkspaceIo::fail(error, MainWindow::tr("Generated workspace does not match this Blueprint. Generate in a matching workspace first."));
    }
    if (verifiedManifest) *verifiedManifest = manifest;
    return true;
}

QString exampleOutputWarning(const EditorExample::Paths &paths)
{
    if (paths.build.isEmpty())
        return MainWindow::tr("Some example folders could not be verified. Choose the missing paths in Output settings before building or exporting.");
    if (paths.exportDirectory.isEmpty())
        return MainWindow::tr("Choose a new empty export folder in Output settings before exporting again.");
    return {};
}

bool sameProvider(const AiProviderSettings &a, const AiProviderSettings &b)
{
    return a.providerId == b.providerId && a.model == b.model && a.endpoint == b.endpoint
        && a.credentialSource == b.credentialSource;
}

QString v2ReviewSourceIdentity(const QString &sourceSha256, const QString &documentSha256,
                               const QString &coreIrSha256, const QString &unitIrSha256)
{
    return QStringLiteral("v2:%1:%2:%3:%4")
        .arg(sourceSha256, documentSha256, coreIrSha256, unitIrSha256);
}

bool verifyV2DiskBlueprintUnchanged(const QString &directory,
                                    const QString &expectedSourceText,
                                    const QString &expectedSha256,
                                    QString *error)
{
    if (directory.isEmpty() || expectedSha256.size() != 64) {
        if (error) *error = MainWindow::tr("Blueprint baseline is unavailable; explicitly reload before generating.");
        return false;
    }
    const QString filePath = QDir(directory).filePath(QStringLiteral("blueprint.json"));
    const QFileInfo info(filePath);
    bool link = info.isSymbolicLink();
#ifdef Q_OS_WIN
    link = link || windowsIsReparsePoint(filePath);
#endif
    constexpr qsizetype SourceLimit = 8 * 1024 * 1024;
    if (!info.exists() || !info.isFile() || link || info.size() > SourceLimit) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk or is unavailable. Explicitly reload before generating.");
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = MainWindow::tr("Cannot read Blueprint from disk. Explicitly reload before generating.");
        return false;
    }
    const QByteArray bytes = file.read(SourceLimit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > SourceLimit
        || bytes.startsWith(QByteArray::fromHex("efbbbf"))) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk or has invalid encoding. Explicitly reload before generating.");
        return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded = decoder.decode(bytes);
    if (decoder.hasError() || WorkspaceIo::sha256(bytes) != expectedSha256 || decoded != expectedSourceText) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk since it was loaded. Explicitly reload before generating.");
        return false;
    }
    return true;
}

QString buildStageName(BuildStage stage)
{
    return stage == BuildStage::Configure ? QObject::tr("configure") : QObject::tr("build");
}

QString encodeCommandArguments(const QStringList &arguments)
{
    QStringList encoded;
    for (QString argument : arguments) {
        argument.replace(QLatin1Char('"'), QStringLiteral("\"\"\""));
        if (argument.isEmpty() || argument.contains(QLatin1Char(' ')) || argument.contains(QLatin1Char('\t')))
            argument = QLatin1Char('"') + argument + QLatin1Char('"');
        encoded.append(argument);
    }
    return encoded.join(QLatin1Char(' '));
}

void setFormLabel(QFormLayout *form, QWidget *field, const QString &text)
{
    if (auto *label = qobject_cast<QLabel *>(form->labelForField(field))) {
        label->setText(text);
    }
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : MainWindow(GenerationController::ClientFactory{}, parent)
{
}

MainWindow::MainWindow(GenerationController::ClientFactory factory, QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("Blueprint Editor"));
    resize(1100, 700);

    m_v2View = new BlueprintV2View(this);
    setCentralWidget(m_v2View);
    m_v2LayoutStore = std::make_unique<BlueprintV2LayoutStore>();
    m_v2NodeExecutable = QStandardPaths::findExecutable(QStringLiteral("node"));
    m_v2ReaderEntry = QDir(QCoreApplication::applicationDirPath())
                          .filePath(QStringLiteral("v2-reader/tools/schema-contracts/blueprint-reader-cli.js"));
    m_v2Reader = new BlueprintV2Reader(this);
    m_v2Compiler = new BlueprintV2Reader(this);
    m_v2CatalogReader = new BlueprintV2Reader(this);
    m_v2BlueprintWatcher = new QFileSystemWatcher(this);
    connect(m_v2Reader,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Operation);
    connect(m_v2Compiler,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Compile);
    connect(m_v2CatalogReader,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Catalog);
    connect(m_v2BlueprintWatcher,&QFileSystemWatcher::fileChanged,this,&MainWindow::onV2BlueprintDiskChanged);
    connect(m_v2BlueprintWatcher,&QFileSystemWatcher::directoryChanged,this,&MainWindow::onV2BlueprintDiskChanged);
    connect(m_v2View,&BlueprintV2View::editPropertiesRequested,this,&MainWindow::editV2Values);
    connect(m_v2View,&BlueprintV2View::topologyRequested,this,&MainWindow::requestV2TopologyEdits);
    connect(m_v2View,&BlueprintV2View::undoRequested,this,&MainWindow::undoV2);
    connect(m_v2View,&BlueprintV2View::redoRequested,this,&MainWindow::redoV2);
    connect(m_v2View,&BlueprintV2View::saveLayoutRequested,this,[this]{ saveV2Layout(); });
    connect(m_v2View,&BlueprintV2View::selectionChanged,this,[this]{
        if (!m_v2Mode) return;
        m_v2LastGenerationError.clear();
        updateGenerationUi();
    });
    connect(m_v2View, &BlueprintV2View::layoutChanged, this, [this](bool appliedPendingPlacement) {
        // A user placement takes effect during the accepted preview's scene rebuild.
        if (!m_v2Mode || (m_suppressV2LayoutDirty && !appliedPendingPlacement)) return;
        m_v2LayoutDirty = true;
        ++m_v2InteractionEpoch;
        updateV2LayoutUi();
        updateProjectTitle();
    });

    m_fileMenu = menuBar()->addMenu(tr("File"));
    m_fileMenu->setObjectName(QStringLiteral("fileMenu"));
    const auto addFileAction = [this](const QString &text, const QString &name,
                                      QKeySequence::StandardKey shortcut) {
        QAction *action = m_fileMenu->addAction(text);
        action->setObjectName(name);
        action->setShortcut(shortcut);
        return action;
    };
    m_newV2Action = addFileAction(tr("New Project..."), QStringLiteral("newV2ProjectAction"), QKeySequence::New);
    m_openV2Action = addFileAction(tr("Open Project..."), QStringLiteral("openV2ProjectAction"), QKeySequence::Open);
    m_recentMenu = m_fileMenu->addMenu(tr("Recent projects"));
    m_recentMenu->setObjectName("recentProjectsMenu");
    connect(m_recentMenu, &QMenu::aboutToShow, this, [this] {
        m_recentMenu->clear();
        for (const auto &directory : EditorChrome::recentDirectories()) {
            auto *entry = m_recentMenu->addAction(QDir::toNativeSeparators(directory).replace("&", "&&"));
            connect(entry, &QAction::triggered, this, [this, directory] {
                if (m_openV2Action->isEnabled()) chooseOpenV2Project(directory);
            });
        }
        if (m_recentMenu->isEmpty()) m_recentMenu->addAction(tr("No recent projects"))->setEnabled(false);
    });
    m_saveV2LayoutAction = m_fileMenu->addAction(tr("Save Layout"));
    m_saveV2LayoutAction->setObjectName(QStringLiteral("saveV2LayoutAction"));
    connect(m_newV2Action, &QAction::triggered, this, &MainWindow::chooseNewV2Project);
    connect(m_openV2Action, &QAction::triggered, this, [this] { chooseOpenV2Project(); });
    // Keep the real canvas in place. An empty viewport offers the same actions as File.
    auto *viewport = m_v2View->graphicsView()->viewport();
    // The routing warning and the welcome panel share one viewport layout.
    auto *overlays = viewport->layout();
    m_welcome = new BlueprintWelcomePanel(m_newV2Action, m_openV2Action, viewport);
    m_welcome->setRecentProjects(EditorChrome::recentDirectories());
    overlays->addWidget(m_welcome);
    overlays->setAlignment(m_welcome, Qt::AlignCenter);
    connect(m_welcome, &BlueprintWelcomePanel::projectDropped, this, [this](const QString &directory) {
        // Leave the native drag loop before asking the user to choose a trusted library.
        if (isVisible() && !m_v2Mode && m_openV2Action->isEnabled() && !QApplication::activeModalWidget())
            chooseOpenV2Project(directory);
    }, Qt::QueuedConnection);
    m_offlineExampleAction = m_fileMenu->addAction(BlueprintWelcomePanel::tr("Try the offline example..."));
    m_offlineExampleAction->setObjectName("openOfflineExampleAction");
    connect(m_welcome, &BlueprintWelcomePanel::exampleRequested, m_offlineExampleAction, &QAction::trigger);
    connect(m_offlineExampleAction, &QAction::triggered, this, [this] {
        const auto parentDir = QFileDialog::getExistingDirectory(
            this, tr("Choose where to create a new example folder"));
        if (!parentDir.isEmpty()) openOfflineExample(parentDir);
    });
    connect(m_saveV2LayoutAction, &QAction::triggered, this, [this] { saveV2Layout(); });
    m_fileMenu->addSeparator();
    m_saveProjectAction = addFileAction(tr("Save"), QStringLiteral("saveProjectAction"), QKeySequence::Save);
    m_saveProjectAsAction = addFileAction(tr("Save As..."), QStringLiteral("saveProjectAsAction"), QKeySequence::SaveAs);
    m_saveProjectAsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    m_projectHistoryAction = m_fileMenu->addAction(tr("Project history..."));
    m_projectHistoryAction->setObjectName("projectHistoryAction");
    connect(m_projectHistoryAction, &QAction::triggered, this, &MainWindow::showProjectHistory);
    connect(m_saveProjectAction, &QAction::triggered, this, [this] { saveProject(); });
    connect(m_saveProjectAsAction, &QAction::triggered, this, [this] { chooseSaveProjectDirectory(); });

    m_blueprintToolbar = addToolBar(tr("Blueprint"));
    m_blueprintToolbar->setObjectName(QStringLiteral("blueprintToolbar"));
    m_blueprintToolbar->setMovable(false);
    m_blueprintToolbar->setIconSize(QSize(18, 18));
    m_blueprintToolbar->addActions({m_newV2Action, m_openV2Action, m_saveProjectAction});
    m_blueprintToolbar->addSeparator();
    m_checkAction = m_fileMenu->addAction(tr("Save and check"));
    m_checkAction->setObjectName("saveAndCheckAction");
    m_checkAction->setShortcut(Qt::Key_F5);
    m_blueprintToolbar->addAction(m_checkAction);
    connect(m_checkAction, &QAction::triggered, this, [this] {
        if (isV2SemanticModified()) saveProject();
        else startV2Compile(V2CompileTrigger::UserCheck);
    });
    m_prepareOutputAction = m_fileMenu->addAction(tr("Prepare output folders..."));
    m_prepareOutputAction->setObjectName("prepareOutputAction");
    connect(m_prepareOutputAction, &QAction::triggered, this, &MainWindow::prepareOutputFolders);
    m_toolbarBuildAction = m_blueprintToolbar->addAction(tr("Build"));
    m_toolbarBuildAction->setObjectName(QStringLiteral("toolbarBuildAction"));
    m_runAction = m_blueprintToolbar->addAction(tr("Run..."));
    m_runAction->setObjectName("runGeneratedAction");
    m_stopAction = m_blueprintToolbar->addAction(tr("Stop"));
    m_stopAction->setObjectName("stopGeneratedAction");
    m_fileMenu->addAction(m_runAction);
    m_fileMenu->addAction(m_stopAction);
    m_toolbarExportAction = m_blueprintToolbar->addAction(tr("Export"));
    m_toolbarExportAction->setObjectName(QStringLiteral("toolbarExportAction"));

    m_editMenu = menuBar()->addMenu(tr("Edit"));
    m_editMenu->setObjectName(QStringLiteral("editMenu"));
    m_menuUndoAction = m_editMenu->addAction(tr("Undo"));
    m_menuUndoAction->setObjectName(QStringLiteral("menuUndoAction"));
    m_menuRedoAction = m_editMenu->addAction(tr("Redo"));
    m_menuRedoAction->setObjectName(QStringLiteral("menuRedoAction"));
    m_menuUndoAction->setShortcut(QKeySequence::Undo);
    m_menuRedoAction->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Y),
                                    QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)});
    connect(m_menuUndoAction, &QAction::triggered, this, &MainWindow::undoV2);
    connect(m_menuRedoAction, &QAction::triggered, this, &MainWindow::redoV2);

    m_blueprintToolbar->insertActions(m_checkAction, {m_menuUndoAction, m_menuRedoAction});
    m_blueprintToolbar->insertSeparator(m_checkAction);
    m_viewMenu = menuBar()->addMenu(tr("View"));
    m_viewMenu->setObjectName(QStringLiteral("viewMenu"));

    m_themeMenu = m_viewMenu->addMenu(tr("Theme"));
    m_themeMenu->setObjectName(QStringLiteral("themeMenu"));
    auto *themeGroup = new QActionGroup(this);
    themeGroup->setExclusive(true);
    m_lightThemeAction = m_themeMenu->addAction(tr("Light"));
    m_lightThemeAction->setObjectName(QStringLiteral("themeLightAction"));
    m_lightThemeAction->setCheckable(true);
    themeGroup->addAction(m_lightThemeAction);
    m_darkThemeAction = m_themeMenu->addAction(tr("Dark"));
    m_darkThemeAction->setObjectName(QStringLiteral("themeDarkAction"));
    m_darkThemeAction->setCheckable(true);
    themeGroup->addAction(m_darkThemeAction);
    connect(m_lightThemeAction, &QAction::triggered, this,
            [this] { applyTheme(EditorTheme::Theme::Light, true); });
    connect(m_darkThemeAction, &QAction::triggered, this,
            [this] { applyTheme(EditorTheme::Theme::Dark, true); });
    m_viewMenu->addSeparator();

    m_aiMenu = menuBar()->addMenu(tr("AI"));
    m_aiMenu->setObjectName(QStringLiteral("aiMenu"));
    m_aiSettingsAction = m_aiMenu->addAction(tr("AI Settings..."));
    m_aiSettingsAction->setObjectName(QStringLiteral("aiSettingsAction"));
    m_planAction = m_aiMenu->addAction(tr("Generation plan..."));
    m_planAction->setObjectName("generationPlanAction");
    connect(m_planAction, &QAction::triggered, this, &MainWindow::showGenerationPlan);
    m_blueprintToolbar->insertAction(m_toolbarBuildAction, m_planAction);
    // Keep example reviews reachable even when the build dock is closed.
    const auto reviewAction = [this](const QString &name, const QString &node) {
        auto *action = new QAction(this);
        action->setObjectName(name + "Action");
        action->setVisible(false);
        m_aiMenu->insertAction(m_planAction, action);
        m_blueprintToolbar->insertAction(m_planAction, action);
        m_blueprintToolbar->widgetForAction(action)->setObjectName(name);
        connect(action, &QAction::triggered, this, [this, node] { resumeReview(node, true); });
        return action;
    };
    m_reviewCompute = reviewAction("reviewExampleCompute", "compute");
    m_reviewResult = reviewAction("reviewExampleResult", "result");
    m_generateAction = m_aiMenu->addAction(tr("Generate runtime module"));
    m_generateAction->setObjectName(QStringLiteral("generateSelectedNodeAction"));
    m_cancelGenerationAction = m_aiMenu->addAction(tr("Cancel generation"));
    m_cancelGenerationAction->setObjectName(QStringLiteral("cancelGenerationAction"));
    m_resumeReviewAction = m_aiMenu->addAction(tr("Resume review"));
    m_resumeReviewAction->setObjectName(QStringLiteral("resumeReviewAction"));
    m_blueprintToolbar->insertAction(m_toolbarBuildAction, m_generateAction);
    m_blueprintToolbar->widgetForAction(m_generateAction)->setProperty("role", "primary");
    m_blueprintToolbar->insertActions(m_toolbarBuildAction, {m_cancelGenerationAction, m_resumeReviewAction});
    m_blueprintToolbar->insertSeparator(m_toolbarBuildAction);
    m_nextStep = new QLabel(this);
    m_nextStep->setTextFormat(Qt::PlainText);
    m_nextStep->setObjectName("workflowNextStep");
    // Messages cover ordinary status bar widgets, so the next step is a permanent one.
    // A narrow window may shorten it. The tooltip keeps the full text.
    m_nextStep->setMinimumWidth(1);
    statusBar()->addPermanentWidget(m_nextStep);
    m_generationStatus = new QLabel(this);
    m_generationStatus->setObjectName(QStringLiteral("generationStatus"));
    m_generationStatus->setTextFormat(Qt::PlainText);
    statusBar()->addPermanentWidget(m_generationStatus);

    // The commands explain in their tooltips why they are unavailable. Menus hide those by default.
    m_fileMenu->setToolTipsVisible(true);
    m_aiMenu->setToolTipsVisible(true);

    m_languageMenu = menuBar()->addMenu(tr("Language"));
    m_languageMenu->setObjectName(QStringLiteral("languageMenu"));
    auto *languageGroup = new QActionGroup(this);
    languageGroup->setExclusive(true);
    m_englishLanguageAction = m_languageMenu->addAction(tr("English"));
    m_englishLanguageAction->setObjectName(QStringLiteral("languageEnglishAction"));
    m_englishLanguageAction->setCheckable(true);
    languageGroup->addAction(m_englishLanguageAction);
    m_chineseLanguageAction = m_languageMenu->addAction(tr("Chinese"));
    m_chineseLanguageAction->setObjectName(QStringLiteral("languageChineseAction"));
    m_chineseLanguageAction->setCheckable(true);
    languageGroup->addAction(m_chineseLanguageAction);

    m_buildDock = new QDockWidget(tr("Build and export"), this);
    m_buildDock->setObjectName(QStringLiteral("buildExportDock"));
    auto *buildWidget = new QWidget(m_buildDock);
    auto *buildLayout = new QVBoxLayout(buildWidget);
    m_buildForm = new QFormLayout;
    m_workspacePathEdit = new QLineEdit(buildWidget);
    m_workspacePathEdit->setObjectName(QStringLiteral("workspacePathEdit"));
    m_workspacePathEdit->setToolTip(tr("Workspace root containing generated-project"));
    m_workspacePathRow = new QWidget(buildWidget);
    auto *workspacePathLayout = new QHBoxLayout(m_workspacePathRow);
    workspacePathLayout->setContentsMargins(0, 0, 0, 0);
    workspacePathLayout->addWidget(m_workspacePathEdit);
    m_browseWorkspaceButton = new QPushButton(tr("Browse..."), m_workspacePathRow);
    m_browseWorkspaceButton->setObjectName(QStringLiteral("browseWorkspaceButton"));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    workspacePathLayout->addWidget(m_browseWorkspaceButton);
    auto *prepare = new QToolButton(m_workspacePathRow);
    prepare->setDefaultAction(m_prepareOutputAction);
    prepare->setToolButtonStyle(Qt::ToolButtonTextOnly);
    workspacePathLayout->addWidget(prepare);
    connect(m_browseWorkspaceButton, &QPushButton::clicked, this, &MainWindow::browseWorkspace);
    m_buildDirectoryEdit = new QLineEdit(buildWidget);
    m_buildDirectoryEdit->setObjectName(QStringLiteral("buildDirectoryEdit"));
    m_exportTargetEdit = new QLineEdit(buildWidget);
    m_exportTargetEdit->setObjectName(QStringLiteral("exportTargetEdit"));
    const auto directoryRow = [this, buildWidget](QLineEdit *edit, QPushButton *&browse) {
        auto *row = new QWidget(buildWidget);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(edit);
        browse = new QPushButton(tr("Browse..."), row);
        browse->setObjectName(edit->objectName() + QStringLiteral("Browse"));
        layout->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const auto epoch = m_projectEpoch;
            const auto folder = QFileDialog::getExistingDirectory(
                this, edit == m_exportTargetEdit ? tr("Empty export directory") : tr("Build directory"),
                edit->text());
            if (epoch == m_projectEpoch && !folder.isEmpty()) edit->setText(folder);
        });
        return row;
    };
    m_cmakeExecutableEdit = new QLineEdit(QStringLiteral("cmake"), buildWidget);
    m_cmakeExecutableEdit->setObjectName(QStringLiteral("cmakeExecutableEdit"));
    m_configureArgumentsEdit = new QLineEdit(buildWidget);
    m_configureArgumentsEdit->setObjectName(QStringLiteral("cmakeConfigureArgumentsEdit"));
    m_configureArgumentsEdit->setPlaceholderText(tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    m_buildForm->addRow(tr("Workspace root"), m_workspacePathRow);
    m_buildForm->addRow(tr("Build directory"), directoryRow(m_buildDirectoryEdit, m_browseBuild));
    m_buildForm->addRow(tr("Empty export directory"), directoryRow(m_exportTargetEdit, m_browseExport));
    m_generatorEdit = new QLineEdit(buildWidget);
    m_generatorEdit->setObjectName("buildGeneratorEdit");
    m_generatorEdit->setPlaceholderText("Ninja");
    m_qtPrefixEdit = new QLineEdit(buildWidget);
    m_qtPrefixEdit->setObjectName("qtPrefixEdit");
    m_qtPrefixEdit->setPlaceholderText("C:/Qt/6.x/mingw_64");
    m_buildForm->addRow(tr("Generator"), m_generatorEdit);
    m_buildForm->addRow(tr("Qt installation"), m_qtPrefixEdit);
    m_buildForm->addRow(tr("CMake executable"), m_cmakeExecutableEdit);
    m_buildForm->addRow(tr("Configure arguments"), m_configureArgumentsEdit);
    auto *buildFormContents = new QWidget(buildWidget);
    m_buildForm->setContentsMargins(EditorTheme::SpaceSmall, 0, EditorTheme::SpaceSmall, 0);
    m_buildForm->setSpacing(EditorTheme::SpaceMedium);
    m_buildForm->setVerticalSpacing(EditorTheme::SpaceSmall);
    m_buildForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    buildFormContents->setLayout(m_buildForm);
    m_buildFormScroll = new QScrollArea(buildWidget);
    m_buildFormScroll->setObjectName(QStringLiteral("buildFormScrollArea"));
    m_buildFormScroll->setWidgetResizable(true);
    m_buildFormScroll->setFrameShape(QFrame::NoFrame);
    m_buildFormScroll->setWidget(buildFormContents);
    buildLayout->setContentsMargins(EditorTheme::SpaceMedium, EditorTheme::SpaceSmall,
                                    EditorTheme::SpaceMedium, EditorTheme::SpaceSmall);
    buildLayout->setSpacing(EditorTheme::SpaceSmall);
    auto *summaryRow = new QHBoxLayout;
    m_buildSummary = new QLabel(buildWidget);
    m_buildSummary->setObjectName("buildProjectSummary");
    m_buildSummary->setTextFormat(Qt::PlainText);
    m_buildSummary->setWordWrap(true);
    m_buildSummary->setMinimumWidth(90);
    m_buildSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_openProjectFolder = new QPushButton(buildWidget);
    m_openProjectFolder->setObjectName("openProjectFolderButton");
    m_copyProjectPath = new QPushButton(buildWidget);
    m_copyProjectPath->setObjectName("copyProjectPathButton");
    const auto projectPath = [this] {
        const auto root = ProjectPaths::managedRoot(m_v2Directory);
        return root.isEmpty() ? m_v2Directory : root;
    };
    connect(m_openProjectFolder, &QPushButton::clicked, this, [projectPath] {
        const auto path = projectPath();
        if (QFileInfo(path).isDir()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    connect(m_copyProjectPath, &QPushButton::clicked, this, [projectPath] {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(projectPath()));
    });
    summaryRow->addWidget(m_buildSummary, 1);
    summaryRow->addWidget(m_openProjectFolder);
    summaryRow->addWidget(m_copyProjectPath);
    buildLayout->addLayout(summaryRow);
    auto *buttons = new QHBoxLayout;
    m_buildProjectButton = new QPushButton(tr("Build"), buildWidget);
    m_buildProjectButton->setObjectName(QStringLiteral("buildProjectButton"));
    m_buildProjectButton->setProperty("role", "primary");
    m_exportProjectButton = new QPushButton(tr("Export"), buildWidget);
    m_exportProjectButton->setObjectName(QStringLiteral("exportProjectButton"));
    buttons->addWidget(m_buildProjectButton);
    auto *run = new QToolButton(buildWidget);
    run->setObjectName("runProjectButton");
    run->setDefaultAction(m_runAction);
    run->setToolButtonStyle(Qt::ToolButtonTextOnly);
    buttons->addWidget(run);
    buttons->addWidget(m_exportProjectButton);
    m_openBuildFolder = new QPushButton(buildWidget);
    m_openBuildFolder->setObjectName(QStringLiteral("openBuildFolderButton"));
    m_openBuildFolder->hide();
    buttons->addWidget(m_openBuildFolder);
    connect(m_openBuildFolder, &QPushButton::clicked, this, [this] {
        if (QFileInfo(m_lastBuildDirectory).isDir())
            QDesktopServices::openUrl(QUrl::fromLocalFile(m_lastBuildDirectory));
    });
    m_openExportFolder = new QPushButton(buildWidget);
    m_openExportFolder->setObjectName(QStringLiteral("openExportFolderButton"));
    m_openExportFolder->hide();
    buttons->addWidget(m_openExportFolder);
    for (auto *field : {m_workspacePathEdit, m_exportTargetEdit})
        connect(field, &QLineEdit::textChanged, this, &MainWindow::clearCompletedExport);
    connect(m_openExportFolder, &QPushButton::clicked, this, [this] {
        if (m_lastExportIdentity.isEmpty()) return;
        const auto path = QDir::cleanPath(m_exportTargetEdit->text());
        if (!isSafeAbsoluteDirectory(path, true, tr("Export directory"), nullptr)
            || WorkspaceFilePolicy::entryIdentity(path) != m_lastExportIdentity) {
            clearCompletedExport();
            statusBar()->showMessage(tr("The exported folder has moved or changed. Check the export directory."));
            focusOutputField(m_exportTargetEdit);
            return;
        }
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
            statusBar()->showMessage(tr("Could not open the export folder. Copy the selected path to your file manager."));
            focusOutputField(m_exportTargetEdit);
        }
    });
    buttons->addStretch();
    m_advancedBuild = new QPushButton(buildWidget);
    m_advancedBuild->setObjectName(QStringLiteral("advancedBuildButton"));
    m_advancedBuild->setCheckable(true);
    buttons->addWidget(m_advancedBuild);
    const auto showOptions = [this, buildLayout](bool expanded) {
        m_buildFormScroll->setVisible(expanded);
        // Apply the measured directory rows before the dock requests space for all settings.
        if (expanded) buildLayout->activate();
        else m_buildFormScroll->verticalScrollBar()->setValue(0);
    };
    connect(m_advancedBuild, &QPushButton::toggled, this, showOptions);
    showOptions(false);
    m_exportTargetEdit->parentWidget()->installEventFilter(this);
    buildLayout->addLayout(buttons);
    m_buildLog = new QPlainTextEdit(buildWidget);
    m_buildLog->setObjectName(QStringLiteral("buildLog"));
    m_buildLog->setReadOnly(true);
    m_buildLog->setFont(EditorTheme::codeFont());
    m_buildLog->setMinimumHeight(m_buildLog->fontMetrics().lineSpacing() * 3 + EditorTheme::SpaceMedium);
    m_buildLog->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));
    m_buildLog->setMaximumBlockCount(10000);
    m_logHighlight = new EditorChrome::LogHighlight(m_buildLog->document());
    // Keep the directory rows and the log visible together on short screens.
    auto *outputRow = new QHBoxLayout;
    outputRow->addWidget(m_buildFormScroll, 2);
    outputRow->addWidget(m_buildLog, 1);
    buildLayout->addLayout(outputRow);
    m_buildDock->setWidget(buildWidget);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    m_buildDock->hide();

    // The standalone workspace can still be built before opening a blueprint.
    m_blueprintToolbar->hide();
    connect(m_buildDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (!m_v2Mode) m_blueprintToolbar->setVisible(visible);
    });
    m_buildDockAction = m_buildDock->toggleViewAction();
    m_buildDockAction->setObjectName(QStringLiteral("buildExportDockAction"));
    m_viewMenu->addAction(m_buildDockAction);
    m_blueprintToolbar->addSeparator();
    m_blueprintToolbar->addAction(m_buildDockAction);
    using EditorTheme::Icon;
    using EditorChrome::tool;
    tool(m_blueprintToolbar, m_newV2Action, Icon::New);
    tool(m_blueprintToolbar, m_openV2Action, Icon::Open);
    tool(m_blueprintToolbar, m_saveProjectAction, Icon::Save);
    tool(m_blueprintToolbar, m_menuUndoAction, Icon::Undo);
    tool(m_blueprintToolbar, m_menuRedoAction, Icon::Redo);
    tool(m_blueprintToolbar, m_checkAction, Icon::Check, true);
    tool(m_blueprintToolbar, m_planAction, Icon::Generate, true);
    tool(m_blueprintToolbar, m_reviewCompute, Icon::Review, true);
    tool(m_blueprintToolbar, m_reviewResult, Icon::Review, true);
    tool(m_blueprintToolbar, m_generateAction, Icon::Generate);
    tool(m_blueprintToolbar, m_cancelGenerationAction, Icon::Stop);
    tool(m_blueprintToolbar, m_resumeReviewAction, Icon::History);
    tool(m_blueprintToolbar, m_toolbarBuildAction, Icon::Build, true);
    tool(m_blueprintToolbar, m_runAction, Icon::Run, true);
    tool(m_blueprintToolbar, m_stopAction, Icon::Stop, true);
    tool(m_blueprintToolbar, m_toolbarExportAction, Icon::Export, true);
    tool(m_blueprintToolbar, m_buildDockAction, Icon::Settings);
    m_recentMenu->setIcon(EditorTheme::icon(Icon::History));
    m_saveProjectAsAction->setIcon(EditorTheme::icon(Icon::SaveAs));
    m_buildProjectButton->setIcon(EditorTheme::icon(Icon::Build, true));
    m_exportProjectButton->setIcon(EditorTheme::icon(Icon::Export));
    m_advancedBuild->setIcon(EditorTheme::icon(Icon::Settings));
    m_workspaceDock = new QDockWidget(tr("Workspace Editor"), this);
    m_workspaceDock->setObjectName(QStringLiteral("workspaceEditorDock"));
    m_workspaceBrowser = new WorkspaceBrowserWidget(m_workspaceDock);
    m_beforeWorkspaceChange = [this](const QString &workspace, const QString &name, QString *error) {
        return snapshotProject(workspace, name, error);
    };
    m_workspaceDock->setWidget(m_workspaceBrowser);
    m_workspaceDock->installEventFilter(this);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    m_workspaceDockAction = m_viewMenu->addAction(tr("Workspace Editor"));
    m_workspaceDockAction->setObjectName(QStringLiteral("workspaceEditorAction"));
    m_workspaceDockAction->setCheckable(true);
    connect(m_workspaceDockAction, &QAction::triggered, this, [this](bool visible) {
        if (visible) {
            if (!m_workspaceBrowser->setWorkspacePath(m_workspacePathEdit->text())) {
                m_workspaceDockAction->setChecked(false);
                return;
            }
            if (!m_workspaceBrowser->refresh()) {
                m_workspaceDockAction->setChecked(false);
                return;
            }
            m_workspaceDock->show();
        } else {
            if (!m_workspaceBrowser->requestCanDiscardChanges()) {
                m_workspaceDockAction->setChecked(true);
                return;
            }
            m_workspaceDock->hide();
        }
    });
    connect(m_workspaceDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        m_workspaceDockAction->setChecked(visible);
    });
    for (QWidget *control : {static_cast<QWidget *>(m_buildProjectButton),
                             static_cast<QWidget *>(m_browseWorkspaceButton),
                             m_blueprintToolbar->widgetForAction(m_toolbarBuildAction),
                             static_cast<QWidget *>(m_exportProjectButton),
                             m_blueprintToolbar->widgetForAction(m_toolbarExportAction)}) {
        if (control) control->installEventFilter(this);
    }
    installEventFilter(this);
    connect(m_workspacePathEdit, &QLineEdit::editingFinished, this, [this] {
        QWidget *focused = QApplication::focusWidget();
        const bool focusedOperation = focused == m_buildProjectButton
            || focused == m_browseWorkspaceButton
            || focused == m_blueprintToolbar->widgetForAction(m_toolbarBuildAction)
            || focused == m_exportProjectButton
            || focused == m_blueprintToolbar->widgetForAction(m_toolbarExportAction);
        if (m_workspaceOperationMousePressPending || m_workspaceOperationPreflightActive
            || (focusedOperation && (QApplication::mouseButtons() & Qt::LeftButton))) {
            m_deferredWorkspaceEdit = true;
            return;
        }
        applyWorkspacePathEdit();
    });
    m_viewMenu->addSeparator();
    m_resetLayoutAction = m_viewMenu->addAction(tr("Reset Layout"));
    m_resetLayoutAction->setObjectName(QStringLiteral("resetLayoutAction"));

    m_buildService = new BuildService(this);
    m_runtime = new RuntimeLauncher(this);
    for (auto *field : {m_workspacePathEdit, m_buildDirectoryEdit, m_generatorEdit, m_qtPrefixEdit, m_cmakeExecutableEdit, m_configureArgumentsEdit})
        connect(field, &QLineEdit::textChanged, this, [this] {
            const bool hadBuild = !m_runtime->executablePath().isEmpty() || !m_runtime->unavailableReason().isEmpty();
            invalidateBuild();
            if (hadBuild) updateGenerationUi();
        });
    connect(m_runAction, &QAction::triggered, this, &MainWindow::runApplication);
    connect(m_stopAction, &QAction::triggered, m_runtime, &RuntimeLauncher::stop);
    connect(m_runtime, &RuntimeLauncher::standardOutput, this, &MainWindow::appendBuildLog);
    connect(m_runtime, &RuntimeLauncher::standardError, this, &MainWindow::appendBuildLog);
    connect(m_runtime, &RuntimeLauncher::finished, this,
            [this](int code, bool crashed, bool stopped, const QString &error) {
        if (!error.isEmpty()) appendBuildLog(error + '\n');
        else if (stopped) appendBuildLog(tr("Application stopped.\n"));
        else if (crashed) appendBuildLog(tr("Application crashed.\n"));
        else appendBuildLog(tr("Application exited with code %1.\n").arg(code));
        updateModePermissions();
    });
    m_generationController = factory ? new GenerationController(std::move(factory), this)
                                     : new GenerationController(this);
    connect(m_generateAction, &QAction::triggered, this, &MainWindow::startGeneration);
    connect(m_cancelGenerationAction, &QAction::triggered,
            this, &MainWindow::cancelGeneration);
    connect(m_resumeReviewAction, &QAction::triggered, this, [this] { resumeReview(); });
    connect(m_generationController, &GenerationController::stateChanged,
            this, [this](GenerationController::State state) {
        if (state == GenerationController::State::Failed || state == GenerationController::State::Cancelled)
            m_plan.reset();
        if (m_reviewRegenerating) {
            if (state == GenerationController::State::Failed) {
                m_reviewRegenerating = false;
                if (m_reviewDialog) {
                    m_reviewDialog->handleRegenerationFailed(m_generationController->errorMessage());
                }
            } else if (state == GenerationController::State::Cancelled) {
                m_reviewRegenerating = false;
                if (m_reviewDialog) {
                    m_reviewDialog->handleRegenerationCancelled();
                }
            } else if (state == GenerationController::State::Idle) {
                m_reviewRegenerating = false;
            }
        } else if (m_v2Mode && state != GenerationController::State::Generating
                   && state != GenerationController::State::Success) {
            m_v2ActiveGeneration.reset();
            updateV2BlueprintWatcher();
        }
        updateGenerationUi();
        showValidationDiagnostics();
    });
    connect(m_generationController, &GenerationController::candidateReady, this,
            [this](const CandidateBatch &batch) {
        if (!m_v2Mode || !m_v2ActiveGeneration || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
            return;
        }
        const auto session = *m_v2ActiveGeneration;
        m_v2ActiveGeneration.reset();
        QString invalidReason;
        if (normalizedProjectDirectory(batch.workspace) != session.workspace) {
            invalidReason = tr("Blueprint generation context became stale before review.");
        } else {
            verifyV2SessionContext(session, &invalidReason, /*invalidateOnFailure=*/false);
        }
        if (!invalidReason.isEmpty()) {
            invalidateV2GenerationContext(invalidReason, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        QString reviewError;
        auto reviewSession = ReviewStore::openInitial(
            batch.workspace, batch.generationId, batch.result,
            v2ReviewSourceIdentity(session.sourceSha256, session.documentSha256,
                                   session.coreIrSha256, session.unitIrSha256),
            &reviewError);
        if (!reviewSession) {
            m_plan.reset();
            const QString message = tr("Cannot open review session: %1").arg(reviewError);
            m_v2LastGenerationError = message;
            statusBar()->showMessage(message);
            if (m_v2View) {
                m_v2View->setOperationStatus(message);
            }
            updateV2BlueprintWatcher();
            updateGenerationUi();
            return;
        }
        openReviewDialog(m_generationSnapshot, batch.workspace, batch.mode,
                         std::move(*reviewSession), session);
    });
    connect(m_generationController, &GenerationController::candidateRegenerated, this,
            [this](const CandidateBatch &batch) {
        const bool wasRegenerating = m_reviewRegenerating;
        m_reviewRegenerating = false;
        if (!wasRegenerating || !m_reviewDialog) {
            updateGenerationUi();
            return;
        }
        if (!m_v2Mode || !m_v2ReviewContext || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
            updateGenerationUi();
            return;
        }
        QString invalidReason;
        if (normalizedProjectDirectory(batch.workspace) != m_v2ReviewContext->workspace) {
            invalidReason = tr("Blueprint generation context became stale before review.");
        } else {
            verifyV2SessionContext(*m_v2ReviewContext, &invalidReason, /*invalidateOnFailure=*/false);
        }
        if (!invalidReason.isEmpty()) {
            invalidateV2GenerationContext(invalidReason, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            if (m_reviewDialog && m_reviewDialog->isRegenerating()) {
                m_reviewDialog->handleRegenerationFailed(invalidReason);
            }
            return;
        }
        m_reviewDialog->handleRegenerationSucceeded(batch);
        updateGenerationUi();
    });
    connect(m_workspacePathEdit, &QLineEdit::textChanged,
            this, &MainWindow::invalidateGenerationContext);
    connect(m_englishLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("en")); });
    connect(m_chineseLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("zh_CN")); });
    connect(m_aiSettingsAction, &QAction::triggered, this, [this] {
        if (!m_v2Operation.isEmpty() || isOfflineContext(m_workspacePathEdit->text())) return;
        AiSettingsDialog dialog(this);
        dialog.exec();
    });
    connect(m_buildProjectButton, &QPushButton::clicked, this, [this] { startBuild(); });
    connect(m_exportProjectButton, &QPushButton::clicked, this, [this] { exportProject(); });
    connect(m_toolbarBuildAction, &QAction::triggered, this, [this] { startBuild(); });
    connect(m_toolbarExportAction, &QAction::triggered, this, [this] { exportProject(); });
    connect(m_resetLayoutAction, &QAction::triggered, this, [this] { resetWindowLayout(); });
    connect(m_buildService, &BuildService::standardOutput, this,
            [this](BuildStage, const QString &text) { appendBuildLog(text); });
    connect(m_buildService, &BuildService::standardError, this,
            [this](BuildStage stage, const QString &text) {
                appendBuildLog(QStringLiteral("[%1 stderr]\n%2").arg(buildStageName(stage), text));
            });
    connect(m_buildService, &BuildService::stageFinished, this,
            [this](BuildStage stage, int exitCode) {
                appendBuildLog(tr("[%1] exit code %2\n").arg(buildStageName(stage)).arg(exitCode));
            });
    connect(m_buildService, &BuildService::finished, this, [this](const BuildResult &result) {
        if (m_pendingBuild && result.success) {
            QString error;
            if (!m_runtime->recordBuild(*m_pendingBuild, result, &error))
                appendBuildLog(tr("Run unavailable: %1\n").arg(error));
        }
        m_pendingBuild.reset();
        updateModePermissions();
        m_openBuildFolder->setVisible(result.success && !m_lastBuildDirectory.isEmpty());
        if (result.success)
            appendBuildLog(tr("Build finished successfully.\n"));
        else
            reportBuildFailure(result);
    });
    const QString savedLanguage = QSettings().value(QStringLiteral("ui/language"),
                                                     QStringLiteral("en")).toString();
    if (!applyLanguage(savedLanguage, false)) {
        applyLanguage(QStringLiteral("en"), false);
    }

    const QString savedTheme = QSettings().value(QStringLiteral("ui/theme"),
                                                 QStringLiteral("light")).toString();
    const EditorTheme::Theme restoredTheme = savedTheme == QStringLiteral("dark")
                                                 ? EditorTheme::Theme::Dark
                                                 : EditorTheme::Theme::Light;
    applyTheme(restoredTheme, false);
    m_v2View->clearDocument();
    updateModePermissions();
    updateProjectTitle();
}

MainWindow::~MainWindow()
{
    QObject::disconnect(m_runtime, nullptr, this, nullptr);
    clearV2BlueprintWatcher();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    if (m_reviewDialog)
        QObject::disconnect(m_reviewDialog, nullptr, this, nullptr);
    QObject::disconnect(m_generationController, nullptr, this, nullptr);
    qApp->removeTranslator(&m_translator);
}

namespace {
QString projectHint(const QString &code, const QString &secondary = {})
{
    if (code.contains("NODE_COUNT"))
        return MainWindow::tr("Keep one Start and one End node, connect the steps and press F5.");
    if (code.contains("CONTROL_FLOW"))
        return MainWindow::tr("Connect all steps in order without branches or loops, then press F5.");
    if (code.startsWith("QT_UI_PAGE"))
        return MainWindow::tr("Keep one page and connect it directly before the End node, then press F5.");
    if (code.contains("QT_DATA"))
        return MainWindow::tr("Connect the input to a matching output of the previous step. If it has none, put a logic module in between.");
    if (code == "EDGE_KIND")
        return MainWindow::tr("Connect execution ports to execution ports and data ports to data ports.");
    if (code == "EDGE_TYPE")
        return MainWindow::tr("These ports carry different types of data. Connect ports of the same type.");
    if (code == "PORT_CARDINALITY")
        return MainWindow::tr("This port has as many connections as it allows. Delete one before adding another.");
    if (code.startsWith("PLUGIN_") || code == "TARGET_UNKNOWN" || code == "NODE_DEFINITION_UNKNOWN")
        return MainWindow::tr("The node library does not match this project. Open the project again with the library it was created with.");
    if (code == "IO_ERROR")
        return MainWindow::tr("Check the free disk space and folder permissions, close other programs that use the project file, then retry.");
    if (code == "PATH_UNSAFE")
        return MainWindow::tr("Use an ordinary folder on a local drive, without links or junctions.");
    if (code == "ENCODING_INVALID")
        return MainWindow::tr("Convert the project file to UTF-8 without a byte order mark, then open it again.");
    if (code == "EXISTING_REJECTED")
        return MainWindow::tr("The project file is damaged or is not a supported blueprint. Restore a backup, then open it again.");
    if (code.contains("PROPERT"))
        return MainWindow::tr("Check the property value and type in Edit properties.");
    if (code.contains("CONFLICT"))
        return MainWindow::tr("The project changed on disk. Save a copy before reopening it.");
    if (code.contains("DIRECTORY"))
        return MainWindow::tr("Choose an empty, writable project directory.");
    if (code.contains("DUPLICATE"))
        return MainWindow::tr("Fix duplicate identifiers in the project file or restore a backup.");
    if (code.contains("COMPILE_"))
        return MainWindow::tr("Check the editor installation and press F5 to retry.");
    if (!secondary.isEmpty())
        return projectHint(secondary);
    return MainWindow::tr("Check the project file, node properties and connections, then retry.");
}

// A misplaced page also leaves its inputs unconnected. Name the cause, not the consequence.
QString checkFailureCode(const QJsonObject &result)
{
    for (const auto &value : result["diagnostics"].toArray()) {
        const auto code = value.toObject()["code"].toString();
        if (code.startsWith("QT_UI_PAGE")) return code;
    }
    return result["code"].toString();
}

QString v2FailureDetail(const QJsonObject &reply, const QString &error, bool technical = false)
{
    const auto result = reply["result"].toObject();
    const auto diagnostics = result["diagnostics"].toArray();
    QString text = error;
    if (!technical && (result.contains("code") || !diagnostics.isEmpty())) {
        const auto first = diagnostics.isEmpty() ? QJsonObject{} : diagnostics.first().toObject();
        text = projectHint(result["code"].toString(), first["code"].toString());
    } else {
        if (result.contains("code"))
            text += "\n" + result["code"].toString() + ": " + result["message"].toString();
        for (const auto &value : diagnostics) {
            const auto d = value.toObject();
            text += "\n" + d["path"].toString() + " " + d["code"].toString() + ": " + d["message"].toString();
        }
    }
    if (result["cleanupFailed"].toBool())
        text += "\n" + MainWindow::tr("Cleanup failed; inspect retained staging file: %1").arg(result["retainedTempPath"].toString());
    return text.trimmed();
}
struct SingleV2UnitInfo {
    QString unitId;
    QString targetId;
};
SingleV2UnitInfo singleV2UnitInfo(const QJsonObject &readResult) {
    const QJsonArray units = readResult.value(QStringLiteral("document")).toObject()
                                 .value(QStringLiteral("units")).toArray();
    if (units.size() != 1)
        return {};
    const QJsonObject unit = units.at(0).toObject();
    return {unit.value(QStringLiteral("id")).toString(),
            unit.value(QStringLiteral("targetId")).toString()};
}
QString singleV2UnitId(const QJsonObject &readResult) {
    return singleV2UnitInfo(readResult).unitId;
}
QJsonArray filterV2CatalogNodesForTarget(const QJsonArray &nodes, const QString &targetId) {
    if (targetId.isEmpty())
        return {};
    QJsonArray filtered;
    for (const QJsonValue &entry : nodes) {
        const QJsonObject node = entry.toObject();
        const QJsonArray targets = node.value(QStringLiteral("supportedTargets")).toArray();
        for (const QJsonValue &supported : targets) {
            if (supported.toString() == targetId) {
                filtered.append(node);
                break;
            }
        }
    }
    return filtered;
}
}
bool MainWindow::isV2WriteInFlight() const {
    return m_v2Operation == QLatin1String("save")
        || m_v2Operation == QLatin1String("save-as")
        || m_v2Operation == QLatin1String("create");
}
void MainWindow::cancelV2Load() {
    if (isV2WriteInFlight()) return;
    ++m_v2LoadSerial;
    m_pendingExample = {};
    m_pendingV2Directory.clear();
    m_pendingV2SaveSourceText.clear();
    m_pendingV2SaveExpectedSha256.clear();
    m_pendingV2SaveAsDirectory.clear();
    m_pendingV2SaveAsSourceText.clear();
    m_pendingV2SaveAsExpectedSha256.clear();
    m_v2PendingPreview = {};
    m_v2Operation.clear();
    if (m_v2Reader) m_v2Reader->cancel();
}
void MainWindow::cancelV2Compile() {
    ++m_v2CompileSerial;
    m_v2PendingCompile.reset();
    if (m_v2Compiler) m_v2Compiler->cancel();
}
void MainWindow::cancelV2Catalog() {
    ++m_v2CatalogSerial;
    m_v2PendingCatalog.reset();
    if (m_v2CatalogReader) m_v2CatalogReader->cancel();
}
void MainWindow::startV2Catalog() {
    if (!m_v2Mode || !m_v2CatalogReader)
        return;
    cancelV2Catalog();
    const SingleV2UnitInfo unit = singleV2UnitInfo(m_v2Accepted.value(QStringLiteral("readResult")).toObject());
    if (unit.unitId.isEmpty() || unit.targetId.isEmpty()) {
        m_v2CatalogNodes = {};
        if (m_v2View) m_v2View->setEditorCatalog({}, {});
        return;
    }
    PendingV2Catalog pending;
    pending.catalogSerial = ++m_v2CatalogSerial;
    pending.projectEpoch = m_projectEpoch;
    pending.documentEpoch = m_v2DocumentEpoch;
    pending.directory = m_v2Directory;
    pending.unitId = unit.unitId;
    pending.targetId = unit.targetId;
    pending.registry = m_v2Registry;
    m_v2PendingCatalog = pending;
    m_v2CatalogReader->catalog(pending.registry);
}
void MainWindow::finishV2Catalog(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto pending = std::move(m_v2PendingCatalog);
    m_v2PendingCatalog.reset();
    if (!pending)
        return;
    const SingleV2UnitInfo currentUnit = singleV2UnitInfo(m_v2Accepted.value(QStringLiteral("readResult")).toObject());
    if (!m_v2Mode
        || pending->catalogSerial != m_v2CatalogSerial
        || pending->projectEpoch != m_projectEpoch
        || pending->documentEpoch != m_v2DocumentEpoch
        || pending->directory != m_v2Directory
        || pending->registry != m_v2Registry
        || pending->unitId != currentUnit.unitId
        || pending->targetId != currentUnit.targetId) {
        return;
    }
    if (error.isEmpty() && outcome == BlueprintV2TransportOutcome::Reply) {
        const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
        if (result.value(QStringLiteral("status")).toString() == QLatin1String("catalog")
            && result.value(QStringLiteral("nodes")).isArray()
            && !currentUnit.unitId.isEmpty() && !currentUnit.targetId.isEmpty()) {
            m_v2CatalogNodes = filterV2CatalogNodesForTarget(
                result.value(QStringLiteral("nodes")).toArray(), currentUnit.targetId);
            if (m_v2View) m_v2View->setEditorCatalog(m_v2CatalogNodes, currentUnit.unitId);
            emit v2CatalogFinished(true);
            return;
        }
    }
    m_v2CatalogNodes = {};
    if (m_v2View) m_v2View->setEditorCatalog({}, currentUnit.unitId);
    emit v2CatalogFinished(false);
}
bool MainWindow::canUndoV2() const {
    return m_v2Mode
        && m_v2Baseline.value(QStringLiteral("writable")).toBool()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && m_v2History.canUndo();
}
bool MainWindow::canRedoV2() const {
    return m_v2Mode
        && m_v2Baseline.value(QStringLiteral("writable")).toBool()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && m_v2History.canRedo();
}
QString MainWindow::v2AcceptedSourceText() const {
    if (!m_v2Mode)
        return {};
    return m_v2Accepted.value(QStringLiteral("readResult")).toObject()
        .value(QStringLiteral("sourceText")).toString();
}
void MainWindow::applyV2HistoryState(const QJsonObject &reply, const QJsonArray &edits) {
    m_v2Accepted = reply;
    m_v2Edits = edits;
    m_v2EditorError.clear();
    invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    {
        const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
        if (m_v2View) {
            m_v2View->setReply(reply.value(QStringLiteral("readResult")).toObject());
            m_v2View->setOperationStatus({});
        }
    }
    updateModePermissions();
    updateProjectTitle();
    if (m_v2Mode && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && !m_v2Dialog && m_v2CompileState == V2CompileState::None) {
        startV2Compile(V2CompileTrigger::LoadOrRestore);
    }
}
void MainWindow::undoV2() {
    if (!canUndoV2())
        return;
    ++m_v2InteractionEpoch;
    const auto snapshot = m_v2History.undo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::redoV2() {
    if (!canRedoV2())
        return;
    ++m_v2InteractionEpoch;
    const auto snapshot = m_v2History.redo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::requestV2TopologyEdits(const QJsonArray &edits) {
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
        || !m_v2Baseline.value(QStringLiteral("writable")).toBool() || edits.isEmpty()) {
        return;
    }
    if (singleV2UnitId(m_v2Accepted.value(QStringLiteral("readResult")).toObject()).isEmpty()) {
        m_v2EditorError = tr("Topology editing is only supported for single-unit blueprint projects.");
        statusBar()->showMessage(m_v2EditorError);
        if (m_v2View) m_v2View->setOperationStatus(m_v2EditorError);
        updateModePermissions();
        emit v2PreviewFinished(false);
        return;
    }
    ++m_v2InteractionEpoch;
    const QJsonArray candidate = BlueprintV2History::appendEdits(
        m_v2Edits, edits, m_v2Baseline.value(QStringLiteral("editTargets")).toObject());
    m_v2PendingPreview = {V2PreviewSource::Topology, candidate};
    m_v2Operation = QStringLiteral("preview");
    updateModePermissions();
    m_v2Reader->preview(m_v2BaselineSourceText, candidate, m_v2Registry);
}
bool MainWindow::isOfflineContext(const QString &workspace) const
{
    return m_offlineProject || EditorExample::isOfflineDirectory(workspace);
}

bool MainWindow::isV2GenerationAvailable() const {
    return canUseV2BuildExport() && !isOfflineContext(m_workspacePathEdit->text());
}
bool MainWindow::canUseV2BuildExport() const {
    return m_v2Mode
        && m_v2CompileState == V2CompileState::Compiled
        && m_v2CompileContext.has_value()
        && m_v2CompileContext->projectEpoch == m_projectEpoch
        && m_v2CompileContext->documentEpoch == m_v2DocumentEpoch
        && m_v2CompileContext->semanticEpoch == m_v2SemanticEpoch
        && m_v2CompileContext->directory == m_v2Directory
        && m_v2CompileContext->sourceText == m_v2BaselineSourceText
        && m_v2CompileContext->sourceSha256 == m_v2BaselineSha256
        && m_v2CompileContext->documentSha256 == m_v2BaselineSha256
        && m_v2CompileContext->registry == m_v2Registry
        && !isV2SemanticModified()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty();
}
void MainWindow::recompileV2Project() {
    if (!m_v2Mode || isV2SemanticModified() || m_v2Uncertain || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return;
    }
    startV2Compile();
}
QString MainWindow::compileHint() const
{
    if (m_v2CompileErrorCode.isEmpty() || m_v2CompileErrorCode == "SOURCE_CHANGED")
        return m_v2CompileError;
    return projectHint(m_v2CompileErrorCode);
}

void MainWindow::showCheckStatus(const QString &message, bool guidance)
{
    // A disk conflict still matters after editing the in-memory blueprint.
    m_v2CheckMessage = m_v2CompileErrorCode == QLatin1String("SOURCE_CHANGED") ? QString() : message;
    m_v2CheckGuidance = guidance;
    statusBar()->showMessage(message);
    if (!guidance) m_v2View->setOperationStatus(message);
}

void MainWindow::startV2Compile(V2CompileTrigger trigger, std::function<void()> prepareExample) {
    if (!m_v2Mode || isV2SemanticModified() || m_v2Uncertain || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return;
    }
    cancelV2Compile();
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2View->setFailureDetail({});

    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, &diskError)) {
        m_v2CompileState = V2CompileState::Failed;
        m_v2CompileErrorCode = QStringLiteral("SOURCE_CHANGED");
        m_v2CompileError = diskError;
        updateModePermissions();
        showCheckStatus(tr("Check failed: %1").arg(diskError.left(240)));
        const quint64 serial = m_v2CompileSerial;
        const quint64 epoch = m_projectEpoch;
        QTimer::singleShot(0, this, [this, serial, epoch] {
            if (m_v2Mode && m_projectEpoch == epoch && m_v2CompileSerial == serial)
                emit v2CompileFinished(false);
        });
        return;
    }

    PendingV2Compile pending;
    pending.prepareExample = std::move(prepareExample);
    pending.trigger = trigger;
    if (trigger == V2CompileTrigger::UserCheck) showCheckStatus(tr("Checking generation capability…"));
    pending.compileSerial = ++m_v2CompileSerial;
    pending.projectEpoch = m_projectEpoch;
    pending.documentEpoch = m_v2DocumentEpoch;
    pending.semanticEpoch = m_v2SemanticEpoch;
    pending.directory = m_v2Directory;
    pending.canonicalDirectory = m_v2CanonicalDirectory;
    pending.sourceText = m_v2BaselineSourceText;
    pending.expectedSha256 = m_v2BaselineSha256;
    pending.registry = m_v2Registry;
    m_v2PendingCompile = pending;
    m_v2CompileState = V2CompileState::Compiling;
    updateModePermissions();
    m_v2Compiler->compile(pending.sourceText, pending.expectedSha256, pending.registry);
}
void MainWindow::finishV2Compile(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto pending = std::move(m_v2PendingCompile);
    m_v2PendingCompile.reset();
    if (!pending)
        return;
    if (!m_v2Mode
        || pending->compileSerial != m_v2CompileSerial
        || pending->projectEpoch != m_projectEpoch
        || pending->documentEpoch != m_v2DocumentEpoch
        || pending->semanticEpoch != m_v2SemanticEpoch
        || pending->directory != m_v2Directory
        || pending->sourceText != m_v2BaselineSourceText
        || pending->expectedSha256 != m_v2BaselineSha256
        || pending->registry != m_v2Registry
        || isV2SemanticModified()
        || m_v2Uncertain) {
        return;
    }

    const auto failCompile = [this, restoring = pending->trigger == V2CompileTrigger::LoadOrRestore](const QString &code, const QString &detail) {
        m_v2CompileContext.reset();
        m_v2ActiveGeneration.reset();
        m_v2ReviewContext.reset();
        clearV2BlueprintWatcher();
        if (m_reviewDialog) {
            m_reviewDialog->invalidateContext();
        }
        if (m_generationController->state() == GenerationController::State::Generating
            || m_generationController->state() == GenerationController::State::Success) {
            m_generationController->invalidateContext(BlueprintDocument{}, QString());
        }
        m_v2CompileState = V2CompileState::Failed;
        m_v2CompileErrorCode = code;
        m_v2CompileError = detail;
        m_v2View->setFailureDetail(detail);
        updateModePermissions();
        // An empty canvas is expected while starting a project. Keep the
        // failed check for generation gating and report it on an explicit F5.
        const auto nodes = m_v2Accepted.value("readResult").toObject().value("nodes");
        const bool emptyDraft = restoring && code.contains("NODE_COUNT")
            && nodes.isArray() && nodes.toArray().isEmpty() && m_v2Baseline["writable"].toBool();
        const auto hint = code.isEmpty() ? projectHint({}) : compileHint();
        showCheckStatus(emptyDraft ? hint : tr("Check failed: %1").arg(hint), emptyDraft);
        emit v2CompileFinished(false);
    };

    if (!error.isEmpty() || outcome != BlueprintV2TransportOutcome::Reply) {
        failCompile(QStringLiteral("COMPILE_TRANSPORT_FAILED"), error);
        return;
    }
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (reply.value(QStringLiteral("canGenerate")) != true
        || result.value(QStringLiteral("status")).toString() != QLatin1String("compiled")) {
        const auto diagnostics = result.value(QStringLiteral("diagnostics")).toArray();
        m_v2CompileDiagnostic = diagnostics.isEmpty() ? QJsonObject{} : diagnostics.first().toObject();
        failCompile(checkFailureCode(result), v2FailureDetail(reply, error, true));
        return;
    }

    QString parseError;
    auto plan = BlueprintV2Runtime::parseCompileReply(reply, pending->expectedSha256, &parseError);
    if (!plan || plan->documentSha256 != pending->expectedSha256) {
        failCompile(QStringLiteral("COMPILE_BRIDGE_REJECTED"),
                    parseError.isEmpty()
                        ? tr("Compile response did not match the expected Blueprint snapshot.")
                        : parseError);
        return;
    }

    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(pending->directory, pending->sourceText, pending->expectedSha256, &diskError)) {
        failCompile(QStringLiteral("SOURCE_CHANGED"), diskError);
        return;
    }

    V2CompileContext context;
    context.projectEpoch = pending->projectEpoch;
    context.documentEpoch = pending->documentEpoch;
    context.semanticEpoch = pending->semanticEpoch;
    context.directory = pending->directory;
    context.canonicalDirectory = pending->canonicalDirectory;
    context.sourceText = pending->sourceText;
    context.sourceSha256 = pending->expectedSha256;
    context.registry = pending->registry;
    context.targetIR = result.value(QStringLiteral("targetIR")).toObject();
    context.document = std::move(plan->document);
    context.documentSha256 = std::move(plan->documentSha256);
    context.coreIrSha256 = std::move(plan->coreIrSha256);
    context.unitIrSha256 = std::move(plan->unitIrSha256);
    m_v2CompileContext = std::move(context);
    m_v2CompileState = V2CompileState::Compiled;
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    updateModePermissions();
    if (pending->trigger == V2CompileTrigger::UserCheck) showCheckStatus(tr("Check passed. The blueprint is ready for generation."));
    if (pending->prepareExample) pending->prepareExample();
    emit v2CompileFinished(true);
}
void MainWindow::setV2ReaderConfiguration(const QString &node, const QString &entry, int timeout) {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview")) return;
    cancelV2Load();
    cancelV2Catalog();
    cancelV2Compile();
    if (m_v2Mode) {
        invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    }
    m_v2NodeExecutable = node;
    m_v2ReaderEntry = entry;
    m_v2TimeoutMs = timeout;
    m_v2Reader->setConfiguration(node, entry, timeout);
    if (m_v2Compiler) m_v2Compiler->setConfiguration(node, entry, timeout);
    if (m_v2CatalogReader) m_v2CatalogReader->setConfiguration(node, entry, timeout);
}
void MainWindow::finishV2Operation(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto operation = m_v2Operation;
    m_v2Operation.clear();
    // Only this load's initial compile can prepare reviews. A failed load drops the callback.
    PendingExample example;
    if (operation == QLatin1String("load")) std::swap(example, m_pendingExample);
    // Verify before any transition prompt can discard the current draft.
    if ((operation == "load" || operation == "create") && error.isEmpty()
        && reply["result"].toObject()["status"] == "loaded"
        && reply["result"].toObject()["sha256"].toString()
            != WorkspaceIo::sha256(reply["readResult"].toObject()["sourceText"].toString().toUtf8())) {
        m_pendingV2Directory.clear();
        m_finishCreateTransition = {};
        statusBar()->showMessage(tr("Loaded Blueprint hash does not match source text."));
        updateModePermissions();
        if (operation == "create") emit v2CreateFinished(false);
        else emit v2LoadFinished(false);
        return;
    }
    if (operation == QLatin1String("load")) {
        statusBar()->clearMessage();
        updateModePermissions();
        if (m_pendingV2Directory.isEmpty()) return;
        const auto directory = m_pendingV2Directory;
        const auto registry = m_pendingV2Registry;
        m_pendingV2Directory.clear();
        if (!error.isEmpty() || reply["readResult"].toObject()["status"] != "read") {
            statusBar()->showMessage(tr("Cannot open project: %1").arg(v2FailureDetail(reply,error)));
            emit v2LoadFinished(false);
            return;
        }
        if (m_buildService->isRunning()) { emit v2LoadFinished(false); return; }
        const auto reloadTarget = [this, directory, registry, example] {
            // A save continuation reloads the same target, including its one-time seed.
            m_pendingExample = example;
            m_pendingV2Directory = directory;
            m_pendingV2Registry = registry;
            m_v2Operation = QStringLiteral("load");
            updateModePermissions();
            statusBar()->showMessage(tr("Opening project…"));
            m_v2Reader->load(directory,registry);
        };
        const bool confirmedExample = example.prepareReviews && m_exampleConfirmedInteraction == m_v2InteractionEpoch;
        if (m_v2Mode && !confirmedExample && !confirmV2Transition(reloadTarget)) { emit v2LoadFinished(false); return; }
        if (example.discardSource) example.discardSource();
        acceptV2Load(reply, directory, registry, false, std::move(example.prepareReviews));
        return;
    }
    if (operation == QLatin1String("create")) {
        const auto directory = m_pendingV2Directory;
        const auto registry = m_pendingV2Registry;
        m_pendingV2Directory.clear();
        const auto result = reply.value(QStringLiteral("result")).toObject();
        const bool success = !directory.isEmpty()
            && error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result.value(QStringLiteral("status")).toString() != QLatin1String("failed")
            && reply.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("read")
            && reply.value(QStringLiteral("writable")).toBool()
            && !m_buildService->isRunning();
        if (success && m_newPaths && m_newPaths->blueprint() == directory)
            m_newPaths->commit();
        const auto finishTransition = std::move(m_finishCreateTransition);
        if (success && (!finishTransition || !finishTransition())) {
            statusBar()->showMessage(tr("Project created, but the current draft changed. Open the new project separately."));
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        if (!success) {
            const QString msg = tr("Cannot create project: %1").arg(v2FailureDetail(reply, error));
            statusBar()->showMessage(msg);
            if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(msg);
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        const QPointer<MainWindow> guard(this);
        m_outputProjectKey.clear();
        acceptV2Load(reply, directory, registry, /*alreadyConfirmed=*/true);
        if (guard) emit v2CreateFinished(true);
        return;
    }
    if (operation == QLatin1String("preview")) {
        const PendingV2Preview pending = std::move(m_v2PendingPreview);
        m_v2PendingPreview = {};
        const bool success = error.isEmpty() && reply["result"].toObject()["status"] == "prepared";
        if (success) {
            m_v2History.push(reply, pending.candidateEdits);
            m_v2Accepted = reply;
            m_v2Edits = pending.candidateEdits;
            m_v2EditorError.clear();
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(reply["readResult"].toObject());
                if (pending.source == V2PreviewSource::Topology) {
                    m_v2View->setOperationStatus({});
                }
            }
            updateProjectTitle();
            if (pending.source == V2PreviewSource::EditDialog && m_v2Dialog) m_v2Dialog->accept();
        } else {
            const QString detail = v2FailureDetail(reply, error);
            if (m_v2View) m_v2View->setFailureDetail(v2FailureDetail(reply, error, true));
            if (pending.source == V2PreviewSource::EditDialog && m_v2Dialog) {
                m_v2Dialog->showError(tr("Preview rejected.\n%1").arg(detail));
            } else {
                m_v2EditorError = tr("Topology edit rejected.\n%1").arg(detail);
                statusBar()->showMessage(m_v2EditorError);
                if (m_v2View) m_v2View->setOperationStatus({}); // setEditorState displays the rejection.
            }
        }
        updateModePermissions();
        emit v2PreviewFinished(success);
        return;
    }
    if (operation == QLatin1String("save-as")) {
        const QString targetDir = m_pendingV2SaveAsDirectory;
        const QString expectedSource = m_pendingV2SaveAsSourceText;
        const QString expectedSha = m_pendingV2SaveAsExpectedSha256;
        // Busy-state UI changes can resize the viewport without a user edit.
        // Use the original view for a clean layout, but keep in-flight moves.
        const BlueprintV2Layout capturedLayout = m_v2LayoutDirty
            ? m_v2View->exportLayout() : m_pendingV2SaveAsLayout;
        m_pendingV2SaveAsLayout = {};
        m_pendingV2SaveAsDirectory.clear();
        m_pendingV2SaveAsSourceText.clear();
        m_pendingV2SaveAsExpectedSha256.clear();
        const auto result = reply.value(QStringLiteral("result")).toObject();
        const QString returnedSource = reply.value(QStringLiteral("readResult")).toObject()
                                           .value(QStringLiteral("sourceText")).toString();
        const QString returnedSourceSha = WorkspaceIo::sha256(returnedSource.toUtf8());
        const QString returnedResultSha = result.value(QStringLiteral("sha256")).toString();
        const bool transportOk = !targetDir.isEmpty()
            && error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result.value(QStringLiteral("status")).toString() != QLatin1String("failed")
            && reply.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("read")
            && reply.value(QStringLiteral("writable")).toBool();
        const bool payloadMatches = !expectedSource.isEmpty()
            && returnedSource == expectedSource
            && returnedSourceSha == expectedSha
            && returnedResultSha == expectedSha;
        const bool success = transportOk && payloadMatches;
        if (success) {
            resetProjectGenerationContext();
            cancelV2Catalog();
            ++m_v2InteractionEpoch;
            ++m_v2DocumentEpoch;
            ++m_v2SemanticEpoch;
            clearV2Resume();
            m_v2Directory = targetDir;
            m_v2CanonicalDirectory = resolveCanonicalPath(targetDir);
            m_v2Baseline = reply;
            m_v2Baseline["writable"] = true;
            m_v2Accepted = m_v2Baseline;
            m_v2Edits = {};
            m_v2Uncertain = false;
            m_v2EditorError.clear();
            m_v2BaselineSourceText = returnedSource;
            m_v2BaselineSha256 = returnedSourceSha;
            m_v2History.reset(m_v2Baseline);
            m_v2CompileContext.reset();
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
            m_v2LastGenerationError.clear();
            m_v2CompileState = V2CompileState::None;
            m_outputProjectKey.clear(); // Save As starts a separate project.
            const auto workspaceWarning = restoreProjectWorkspace();
            BlueprintV2Layout existingLayout;
            bool foundLayout = false;
            QString layoutError;
            const QString blueprintFile = QDir(targetDir).filePath(QStringLiteral("blueprint.json"));
            const bool layoutOpened = m_v2LayoutStore->open(blueprintFile, existingLayout, foundLayout, layoutError);
            // A clean source layout still needs its own copy at the new identity.
            // Never adopt an existing target layout as our overwrite baseline.
            if (foundLayout)
                layoutError = tr("The destination already has a layout. Its file was not replaced.");
            const bool copied = layoutOpened && !foundLayout
                && m_v2LayoutStore->save(capturedLayout, layoutError);
            m_v2LayoutWritable = copied;
            m_v2LayoutDirty = !copied;
            m_v2LayoutNotice = !layoutOpened ? V2LayoutNotice::OpenFailed
                : copied ? V2LayoutNotice::None : V2LayoutNotice::SaveFailed;
            m_v2LayoutErrorDetail = layoutError;
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                if (m_v2View) m_v2View->setReply(reply["readResult"].toObject());
            }
            statusBar()->showMessage(copied ? tr("Blueprint saved to new directory.")
                : tr("Blueprint saved, but its layout was not copied. %1").arg(layoutError));
            if (m_v2View) m_v2View->setOperationStatus(workspaceWarning.isEmpty()
                ? statusBar()->currentMessage() : workspaceWarning);
            updateModePermissions();
            updateProjectTitle();
            const quint64 savedEpoch = m_projectEpoch;
            const quint64 savedDocumentEpoch = m_v2DocumentEpoch;
            const quint64 savedSemanticEpoch = m_v2SemanticEpoch;
            const QString savedDirectory = m_v2Directory;
            const QPointer<MainWindow> guard(this);
            emit v2SaveAsFinished(true);
            if (!guard) return;
            emit v2SaveFinished(true);
            if (!guard) return;
            if (m_v2Mode && savedEpoch == m_projectEpoch && savedDocumentEpoch == m_v2DocumentEpoch
                && savedSemanticEpoch == m_v2SemanticEpoch && savedDirectory == m_v2Directory
                && m_v2Operation.isEmpty() && !m_v2Dialog && !isV2SemanticModified() && !m_v2Uncertain) {
                startV2Catalog();
                if (m_v2CompileState == V2CompileState::None) {
                    startV2Compile();
                }
            }
            return;
        }
        const QString message = (transportOk && !payloadMatches)
            ? tr("Blueprint Save As verification failed: saved bytes or SHA-256 did not match accepted draft; original project retained.")
            : outcome == BlueprintV2TransportOutcome::Unknown
                ? tr("Blueprint Save As outcome unknown for the target directory; original project retained.")
                : tr("Blueprint Save As failed; original project retained.");
        const QString detail = v2FailureDetail(reply, error);
        statusBar()->showMessage(detail.isEmpty() ? message : (message + "\n" + detail));
        if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        updateModePermissions();
        updateProjectTitle();
        const QPointer<MainWindow> guard(this);
        emit v2SaveAsFinished(false);
        if (guard) emit v2SaveFinished(false);
        return;
    }
    if (operation == QLatin1String("save")) {
        const QString expectedSource = m_pendingV2SaveSourceText;
        const QString expectedSha = m_pendingV2SaveExpectedSha256;
        m_pendingV2SaveSourceText.clear();
        m_pendingV2SaveExpectedSha256.clear();
        const auto result = reply["result"].toObject();
        const QString returnedSource = reply.value(QStringLiteral("readResult")).toObject()
                                           .value(QStringLiteral("sourceText")).toString();
        const QString returnedSourceSha = WorkspaceIo::sha256(returnedSource.toUtf8());
        const QString returnedResultSha = result.value(QStringLiteral("sha256")).toString();
        const bool transportVerified = error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result["status"] == "saved"
            && result["writeState"] == "verified";
        const bool payloadMatches = !expectedSource.isEmpty()
            && returnedSource == expectedSource
            && returnedSourceSha == expectedSha
            && returnedResultSha == expectedSha;
        const bool success = transportVerified && payloadMatches;
        const auto epoch = m_v2ResumeEpoch;
        const auto serial = m_v2ResumeSerial;
        const auto interaction = m_v2ResumeInteractionEpoch;
        const auto directory = m_v2ResumeDirectory;
        const auto *pendingCreate = m_newPaths.get();
        auto resume = std::move(m_v2Resume);
        clearV2Resume();
        if (success) {
            m_v2Baseline = reply;
            m_v2Baseline["writable"] = true;
            m_v2Accepted = m_v2Baseline;
            m_v2Edits = {};
            m_v2Uncertain = false;
            m_v2EditorError.clear();
            m_v2BaselineSourceText = returnedSource;
            m_v2BaselineSha256 = returnedSourceSha;
            m_v2History.reset(m_v2Baseline);
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(reply["readResult"].toObject());
            }
            statusBar()->showMessage(tr("Blueprint saved and verified."));
        } else {
            const bool digestMismatch = transportVerified && !payloadMatches;
            m_v2Uncertain = outcome == BlueprintV2TransportOutcome::Unknown
                || result["writeState"] == "committed-unverified"
                || digestMismatch;
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            const auto message = digestMismatch
                ? tr("Save outcome unknown: saved bytes or SHA-256 did not match accepted draft. Inspect the file and explicitly reload before saving again.")
                : m_v2Uncertain
                    ? tr("Save outcome unknown. Inspect the file and explicitly reload before saving again.")
                    : outcome == BlueprintV2TransportOutcome::NotDispatched
                        ? tr("Blueprint was not written; draft retained and saving can be retried.")
                        : tr("Blueprint save failed; draft retained.");
            const QString detail = v2FailureDetail(reply, error);
            statusBar()->showMessage(detail.isEmpty() ? message : (message + "\n" + detail));
        }
        m_v2View->setOperationStatus(statusBar()->currentMessage());
        updateModePermissions();
        updateProjectTitle();
        const quint64 savedEpoch = m_projectEpoch;
        const quint64 savedDocumentEpoch = m_v2DocumentEpoch;
        const quint64 savedSemanticEpoch = m_v2SemanticEpoch;
        const QString savedDirectory = m_v2Directory;
        const QPointer<MainWindow> guard(this);
        emit v2SaveFinished(success);
        if (!guard) return;
        // Completion listeners or in-flight user edits can start a newer interaction or dirty the layout.
        // Resume only while the same clean v2 document and the original intent still own the UI.
        if (success && resume && m_v2Mode && epoch == m_projectEpoch && serial == m_v2LoadSerial &&
            interaction == m_v2InteractionEpoch && directory == m_v2Directory &&
            m_v2Operation.isEmpty() && !m_v2Dialog && !isModified() && !m_v2Uncertain) {
            resume();
        } else if (resume && pendingCreate && m_newPaths.get() == pendingCreate) {
            // Release only empty, identity-matched directories before notifying observers.
            m_newPaths.reset();
            emit v2CreateFinished(false);
        } else if (success && m_v2Mode && savedEpoch == m_projectEpoch && savedDocumentEpoch == m_v2DocumentEpoch &&
                   savedSemanticEpoch == m_v2SemanticEpoch && savedDirectory == m_v2Directory &&
                   m_v2Operation.isEmpty() && !m_v2Dialog && !isV2SemanticModified() && !m_v2Uncertain &&
                   m_v2CompileState == V2CompileState::None) {
            startV2Compile();
        }
    }
}
void MainWindow::acceptV2Load(const QJsonObject &reply,const QString &directory,const QJsonObject &registry,
                              bool alreadyConfirmed, std::function<void()> prepareExample) {
    const auto serial=m_v2LoadSerial;
    if(!alreadyConfirmed){
        if(!m_workspaceBrowser->requestCanDiscardChanges()||serial!=m_v2LoadSerial){emit v2LoadFinished(false);return;}
    }
    resetProjectGenerationContext();
    cancelV2Catalog();
    ++m_v2InteractionEpoch;
    ++m_v2DocumentEpoch;
    ++m_v2SemanticEpoch;
    clearV2Resume();
    // Fit the initial graph or restore the saved viewport without a later
    // asynchronous check opening the build log on top of it.
    m_buildDock->hide();
    if (!m_v2Mode) m_blueprintToolbar->show();
    layout()->activate();
    m_v2Mode=true;m_v2Directory=directory;m_v2CanonicalDirectory=resolveCanonicalPath(directory);m_v2Registry=registry;m_v2Baseline=reply;m_v2Accepted=reply;m_v2Edits={};m_v2Uncertain=false;
    m_v2EditorError.clear();
    m_v2CatalogNodes = {};
    m_v2History.reset(reply);
    m_v2BaselineSourceText = reply["readResult"].toObject()["sourceText"].toString();
    m_v2BaselineSha256 = WorkspaceIo::sha256(m_v2BaselineSourceText.toUtf8());
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2CompileState = V2CompileState::None;
    const auto workspaceWarning = restoreProjectWorkspace(bool(prepareExample));
    BlueprintV2Layout loadedLayout;
    bool layoutFound = false;
    QString layoutError;
    const QString blueprintFile = QDir(directory).filePath(QStringLiteral("blueprint.json"));
    const bool layoutOpened = m_v2LayoutStore->open(blueprintFile, loadedLayout, layoutFound, layoutError);
    m_v2LayoutWritable = layoutOpened;
    m_v2LayoutDirty = false;
    if (!layoutOpened) {
        m_v2LayoutNotice = V2LayoutNotice::OpenFailed;
        m_v2LayoutErrorDetail = layoutError;
    } else {
        m_v2LayoutNotice = V2LayoutNotice::None;
        m_v2LayoutErrorDetail.clear();
    }

    {
        const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
        m_v2View->setOperationStatus({});
        m_v2View->setGenerationCapability(false);
        m_v2View->setEditorCatalog({}, singleV2UnitId(reply["readResult"].toObject()));
        updateModePermissions();
        if (m_v2View->isVisible() && m_v2View->layout()) {
            m_v2View->layout()->activate();
        }
        m_v2View->openDocument(reply["readResult"].toObject(),
                               (layoutOpened && layoutFound) ? &loadedLayout : nullptr);
    }
    if (!workspaceWarning.isEmpty()) {
        m_v2View->setOperationStatus(workspaceWarning);
    } else if (!m_exampleWorkspace.isEmpty()) {
        // Restored reviews need the identity from this load's successful compile.
        connect(this, &MainWindow::v2CompileFinished, this, [this, epoch = m_v2DocumentEpoch](bool ok) {
            if (ok && epoch == m_v2DocumentEpoch) showExampleReviewProgress();
        }, Qt::SingleShotConnection);
    }
    updateProjectTitle();
    if (!layoutOpened) {
        statusBar()->showMessage(
            tr("Layout could not be loaded; layout saving is disabled until explicit reopen: %1")
                .arg(layoutError));
    }
    const quint64 loadedEpoch = m_projectEpoch;
    const quint64 loadedDocumentEpoch = m_v2DocumentEpoch;
    const quint64 loadedSemanticEpoch = m_v2SemanticEpoch;
    const QPointer<MainWindow> guard(this);
    emit v2LoadFinished(true);
    if (guard && m_v2Mode && loadedEpoch == m_projectEpoch && loadedDocumentEpoch == m_v2DocumentEpoch
        && loadedSemanticEpoch == m_v2SemanticEpoch && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && !m_v2Dialog) {
        startV2Catalog();
        if (m_v2CompileState == V2CompileState::None) {
            startV2Compile(V2CompileTrigger::LoadOrRestore, std::move(prepareExample));
        }
    }
}

void MainWindow::clearV2Resume()
{
    m_v2Resume = {};
    m_v2ResumeEpoch = 0;
    m_v2ResumeSerial = 0;
    m_v2ResumeInteractionEpoch = 0;
    m_v2ResumeDirectory.clear();
}

bool MainWindow::saveV2Layout()
{
    return saveV2LayoutInternal(/*bumpInteractionEpoch=*/true);
}

bool MainWindow::saveV2LayoutInternal(bool bumpInteractionEpoch)
{
    if (!m_v2Mode || !m_v2LayoutWritable || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return false;
    }
    if (bumpInteractionEpoch) {
        ++m_v2InteractionEpoch;
    }
    const BlueprintV2Layout layout = m_v2View->exportLayout();
    QString error;
    if (!m_v2LayoutStore->save(layout, error)) {
        m_v2LayoutWritable = false;
        m_v2LayoutDirty = true;
        m_v2LayoutNotice = V2LayoutNotice::SaveFailed;
        m_v2LayoutErrorDetail = error;
        updateV2LayoutUi();
        updateProjectTitle();
        statusBar()->showMessage(tr("Blueprint layout save failed: %1").arg(error));
        emit v2LayoutSaveFinished(false);
        return false;
    }
    m_v2LayoutDirty = false;
    // Success is shown in the status bar. Inserting a notice above the canvas
    // here would shrink the viewport immediately after saving its fit.
    m_v2LayoutNotice = V2LayoutNotice::None;
    m_v2LayoutErrorDetail.clear();
    updateV2LayoutUi();
    updateProjectTitle();
    statusBar()->showMessage(tr("Blueprint layout saved."));
    emit v2LayoutSaveFinished(true);
    return true;
}

void MainWindow::updateV2LayoutUi()
{
    const bool busy = !m_v2Operation.isEmpty();
    const bool canSaveLayout = m_v2Mode && m_v2LayoutWritable && !busy;
    if (m_saveV2LayoutAction) {
        m_saveV2LayoutAction->setEnabled(canSaveLayout);
    }
    if (!m_v2View) {
        return;
    }
    QString notice;
    if (m_v2Mode) {
        switch (m_v2LayoutNotice) {
        case V2LayoutNotice::None:
            break;
        case V2LayoutNotice::OpenFailed:
            notice = tr("Layout could not be loaded; layout saving is disabled until explicit reopen: %1")
                         .arg(m_v2LayoutErrorDetail);
            break;
        case V2LayoutNotice::SaveFailed:
            notice = tr("Blueprint layout save failed: %1").arg(m_v2LayoutErrorDetail);
            break;
        }
    }
    m_v2View->setLayoutSaveState(canSaveLayout, m_v2Mode && m_v2LayoutDirty, notice);
}
void MainWindow::editV2Values() {
    if(!m_v2Mode||!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool())return;
    ++m_v2InteractionEpoch;
    BlueprintV2EditDialog dialog(m_v2Accepted["editTargets"].toObject(),m_v2View->selectedSourceIndex(),m_v2Baseline["editTargets"].toObject(),m_v2Edits,this);
    dialog.setNodeType(m_v2View->selectedNodeType());
    m_v2Dialog=&dialog;
    const auto epoch=m_projectEpoch;
    connect(&dialog,&BlueprintV2EditDialog::previewRequested,this,[this,&dialog,epoch]{
        if(epoch!=m_projectEpoch||!m_v2Operation.isEmpty())return;
        const QJsonArray delta = dialog.deltaEdits();
        const QJsonArray candidate = dialog.edits();
        if (delta.isEmpty()) {
            dialog.accept();
            emit v2PreviewFinished(true);
            return;
        }
        if(candidate.isEmpty()){
            const bool wasSemanticDirty = !m_v2Edits.isEmpty();
            m_v2History.push(m_v2Baseline, {});
            m_v2Accepted=m_v2Baseline;m_v2Edits={};m_v2EditorError.clear();
            if (wasSemanticDirty) {
                invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            }
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(m_v2Baseline["readResult"].toObject());
            }
            updateModePermissions();updateProjectTitle();dialog.accept();emit v2PreviewFinished(true);return;
        }
        m_v2PendingPreview = {V2PreviewSource::EditDialog, candidate};
        dialog.setPending(true);m_v2Operation=QStringLiteral("preview");updateModePermissions();m_v2Reader->preview(m_v2BaselineSourceText,candidate,m_v2Registry);
    });
    const QPointer<MainWindow> guard(this);
    dialog.exec();
    if (!guard) return;
    m_v2Dialog=nullptr;
    updateModePermissions();
    if (m_v2Mode && epoch == m_projectEpoch && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && m_v2CompileState == V2CompileState::None) {
        startV2Compile();
    }
}
bool MainWindow::confirmV2Transition(std::function<void()> resume) {
    if (!m_v2Operation.isEmpty() || m_v2Dialog) return false;
    if (!isModified()) return true;
    const quint64 epoch = m_projectEpoch;
    const quint64 serial = m_v2LoadSerial;
    const quint64 interaction = m_v2InteractionEpoch;
    const QString directory = m_v2Directory;
    const bool semanticDirty = isV2SemanticModified();
    const bool layoutDirty = isV2LayoutModified();
    const bool canSaveSemantic = !semanticDirty || (m_v2Baseline["writable"].toBool() && !m_v2Uncertain);
    const bool canSaveLayout = !layoutDirty || m_v2LayoutWritable;
    const bool canSaveAll = canSaveSemantic && canSaveLayout;

    QMessageBox prompt(QMessageBox::Warning, tr("Unsaved blueprint changes"),
                       tr("Save changes to the current blueprint project?"),
                       QMessageBox::NoButton, this);
    prompt.setObjectName(QStringLiteral("unsavedBlueprintChangesDialog"));
    auto *save = prompt.addButton(tr("Save"), QMessageBox::AcceptRole);
    save->setObjectName(QStringLiteral("saveBlueprintChangesButton"));
    save->setEnabled(canSaveAll);
    auto *discard = prompt.addButton(tr("Discard"), QMessageBox::DestructiveRole);
    discard->setObjectName(QStringLiteral("discardBlueprintChangesButton"));
    auto *cancel = prompt.addButton(tr("Cancel"), QMessageBox::RejectRole);
    cancel->setObjectName(QStringLiteral("cancelBlueprintChangesButton"));
    prompt.setDefaultButton(cancel);
    prompt.setEscapeButton(cancel);
    prompt.exec();

    if (!m_v2Mode || epoch != m_projectEpoch || serial != m_v2LoadSerial
        || interaction != m_v2InteractionEpoch || directory != m_v2Directory
        || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return false;
    }
    if (prompt.clickedButton() == save) {
        // Save layout synchronously first if dirty; partial success is preserved even if semantic save later fails.
        if (isV2LayoutModified()) {
            if (!saveV2LayoutInternal(/*bumpInteractionEpoch=*/false)) {
                return false;
            }
            if (!m_v2Mode || epoch != m_projectEpoch || serial != m_v2LoadSerial
                || interaction != m_v2InteractionEpoch || directory != m_v2Directory
                || !m_v2Operation.isEmpty() || m_v2Dialog || isV2LayoutModified()) {
                return false;
            }
        }
        if (!isV2SemanticModified()) {
            return !isModified();
        }
        m_v2Resume = std::move(resume);
        m_v2ResumeEpoch = m_projectEpoch;
        m_v2ResumeSerial = m_v2LoadSerial;
        m_v2ResumeInteractionEpoch = m_v2InteractionEpoch;
        m_v2ResumeDirectory = m_v2Directory;
        if (!saveProject()) {
            clearV2Resume();
        }
        return false;
    }
    return prompt.clickedButton() == discard;
}
void MainWindow::createV2Project(const QString &directory,
                                 const QString &projectId,
                                 const QString &projectName,
                                 const QString &targetId,
                                 const QJsonObject &registry) {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview") || m_v2Dialog) return;
    const auto failed = [this](const QString &error) {
        statusBar()->showMessage(tr("Cannot create project: %1").arg(error));
        if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        emit v2CreateFinished(false);
    };
    if (m_runtime->isRunning()) { failed(tr("Close the running application or click Stop first.")); return; }
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before creating Blueprint.")); return; }
    QString pathError;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &pathError)) {
        failed(pathError);
        return;
    }
    if (directory.trimmed().isEmpty() || projectId.trimmed().isEmpty()
        || projectName.trimmed().isEmpty() || targetId.trimmed().isEmpty()
        || !registry.contains(QStringLiteral("descriptors"))
        || !registry.contains(QStringLiteral("trustedLocks"))) {
        failed(tr("Directory, project ID, project name, target ID, and trusted registry are required."));
        return;
    }
    if (m_v2Mode && !confirmV2Transition([this, directory, projectId, projectName, targetId, registry] {
            createV2Project(directory, projectId, projectName, targetId, registry);
        })) {
        if (m_v2Operation != QLatin1String("save"))
            emit v2CreateFinished(false);
        return;
    }
    const quint64 origin = m_projectEpoch;
    const quint64 interaction = m_v2InteractionEpoch;
    const auto serial = m_v2LoadSerial;
    std::function<void()> discardSource;
    if (!m_workspaceBrowser->requestCanDiscardChanges(&discardSource) || origin != m_projectEpoch
        || interaction != m_v2InteractionEpoch || serial != m_v2LoadSerial || isV2WriteInFlight()) {
        emit v2CreateFinished(false);
        return;
    }
    cancelV2Load();
    m_pendingV2Directory = normalizedProjectDirectory(directory);
    m_pendingV2Registry = registry;
    // Keep the source and its undo history until the reader confirms creation.
    // A newer edit is outside the original discard confirmation.
    m_finishCreateTransition = [this, origin, interaction, discardSource = std::move(discardSource)] {
        if (origin != m_projectEpoch || interaction != m_v2InteractionEpoch) return false;
        if (discardSource) discardSource();
        return !m_workspaceBrowser->hasUnsavedChanges();
    };
    m_v2Operation = QStringLiteral("create");
    updateModePermissions();
    statusBar()->showMessage(tr("Creating blueprint project…"));
    if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->createProject(m_pendingV2Directory, projectId, projectName, targetId, registry);
}
void MainWindow::chooseNewV2Project() {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview") || m_v2Dialog) return;
    if (m_v2Mode) ++m_v2InteractionEpoch;
    BlueprintV2ProjectDialog dialog(this);
    dialog.setConfiguration(m_v2NodeExecutable, m_v2ReaderEntry);
    // Suggest a parent folder that works as it is, so that a project only needs a name.
    QStringList parents;
    for (const auto &recent : EditorChrome::recentDirectories()) parents << QFileInfo(recent).absolutePath();
    parents << QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto unusedName = QUuid::createUuid().toString(QUuid::Id128);
    for (const auto &parent : parents) {
        if (!ProjectPaths::check(parent, unusedName).isEmpty()) continue;
        dialog.setDirectory(parent);
        break;
    }
    while (dialog.exec() == QDialog::Accepted) {
        auto paths = std::make_unique<ProjectPaths>();
        QString error;
        if (!paths->create(dialog.directory(), dialog.folderName(), &error)) {
            dialog.showCreationError(error);
            continue;
        }
        const auto directory = paths->blueprint();
        m_newPaths = std::move(paths);
        connect(this, &MainWindow::v2CreateFinished, this, [this] { m_newPaths.reset(); },
                Qt::SingleShotConnection);
        createV2Project(directory, dialog.projectId(), dialog.projectName(), dialog.targetId(), dialog.registry());
        break;
    }
}
QString MainWindow::restoreProjectWorkspace(bool creatingExample)
{
    // Re-check the actual directories after asynchronous loading or setup.
    // Only openOfflineExample may populate a newly created workspace.
    const auto example = EditorExample::pairedPaths(m_v2Directory);
    m_offlineProject = m_offlineProject || example.has_value()
        || EditorExample::isOfflineDirectory(m_v2Directory);
    // A reload after an external edit may replace blueprint.json but must
    // still refer to the same project directory and parent.
    const auto key = m_offlineProject ? QString() : ProjectPaths::directoryKey(m_v2Directory);
    const bool reloading = !key.isEmpty() && key == m_outputProjectKey
        && !EditorExample::isOfflineDirectory(m_workspacePathEdit->text());
    m_outputProjectKey = key;
    const auto root = m_offlineProject ? QString() : ProjectPaths::managedRoot(m_v2Directory);
    if (!m_offlineProject && !reloading)
        EditorChrome::recentDirectories(root.isEmpty() ? m_v2Directory : root);
    const auto workspace = root.isEmpty() ? QString() : QDir(root).filePath("workspace");
    m_workspaceBrowser->setManagedWorkspace(workspace);
    if (!m_offlineProject) {
        if (!reloading) {
            m_exportTargetEdit->clear();
            m_buildDirectoryEdit->setText(root.isEmpty() ? QString() : QDir(root).filePath("build"));
            m_workspacePathEdit->setText(workspace);
        }
        applyWorkspacePathEdit();
        if (ProjectPaths::conflictsWithBlueprint(m_buildDirectoryEdit->text())) {
            m_buildDirectoryEdit->clear();
            return tr("The build directory contains a blueprint project. Choose a different build directory.");
        }
        return {};
    }

    // Never inherit a different project's build cache or export destination.
    m_exampleWorkspace.clear();
    m_buildDirectoryEdit->clear();
    m_exportTargetEdit->clear();
    const bool hasReview = example
        && QFileInfo(QDir(example->workspace).filePath("generation-manifest.json")).isFile();
    m_workspacePathEdit->setText(hasReview ? example->workspace : QString());
    applyWorkspacePathEdit();
    if (!m_offlineProject) return {};
    if (!hasReview && creatingExample)
        return tr("Preparing the offline review…");
    if (!hasReview || m_workspacePathEdit->text() != example->workspace)
        return tr("The offline review workspace is unavailable. Create a fresh example from the welcome screen.");

    m_exampleWorkspace = example->workspace;
    m_buildDirectoryEdit->setText(example->build);
    m_exportTargetEdit->setText(example->exportDirectory);
    return exampleOutputWarning(*example);
}

void MainWindow::clearExampleReviewProgress()
{
    if (m_exampleProgress.isEmpty()) return;
    // A more recent diagnostic may have replaced the hint in the shared label.
    if (m_v2View->operationStatus() == m_exampleProgress)
        m_v2View->setOperationStatus({});
    m_exampleProgress.clear();
}

void MainWindow::showExampleReviewProgress()
{
    clearExampleReviewProgress();
    if (!m_offlineProject || m_exampleWorkspace.isEmpty() || !canUseV2BuildExport()
        || !m_v2LastGenerationError.isEmpty() || !m_v2EditorError.isEmpty()
        || QDir(m_workspacePathEdit->text()) != QDir(m_exampleWorkspace))
        return;
    const auto &compiled = *m_v2CompileContext;
    if (!EditorExample::matchesSourceDigest(compiled.sourceSha256)
        || !verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, nullptr))
        return;
    const auto example = EditorExample::pairedPaths(compiled.directory);
    if (!example || example->workspace != m_exampleWorkspace) return;
    const auto warning = exampleOutputWarning(*example);
    const auto status = m_v2View->operationStatus();
    if (!status.isEmpty() && status != warning) return;
    if (!warning.isEmpty()) {
        // A missing original folder may have been replaced in Output settings.
        const auto build = m_buildDirectoryEdit->text();
        const auto output = m_exportTargetEdit->text();
        if ((example->build.isEmpty() && !validateV2OutputPath(
                build, false, compiled.directory, compiled.canonicalDirectory, {}, nullptr))
            || (example->exportDirectory.isEmpty()
                && (!validateV2OutputPath(output, true, compiled.directory, compiled.canonicalDirectory, {}, nullptr)
                    || !QDir(output).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)))) {
            m_v2View->setOperationStatus(warning);
            return;
        }
        m_v2View->setOperationStatus({});
    }

    QJsonObject manifest;
    if (!verifyV2GeneratedWorkspace(m_exampleWorkspace, compiled.document, nullptr, &manifest)) return;
    const auto identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                  compiled.coreIrSha256, compiled.unitIrSha256);
    // A rejection, missing review or manual edit is not a pending example step.
    const auto accepted = [&](const QString &node) -> std::optional<bool> {
        const auto session = ReviewStore::loadLatest(m_exampleWorkspace, node);
        if (!session || session->sourceIdentity != identity || session->versions.isEmpty()) return {};
        const auto &version = session->versions.last();
        if (version.generationId != QStringLiteral("example_") + node || version.files.size() != 1) return {};
        const auto batch = manifest.value("batches").toObject().value(version.generationId).toObject();
        if (batch.value("nodeId") != node || batch.value("model") != "offline-example"
            || batch.value("state") != "active") return {};
        const auto &file = version.files.first();
        const auto record = batch.value("files").toObject().value(file.relativePath).toObject();
        if (record.value("sha256") != file.candidateSha256) return {};
        if (record.value("state") == "pending") {
            const auto preview = GenerationService::previewCandidate(
                m_exampleWorkspace, version.generationId, node, file.relativePath);
            if (!preview || preview->candidateSha256 != file.candidateSha256) return {};
            return false;
        }
        if (!GenerationPlanDialog::accepted(m_exampleWorkspace, node, identity, session->id)) return {};
        return true;
    };
    const auto compute = accepted("compute");
    const auto result = accepted("result");
    if (!compute || !result) return;
    if (*compute && *result)
        m_exampleProgress = tr("Offline example — 2/2 accepted. Check Output settings, then build.");
    else if (*compute || *result)
        m_exampleProgress = tr("Offline example — 1/2 accepted. Next, choose %1.")
                                .arg((*compute ? m_reviewResult : m_reviewCompute)->text());
    else
        m_exampleProgress = tr("Offline example ready. Review Compute and Result on the toolbar, accept each file, then build.");
    m_v2View->setOperationStatus(m_exampleProgress);
}

void MainWindow::openOfflineExample(const QString &parentDirectory)
{
    if (!m_v2Operation.isEmpty() || m_buildService->isRunning() || m_runtime->isRunning()
        || m_plan || m_reviewDialog || m_v2Dialog || parentDirectory.isEmpty())
        return;
    if (!QFileInfo(m_v2ReaderEntry).isFile() || m_v2NodeExecutable.isEmpty()) {
        statusBar()->showMessage(tr("The example needs Node.js and the Blueprint reader. See the setup guide."));
        return;
    }
    QString error;
    if (!EditorExample::checkOutputParentDirectory(parentDirectory, &error,
            {m_workspaceBrowser->workspacePath(), m_workspacePathEdit->text(),
             m_buildDirectoryEdit->text(), m_exportTargetEdit->text()})) {
        statusBar()->showMessage(error);
        return;
    }
    // A cancelled transition must not create an unused example on disk.
    if (m_v2Mode && !confirmV2Transition([this, parentDirectory] { openOfflineExample(parentDirectory); }))
        return;
    const auto epoch = m_projectEpoch;
    const auto serial = m_v2LoadSerial;
    const auto interaction = m_v2InteractionEpoch;
    std::function<void()> discardSource;
    if (!m_workspaceBrowser->requestCanDiscardChanges(&discardSource) || epoch != m_projectEpoch
        || serial != m_v2LoadSerial || interaction != m_v2InteractionEpoch
        || !m_v2Operation.isEmpty() || m_buildService->isRunning() || m_runtime->isRunning()
        || m_plan || m_reviewDialog || m_v2Dialog || (!discardSource && m_workspaceBrowser->hasUnsavedChanges()))
        return;
    m_exampleConfirmedInteraction = interaction;
    const auto paths = EditorExample::create(parentDirectory, &error);
    if (!paths) {
        statusBar()->showMessage(error);
        return;
    }

    // Only the compile started by this load may seed the isolated example workspace.
    // Subsequent opens, recompiles and Save As must never import sample code.
    openV2Project(paths->project, paths->bundle);
    if (m_v2Operation != QLatin1String("load") || m_pendingV2Directory != paths->project)
        return;
    m_pendingExample.discardSource = std::move(discardSource);
    m_pendingExample.prepareReviews = [this, paths = *paths, loadSerial = m_v2LoadSerial, targetEpoch = m_projectEpoch + 1] {
        if (loadSerial != m_v2LoadSerial || targetEpoch != m_projectEpoch || !canUseV2BuildExport()
            || m_v2Directory != paths.project || m_v2CompileContext->sourceSha256 != EditorExample::sourceDigest())
            return;
        const auto &context = *m_v2CompileContext;
        const auto identity = v2ReviewSourceIdentity(context.sourceSha256, context.documentSha256,
                                                     context.coreIrSha256, context.unitIrSha256);
        QString detail;
        if (!EditorExample::prepareReviews(paths, context.document, identity, &detail)) {
            m_v2View->setOperationStatus(tr("Could not prepare the offline review. %1").arg(detail));
            return;
        }
        const auto warning = restoreProjectWorkspace();
        updateGenerationUi();
        if (warning.isEmpty())
            m_exampleProgress = tr("Offline example ready. Review Compute and Result on the toolbar, accept each file, then build.");
        m_v2View->setOperationStatus(warning.isEmpty() ? m_exampleProgress : warning);
    };
}

namespace {
bool readProjectUtf8(const QString &path, qsizetype limit, QString &text)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
    const auto bytes = file.read(limit + 1);
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    text = decoder.decode(bytes);
    return file.error() == QFileDevice::NoError && bytes.size() <= limit && !decoder.hasError();
}

QString projectSourceIssue(const QString &directory)
{
    QString error;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &error)) return error;
    QString source;
    if (!readProjectUtf8(QDir(directory).filePath("blueprint.json"), 8 * 1024 * 1024, source))
        return MainWindow::tr("Cannot read blueprint.json as UTF-8 (limit: 8 MiB).");
    // This early check provides a clear diagnostic only. The reader remains authoritative.
    if (QJsonDocument::fromJson(source.toUtf8()).object().value("schemaVersion") == 1)
        return MainWindow::tr("Schema 1 projects are no longer supported. The original files were not modified.");
    return {};
}

QString readProjectRegistry(const QString &bundlePath, QJsonObject &registry)
{
    if (bundlePath.isEmpty()) {
        registry = QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
        return {};
    }
    QString error;
    if (!WorkspaceFilePolicy::validatePathSpelling(bundlePath, &error)) return error;
    if (!QFileInfo(bundlePath).isFile())
        return MainWindow::tr("Choose an existing trusted declaration file or leave the field empty.");
    QString text;
    if (!readProjectUtf8(bundlePath, 16 * 1024 * 1024, text))
        return MainWindow::tr("Cannot read the trusted declaration bundle.");
    QJsonParseError parse;
    const auto bundle = QJsonDocument::fromJson(text.toUtf8(), &parse).object();
    if (parse.error != QJsonParseError::NoError || !bundle.contains("descriptors") || !bundle.contains("trustedLocks"))
        return MainWindow::tr("Invalid trusted declaration bundle: descriptors and trustedLocks are required.");
    if (!bundle.value("descriptors").isArray() || !bundle.value("trustedLocks").isArray())
        return MainWindow::tr("In the trusted declaration file, descriptors and trustedLocks must both be arrays.");
    registry = bundle;
    return {};
}
}

void MainWindow::openV2Project(const QString &input, const QString &bundlePath) {
    const auto located = ProjectPaths::locate(input);
    const auto directory = located.isEmpty() ? input : located;
    if(isV2WriteInFlight()||m_v2Operation=="preview"||m_v2Dialog)return;
    cancelV2Load();
    updateModePermissions();
    const auto failed = [this](const QString &error) { statusBar()->showMessage(tr("Cannot open project: %1").arg(error)); emit v2LoadFinished(false); };
    if (m_runtime->isRunning()) { failed(tr("Close the running application or click Stop first.")); return; }
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before opening Blueprint.")); return; }
    QJsonObject registry;
    const auto sourceIssue = projectSourceIssue(directory);
    if (!sourceIssue.isEmpty()) { failed(sourceIssue); return; }
    const auto bundleIssue = readProjectRegistry(bundlePath, registry);
    if (!bundleIssue.isEmpty()) { failed(bundleIssue); return; }
    startV2ProjectLoad(directory, registry);
}

void MainWindow::startV2ProjectLoad(const QString &directory, const QJsonObject &registry) {
    m_pendingV2Directory = normalizedProjectDirectory(directory);
    m_pendingV2Registry = registry;
    m_v2Operation = QStringLiteral("load");
    updateModePermissions();
    statusBar()->showMessage(tr("Opening project…"));
    m_v2Reader->load(m_pendingV2Directory, registry);
}
void MainWindow::chooseOpenV2Project(const QString &suggestedDirectory) {
    if (m_v2Mode) ++m_v2InteractionEpoch;
    QDialog dialog(this); dialog.setObjectName("openV2ProjectDialog"); dialog.setWindowTitle(tr("Open Project"));
    auto *layout = new QFormLayout(&dialog);
    auto *directory = new QLineEdit(&dialog); directory->setObjectName("v2ProjectDirectoryEdit");
    directory->setPlaceholderText(tr("Project folder or blueprint.json"));
    directory->setText(suggestedDirectory);
    auto *bundle = new QLineEdit(&dialog); bundle->setObjectName("v2TrustedBundleEdit");
    auto *browse = new QPushButton(tr("Browse..."), &dialog), *trustBrowse = new QPushButton(tr("Browse..."), &dialog);
    auto *projectRow = new QWidget(&dialog); auto *pr = new QHBoxLayout(projectRow); pr->setContentsMargins(0,0,0,0); pr->addWidget(directory); pr->addWidget(browse);
    auto *bundleRow = new QWidget(&dialog); auto *br = new QHBoxLayout(bundleRow); br->setContentsMargins(0,0,0,0); br->addWidget(bundle); br->addWidget(trustBrowse);
    layout->addRow(tr("Project directory"), projectRow); layout->addRow(tr("Trusted declaration bundle (optional)"), bundleRow);
    auto *builtIn = new QCheckBox(tr("Use the built-in Qt Widgets node library"), &dialog);
    builtIn->setObjectName("useBuiltInLibrary");
    layout->addRow(builtIn);
    connect(builtIn, &QCheckBox::toggled, bundleRow, &QWidget::setDisabled);
    auto *note = new QLabel(tr("Default: no plugins. The optional bundle is independent trusted metadata; it does not install or execute plugins."), &dialog); note->setWordWrap(true); layout->addRow(note);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Project directory"), directory->text());
        if (!path.isEmpty()) directory->setText(path);
    });
    connect(trustBrowse, &QPushButton::clicked, &dialog, [&] { auto path = QFileDialog::getOpenFileName(&dialog, tr("Trusted declaration bundle"), {}, "JSON (*.json)"); if (!path.isEmpty()) bundle->setText(path); });
    auto *issue = new QLabel(&dialog);
    issue->setObjectName("openProjectIssue");
    issue->setTextFormat(Qt::PlainText);
    issue->setWordWrap(true);
    issue->hide();
    layout->addRow(issue);
    auto *buttons = new QDialogButtonBox(&dialog); layout->addRow(buttons);
    auto *open = buttons->addButton(tr("Open"), QDialogButtonBox::AcceptRole);
    open->setObjectName("confirmOpenProjectButton");
    open->setProperty("role", "primary");
    open->setEnabled(!directory->text().trimmed().isEmpty());
    buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    connect(directory, &QLineEdit::textChanged, &dialog, [open, issue](const QString &text) {
        open->setEnabled(!text.trimmed().isEmpty());
        issue->hide();
    });
    connect(bundle, &QLineEdit::textChanged, issue, &QLabel::hide);
    connect(builtIn, &QCheckBox::toggled, issue, &QLabel::hide);
    QString selectedDirectory;
    QJsonObject selectedRegistry;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto showIssue = [issue](const QString &message, QWidget *field) {
            issue->setText(message);
            issue->show();
            field->setFocus();
        };
        QString pathError;
        if (!WorkspaceFilePolicy::validatePathSpelling(directory->text(), &pathError)) {
            showIssue(pathError, directory);
            return;
        }
        const auto project = BlueprintWelcomePanel::projectDirectoryForPath(directory->text());
        if (project.isEmpty()) {
            showIssue(tr("Choose a folder containing blueprint.json or select the file itself."), directory);
            return;
        }
        const auto sourceIssue = projectSourceIssue(project);
        if (!sourceIssue.isEmpty()) {
            showIssue(sourceIssue, directory);
            return;
        }
        const auto path = builtIn->isChecked() ? BlueprintV2ProjectDialog::builtInBundlePath() : bundle->text();
        // Read only on explicit confirmation. Load the same declarations after the dialog closes.
        const auto bundleIssue = readProjectRegistry(path, selectedRegistry);
        if (!bundleIssue.isEmpty()) {
            showIssue(bundleIssue, builtIn->isChecked() ? static_cast<QWidget *>(builtIn) : bundle);
            return;
        }
        selectedDirectory = project;
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(650, 230);
    if (dialog.exec() != QDialog::Accepted || selectedDirectory.isEmpty() || !m_openV2Action->isEnabled())
        return;
    cancelV2Load();
    startV2ProjectLoad(selectedDirectory, selectedRegistry);
}
void MainWindow::updateModePermissions() {
    // Opening the project folder does not require a compilable blueprint.
    // updateGenerationUi separately guards Build, Export and Run.
    m_buildDockAction->setEnabled(m_v2Operation.isEmpty());
    m_buildDock->widget()->setEnabled(m_v2Operation.isEmpty());
    m_menuUndoAction->setEnabled(canUndoV2());
    m_menuRedoAction->setEnabled(canRedoV2());
    m_workspaceBrowser->setReadOnly(m_v2Mode); updateGenerationUi();
    const bool busy = !m_v2Operation.isEmpty() || m_v2Dialog;
    const bool canOpenProject = !busy && !m_buildService->isRunning() && !m_runtime->isRunning();
    m_welcome->setVisible(!m_v2Mode);
    m_welcome->setExampleEnabled(canOpenProject);
    const bool editable = m_v2Mode && m_v2Baseline["writable"].toBool() && !m_v2Uncertain;
    const QString policy = m_v2Baseline["readOnlyReason"].toString();
    m_offlineExampleAction->setEnabled(canOpenProject && !m_plan && !m_reviewDialog);
    m_newV2Action->setEnabled(canOpenProject);
    m_openV2Action->setEnabled(canOpenProject);
    m_recentMenu->setEnabled(canOpenProject);
    m_saveProjectAction->setEnabled(editable && !busy && isV2SemanticModified());
    m_saveProjectAsAction->setEnabled(editable && !busy && !m_buildService->isRunning() && !m_runtime->isRunning());
    m_v2View->setEditState(editable, busy, m_v2Uncertain
        ? tr("Save outcome unknown; explicit reload required")
        : policy.isEmpty() ? QString() : tr("Directory protection prevents editing (%1)").arg(policy));
    m_v2View->setEditorState(editable && !busy, canUndoV2(), canRedoV2(), m_v2EditorError);
    const bool missingInput = m_v2CompileState == V2CompileState::Failed
        && m_v2CompileErrorCode == QLatin1String("QT_DATA_INPUT_UNBOUND")
        && !isV2SemanticModified() && !m_v2Uncertain && !busy;
    m_v2View->setGenerationCapability(canUseV2BuildExport(), compileHint(),
                                      missingInput ? m_v2CompileDiagnostic : QJsonObject{});
    updateV2LayoutUi();
}

bool MainWindow::snapshotProject(const QString &workspace, const QString &name, QString *error)
{
    if (isOfflineContext(workspace)) return true;
    if (!workspace.isEmpty()
        && !validateV2OutputPath(workspace, false, m_v2Directory, m_v2CanonicalDirectory,
                                 tr("Generated workspace"), error)) return false;
    ProjectHistory::Store store(m_v2Directory, workspace, m_v2BaselineSha256);
    QString reason;
    if (store.save(name, {}, false, &reason)) return true;
    return WorkspaceIo::fail(error, tr("Could not save an automatic project version. %1").arg(reason));
}

void MainWindow::showProjectHistory()
{
    if (!m_projectHistoryAction->isEnabled()) return;
    if (isModified() || m_workspaceBrowser->hasUnsavedChanges()) {
        const auto message = tr("Save blueprint, layout and source changes before opening project history.");
        statusBar()->showMessage(message);
        m_v2View->setOperationStatus(message);
        return;
    }
    const auto workspace = m_workspacePathEdit->text();
    QString error;
    if (!workspace.isEmpty()
        && !validateV2OutputPath(workspace, false, m_v2Directory, m_v2CanonicalDirectory,
                                 tr("Generated workspace"), &error)) {
        m_v2View->setOperationStatus(error);
        return;
    }
    const auto current = [this, workspace, epoch = m_projectEpoch, document = m_v2DocumentEpoch] {
        return m_projectHistoryAction->isEnabled() && !isModified() && !m_workspaceBrowser->hasUnsavedChanges()
            && workspace == m_workspacePathEdit->text() && epoch == m_projectEpoch && document == m_v2DocumentEpoch;
    };
    ProjectHistoryDialog history(m_v2Directory, workspace, m_v2BaselineSha256, current, this);
    if (history.exec() != QDialog::Accepted || history.restoredBlueprint().isEmpty() || !current()) return;
    // History never supplies executable plugins or trust declarations. Apply
    // the same Reader validation and active registry used for the original.
    startV2ProjectLoad(history.restoredBlueprint(), m_v2Registry);
}

bool MainWindow::saveProject()
{
    if(!m_v2Mode||!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool()||m_v2Edits.isEmpty())return false;
    const QString acceptedSource = v2AcceptedSourceText();
    if (acceptedSource.isEmpty()) return false;
    // A stale source belongs to the Reader's existing compare-and-save flow.
    // Do not archive it as if it were the document the user opened.
    QString historyError;
    if (verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, nullptr)
        && !snapshotProject(m_workspacePathEdit->text(), tr("Before saving the blueprint"), &historyError)) {
        historyError += tr(" Use Save As to keep the edited blueprint in a new directory.");
        m_v2View->setOperationStatus(historyError);
        statusBar()->showMessage(historyError);
        return false;
    }
    m_pendingV2SaveSourceText = acceptedSource;
    m_pendingV2SaveExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
    invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    m_v2Operation="save";updateModePermissions();statusBar()->showMessage(tr("Saving Blueprint…"));m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->save(m_v2Directory,m_v2Baseline["readResult"].toObject()["sourceText"].toString(),m_v2Baseline["result"].toObject()["sha256"].toString(),m_v2Edits,m_v2Registry);return true;
}

bool MainWindow::saveProjectAs(const QString &directory)
{
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
        || !m_v2Baseline.value(QStringLiteral("writable")).toBool()
        || m_buildService->isRunning() || m_runtime->isRunning()) {
        return false;
    }
    const QString acceptedSource = v2AcceptedSourceText();
    if (directory.trimmed().isEmpty() || acceptedSource.isEmpty())
        return false;
    QString pathError;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &pathError)) {
        statusBar()->showMessage(pathError);
        m_v2View->setOperationStatus(pathError);
        return false;
    }
    const auto root = ProjectPaths::managedRoot(m_v2Directory);
    QStringList outputs{m_workspaceBrowser->workspacePath(), m_workspacePathEdit->text(),
                        m_buildDirectoryEdit->text(), m_exportTargetEdit->text()};
    if (!root.isEmpty())
        outputs << QDir(root).filePath("workspace") << QDir(root).filePath("build");
    for (const auto &output : outputs) {
        if (QDir::isAbsolutePath(output)
            && (pathsOverlap(directory, output) || overlapsByFileIdentity(directory, output))) {
            const auto issue = tr("Choose a folder outside the workspace, build and export directories for Save As.");
            statusBar()->showMessage(issue);
            m_v2View->setOperationStatus(issue);
            return false;
        }
    }
    const auto epoch = m_projectEpoch;
    const auto interaction = m_v2InteractionEpoch;
    if (!m_workspaceBrowser->requestCanDiscardChanges() || epoch != m_projectEpoch
        || interaction != m_v2InteractionEpoch || !m_v2Operation.isEmpty())
        return false;
    ++m_v2InteractionEpoch;
    m_pendingV2SaveAsDirectory = normalizedProjectDirectory(directory);
    m_pendingV2SaveAsSourceText = acceptedSource;
    m_pendingV2SaveAsExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
    m_pendingV2SaveAsLayout = m_v2View->exportLayout();
    m_v2Operation = QStringLiteral("save-as");
    updateModePermissions();
    statusBar()->showMessage(tr("Saving Blueprint as…"));
    if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->saveAs(m_pendingV2SaveAsDirectory, acceptedSource, m_v2Registry);
    return true;
}

QString MainWindow::projectDirectory() const { return m_v2Directory; }

bool MainWindow::isModified() const
{
    return isV2SemanticModified() || isV2LayoutModified();
}

void MainWindow::updateProjectTitle()
{
    QString title = tr("Blueprint Editor");
    if (m_v2Mode) {
        title += QStringLiteral(" — ") + m_v2Accepted["readResult"].toObject()["document"].toObject()["projectName"].toString();
        if (!m_v2Baseline["writable"].toBool()) title += tr(" (read-only)");
        if (isModified()) title += QStringLiteral(" *");
    }
    setWindowTitle(title);
}

bool MainWindow::chooseSaveProjectDirectory()
{
    const QString initial = m_v2Directory;
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Save blueprint project as"),
        initial.isEmpty() ? QDir::currentPath() : initial);
    return !directory.isEmpty() && saveProjectAs(directory);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_runtime->isRunning()) {
        statusBar()->showMessage(tr("Close the running application or click Stop first."));
        event->ignore();
        return;
    }
    if (isV2WriteInFlight()) { event->ignore(); return; }
    if (m_v2Operation == QStringLiteral("load")) {
        cancelV2Load();
        statusBar()->clearMessage();
        updateModePermissions();
    }
    if(m_v2Mode&&!confirmV2Transition([this]{close();})){event->ignore();return;}
    // Blueprint Discard only approves closing; source Discard changes the buffer.
    // Ask the blueprint owner first so cancelling it cannot discard source edits.
    if (!m_workspaceBrowser->requestCanDiscardChanges()) {
        event->ignore();
        return;
    }
    resetProjectGenerationContext();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    event->accept();
}

void MainWindow::resetProjectGenerationContext()
{
    m_plan.reset();
    m_v2CheckMessage.clear();
    m_buildLog->clear();
    invalidateBuild();
    m_offlineProject = false;
    m_checkedWorkspace.clear();
    m_offlineWorkspace = false;
    m_exampleWorkspace.clear();
    m_openBuildFolder->hide();
    m_lastBuildDirectory.clear();
    clearCompletedExport();
    ++m_projectEpoch;
    cancelV2Compile();
    m_reviewRegenerating = false;
    m_v2ActiveGeneration.reset();
    m_v2ReviewContext.reset();
    m_v2LastGenerationError.clear();
    clearV2BlueprintWatcher();
    m_generationSnapshot = {};
    m_generationNodeId.clear();
    if (m_reviewDialog) {
        const auto dialog = m_reviewDialog;
        QObject::disconnect(dialog, nullptr, this, nullptr);
        m_reviewDialog = nullptr;
        dialog->invalidateContext();
        // An invalidated review with unsaved text must stay available for copying or discard.
        dialog->close();
    }
    m_generationController->resetContext();
    updateGenerationUi();
}

QString MainWindow::currentLanguage() const
{
    return m_currentLanguage;
}

bool MainWindow::setLanguage(const QString &languageCode)
{
    return applyLanguage(languageCode, true);
}

bool MainWindow::applyLanguage(const QString &languageCode, bool persist)
{
    if (languageCode != QStringLiteral("en") && languageCode != QStringLiteral("zh_CN")) {
        return false;
    }

    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    if (languageCode != m_currentLanguage) {
        if (languageCode == QStringLiteral("zh_CN")) {
            if (!m_translator.load(QStringLiteral(":/i18n/BlueprintEditor_zh_CN.qm"))) {
                return false;
            }
            m_currentLanguage = languageCode;
            qApp->installTranslator(&m_translator);
        } else {
            m_currentLanguage = languageCode;
            qApp->removeTranslator(&m_translator);
        }
    }

    if (persist) {
        QSettings().setValue(QStringLiteral("ui/language"), m_currentLanguage);
    }
    updateLanguageActions();
    retranslateUi();
    return true;
}

void MainWindow::setTheme(EditorTheme::Theme theme)
{
    applyTheme(theme, true);
}

void MainWindow::applyTheme(EditorTheme::Theme theme, bool persist)
{
    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    m_theme = theme;
    EditorTheme::setTheme(*qApp, theme);
    m_logHighlight->rehighlight();

    if (m_v2View) m_v2View->refreshPresentation();

    if (persist) {
        QSettings().setValue(QStringLiteral("ui/theme"),
                             theme == EditorTheme::Theme::Dark ? QStringLiteral("dark")
                                                               : QStringLiteral("light"));
    }
    updateThemeActions();
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
    }
}

void MainWindow::updateLanguageActions()
{
    m_englishLanguageAction->setChecked(m_currentLanguage == QStringLiteral("en"));
    m_chineseLanguageAction->setChecked(m_currentLanguage == QStringLiteral("zh_CN"));
}

void MainWindow::updateThemeActions()
{
    m_lightThemeAction->setChecked(m_theme == EditorTheme::Theme::Light);
    m_darkThemeAction->setChecked(m_theme == EditorTheme::Theme::Dark);
}

void MainWindow::retranslateUi()
{
    m_welcome->retranslateUi();
    m_planAction->setText(tr("Generation plan..."));
    m_checkAction->setText(tr("Save and check"));
    m_prepareOutputAction->setText(tr("Prepare output folders..."));
    m_runAction->setText(tr("Run..."));
    m_stopAction->setText(tr("Stop"));
    m_reviewCompute->setText(tr("Review Compute"));
    m_reviewResult->setText(tr("Review Result"));
    if (m_v2View && !m_exampleProgress.isEmpty() && m_v2View->operationStatus() == m_exampleProgress)
        showExampleReviewProgress();
    if (!m_v2CheckMessage.isEmpty() && (m_v2CompileContext || !m_v2CompileErrorCode.isEmpty())) {
        const auto previous = m_v2CheckMessage;
        if (m_v2CheckGuidance)
            m_v2CheckMessage = compileHint();
        else
            m_v2CheckMessage = !m_v2CompileErrorCode.isEmpty() ? tr("Check failed: %1").arg(compileHint())
                : tr("Check passed. The blueprint is ready for generation.");
        if (statusBar()->currentMessage() == previous) statusBar()->showMessage(m_v2CheckMessage);
        if (m_v2View->operationStatus() == previous) m_v2View->setOperationStatus(m_v2CheckMessage);
    }
    m_advancedBuild->setText(tr("Advanced settings"));
    m_openProjectFolder->setText(tr("Open folder"));
    m_copyProjectPath->setText(tr("Copy path"));
    setFormLabel(m_buildForm, m_generatorEdit, tr("Generator"));
    setFormLabel(m_buildForm, m_qtPrefixEdit, tr("Qt installation"));
    m_openBuildFolder->setText(tr("Open build folder"));
    m_openExportFolder->setText(tr("Open export folder"));
    m_offlineExampleAction->setText(BlueprintWelcomePanel::tr("Try the offline example..."));
    m_newV2Action->setText(tr("New Project..."));
    m_openV2Action->setText(tr("Open Project..."));
    m_saveV2LayoutAction->setText(tr("Save Layout"));
    updateV2LayoutUi();
    updateProjectTitle();
    m_fileMenu->setTitle(tr("File"));
    m_recentMenu->setTitle(tr("Recent projects"));
    m_checkAction->setIconText(tr("Check"));
    m_planAction->setIconText(tr("Generate"));
    m_runAction->setIconText(tr("Run"));
    m_saveProjectAction->setText(tr("Save"));
    m_projectHistoryAction->setText(tr("Project history..."));
    m_saveProjectAsAction->setText(tr("Save As..."));
    m_blueprintToolbar->setWindowTitle(tr("Blueprint"));
    m_editMenu->setTitle(tr("Edit"));
    m_menuUndoAction->setText(tr("Undo"));
    m_menuRedoAction->setText(tr("Redo"));
    for (auto *action : {m_newV2Action, m_openV2Action, m_saveProjectAction, m_menuUndoAction, m_menuRedoAction})
        action->setToolTip(tr("%1 (%2)").arg(action->text(), action->shortcut().toString(QKeySequence::NativeText)));
    m_viewMenu->setTitle(tr("View"));
    m_aiMenu->setTitle(tr("AI"));
    m_aiSettingsAction->setText(tr("AI Settings..."));
    m_generateAction->setText(tr("Generate runtime module"));
    m_cancelGenerationAction->setText(tr("Cancel generation"));
    m_resumeReviewAction->setText(tr("Resume review"));
    updateModePermissions();
    m_languageMenu->setTitle(tr("Language"));
    m_englishLanguageAction->setText(tr("English"));
    m_chineseLanguageAction->setText(tr("Chinese"));
    m_themeMenu->setTitle(tr("Theme"));
    m_lightThemeAction->setText(tr("Light"));
    m_darkThemeAction->setText(tr("Dark"));

    m_buildDock->setWindowTitle(tr("Build and export"));
    m_workspaceDock->setWindowTitle(tr("Workspace Editor"));
    m_workspaceDockAction->setText(tr("Workspace Editor"));
    m_buildDockAction->setText(tr("Build and export"));
    m_buildDockAction->setIconText(tr("Output settings"));
    m_buildDockAction->setToolTip(tr("Show or hide workspace paths, CMake options and build output"));
    m_resetLayoutAction->setText(tr("Reset Layout"));
    m_workspacePathEdit->setToolTip(tr("Workspace root containing generated-project"));
    m_cmakeExecutableEdit->setToolTip(tr("Use CMake 3.22 or later from PATH, or enter its full executable path."));
    m_generatorEdit->setToolTip(tr("For Ninja, add the directory containing ninja to PATH before opening the editor."));
    m_qtPrefixEdit->setToolTip(tr("Choose the Qt 6 kit root containing lib/cmake/Qt6/Qt6Config.cmake."));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    m_configureArgumentsEdit->setPlaceholderText(
        tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    const auto labelDirectory = [this](QLineEdit *field, QPushButton *browse, const QString &label) {
        setFormLabel(m_buildForm, field->parentWidget(), label);
        field->setAccessibleName(label);
        browse->setText(tr("Browse..."));
        browse->setAccessibleName(browse->text() + QStringLiteral(" — ") + label);
    };
    labelDirectory(m_workspacePathEdit, m_browseWorkspaceButton, tr("Workspace root"));
    labelDirectory(m_buildDirectoryEdit, m_browseBuild, tr("Build directory"));
    labelDirectory(m_exportTargetEdit, m_browseExport, tr("Empty export directory"));
    setFormLabel(m_buildForm, m_cmakeExecutableEdit, tr("CMake executable"));
    setFormLabel(m_buildForm, m_configureArgumentsEdit, tr("Configure arguments"));
    m_buildProjectButton->setText(tr("Build"));
    m_exportProjectButton->setText(tr("Export project"));
    m_toolbarBuildAction->setText(tr("Build"));
    m_toolbarExportAction->setText(tr("Export"));
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));

    // The check result was already translated above. Retire only messages
    // that still belong to the previous language.
    if (statusBar()->currentMessage() != m_v2CheckMessage)
        statusBar()->clearMessage();
}

void MainWindow::setBuildToolConfiguration(const QString &cmakeExecutable,
                                           const QStringList &configureArguments,
                                           const QStringList &buildArguments)
{
    m_cmakeExecutableEdit->setText(cmakeExecutable);
    m_configureArgumentsEdit->setText(encodeCommandArguments(configureArguments));
    m_buildArguments = buildArguments;
}

QString MainWindow::selectedV2NodeId() const
{
    if (!m_v2Mode || !m_v2View || !m_v2CompileContext) {
        return {};
    }
    const int index = m_v2View->selectedSourceIndex();
    if (index < 0) {
        return {};
    }
    const QJsonArray nodes = m_v2Accepted.value(QStringLiteral("readResult")).toObject()
                                 .value(QStringLiteral("nodes")).toArray();
    if (index >= nodes.size()) {
        return {};
    }
    const QString nodeId = nodes.at(index).toObject().value(QStringLiteral("nodeId")).toString();
    if (nodeId.isEmpty()) {
        return {};
    }
    int occurrences = 0;
    for (const QJsonValue &entry : nodes) {
        if (entry.toObject().value(QStringLiteral("nodeId")).toString() == nodeId) {
            ++occurrences;
        }
    }
    if (occurrences != 1) {
        return {};
    }
    for (const BlueprintNode &node : m_v2CompileContext->document.nodes) {
        if (node.id == nodeId) {
            return nodeId;
        }
    }
    return {};
}

void MainWindow::invalidateV2GenerationContext(const QString &reason, bool clearCompiledPlan, bool showFeedback)
{
    m_plan.reset();
    invalidateBuild();
    if (clearCompiledPlan) {
        ++m_v2SemanticEpoch;
        cancelV2Compile();
        m_v2CompileContext.reset();
        if (m_v2Uncertain) {
            m_v2CompileState = V2CompileState::Uncertain;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        } else if (isV2SemanticModified()) {
            // Retire the check for the previous snapshot, preserving newer feedback.
            if (!m_v2CheckMessage.isEmpty()) {
                if (statusBar()->currentMessage() == m_v2CheckMessage) statusBar()->clearMessage();
                if (m_v2View && m_v2View->operationStatus() == m_v2CheckMessage)
                    m_v2View->setOperationStatus({});
                m_v2CheckMessage.clear();
            }
            m_v2CompileState = V2CompileState::UnsavedDraft;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        } else if (!reason.isEmpty()) {
            m_v2CompileState = V2CompileState::Failed;
            m_v2CompileError = reason;
            m_v2CompileErrorCode.clear();
        } else {
            m_v2CompileState = V2CompileState::None;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        }
    }
    const bool wasRegenerating = m_reviewRegenerating;
    m_reviewRegenerating = false;
    m_v2ActiveGeneration.reset();
    m_v2ReviewContext.reset();
    clearV2BlueprintWatcher();
    if (m_reviewDialog) {
        if (wasRegenerating) {
            m_reviewDialog->handleRegenerationCancelled();
        }
        m_reviewDialog->invalidateContext();
    }
    if (m_generationController->state() == GenerationController::State::Generating
        || m_generationController->state() == GenerationController::State::Success) {
        m_generationController->invalidateContext(BlueprintDocument{}, QString());
    }
    if (showFeedback && !reason.isEmpty()) {
        m_v2LastGenerationError = reason;
        statusBar()->showMessage(reason);
        if (m_v2View) {
            m_v2View->setOperationStatus(reason);
        }
    }
    updateModePermissions();
}

void MainWindow::cancelGeneration()
{
    m_plan.reset();
    if (m_v2Mode && !m_reviewRegenerating) {
        m_v2ActiveGeneration.reset();
        updateV2BlueprintWatcher();
    }
    m_generationController->cancel();
    updateGenerationUi();
}

void MainWindow::updateV2BlueprintWatcher()
{
    clearV2BlueprintWatcher();
    if (!m_v2Mode || !m_v2BlueprintWatcher || (!m_v2ActiveGeneration && !m_v2ReviewContext)
        || m_v2Directory.isEmpty()) {
        return;
    }
    const QString filePath = QDir(m_v2Directory).filePath(QStringLiteral("blueprint.json"));
    if (QFileInfo::exists(m_v2Directory)) {
        m_v2BlueprintWatcher->addPath(m_v2Directory);
    }
    if (QFileInfo::exists(filePath)) {
        m_v2BlueprintWatcher->addPath(filePath);
    }
}

void MainWindow::clearV2BlueprintWatcher()
{
    if (!m_v2BlueprintWatcher)
        return;
    const QStringList files = m_v2BlueprintWatcher->files();
    if (!files.isEmpty())
        m_v2BlueprintWatcher->removePaths(files);
    const QStringList dirs = m_v2BlueprintWatcher->directories();
    if (!dirs.isEmpty())
        m_v2BlueprintWatcher->removePaths(dirs);
}

void MainWindow::onV2BlueprintDiskChanged()
{
    if (!m_v2Mode || (!m_v2ActiveGeneration && !m_v2ReviewContext)) {
        clearV2BlueprintWatcher();
        return;
    }
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, &diskError)) {
        invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
    }
}

bool MainWindow::verifyV2SessionContext(const V2GenerationSession &session, QString *error, bool invalidateOnFailure)
{
    QString reason;
    const bool stateMatches = m_v2Mode
        && m_projectEpoch == session.projectEpoch
        && m_v2DocumentEpoch == session.documentEpoch
        && m_v2SemanticEpoch == session.semanticEpoch
        && m_v2Directory == session.directory
        && m_v2BaselineSourceText == session.sourceText
        && m_v2BaselineSha256 == session.sourceSha256
        && m_v2Registry == session.registry
        && m_v2CompileContext.has_value()
        && m_v2CompileContext->documentSha256 == session.documentSha256
        && m_v2CompileContext->coreIrSha256 == session.coreIrSha256
        && m_v2CompileContext->unitIrSha256 == session.unitIrSha256
        && m_v2CompileContext->targetIR == session.targetIR
        && !isV2SemanticModified()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && normalizedProjectDirectory(m_workspacePathEdit->text()) == session.workspace;
    if (!stateMatches) {
        reason = tr("The Blueprint context changed. Acceptance is disabled.");
    } else if (!verifyV2DiskBlueprintUnchanged(session.directory, session.sourceText, session.sourceSha256, &reason)) {
    } else if (!validateV2OutputPath(session.workspace, /*mustExist=*/true, session.directory, session.canonicalDirectory,
                                     tr("Generated workspace"), &reason)) {
    }
    if (!reason.isEmpty()) {
        if (error) *error = reason;
        if (invalidateOnFailure) {
            ++m_v2SemanticEpoch;
            cancelV2Compile();
            m_v2CompileContext.reset();
            if (m_v2Uncertain) {
                m_v2CompileState = V2CompileState::Uncertain;
                m_v2CompileError.clear();
                m_v2CompileErrorCode.clear();
            } else if (isV2SemanticModified()) {
                m_v2CompileState = V2CompileState::UnsavedDraft;
                m_v2CompileError.clear();
                m_v2CompileErrorCode.clear();
            } else {
                m_v2CompileState = V2CompileState::Failed;
                m_v2CompileError = reason;
                m_v2CompileErrorCode.clear();
            }
            m_v2ActiveGeneration.reset();
            m_v2ReviewContext.reset();
            clearV2BlueprintWatcher();
            m_v2LastGenerationError = reason;
            statusBar()->showMessage(reason);
            if (m_v2View) m_v2View->setOperationStatus(reason);
            updateModePermissions();
        }
        return false;
    }
    return true;
}

void MainWindow::showGenerationPlan()
{
    if (!m_planAction->isEnabled() || !isV2GenerationAvailable()) return;
    const auto compiled = *m_v2CompileContext;
    const auto workspace = m_workspacePathEdit->text();
    QString error;
    const auto workspaceReady = [&] {
        if (!ProjectPaths::ensureWorkspace(compiled.directory, workspace, &error)) return false;
        if (!validateV2OutputPath(workspace, true, compiled.directory, compiled.canonicalDirectory,
                                  tr("Generated workspace"), &error)) return false;
        const QDir directory(workspace);
        return (directory.isReadable()
                && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
            || verifyV2GeneratedWorkspace(workspace, compiled.document, &error);
    };
    if (!workspaceReady()) {
        m_v2View->setOperationStatus(tr("%1 Choose an empty workspace or use Prepare output folders.").arg(error));
        focusOutputField(m_workspacePathEdit);
        return;
    }
    const bool needsModules = std::any_of(compiled.document.nodes.cbegin(), compiled.document.nodes.cend(),
        [](const auto &node) { return node.type == NodeType::LogicModule || node.type == NodeType::UiPage; });
    if (!needsModules) {
        QMessageBox question(QMessageBox::Question, tr("Create local project"),
            tr("This blueprint needs no AI requests. Create the project files in %1?").arg(workspace),
            QMessageBox::Yes | QMessageBox::Cancel, this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        if (question.exec() != QMessageBox::Yes || !m_planAction->isEnabled() || !isV2GenerationAvailable()
            || compiled.projectEpoch != m_projectEpoch || compiled.documentEpoch != m_v2DocumentEpoch
            || compiled.semanticEpoch != m_v2SemanticEpoch || workspace != m_workspacePathEdit->text())
            return;
        if (!snapshotProject(workspace, tr("Before generation"), &error)) {
            m_v2View->setOperationStatus(error);
            return;
        }
        invalidateBuild();
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
            || !workspaceReady()
            || !ProjectScaffolder::createRuntime(compiled.document, workspace, &error)) {
            m_v2View->setOperationStatus(error);
            return;
        }
        m_v2View->setOperationStatus(tr("Local project ready to build. No AI requests were sent."));
        return;
    }
    const auto identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                  compiled.coreIrSha256, compiled.unitIrSha256);
    const auto provider = AiProviderSettings::load(QSettings());
    GenerationPlanDialog dialog(compiled.document, workspace, identity, provider, this);
    if (dialog.exec() != QDialog::Accepted || !isV2GenerationAvailable()
        || compiled.projectEpoch != m_projectEpoch || compiled.documentEpoch != m_v2DocumentEpoch
        || compiled.semanticEpoch != m_v2SemanticEpoch || workspace != m_workspacePathEdit->text()
        || !m_planAction->isEnabled()) return;
    if (!dialog.resumeNode().isEmpty()) {
        resumeReview(dialog.resumeNode(), /*example=*/false, provider);
        return;
    }
    const auto nodes = dialog.selectedNodes();
    if (nodes.isEmpty()) return;
    m_plan = GenerationPlan{nodes, workspace, identity, provider, m_projectEpoch, m_v2DocumentEpoch,
                            m_v2SemanticEpoch, int(nodes.size())};
    advanceGenerationPlan();
}

void MainWindow::advanceGenerationPlan()
{
    if (!m_plan) return;
    const auto settings = AiProviderSettings::load(QSettings());
    const auto &plan = *m_plan;
    if (plan.remaining.isEmpty() || !isV2GenerationAvailable() || m_v2Dialog || m_reviewDialog
        || m_projectEpoch != plan.projectEpoch || m_v2DocumentEpoch != plan.documentEpoch
        || m_v2SemanticEpoch != plan.semanticEpoch || plan.workspace != m_workspacePathEdit->text()
        || !sameProvider(settings, plan.provider)
        || m_buildService->isRunning() || m_runtime->isRunning()) {
        m_plan.reset();
        m_v2View->setOperationStatus(tr("Generation stopped. Check the project, workspace and model before continuing."));
        updateGenerationUi();
        return;
    }
    // A provider may synchronously fail and clear the queue.
    const auto id = plan.remaining.first().nodeId;
    generateNode(id);
    if (m_plan && !m_reviewDialog && !m_v2ActiveGeneration) {
        m_plan.reset();
        updateGenerationUi();
    }
}

void MainWindow::finishPlannedReview(const QString &nodeId, const QString &sessionId)
{
    if (!m_plan || m_plan->remaining.isEmpty() || m_plan->remaining.first().nodeId != nodeId) return;
    if (!m_plan->currentReviewAccepted
        || !GenerationPlanDialog::accepted(m_plan->workspace, nodeId, m_plan->sourceIdentity, sessionId)) {
        m_plan.reset();
        m_v2View->setOperationStatus(tr("Queue stopped. Open the generation plan to check remaining modules and reviews."));
        return;
    }
    m_plan->currentReviewAccepted = false;
    m_plan->remaining.removeFirst();
    if (m_plan->remaining.isEmpty()) {
        m_plan.reset();
        m_v2View->setOperationStatus(tr("Selected modules accepted. Check any remaining modules before building."));
    } else {
        // Leave the previous modal dialog's destruction stack before showing another.
        QTimer::singleShot(0, this, &MainWindow::advanceGenerationPlan);
    }
}

void MainWindow::startGeneration()
{
    if (!m_v2Mode || !m_generateAction->isEnabled() || m_plan)
        return;
    generateNode(selectedV2NodeId());
}

void MainWindow::generateNode(const QString &nodeId)
{
    if (!m_v2Mode || isOfflineContext(m_workspacePathEdit->text()))
        return;
    if (!m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog
        || m_generationController->state() == GenerationController::State::Generating)
        return;
    if (m_v2Uncertain) {
        const QString message = tr("Save outcome unknown. Inspect the file and explicitly reload before generating.");
        m_v2LastGenerationError = message;
        statusBar()->showMessage(message);
        m_v2View->setOperationStatus(message);
        updateGenerationUi();
        return;
    }
    if (isV2SemanticModified()) {
        const QString message = tr("Save Blueprint semantic changes before generating.");
        m_v2LastGenerationError = message;
        statusBar()->showMessage(message);
        m_v2View->setOperationStatus(message);
        updateGenerationUi();
        return;
    }
    if (!canUseV2BuildExport()) {
        const QString message = m_v2CompileError.isEmpty()
            ? tr("Blueprint cannot generate until compilation succeeds.")
            : tr("Blueprint cannot generate: %1").arg(compileHint());
        m_v2LastGenerationError = message;
        statusBar()->showMessage(message);
        m_v2View->setOperationStatus(message);
        updateGenerationUi();
        return;
    }
    const auto compiled = *m_v2CompileContext;
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &diskError)) {
        invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
        return;
    }
    if (nodeId.isEmpty())
        return;
    const QString workspace = m_workspacePathEdit->text();
    QString pathError;
    const bool validPath = ProjectPaths::ensureWorkspace(compiled.directory, workspace, &pathError)
        && validateV2OutputPath(workspace, /*mustExist=*/true, compiled.directory,
                                                compiled.canonicalDirectory, tr("Generated workspace"), &pathError);
    if (validPath && !m_plan) {
        // Leave invalid workspaces to the scaffold checks below. They can name
        // the exact untracked or modified file that prevented generation.
        const auto initial = ReviewStore::initialStatus(workspace, nodeId);
        if (initial == ReviewStore::InitialStatus::HistoryFull || initial == ReviewStore::InitialStatus::PendingBatch)
            pathError = GenerationPlanDialog::initialRequestError(initial);
    }
    // Before the first generation only the blueprint belongs to this project.
    // Leave any untracked output to the existing scaffold diagnostics.
    QJsonObject manifest;
    const bool existing = validPath && QFileInfo::exists(QDir(workspace).filePath("generation-manifest.json"));
    const bool legacy = existing && WorkspaceIo::loadManifestSnapshot(workspace, manifest, nullptr)
        && manifest.value("version") == 1;
    if (!validPath || !pathError.isEmpty()
        || !snapshotProject(existing && !legacy ? workspace : QString(), tr("Before generation"), &pathError)) {
        m_v2LastGenerationError = pathError;
        statusBar()->showMessage(pathError);
        m_v2View->setOperationStatus(pathError);
        updateGenerationUi();
        return;
    }
    m_v2LastGenerationError.clear();
    m_v2View->setOperationStatus({});
    m_generationNodeId = nodeId;
    invalidateBuild();
    // Capture before startRuntime(): injected clients may complete synchronously.
    m_generationSnapshot = compiled.document;
    V2GenerationSession session;
    session.projectEpoch = compiled.projectEpoch;
    session.documentEpoch = compiled.documentEpoch;
    session.semanticEpoch = compiled.semanticEpoch;
    session.directory = compiled.directory;
    session.canonicalDirectory = compiled.canonicalDirectory;
    session.sourceText = compiled.sourceText;
    session.sourceSha256 = compiled.sourceSha256;
    session.registry = compiled.registry;
    session.targetIR = compiled.targetIR;
    session.documentSha256 = compiled.documentSha256;
    session.coreIrSha256 = compiled.coreIrSha256;
    session.unitIrSha256 = compiled.unitIrSha256;
    session.workspace = normalizedProjectDirectory(workspace);
    session.nodeId = nodeId;
    session.provider = m_plan ? m_plan->provider : AiProviderSettings::load(QSettings());
    m_v2ActiveGeneration = session;
    updateV2BlueprintWatcher();

    QPointer<MainWindow> owner(this);
    const auto planned = m_plan ? std::optional{m_plan->remaining.first()} : std::nullopt;
    auto contextGuard = [owner, session, planned](QString *error) -> bool {
        if (!owner) {
            if (error) *error = MainWindow::tr("The Blueprint window is no longer available.");
            return false;
        }
        if (!owner->verifyV2SessionContext(session, error, /*invalidateOnFailure=*/true)) return false;
        // Check the exact review displayed in the preview, before sending and
        // again before persisting. Another instance may have cancelled a retry.
        if (planned && (!owner->m_plan || !GenerationPlanDialog::canRequest(
                session.workspace, *planned, owner->m_plan->sourceIdentity))) {
            const auto reason = GenerationPlanDialog::tr("Review changed. Reopen the generation plan to confirm.");
            owner->m_v2View->setOperationStatus(reason);
            if (error) *error = reason;
            return false;
        }
        return true;
    };
    const bool started = m_generationController->startRuntime(
        m_generationSnapshot, m_generationNodeId, workspace, session.provider,
        std::move(contextGuard));
    if (!started) {
        m_plan.reset();
        m_v2ActiveGeneration.reset();
        updateV2BlueprintWatcher();
    }
    updateGenerationUi();
}

void MainWindow::openReviewDialog(const BlueprintDocument &snapshot,
                                  const QString &workspace,
                                  ProjectScaffolder::Mode mode,
                                  ReviewSession session,
                                  const V2GenerationSession &v2Session)
{
    QPointer<MainWindow> owner(this);

    invalidateBuild();
    CandidateReviewDialog::ReviewIntegration integration;
    const auto sessionId = session.id;
    integration.session = std::move(session);
    integration.beforeApply = [owner, workspace](QString *error) {
        return owner && owner->snapshotProject(workspace, MainWindow::tr("Before accepting code"), error);
    };
    // Resuming a review is independent of the queue. Keep the provider the
    // user saw even when the plan is stopped or an initial response was delayed.
    const auto confirmedProvider = v2Session.provider;
    if (v2Session.resumedWithoutPlan) {
        integration.requireProviderConfirmation = true;
        integration.providerModel = confirmedProvider.model;
        integration.providerOrigin = confirmedProvider.displayOrigin();
    }
    integration.regenerate = [owner, snapshot, workspace, mode, confirmedProvider](
                                 const ReviewSession &submitted, QString *error) -> bool {
        if (!owner || !owner->m_reviewDialog) {
            if (error) {
                *error = MainWindow::tr("The review dialog is no longer available.");
            }
            return false;
        }
        if (owner->m_reviewRegenerating
            || owner->m_generationController->state() == GenerationController::State::Generating) {
            if (error) {
                *error = MainWindow::tr("Another generation is already in progress.");
            }
            return false;
        }

        if (!owner->m_v2Mode || !owner->m_v2ReviewContext.has_value()
            || owner->isOfflineContext(workspace)
            || !owner->m_v2Operation.isEmpty() || owner->m_v2Dialog) {
            if (error) {
                *error = MainWindow::tr("The Blueprint context changed. Regeneration is disabled.");
            }
            owner->m_reviewDialog->invalidateContext();
            return false;
        }
        const auto activeReview = *owner->m_v2ReviewContext;
        if (!owner->verifyV2SessionContext(activeReview, error, /*invalidateOnFailure=*/true)) {
            if (owner && owner->m_reviewDialog) {
                owner->m_reviewDialog->invalidateContext();
            }
            return false;
        }
        auto contextGuard = [owner, activeReview](QString *guardError) -> bool {
            if (!owner) {
                if (guardError) {
                    *guardError = MainWindow::tr("The Blueprint window is no longer available.");
                }
                return false;
            }
            const bool ok = owner->verifyV2SessionContext(activeReview, guardError,
                                                          /*invalidateOnFailure=*/true);
            if (!ok && owner && owner->m_reviewDialog) {
                owner->m_reviewDialog->invalidateContext();
            }
            return ok;
        };

        const auto settings = AiProviderSettings::load(QSettings());
        if (!sameProvider(confirmedProvider, settings)) {
            owner->m_plan.reset();
            owner->updateGenerationUi();
            if (error) *error = MainWindow::tr("AI settings changed. Reopen the generation plan to confirm the provider.");
            return false;
        }
        if (!owner->snapshotProject(workspace, MainWindow::tr("Before regeneration"), error))
            return false;
        owner->m_reviewRegenerating = true;
        const bool started = owner->m_generationController->regenerate(
            snapshot, workspace, settings, mode,
            submitted, std::move(contextGuard));
        if (!owner) {
            return false;
        }
        if (!started) {
            if (owner->m_reviewRegenerating) {
                owner->m_reviewRegenerating = false;
                if (error && error->isEmpty()) {
                    const QString ctrlErr = owner->m_generationController->errorMessage();
                    *error = ctrlErr.isEmpty()
                        ? MainWindow::tr("Could not start regeneration.")
                        : ctrlErr;
                }
            }
            owner->updateGenerationUi();
            return false;
        }
        owner->updateGenerationUi();
        return true;
    };
    integration.cancelRegenerate = [owner]() {
        if (owner && owner->m_reviewRegenerating) {
            owner->cancelGeneration();
        }
    };
    // Bundled candidates are for local review only. Never submit a demo review
    // to an AI provider, even when credentials happen to be configured.
    const bool exampleReview = !integration.session.versions.isEmpty()
        && integration.session.versions.last().generationId == QStringLiteral("example_") + integration.session.nodeId;
    if (isOfflineContext(workspace) || exampleReview) {
        integration.regenerate = {};
        integration.allowComments = false;
    }

    m_v2ReviewContext = v2Session;
    auto reviewGuard = [owner, activeV2 = v2Session](QString *error) -> bool {
        if (!owner) {
            if (error) {
                *error = MainWindow::tr("The Blueprint window is no longer available.");
            }
            return false;
        }
        return owner->verifyV2SessionContext(activeV2, error, /*invalidateOnFailure=*/true);
    };
    auto *dialog = new CandidateReviewDialog(snapshot, workspace, std::move(integration),
                                       this, mode, std::move(reviewGuard));
    updateV2BlueprintWatcher();

    m_reviewDialog = dialog;
    connect(dialog, &CandidateReviewDialog::stopFollowingGenerationRequested, this, [this, dialog] {
        if (dialog != m_reviewDialog || !m_plan || m_plan->remaining.size() < 2) return;
        // Only drop future requests. The current review and any accepted files
        // stay intact, including a regeneration the user explicitly requested.
        m_plan.reset();
        m_v2View->setOperationStatus(tr("Further generation stopped. Accepted files were kept."));
        updateGenerationUi();
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::ApplicationModal);
    // Another window may have accepted the batch while this review was pending.
    // Only a completed local review can authorize the next request.
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (m_plan && m_reviewDialog == dialog)
            m_plan->currentReviewAccepted = dialog->canContinueGeneration();
    });
    connect(dialog, &QObject::destroyed, this, [this, nodeId = v2Session.nodeId, sessionId, exampleReview](QObject *object) {
        if (m_reviewDialog.isNull() || QPointer<QObject>(m_reviewDialog).data() == object) {
            // QWidget may emit destroyed before clearing QPointer. Callbacks can refresh the UI.
            m_reviewDialog.clear();
            if (m_reviewRegenerating) {
                m_reviewRegenerating = false;
                m_generationController->cancel();
            }
            if (m_v2ReviewContext) {
                m_v2ReviewContext.reset();
                updateV2BlueprintWatcher();
                if (exampleReview) showExampleReviewProgress();
            }
            finishPlannedReview(nodeId, sessionId);
        }
        updateGenerationUi();
    });
    dialog->show();
    updateGenerationUi();
}

void MainWindow::resumeReview(const QString &requestedNode, bool example,
                              std::optional<AiProviderSettings> plannedProvider)
{
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog
        || m_generationController->state() == GenerationController::State::Generating) {
        return;
    }
    const auto failV2 = [this](const QString &message) {
        m_v2LastGenerationError = message;
        statusBar()->showMessage(message);
        if (m_v2View) {
            m_v2View->setOperationStatus(message);
        }
        updateGenerationUi();
    };
    if (m_v2Uncertain) {
        failV2(tr("Save outcome unknown. Inspect the file and explicitly reload before resuming review."));
        return;
    }
    if (isV2SemanticModified()) {
        failV2(tr("Save Blueprint semantic changes before resuming review."));
        return;
    }
    if (!canUseV2BuildExport()) {
        const QString message = m_v2CompileError.isEmpty()
            ? tr("Blueprint cannot resume review until compilation succeeds.")
            : tr("Blueprint cannot resume review: %1").arg(compileHint());
        failV2(message);
        return;
    }
    const auto compiled = *m_v2CompileContext;
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                        compiled.sourceSha256, &diskError)) {
        invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
        return;
    }
    const QString nodeId = requestedNode.isEmpty() ? selectedV2NodeId() : requestedNode;
    if (nodeId.isEmpty() || (example &&
        (m_exampleWorkspace.isEmpty() || QDir(m_workspacePathEdit->text()) != QDir(m_exampleWorkspace)
         || !EditorExample::matchesSourceDigest(compiled.sourceSha256)))) {
        return;
    }
    const QString workspace = m_workspacePathEdit->text();
    QString pathError;
    if (!validateV2OutputPath(workspace, /*mustExist=*/true, compiled.directory,
                              compiled.canonicalDirectory, tr("Generated workspace"), &pathError)) {
        failV2(pathError);
        return;
    }
    QString workspaceError;
    if (!verifyV2GeneratedWorkspace(workspace, compiled.document, &workspaceError)) {
        failV2(workspaceError);
        return;
    }
    QString loadError;
    auto loaded = ReviewStore::loadLatest(workspace, nodeId, &loadError);
    if (!loaded) {
        failV2(loadError.isEmpty()
                   ? tr("No saved review found for the selected node in this workspace.")
                   : tr("Cannot open saved review: %1").arg(loadError));
        return;
    }
    const QString expectedIdentity = v2ReviewSourceIdentity(
        compiled.sourceSha256, compiled.documentSha256,
        compiled.coreIrSha256, compiled.unitIrSha256);
    if (loaded->versions.isEmpty() || loaded->sourceIdentity != expectedIdentity
        || (example && loaded->versions.last().generationId != QStringLiteral("example_") + nodeId)) {
        failV2(tr("Saved review does not match the current Blueprint source."));
        return;
    }
    V2GenerationSession session;
    session.projectEpoch = compiled.projectEpoch;
    session.documentEpoch = compiled.documentEpoch;
    session.semanticEpoch = compiled.semanticEpoch;
    session.directory = compiled.directory;
    session.canonicalDirectory = compiled.canonicalDirectory;
    session.sourceText = compiled.sourceText;
    session.sourceSha256 = compiled.sourceSha256;
    session.registry = compiled.registry;
    session.targetIR = compiled.targetIR;
    session.documentSha256 = compiled.documentSha256;
    session.coreIrSha256 = compiled.coreIrSha256;
    session.unitIrSha256 = compiled.unitIrSha256;
    session.workspace = normalizedProjectDirectory(workspace);
    session.nodeId = nodeId;
    session.provider = plannedProvider ? *plannedProvider : AiProviderSettings::load(QSettings());
    session.resumedWithoutPlan = !plannedProvider;

    m_v2LastGenerationError.clear();
    if (!m_exampleWorkspace.isEmpty() && QDir(workspace) == QDir(m_exampleWorkspace)) {
        clearExampleReviewProgress();
    } else if (m_v2View) {
        m_v2View->setOperationStatus({});
    }
    m_generationNodeId = nodeId;
    m_generationSnapshot = compiled.document;
    openReviewDialog(m_generationSnapshot, workspace, ProjectScaffolder::Mode::LinearRuntime,
                     std::move(*loaded), session);
}

void MainWindow::invalidateGenerationContext()
{
    m_plan.reset();
    if (m_v2Mode) {
        m_v2LastGenerationError.clear();
        const QString currentWorkspace = normalizedProjectDirectory(m_workspacePathEdit->text());
        const bool activeMatches = !m_v2ActiveGeneration || m_v2ActiveGeneration->workspace == currentWorkspace;
        const bool reviewMatches = !m_v2ReviewContext || m_v2ReviewContext->workspace == currentWorkspace;
        if (!activeMatches || !reviewMatches) {
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/false, /*showFeedback=*/false);
            return;
        }
        updateGenerationUi();
    }
}

void MainWindow::updateGenerationUi()
{
    if (!m_generationController)
        return;
    const auto workspace = m_workspacePathEdit->text();
    // Selection changes refresh the UI frequently. Only cache the display
    // decision. Both AI entry points recheck the actual workspace on disk.
    if (m_v2Mode && !m_offlineProject && m_checkedWorkspace != workspace) {
        m_checkedWorkspace = workspace;
        m_offlineWorkspace = EditorExample::isOfflineDirectory(workspace);
    }
    const bool offline = m_v2Mode && (m_offlineProject || m_offlineWorkspace);
    const bool generating = m_generationController->state() == GenerationController::State::Generating;
    if (m_reviewDialog)
        m_reviewDialog->setFollowingGenerationPending(m_plan && m_plan->remaining.size() > 1);
    const bool idle = !generating && !m_plan && !m_reviewDialog && !m_v2Dialog
        && !m_buildService->isRunning() && !m_runtime->isRunning();
    const bool canBuild = idle && (!m_v2Mode || canUseV2BuildExport()) && m_v2Operation.isEmpty();
    m_toolbarBuildAction->setEnabled(canBuild);
    m_buildProjectButton->setEnabled(canBuild);
    m_openProjectFolder->setEnabled(m_v2Mode);
    m_projectHistoryAction->setEnabled(m_v2Mode && idle && !offline && !m_v2Uncertain && m_v2Operation.isEmpty());
    m_copyProjectPath->setEnabled(m_v2Mode);
    m_exportProjectButton->setEnabled(canBuild);
    m_toolbarExportAction->setEnabled(canBuild);
    m_runAction->setEnabled(m_v2Mode && canBuild && !m_runtime->executablePath().isEmpty());
    m_runAction->setVisible(!m_runtime->isRunning());
    m_stopAction->setVisible(m_runtime->isRunning());
    m_aiSettingsAction->setEnabled(!offline && !m_plan && !generating && m_v2Operation.isEmpty());
    m_planAction->setVisible(!offline);
    m_generateAction->setVisible(!offline);
    m_cancelGenerationAction->setVisible(!offline || generating || m_plan.has_value());
    m_planAction->setEnabled(!offline && idle && canUseV2BuildExport());
    m_prepareOutputAction->setEnabled(!m_offlineProject && idle && canUseV2BuildExport());
    m_checkAction->setEnabled(m_v2Mode && idle && m_v2Operation.isEmpty() && !m_v2Uncertain
        && (m_v2Baseline["writable"].toBool() || !isV2SemanticModified())
        && m_v2CompileState != V2CompileState::Compiling);
    const bool example = !m_exampleWorkspace.isEmpty() && QDir(workspace) == QDir(m_exampleWorkspace)
        && canUseV2BuildExport()
        && EditorExample::matchesSourceDigest(m_v2CompileContext->sourceSha256);
    if (!example) clearExampleReviewProgress();
    for (auto *action : {m_reviewCompute, m_reviewResult}) {
        action->setVisible(example);
        action->setEnabled(example && idle);
    }
    if (m_v2Mode) {
        const auto state = m_generationController->state();
        const bool busy = !m_v2Operation.isEmpty() || m_v2Dialog != nullptr;
        const bool compiledReady = canUseV2BuildExport();
        const QString selectedId = compiledReady ? selectedV2NodeId() : QString();
        bool runtimeGeneratable = false;
        if (compiledReady && !selectedId.isEmpty()) {
            for (const auto &node : m_v2CompileContext->document.nodes) {
                if (node.id == selectedId) {
                    runtimeGeneratable = node.type == NodeType::LogicModule || node.type == NodeType::UiPage;
                    break;
                }
            }
        }
        const bool canStart = compiledReady && !busy && idle;
        m_generateAction->setEnabled(runtimeGeneratable && canStart && !offline);
        m_cancelGenerationAction->setEnabled(state == GenerationController::State::Generating || m_plan.has_value());
        m_resumeReviewAction->setEnabled(
            runtimeGeneratable && canStart && !m_workspacePathEdit->text().trimmed().isEmpty());

        QString status;
        QString tooltip;
        if (m_runtime->isRunning()) {
            status = tr("Generated application running");
        } else if (m_buildService->isRunning()) {
            status = tr("Building project…");
        } else if (m_v2Uncertain) {
            status = tr("Reload required before generating");
        } else if (isV2SemanticModified()) {
            status = tr("Save changes before generating");
        } else if (m_v2CompileState == V2CompileState::Compiling) {
            status = tr("Checking generation capability…");
        } else if (!compiledReady) {
            status = tr("Generation unavailable");
            tooltip = compileHint();
        } else if (!m_v2LastGenerationError.isEmpty() && state != GenerationController::State::Generating) {
            status = tr("Failed: %1").arg(m_v2LastGenerationError);
            tooltip = m_v2LastGenerationError;
        } else if (offline) {
            status = tr("Offline example — AI generation disabled");
        } else {
            switch (state) {
            case GenerationController::State::Idle:
                status = runtimeGeneratable
                    ? tr("Ready to generate")
                    : tr("Blueprint ready — select a LogicModule or UiPage node");
                break;
            case GenerationController::State::Generating: status = tr("Generating"); break;
            case GenerationController::State::Success: status = tr("Candidates generated"); break;
            case GenerationController::State::Failed:
                status = tr("Failed: %1").arg(m_generationController->errorMessage()); break;
            case GenerationController::State::Cancelled: status = tr("Cancelled"); break;
            }
            if (!m_generationNodeId.isEmpty() && state != GenerationController::State::Idle) {
                status = tr("%1: %2").arg(m_generationNodeId, status);
            }
        }
        if (m_plan)
            status = tr("Queue %1/%2 · %3").arg(m_plan->total - m_plan->remaining.size() + 1)
                         .arg(m_plan->total).arg(m_plan->remaining.first().nodeId);
        const bool checkFailed = m_v2CompileState == V2CompileState::Failed && !tooltip.isEmpty();
        const QString runIssue = canBuild ? m_runtime->unavailableReason() : QString();
        const QString next = m_runtime->isRunning() ? tr("Stop the running app before rebuilding")
            : m_buildService->isRunning() ? tr("Follow the build log in Output settings")
            : m_reviewDialog ? tr("Review the changes before accepting")
            : generating ? tr("Wait for the response or cancel generation")
            : m_v2Uncertain ? tr("Reopen the project to verify the saved files")
            : m_v2CompileState == V2CompileState::Compiling ? tr("Checking the blueprint…")
            : m_runAction->isEnabled() ? tr("Run or export the project")
            : checkFailed ? tooltip
            : !compiledReady ? tr("Save and check (F5)")
            : !runIssue.isEmpty() && m_runtime->requiresSingleConfigBuild()
                ? tr("Export, or rebuild with Ninja to run it here")
            : !runIssue.isEmpty() ? tr("Build this project before running it")
            : workspace.isEmpty() ? tr("Prepare output folders")
            : offline ? tr("Review the example files, then build")
            : tr("Review the generation plan, then build");
        const auto project = m_v2Accepted["readResult"].toObject()["document"].toObject()
                                 ["projectName"].toString(QFileInfo(m_v2Directory).fileName());
        m_buildSummary->setText(tr("%1 · %2 · Next: %3").arg(project, status, next));
        m_buildSummary->setToolTip(QDir::toNativeSeparators(m_v2Directory));
        // The message beside this label already names the repair. Keep room for both.
        m_nextStep->setText(tr("Next: %1").arg(checkFailed ? tr("Save and check (F5)") : next));
        m_nextStep->setToolTip(next);
        m_checkAction->setToolTip(m_checkAction->isEnabled() ? tr("Save and check the blueprint (F5)") : next);
        m_prepareOutputAction->setToolTip(m_offlineProject
            ? tr("The offline example uses its own output folders.")
            : m_prepareOutputAction->isEnabled() ? m_prepareOutputAction->text() : next);
        m_planAction->setToolTip(m_planAction->isEnabled() ? tr("Choose modules and confirm before generation") : next);
        m_generateAction->setToolTip(m_generateAction->isEnabled() ? tr("Generate the selected module only")
            : canStart ? tr("Select a logic module or page first") : next);
        m_resumeReviewAction->setToolTip(m_resumeReviewAction->isEnabled() ? tr("Resume review for the selected module")
            : canStart && !workspace.isEmpty() ? tr("Select a logic module or page first") : next);
        m_runAction->setToolTip(m_runAction->isEnabled() ? tr("Run the last successful build")
            : !runIssue.isEmpty() ? runIssue
            : canBuild ? tr("Build this project before running it") : next);
        for (auto *action : {m_toolbarBuildAction, m_toolbarExportAction})
            action->setToolTip(canBuild ? action->text() : next);
        m_buildProjectButton->setToolTip(m_toolbarBuildAction->toolTip());
        m_exportProjectButton->setToolTip(m_toolbarExportAction->toolTip());
        m_generationStatus->setText(status);
        m_generationStatus->setToolTip(tooltip);
        return;
    }
    m_prepareOutputAction->setToolTip(tr("Open a project to prepare its output folders."));
    m_buildSummary->setText(tr("Open a project or choose a workspace in Advanced settings."));
    m_generationStatus->setToolTip({});
    m_generateAction->setEnabled(false);
    m_cancelGenerationAction->setEnabled(false);
    m_resumeReviewAction->setEnabled(false);
    m_nextStep->clear();
    m_generationStatus->clear();
}

void MainWindow::showValidationDiagnostics()
{
    const QVector<BlueprintDiagnostic> diagnostics = m_generationController->diagnostics();
    if (m_generationController->state() != GenerationController::State::Failed
        || diagnostics.isEmpty()) {
        return;
    }
    // A blueprint structure error is not an AI failure, so it gets its own report
    // instead of only the generic status bar message.
    ValidationDiagnosticsDialog dialog(diagnostics, this);
    dialog.exec();
}

void MainWindow::applyWorkspacePathEdit()
{
    const QString path = m_workspacePathEdit->text();
    if (!m_workspaceBrowser->setWorkspacePath(path)) {
        const QSignalBlocker blocked(m_workspacePathEdit);
        m_workspacePathEdit->setText(m_workspaceBrowser->workspacePath());
    }
}

void MainWindow::browseWorkspace()
{
    // Opening the picker must not commit a pending path through editingFinished.
    const QString inputBeforeDialog = m_workspacePathEdit->text();
    const quint64 epoch = m_projectEpoch;
    const bool inV2 = m_v2Mode;
    m_workspaceOperationPreflightActive = true;
    const QString activePath = m_workspaceBrowser->workspacePath();
    const QString initialDirectory = activePath.isEmpty()
        ? inputBeforeDialog : activePath;
    const QPointer<MainWindow> guard(this);
    const QString selected = QFileDialog::getExistingDirectory(
        this, tr("Select workspace directory"), initialDirectory);
    if (!guard)
        return;
    if (m_projectEpoch == epoch && m_v2Mode == inV2) {
        if (!selected.isEmpty() && m_workspaceBrowser->setWorkspacePath(selected)) {
            m_workspacePathEdit->setText(selected);
        } else {
            const QSignalBlocker blocked(m_workspacePathEdit);
            m_workspacePathEdit->setText(selected.isEmpty() ? inputBeforeDialog : activePath);
        }
    }
    m_workspaceOperationPreflightActive = false;
    m_workspaceOperationMousePressPending = false;
    m_deferredWorkspaceEdit = false;
}

void MainWindow::finishAbortedWorkspaceOperationClick()
{
    if (!m_workspaceOperationMousePressPending || m_workspaceOperationPreflightActive) return;
    m_workspaceOperationMousePressPending = false;
    if (!m_deferredWorkspaceEdit) return;
    m_deferredWorkspaceEdit = false;
    applyWorkspacePathEdit();
}

void MainWindow::focusOutputField(QLineEdit *field)
{
    m_buildDock->show();
    m_buildDock->raise();
    m_advancedBuild->setChecked(true);
    field->setFocus(Qt::OtherFocusReason);
    field->selectAll();
    QTimer::singleShot(0, field, [this, field] {
        if (!field->hasFocus()) return;
        const auto center = field->mapTo(m_buildFormScroll->widget(), field->rect().center());
        m_buildFormScroll->ensureVisible(center.x(), center.y(), 0, field->height() / 2 + EditorTheme::SpaceSmall);
    });
}

void MainWindow::reportBuildFailure(const BuildResult &result)
{
    m_buildDock->show();
    m_advancedBuild->setChecked(true);
    appendBuildLog(tr("Build failed: %1\n").arg(result.error));
    const auto hint = [this](QLineEdit *field, const QString &message) {
        // A changed project or tool setting invalidates the old build context.
        if (m_lastBuildDirectory.isEmpty())
            appendBuildLog(message);
        else
            reportOutputIssue(field, message);
    };
    if (result.cmakeFailedToStart) {
        hint(m_cmakeExecutableEdit, tr("Cannot start CMake. Check the CMake executable in Advanced settings. Install CMake 3.22 or later and enter the full path to cmake.\n"));
        return;
    }
    // Build output includes both stages. Do not turn an earlier configure warning
    // into the diagnosis for an unrelated compiler or linker failure.
    if (result.buildStarted)
        return;
    const auto reported = [&result](const QString &token) {
        return result.standardOutput.contains(token, Qt::CaseInsensitive)
            || result.standardError.contains(token, Qt::CaseInsensitive);
    };
    if (reported("CMake 3.22 or higher is required"))
        hint(m_cmakeExecutableEdit, tr("Upgrade to CMake 3.22 or later. Check cmake --version and select the new executable in Advanced settings.\n"));
    else if (reported("does not match the generator used previously")
             || reported("does not match the source") || reported("where CMakeCache.txt was created"))
        hint(m_buildDirectoryEdit, tr("CMake cached a different source or generator. Choose a new empty build directory and retry.\n"));
    else if (reported("could not create named generator"))
        hint(m_generatorEdit, tr("Unknown generator. Run cmake --help for available names and enter one name, such as Ninja.\n"));
    else if (reported("CMAKE_MAKE_PROGRAM") || reported("unable to find a build program"))
        hint(m_generatorEdit, tr("Build tool unavailable. Install the selected generator's tool and add it to PATH. For Ninja, check ninja --version and restart the editor.\n"));
    else if (reported("Qt6Config.cmake") || reported("qt6-config.cmake") || reported("Qt6_FOUND")
             || reported("Qt6WidgetsConfig.cmake") || reported("Qt6TestConfig.cmake"))
        hint(m_qtPrefixEdit, tr("Qt 6 was not found or is incomplete. Set Qt installation to the matching kit root containing lib/cmake/Qt6. Check Qt Widgets and Qt Test.\n"));
    else if (reported("CMAKE_CXX_COMPILER") || reported("C++ compiler identification is unknown"))
        hint(m_configureArgumentsEdit, tr("Install a C++ compiler matching your Qt kit and add it to PATH. For MinGW, check g++ --version and restart the editor.\n"));
}

void MainWindow::reportOutputIssue(QLineEdit *field, const QString &message)
{
    if (m_v2Mode) m_v2View->setOperationStatus({});
    appendBuildLog(message.endsWith('\n') ? message : message + '\n');
    statusBar()->showMessage(message.trimmed());
    if (field) focusOutputField(field);
}

bool MainWindow::validateOutputDirectories(QLineEdit *destination)
{
    const bool exporting = destination == m_exportTargetEdit;
    const auto fail = [this, exporting](QLineEdit *field, const QString &detail) {
        reportOutputIssue(field, exporting ? tr("Export failed: %1\n").arg(detail)
                                           : tr("Build request rejected: %1\n").arg(detail));
        return false;
    };
    const auto workspace = m_workspacePathEdit->text();
    const auto &compiled = *m_v2CompileContext;
    QString error;
    if (!validateV2OutputPath(workspace, true, compiled.directory, compiled.canonicalDirectory,
                              tr("Generated workspace"), &error))
        return fail(m_workspacePathEdit, error);
    if (!validateV2OutputPath(destination->text(), exporting, compiled.directory, compiled.canonicalDirectory,
                              exporting ? tr("Export directory") : tr("Build directory"), &error))
        return fail(destination, error);
    if (outputFoldersOverlap(m_buildDirectoryEdit->text(), m_exportTargetEdit->text())) {
        return fail(destination, tr("Choose separate build and export folders. Neither folder can contain the other."));
    }
    return true;
}

void MainWindow::clearCompletedExport()
{
    m_lastExportIdentity.clear();
    m_openExportFolder->hide();
}

bool MainWindow::prepareWorkspaceOperation()
{
    if (!m_v2Operation.isEmpty()) return false;
    const bool inV2 = m_v2Mode;
    if (inV2 && !canUseV2BuildExport()) return false;
    m_buildDock->show();
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    const auto current = [this, inV2, epoch, v2DocEpoch, v2Semantic] {
        if (!m_v2Operation.isEmpty() || m_v2Mode != inV2 || m_projectEpoch != epoch) return false;
        if (inV2) return m_v2DocumentEpoch == v2DocEpoch && m_v2SemanticEpoch == v2Semantic && canUseV2BuildExport();
        return true;
    };
    m_workspaceOperationPreflightActive = true;
    const auto cleanup = qScopeGuard([this] {
        m_workspaceOperationPreflightActive = false;
        m_workspaceOperationMousePressPending = false;
        m_deferredWorkspaceEdit = false;
    });
    const QString target = m_workspacePathEdit->text();
    if (inV2) {
        QString pathError;
        if (!validateV2OutputPath(target, /*mustExist=*/true, m_v2CompileContext->directory,
                                  m_v2CompileContext->canonicalDirectory, tr("Generated workspace"), &pathError)) {
            reportOutputIssue(m_workspacePathEdit, pathError);
            return false;
        }
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            appendBuildLog(diskError + QLatin1Char('\n'));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return false;
        }
    }
    const bool switched = m_workspaceBrowser->setWorkspacePath(target);
    // Both source prompts may dispatch a Reader reply or another project transition.
    if (!current()) return false;
    if (!switched) {
        const QSignalBlocker blocked(m_workspacePathEdit);
        m_workspacePathEdit->setText(m_workspaceBrowser->workspacePath());
    }
    const bool ready = switched && m_workspaceBrowser->requestCanDiscardChanges();
    return current() && ready;
}

void MainWindow::startBuild()
{
    if (m_runtime->isRunning() || m_buildService->isRunning()) return;
    invalidateBuild();
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    BuildRequest request;
    const QString workspace = m_workspacePathEdit->text();
    request.buildDirectory = m_buildDirectoryEdit->text();
    if (workspace.isEmpty() || request.buildDirectory.isEmpty()) {
        reportOutputIssue(workspace.isEmpty() ? m_workspacePathEdit : m_buildDirectoryEdit,
                          tr("Build request rejected: workspace and build paths must not be empty.\n"));
        return;
    }
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        QString pathError;
        if (!validateOutputDirectories(m_buildDirectoryEdit)) return;
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            m_advancedBuild->setChecked(true);
            appendBuildLog(tr("Build request rejected: %1\n").arg(diskError));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
            reportOutputIssue(m_workspacePathEdit, tr("Build request rejected: %1\n").arg(pathError));
            return;
        }
        m_v2View->setOperationStatus({});
    }
    // Another project may have been saved here since this path was set.
    if (ProjectPaths::conflictsWithBlueprint(request.buildDirectory)) {
        const auto issue = tr("The build directory contains a blueprint project. Choose a different build directory.");
        m_advancedBuild->setChecked(true);
        appendBuildLog(tr("Build request rejected: %1\n").arg(issue));
        statusBar()->showMessage(issue);
        if (inV2) m_v2View->setOperationStatus(issue);
        m_buildDirectoryEdit->setFocus();
        m_buildDirectoryEdit->selectAll();
        return;
    }
    request.sourceDirectory = QDir(workspace)
                                  .filePath(QStringLiteral("generated-project"));
    request.cmakeExecutable = m_cmakeExecutableEdit->text();
    request.configureArguments = QProcess::splitCommand(m_configureArgumentsEdit->text());
    const auto generator = m_generatorEdit->text().trimmed();
    if (generator.startsWith(QLatin1Char('-'))) {
        reportOutputIssue(m_generatorEdit, tr("Enter a CMake generator name such as Ninja, without command-line options."));
        return;
    }
    if (!generator.isEmpty())
        request.configureArguments << "-G" << generator;
    if (!m_qtPrefixEdit->text().isEmpty())
        request.configureArguments << "-DCMAKE_PREFIX_PATH=" + m_qtPrefixEdit->text();
    request.buildArguments = m_buildArguments;
    QString error;
    appendBuildLog(tr("Starting configure for %1\n").arg(request.sourceDirectory));
    m_buildProjectButton->setEnabled(false);
    m_toolbarBuildAction->setEnabled(false);
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport()))) {
        updateModePermissions();
        return;
    }
    m_openBuildFolder->hide();
    m_lastBuildDirectory = QFileInfo(request.buildDirectory).absoluteFilePath();
    if (inV2) m_pendingBuild = request;
    using Field = BuildService::InvalidField;
    Field invalidField = Field::None;
    if (!m_buildService->start(request, &error, &invalidField)) {
        m_pendingBuild.reset();
        updateModePermissions();
        QLineEdit *field = nullptr;
        switch (invalidField) {
        case Field::CMakeExecutable:
            field = m_cmakeExecutableEdit;
            if (request.cmakeExecutable.trimmed().isEmpty())
                error = tr("Enter cmake or the full path to the CMake executable.");
            break;
        case Field::ConfigureArguments:
            field = m_configureArgumentsEdit;
            appendBuildLog(error + '\n');
            error = tr("Remove the reserved CMake option. Use the directory fields for source and build paths.");
            break;
        case Field::BuildDirectory: field = m_buildDirectoryEdit; break;
        case Field::SourceDirectory: field = m_workspacePathEdit; break;
        case Field::None: break;
        }
        reportOutputIssue(field, tr("Build request rejected: %1\n").arg(error));
        return;
    }
    updateModePermissions();
}

void MainWindow::invalidateBuild()
{
    m_pendingBuild.reset();
    m_runtime->invalidate();
    m_runAction->setEnabled(false);
    m_lastBuildDirectory.clear();
    m_openBuildFolder->hide();
}

void MainWindow::runApplication()
{
    const QString executable = m_runtime->executablePath();
    if (!m_runAction->isEnabled() || !canUseV2BuildExport() || executable.isEmpty()) return;
    QMessageBox confirmation(QMessageBox::Question, tr("Run generated application"),
        tr("Run this program with your account permissions? Only run code you trust.\n\n%1")
            .arg(QDir::toNativeSeparators(executable)),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    confirmation.setTextFormat(Qt::PlainText);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    if (confirmation.exec() != QMessageBox::Yes || !m_runAction->isEnabled()
        || !canUseV2BuildExport() || executable != m_runtime->executablePath()) return;
    const auto &compiled = *m_v2CompileContext;
    QString error;
    const auto workspace = m_workspacePathEdit->text();
    m_buildDock->show();
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
        || !verifyV2GeneratedWorkspace(workspace, compiled.document, &error)
        || !m_runtime->start(&error)) {
        invalidateBuild();
        appendBuildLog(tr("Run unavailable: %1\n").arg(error));
    } else {
        appendBuildLog(tr("Starting %1\n").arg(executable));
    }
    updateModePermissions();
}

void MainWindow::prepareOutputFolders()
{
    const auto epoch = m_projectEpoch;
    const auto parent = QFileDialog::getExistingDirectory(this,
        tr("Choose a parent for a new workspace, build and export folder"),
        QFileInfo(m_v2Directory).absolutePath());
    if (!parent.isEmpty() && epoch == m_projectEpoch) createOutputFolders(parent);
}

bool MainWindow::createOutputFolders(const QString &parentDirectory)
{
    if (!m_prepareOutputAction->isEnabled() || !canUseV2BuildExport() || parentDirectory.isEmpty())
        return false;
    QString error;
    const auto active = m_workspaceBrowser->workspacePath();
    QStringList outputs{active, m_buildDirectoryEdit->text(), m_exportTargetEdit->text()};
    outputs.append(m_workspacePathEdit->text());
    if (!EditorExample::checkOutputParentDirectory(parentDirectory, &error, outputs)) {
        m_v2View->setOperationStatus(error);
        return false;
    }
    ProjectPaths folder;
    const QDir root(QDir(parentDirectory).filePath("QtBlueprint-output-" + QUuid::createUuid().toString(QUuid::Id128)));
    if (!folder.makeDirectory(root.absolutePath()) || !folder.makeDirectory(root.filePath("workspace"))
        || !folder.makeDirectory(root.filePath("build")) || !folder.makeDirectory(root.filePath("export"))) {
        m_v2View->setOperationStatus(tr("Cannot create output folders. Choose a writable directory."));
        return false;
    }
    const auto workspace = root.filePath("workspace");
    const auto epoch = m_projectEpoch;
    if (!m_workspaceBrowser->setWorkspacePath(workspace) || epoch != m_projectEpoch) return false;
    folder.release();
    m_workspacePathEdit->setText(workspace);
    m_buildDirectoryEdit->setText(root.filePath("build"));
    m_exportTargetEdit->setText(root.filePath("export"));
    m_buildDock->show();
    m_v2View->setOperationStatus(tr("Output folders ready. Open the generation plan to choose modules."));
    return true;
}

void MainWindow::exportProject()
{
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    const QString workspace = m_workspacePathEdit->text();
    if (inV2 && m_exportTargetEdit->text().isEmpty()) {
        const auto selected = QFileDialog::getExistingDirectory(this, tr("Empty export directory"));
        if (selected.isEmpty() || epoch != m_projectEpoch) return;
        if (workspace != m_workspacePathEdit->text()) return;
        m_exportTargetEdit->setText(selected);
    }
    const QString exportTarget = m_exportTargetEdit->text();
    if (exportTarget.isEmpty()) {
        const auto hint = tr("Choose an existing empty folder as the export directory.");
        reportOutputIssue(m_exportTargetEdit, tr("Export failed: %1\n").arg(hint));
        return;
    }
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        QString pathError;
        if (!validateOutputDirectories(m_exportTargetEdit)) return;
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            appendBuildLog(tr("Export failed: %1\n").arg(diskError));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
            reportOutputIssue(m_workspacePathEdit, tr("Export failed: %1\n").arg(pathError));
            return;
        }
    }
    QString error;
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())))
        return;
    // A running build keeps its original destination even if the form has been edited.
    if (outputFoldersOverlap(m_buildService->activeBuildDirectory(), exportTarget)) {
        reportOutputIssue(m_exportTargetEdit, tr("Export failed: %1\n").arg(
            tr("Choose an export folder outside the active build directory.")));
        return;
    }
    ProjectExporter::InvalidPath invalidPath;
    const bool exported = ProjectExporter::exportProject(workspace, exportTarget, &error, &invalidPath);
    if (exported) {
        m_lastExportIdentity = WorkspaceFilePolicy::entryIdentity(QDir::cleanPath(exportTarget));
        m_openExportFolder->setVisible(!m_lastExportIdentity.isEmpty());
    } else if (invalidPath != ProjectExporter::InvalidPath::None) {
        focusOutputField(invalidPath == ProjectExporter::InvalidPath::Target ? m_exportTargetEdit : m_workspacePathEdit);
    }
    const auto message = exported ? tr("Export finished successfully.\n") : tr("Export failed: %1\n").arg(error);
    if (inV2) m_v2View->setOperationStatus({});
    if (!exported) { m_buildDock->show(); m_advancedBuild->setChecked(true); }
    appendBuildLog(message);
    statusBar()->showMessage(message.trimmed());
}

void MainWindow::resetWindowLayout()
{
    if (!m_workspaceBrowser->requestCanDiscardChanges()) return;
    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    m_workspaceDock->hide();
    m_workspaceDock->setFloating(false);
    removeDockWidget(m_workspaceDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    m_buildDock->setFloating(false);
    removeDockWidget(m_buildDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    m_buildDock->setVisible(!m_v2Mode || canUseV2BuildExport());
    resizeDocks({m_buildDock}, {260}, Qt::Vertical);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    // The export row is the last of the three directory rows. Measure its actual
    // position after expansion so wrapped labels and theme changes are included.
    if ((event->type() == QEvent::Show || event->type() == QEvent::Move || event->type() == QEvent::Resize)
        && m_advancedBuild && m_advancedBuild->isChecked() && watched == m_exportTargetEdit->parentWidget()) {
        const auto bottom = m_exportTargetEdit->parentWidget()->geometry().bottom() + 1;
        m_buildFormScroll->setFixedHeight(bottom + m_buildForm->contentsMargins().bottom());
    }
    if (watched == this && event->type() == QEvent::WindowDeactivate) {
        QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                  Qt::QueuedConnection);
    }
    if (watched == m_buildProjectButton
        || watched == m_browseWorkspaceButton
        || watched == m_blueprintToolbar->widgetForAction(m_toolbarBuildAction)
        || watched == m_exportProjectButton
        || watched == m_blueprintToolbar->widgetForAction(m_toolbarExportAction)) {
        if (event->type() == QEvent::MouseButtonPress
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            m_workspaceOperationMousePressPending = true;
        } else if (event->type() == QEvent::MouseButtonRelease
                   && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                      Qt::QueuedConnection);
        } else if (event->type() == QEvent::UngrabMouse) {
            QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                      Qt::QueuedConnection);
        }
    }
    if (watched == m_workspaceDock && event->type() == QEvent::Close
        && !m_workspaceBrowser->requestCanDiscardChanges()) {
        static_cast<QCloseEvent *>(event)->ignore();
        return true;
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::appendBuildLog(const QString &text)
{
    m_buildLog->moveCursor(QTextCursor::End);
    m_buildLog->insertPlainText(text);
    m_buildLog->moveCursor(QTextCursor::End);
}
