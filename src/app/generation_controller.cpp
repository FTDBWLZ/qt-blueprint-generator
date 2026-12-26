#include "app/generation_controller.h"
#include "ai/openai_compatible_client.h"
#include "blueprint/blueprint_validator.h"
#include "generation/project_scaffolder.h"
#include "generation/prompt_compiler.h"
#include "generation/review_feedback_formatter.h"
#include "generation/review_lock.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <memory>
#include <utility>

namespace {
// Match GenerationService's platform rule: a case-only rename must not pass as the
// same reviewed path on case-sensitive filesystems.
#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity pathCaseSensitivity = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity pathCaseSensitivity = Qt::CaseSensitive;
#endif
QString normalized(const QString &workspace)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(workspace));
}
bool readScaffold(const QString &workspace, const QString &relative, QByteArray &bytes)
{
    std::optional<QByteArray> content;
    if (!WorkspaceIo::read(workspace, "generated-project/" + relative, content, nullptr) || !content)
        return false;
    bytes = *content;
    return true;
}
QJsonObject moduleContext(QJsonObject ir, const QString &nodeId)
{
    // Keep direct public interfaces. A neighbouring module's own requirements
    // do not belong in this request or in subsequent review feedback.
    QJsonArray selected;
    for (const auto &entry : ir.value("modules").toArray()) {
        auto module = entry.toObject();
        if (module.value("id") != nodeId) continue;
        for (const auto *key : {"upstream", "downstream"}) {
            QJsonArray interfaces;
            for (const auto &edge : module.value(key).toArray()) {
                auto neighbour = edge.toObject();
                neighbour.remove("description");
                interfaces.append(neighbour);
            }
            module[key] = interfaces;
        }
        selected.append(module);
    }
    ir["modules"] = selected;
    return ir;
}
// The reviewed baseline is authoritative: a regeneration must not silently adopt a file
// that changed (or appeared) since the review was submitted. Read-only.
bool baselineMatches(const QString &workspace, const QVector<ReviewFile> &files)
{
    for (const ReviewFile &file : files) {
        std::optional<QByteArray> current;
        if (!WorkspaceIo::read(workspace, "generated-project/" + file.relativePath, current, nullptr))
            return false;
        if (file.baselineSha256.isEmpty()) {
            if (current) return false;
        } else if (!current || WorkspaceIo::sha256(*current) != file.baselineSha256) {
            return false;
        }
    }
    return true;
}

// Every candidate path of the reviewed version must still be returned; new paths are allowed.
bool coversExistingPaths(const QVector<ReviewFile> &existing, const QVector<GeneratedFile> &generated)
{
    for (const ReviewFile &file : existing) {
        bool present = false;
        for (const GeneratedFile &candidate : generated) {
            if (QString::compare(file.relativePath, candidate.relativePath, pathCaseSensitivity) == 0) {
                present = true;
                break;
            }
        }
        if (!present) return false;
    }
    return true;
}
}

GenerationController::GenerationController(QObject *parent)
    : GenerationController([](const AiProviderSettings &s, QObject *owner) {
          // Code generation can take longer than a connection check.
          auto *network = new QNetworkAccessManager(owner);
          auto *client = new OpenAiCompatibleClient(s.endpoint, s.model, network,
                                                     std::chrono::seconds(180), owner);
          client->setCredentialSource(s.credentialSource);
          return client;
      }, parent)
{
}

GenerationController::GenerationController(ClientFactory factory, QObject *parent)
    : QObject(parent), m_factory(std::move(factory))
{
}

bool GenerationController::startRuntime(BlueprintDocument document, QString nodeId,
                                        QString workspace, AiProviderSettings provider,
                                        ContextGuard contextGuard, IncrementalGeneration::PlannedUpdate update,
                                        QString reviewIdentity)
{
    return startInMode(std::move(document), std::move(nodeId), std::move(workspace), std::move(provider),
                       ProjectScaffolder::Mode::LinearRuntime, std::move(contextGuard), std::move(update),
                       std::move(reviewIdentity));
}

bool GenerationController::start(BlueprintDocument document, QString nodeId,
                                 QString workspace, AiProviderSettings provider)
{
    return startInMode(std::move(document), std::move(nodeId), std::move(workspace), std::move(provider),
                       ProjectScaffolder::Mode::ModulesOnly);
}

bool GenerationController::contextStillValid(const QUuid &token, const ContextGuard &contextGuard)
{
    if (m_token != token || m_state != State::Generating) return false;
    if (!contextGuard) return true;
    QString error;
    const QPointer<GenerationController> guard(this);
    const bool ok = contextGuard(&error);
    if (!guard || m_token != token || m_state != State::Generating) return false;
    if (!ok)
        finish(State::Failed, error.isEmpty() ? QT_TR_NOOP("The generation context changed.")
                                              : QT_TR_NOOP("The generation context changed: %1"), error);
    return ok;
}

bool GenerationController::startInMode(BlueprintDocument document, QString nodeId,
                                      QString workspace, AiProviderSettings provider, ProjectScaffolder::Mode mode,
                                      ContextGuard contextGuard, IncrementalGeneration::PlannedUpdate update,
                                      QString reviewIdentity)
{
    if (m_state == State::Generating) return false;
    m_batch.reset();
    m_diagnostics.clear();
    m_errorDetail.clear();
    const auto fail = [this](const char *message) { finish(State::Failed, message); return false; };
    bool generatable = false;
    for (const auto &node : document.nodes) {
        if (node.id == nodeId)
            generatable = node.type == NodeType::UiPage || node.type == NodeType::LogicModule
                          || node.type == NodeType::Decision;
    }
    if (!generatable) return fail(QT_TR_NOOP("Select a UI page, logic module, or decision node."));
    if (!provider.validate()) return fail(QT_TR_NOOP("AI provider settings are invalid."));
    if (!QDir::isAbsolutePath(workspace) || !QFileInfo(workspace).isDir())
        return fail(QT_TR_NOOP("Select an existing absolute workspace directory."));
    const QVector<BlueprintDiagnostic> validationDiagnostics =
        BlueprintValidator::validate(document, {workspace});
    if (!validationDiagnostics.isEmpty()) {
        m_diagnostics = validationDiagnostics;
        return fail(QT_TR_NOOP("Fix blueprint validation errors before generating."));
    }
    if (contextGuard) {
        QString guardError;
        const QPointer<GenerationController> guard(this);
        const bool ok = contextGuard(&guardError);
        if (!guard) return false;
        if (!ok) {
            if (guardError.isEmpty())
                finish(State::Failed, QT_TR_NOOP("The generation context changed."));
            else
                finish(State::Failed, QT_TR_NOOP("The generation context changed: %1"), guardError);
            return false;
        }
    }
    QString scaffoldError;
    const auto scaffold = mode == ProjectScaffolder::Mode::LinearRuntime
        ? &ProjectScaffolder::createRuntime : &ProjectScaffolder::create;
    // An incremental request uses freshly rendered contracts in memory. Its
    // successful first candidate commits the approved scaffold changes.
    if (update) {
        const auto proposed = ProjectScaffolder::renderRuntime(document, &scaffoldError);
        if (!proposed || proposed->manifest != update->target().manifest
            || !update->verify(workspace, &scaffoldError))
            return fail(QT_TR_NOOP("The generation context changed."));
    } else if (!scaffold(document, workspace, &scaffoldError)) {
        // This detail comes from local workspace checks, never from the AI provider.
        finish(State::Failed, QT_TR_NOOP("Could not initialize workspace scaffold: %1"), scaffoldError);
        return false;
    }

    QByteArray ir, types, contract;
    const auto readContract = [&](const QString &path, QByteArray &bytes) {
        if (!update) return readScaffold(workspace, path, bytes);
        bytes = update->target().files.value(path);
        return !bytes.isEmpty();
    };
    if (!readContract("src/contracts/blueprint.json", ir)
        || !readContract("src/contracts/types.h", types)
        || !readContract("src/modules/" + nodeId + "/contract.h", contract))
        return fail(QT_TR_NOOP("Could not read the workspace contracts."));
    QJsonParseError parseError;
    const QJsonDocument parsed = QJsonDocument::fromJson(ir, &parseError);
    if (parseError.error != QJsonParseError::NoError || !parsed.isObject())
        return fail(QT_TR_NOOP("The workspace blueprint contract is invalid."));
    auto prompt = PromptCompiler::compileModulePrompt(moduleContext(parsed.object(), nodeId), nodeId);
    if (!prompt) return fail(QT_TR_NOOP("Could not prepare the node generation prompt."));
    *prompt += QStringLiteral("\n\nPublic types:\n") + QString::fromUtf8(types)
        + QStringLiteral("\nNode contract:\n") + QString::fromUtf8(contract)
        + QStringLiteral("\nCandidate file boundary:\n"
                         "- Every returned path must start with exactly one allowed root:\n"
                         "  - src/modules/%1/implementation/\n"
                         "  - tests/%1/\n"
                         "- Allowed extensions: .h, .hpp, .cpp, .cc\n"
                         "- Do not return protected scaffold files or paths outside these roots.\n"
                         "- Include the actual node contract above and derive from its class, using its exact namespace and signatures.\n"
                         "- The contract include is \"modules/%1/contract.h\" and the shared types include is \"contracts/types.h\". Do not infer header paths from module metadata.\n"
                         "- Each test .cpp/.cc is a separate executable and must provide its own main() (or Qt Test main macro).\n").arg(nodeId);
    if (mode == ProjectScaffolder::Mode::LinearRuntime)
        *prompt += QStringLiteral("\nRuntime implementation duties:\n"
            "- Define the exact factory declared in the protected contract, in its exact namespace, in a .cpp/.cc file under the implementation root.\n"
            "- Return std::unique_ptr of the protected contract class; the concrete class name and implementation filename are your choice.\n"
            "- Default arguments belong only in the protected declaration; omit them from factory definitions. Factories must return a non-null value.\n"
            "- LogicModule must implement execute(const Inputs &) and return exactly the declared output keys with valid values and exact declared Qt metatypes. QVariant accepts any valid value.\n"
            "- UiPage factory must construct the actual QWidget from the supplied Inputs. Please copy values the page retains: the factory's Inputs reference is valid only during the call; do not retain this reference for asynchronous UI work.\n"
            "- Runtime owns factory results and passes nullptr parents. Do not introduce a second owner or delete the returned objects.\n"
            "- The protected controller binds direct predecessor outputs by exact port name/type, executes logic in flow order, then shows the terminal page. End means startup assembly completed.\n");
    // Preserve existing file names for replacements. No source text or other
    // modules' paths are added to the request.
    const auto preflight = [update, nodeId, workspace](QString *error, ReviewStore::InitialRevision *revision) {
        if (!update) return ReviewStore::initialStatus(workspace, nodeId, error, revision);
        const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, update->previewManifest(), error);
        *revision = inspection.revision;
        return inspection.status;
    };
    ReviewStore::InitialRevision initialRevision;
    if (mode == ProjectScaffolder::Mode::LinearRuntime) {
        QString error;
        if (preflight(&error, &initialRevision) != ReviewStore::InitialStatus::Ready) {
            finish(State::Failed, QT_TR_NOOP("Cannot start a new review: %1"), error);
            return false;
        }
        // The last batch may be rejected or partial. The manifest records
        // which older, approved files still form the current implementation.
        QJsonObject manifest;
        if (update) manifest = update->previewManifest();
        else if (!WorkspaceIo::loadManifestSnapshot(workspace, manifest, &error)) {
            finish(State::Failed, QT_TR_NOOP("Cannot start a new review: %1"), error);
            return false;
        }
        QStringList existing;
        const auto previousFiles = manifest.value("files").toObject();
        for (auto it = previousFiles.begin(); it != previousFiles.end(); ++it)
            if (it.value().toObject().value("nodeId") == nodeId && WorkspaceIo::ownedPath(nodeId, it.key()))
                existing.append(it.key());
        if (!existing.isEmpty())
            *prompt += QStringLiteral("\nReplace existing module files in place when applicable. "
                                      "Do not add a second factory or test main. Approved paths:\n")
                + existing.join('\n') + '\n';
    }
    if (!m_factory) return fail(QT_TR_NOOP("AI client is unavailable."));
    auto *session = new QObject(this);
    IAiClient *client = m_factory(provider, session);
    if (!client) { session->deleteLater(); return fail(QT_TR_NOOP("AI client is unavailable.")); }
    client->setParent(session);
    // Capture only the structured kind before GenerationService forwards its failure.
    // Associate it with the request ID so unrelated or late client signals cannot classify it.
    auto providerFailure = std::make_shared<std::pair<QUuid, AiErrorKind>>();
    connect(client, &IAiClient::requestFailed, session,
            [providerFailure](const QUuid &id, const AiClientError &error) {
        *providerFailure = {id, error.kind};
    });
    auto *service = new GenerationService(client, session);
    m_document = document;
    m_workspace = normalized(workspace);
    m_session = session;
    // Allocate identity before generate(): a fake client may complete inside that call.
    const QUuid token = m_token = QUuid::createUuid();
    const QString generationId = QStringLiteral("generation_") + token.toString(QUuid::Id128);
    const QString capturedWorkspace = m_workspace;
    const auto reviewUnchanged = [mode, preflight, initialRevision](QString *error) {
        if (mode != ProjectScaffolder::Mode::LinearRuntime) return true;
        ReviewStore::InitialRevision current;
        if (preflight(error, &current) != ReviewStore::InitialStatus::Ready)
            return false;
        if (current == initialRevision) return true;
        *error = tr("The review changed during generation.");
        return false;
    };
    connect(service, &GenerationService::generationSucceeded, this,
            [this, token, document, capturedWorkspace, provider, prompt = *prompt, generationId, mode, scaffold,
             contextGuard, reviewUnchanged, update, reviewIdentity](const QUuid &, const GenerationResult &result) {
        if (!contextStillValid(token, contextGuard)) return;
        if (!update && !scaffold(document, capturedWorkspace, nullptr)) {
            finish(State::Failed, QT_TR_NOOP("The workspace scaffold changed during generation."));
            return;
        }
        // Another editor could have used the last review slot during the request.
        // Serialize only the final check and write, never provider calls or UI signals.
        QString reviewError;
        const auto persist = [&] {
            std::optional<WorkspaceIo::ReviewLock> lock;
            if (mode == ProjectScaffolder::Mode::LinearRuntime) {
                lock.emplace(capturedWorkspace, result.nodeId);
                if (!lock->acquire(&reviewError) || !reviewUnchanged(&reviewError)) return false;
            }
            return GenerationService::persistBatch(capturedWorkspace, generationId, result, provider.model, prompt,
                                                    reviewIdentity, update || !reviewIdentity.isEmpty() ? &reviewError : nullptr,
                                                    update.get());
        };
        if (!persist()) {
            finish(State::Failed, reviewError.isEmpty() ? QT_TR_NOOP("The generated candidate could not be safely saved.")
                                                         : QT_TR_NOOP("Cannot start a new review: %1"), reviewError);
            return;
        }
        const CandidateBatch batch{generationId, capturedWorkspace, result, mode};
        m_batch = batch;
        const QPointer<GenerationController> guard(this);
        finish(State::Success);
        if (guard && m_batch && m_batch->generationId == generationId)
            emit candidateReady(batch);
    });
    connect(service, &GenerationService::generationFailed, this,
            [this, token, providerFailure, clientGuard = QPointer<IAiClient>(client)](const QUuid &id, const QString &) {
        if (m_token != token || m_state != State::Generating) return;
        if (!clientGuard) { finish(State::Failed, QT_TR_NOOP("AI client is unavailable.")); return; }
        const auto kind = providerFailure->first == id ? providerFailure->second : AiErrorKind::InvalidResponse;
        const char *message = QT_TR_NOOP("AI generation failed. Check provider settings and try again.");
        switch (kind) {
        case AiErrorKind::InvalidConfiguration: message = QT_TR_NOOP("AI provider settings are invalid."); break;
        case AiErrorKind::CredentialUnavailable: message = QT_TR_NOOP("AI provider credentials are unavailable. Check the selected source in AI > AI Settings."); break;
        case AiErrorKind::Network: message = QT_TR_NOOP("AI generation failed due to a network error."); break;
        case AiErrorKind::Timeout: message = QT_TR_NOOP("AI generation timed out. Try again."); break;
        case AiErrorKind::Authentication: message = QT_TR_NOOP("AI provider authentication failed. Replace the key in AI > AI Settings."); break;
        case AiErrorKind::PaymentRequired: message = QT_TR_NOOP("AI provider payment or quota is required."); break;
        case AiErrorKind::EndpointNotFound: message = QT_TR_NOOP("AI provider endpoint was not found."); break;
        case AiErrorKind::ModelNotFound: message = QT_TR_NOOP("The configured AI model was not found."); break;
        case AiErrorKind::RateLimited: message = QT_TR_NOOP("AI provider rate limit reached. Try again later."); break;
        case AiErrorKind::InvalidResponse: message = QT_TR_NOOP("AI returned an invalid or unsafe generation response."); break;
        case AiErrorKind::ProviderUnavailable: message = QT_TR_NOOP("AI provider is unavailable. Try again later."); break;
        case AiErrorKind::Unknown: break;
        }
        finish(State::Failed, message);
    });
    m_state = State::Generating;
    m_error = nullptr;
    const QPointer<GenerationController> guard(this);
    emit stateChanged(m_state);
    if (!guard || m_token != token || m_state != State::Generating) return true;
    // A synchronous observer may have changed the active plan before dispatch.
    if (!contextStillValid(token, contextGuard)) return false;
    QString reviewError;
    if (!reviewUnchanged(&reviewError)) {
        finish(State::Failed, QT_TR_NOOP("Cannot start a new review: %1"), reviewError);
        return false;
    }
    service->generate(*prompt, nodeId, QDir(capturedWorkspace).filePath("candidates/" + generationId + '/' + nodeId));
    return true;
}

bool GenerationController::regenerate(BlueprintDocument document, QString absoluteWorkspace,
                                      AiProviderSettings provider, ProjectScaffolder::Mode mode,
                                      ReviewSession submitted, ContextGuard contextGuard)
{
    if (m_state == State::Generating) return false;
    m_batch.reset();
    m_diagnostics.clear();
    m_errorDetail.clear();
    const auto fail = [this](const char *message, const QString &detail = {}) {
        finish(State::Failed, message, detail);
        return false;
    };
    if (!provider.validate()) return fail(QT_TR_NOOP("AI provider settings are invalid."));
    if (!QDir::isAbsolutePath(absoluteWorkspace) || !QFileInfo(absoluteWorkspace).isDir())
        return fail(QT_TR_NOOP("Select an existing absolute workspace directory."));
    const QVector<BlueprintDiagnostic> validationDiagnostics =
        BlueprintValidator::validate(document, {absoluteWorkspace});
    if (!validationDiagnostics.isEmpty()) {
        m_diagnostics = validationDiagnostics;
        return fail(QT_TR_NOOP("Fix blueprint validation errors before regenerating."));
    }
    QString storeError;
    const auto latest = ReviewStore::loadLatest(absoluteWorkspace, submitted.nodeId, &storeError);
    if (!latest)
        return fail(QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
    if (latest->id != submitted.id || latest->revision != submitted.revision)
        return fail(QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
    // Older editors could commit feedback even when no version slot remained.
    if (ReviewStore::atVersionLimit(*latest))
        return fail(QT_TR_NOOP("Review version limit reached. Keep this workspace and use a new workspace to generate again."));
    if (!ReviewStore::verifySubmission(absoluteWorkspace, submitted, &storeError))
        return fail(QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
    // The freshly loaded record is authoritative for the exact frozen submission.
    const ReviewSession frozen = *latest;
    if (frozen.versions.isEmpty())
        return fail(QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
    if (!baselineMatches(absoluteWorkspace, frozen.versions.last().files))
        return fail(QT_TR_NOOP("A reviewed file changed on disk since the review was submitted."));
    if (contextGuard) {
        QString guardError;
        const QPointer<GenerationController> guard(this);
        const bool ok = contextGuard(&guardError);
        if (!guard) return false;
        if (!ok) {
            finish(State::Failed, guardError.isEmpty()
                ? QT_TR_NOOP("The generation context changed.")
                : QT_TR_NOOP("The generation context changed: %1"), guardError);
            return false;
        }
    }
    QString scaffoldError;
    const auto scaffold = mode == ProjectScaffolder::Mode::LinearRuntime
        ? &ProjectScaffolder::createRuntime : &ProjectScaffolder::create;
    if (!scaffold(document, absoluteWorkspace, &scaffoldError))
        return fail(QT_TR_NOOP("Could not initialize workspace scaffold: %1"), scaffoldError);
    const QString nodeId = submitted.nodeId;
    QByteArray ir, types, contract;
    if (!readScaffold(absoluteWorkspace, "src/contracts/blueprint.json", ir)
        || !readScaffold(absoluteWorkspace, "src/contracts/types.h", types)
        || !readScaffold(absoluteWorkspace, "src/modules/" + nodeId + "/contract.h", contract))
        return fail(QT_TR_NOOP("Could not read the workspace contracts."));
    QJsonParseError parseError;
    const QJsonDocument parsed = QJsonDocument::fromJson(ir, &parseError);
    if (parseError.error != QJsonParseError::NoError || !parsed.isObject())
        return fail(QT_TR_NOOP("The workspace blueprint contract is invalid."));
    auto prompt = PromptCompiler::compileModulePrompt(moduleContext(parsed.object(), nodeId), nodeId);
    if (!prompt) return fail(QT_TR_NOOP("Could not prepare the node generation prompt."));
    *prompt += QStringLiteral("\n\nPublic types:\n") + QString::fromUtf8(types)
        + QStringLiteral("\nNode contract:\n") + QString::fromUtf8(contract)
        + QStringLiteral("\nCandidate file boundary:\n"
                         "- Every returned path must start with exactly one allowed root:\n"
                         "  - src/modules/%1/implementation/\n"
                         "  - tests/%1/\n"
                         "- Allowed extensions: .h, .hpp, .cpp, .cc\n"
                         "- Do not return protected scaffold files or paths outside these roots.\n"
                         "- Include the actual node contract above and derive from its class, using its exact namespace and signatures.\n"
                         "- The contract include is \"modules/%1/contract.h\" and the shared types include is \"contracts/types.h\". Do not infer header paths from module metadata.\n"
                         "- Each test .cpp/.cc is a separate executable and must provide its own main() (or Qt Test main macro).\n").arg(nodeId);
    if (mode == ProjectScaffolder::Mode::LinearRuntime)
        *prompt += QStringLiteral("\nRuntime implementation duties:\n"
            "- Define the exact factory declared in the protected contract, in its exact namespace, in a .cpp/.cc file under the implementation root.\n"
            "- Return std::unique_ptr of the protected contract class; the concrete class name and implementation filename are your choice.\n"
            "- Default arguments belong only in the protected declaration; omit them from factory definitions. Factories must return a non-null value.\n"
            "- LogicModule must implement execute(const Inputs &) and return exactly the declared output keys with valid values and exact declared Qt metatypes. QVariant accepts any valid value.\n"
            "- UiPage factory must construct the actual QWidget from the supplied Inputs. Please copy values the page retains: the factory's Inputs reference is valid only during the call; do not retain this reference for asynchronous UI work.\n"
            "- Runtime owns factory results and passes nullptr parents. Do not introduce a second owner or delete the returned objects.\n"
            "- The protected controller binds direct predecessor outputs by exact port name/type, executes logic in flow order, then shows the terminal page. End means startup assembly completed.\n");
    QString fbError;
    const auto fb = ReviewFeedbackFormatter::compose(absoluteWorkspace, frozen, &fbError);
    if (!fb)
        return fail(QT_TR_NOOP("The reviewed candidate snapshot changed. Reload the latest review before regenerating."));
    *prompt += QStringLiteral(
                   "\n\nRegeneration feedback (strict JSON):\n"
                   "Keep every existing candidate path listed in \"files\"; you may add new files under the allowed candidate roots, and every returned path is still validated.\n")
        + *fb + QStringLiteral("\n");
    if (!m_factory) return fail(QT_TR_NOOP("AI client is unavailable."));

    // Only this submission is busy while waiting for the provider. Both IDs are
    // validated and dot-free. Hash the pair to bound the length of the lock path.
    const QString lockPath = QStringLiteral("reviews/regenerate.")
        + WorkspaceIo::sha256((frozen.nodeId + '.' + frozen.versions.last().submissionId).toUtf8())
        + QStringLiteral(".lock");
    const char *lockError = QT_TR_NOOP("Cannot lock the review for regeneration. Check the workspace and try again.");
    if (!WorkspaceIo::checkPath(absoluteWorkspace, lockPath, nullptr)) return fail(lockError);
    auto claim = std::make_unique<QLockFile>(QDir(absoluteWorkspace).filePath(lockPath));
    claim->setStaleLockTime(0);
    if (!claim->tryLock(0))
        return fail(claim->error() == QLockFile::LockFailedError
            ? QT_TR_NOOP("Regeneration for this review is already in progress. Wait for it to finish, then resume the latest review.")
            : lockError);

    auto *session = new QObject(this);
    const QPointer<GenerationController> factoryGuard(this);
    IAiClient *client = m_factory(provider, session);
    if (!factoryGuard) return false;
    m_regenerationLock = std::move(claim);
    if (!client) { session->deleteLater(); return fail(QT_TR_NOOP("AI client is unavailable.")); }
    client->setParent(session);
    auto providerFailure = std::make_shared<std::pair<QUuid, AiErrorKind>>();
    connect(client, &IAiClient::requestFailed, session,
            [providerFailure](const QUuid &id, const AiClientError &error) {
        *providerFailure = {id, error.kind};
    });
    auto *service = new GenerationService(client, session);
    m_document = document;
    m_workspace = normalized(absoluteWorkspace);
    m_session = session;
    const QUuid token = m_token = QUuid::createUuid();
    const QString generationId = QStringLiteral("generation_") + token.toString(QUuid::Id128);
    const QString capturedWorkspace = m_workspace;
    connect(service, &GenerationService::generationSucceeded, this,
            [this, token, document, capturedWorkspace, provider, prompt = *prompt, generationId, mode, scaffold,
             contextGuard, frozen]
            (const QUuid &, const GenerationResult &result) {
        if (!contextStillValid(token, contextGuard)) return;
        if (!scaffold(document, capturedWorkspace, nullptr)) {
            finish(State::Failed, QT_TR_NOOP("The workspace scaffold changed during generation."));
            return;
        }
        if (!coversExistingPaths(frozen.versions.last().files, result.files)) {
            finish(State::Failed, QT_TR_NOOP("The regeneration response omitted an existing candidate file."));
            return;
        }
        // Recheck after the response: a reviewed baseline changed during the async request
        // must fail rather than let persistCandidate adopt a new baseline silently.
        if (!baselineMatches(capturedWorkspace, frozen.versions.last().files)) {
            finish(State::Failed, QT_TR_NOOP("A reviewed file changed on disk since the review was submitted."));
            return;
        }
        // Reject superseded replies before they can create even a cancelled batch.
        // Release the lock before appendVersion reacquires it or UI signals run.
        QString reviewError;
        const auto persist = [&] {
            WorkspaceIo::ReviewLock lock(capturedWorkspace, frozen.nodeId);
            return lock.acquire(&reviewError)
                && ReviewStore::canRegenerate(capturedWorkspace, frozen, &reviewError)
                && GenerationService::persistCandidate(capturedWorkspace, generationId, result, provider.model, prompt);
        };
        if (!persist()) {
            finish(State::Failed, reviewError.isEmpty()
                ? QT_TR_NOOP("The generated candidate could not be safely saved.")
                : QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
            return;
        }
        auto linked = frozen;
        QString ae;
        if (!ReviewStore::appendVersion(capturedWorkspace, linked, generationId, result, &ae)) {
            GenerationService::cancelCandidate(capturedWorkspace, generationId, result.nodeId, nullptr);
            finish(State::Failed, QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
            return;
        }
        // The linked review version is authoritative. Best-effort cancel the superseded parent
        // so its pending batch cannot be applied later; bytes and history are preserved.
        GenerationService::cancelCandidate(capturedWorkspace, frozen.versions.last().generationId,
                                           result.nodeId, nullptr);
        const CandidateBatch batch{generationId, capturedWorkspace, result, mode};
        m_batch = batch;
        const QPointer<GenerationController> guard(this);
        finish(State::Success);
        if (guard && m_batch && m_batch->generationId == generationId)
            emit candidateRegenerated(batch);
    });
    connect(service, &GenerationService::generationFailed, this,
            [this, token, providerFailure, clientGuard = QPointer<IAiClient>(client)](const QUuid &id, const QString &) {
        if (m_token != token || m_state != State::Generating) return;
        if (!clientGuard) { finish(State::Failed, QT_TR_NOOP("AI client is unavailable.")); return; }
        const auto kind = providerFailure->first == id ? providerFailure->second : AiErrorKind::InvalidResponse;
        const char *message = QT_TR_NOOP("AI generation failed. Check provider settings and try again.");
        switch (kind) {
        case AiErrorKind::InvalidConfiguration: message = QT_TR_NOOP("AI provider settings are invalid."); break;
        case AiErrorKind::CredentialUnavailable: message = QT_TR_NOOP("AI provider credentials are unavailable. Check the selected source in AI > AI Settings."); break;
        case AiErrorKind::Network: message = QT_TR_NOOP("AI generation failed due to a network error."); break;
        case AiErrorKind::Timeout: message = QT_TR_NOOP("AI generation timed out. Try again."); break;
        case AiErrorKind::Authentication: message = QT_TR_NOOP("AI provider authentication failed. Replace the key in AI > AI Settings."); break;
        case AiErrorKind::PaymentRequired: message = QT_TR_NOOP("AI provider payment or quota is required."); break;
        case AiErrorKind::EndpointNotFound: message = QT_TR_NOOP("AI provider endpoint was not found."); break;
        case AiErrorKind::ModelNotFound: message = QT_TR_NOOP("The configured AI model was not found."); break;
        case AiErrorKind::RateLimited: message = QT_TR_NOOP("AI provider rate limit reached. Try again later."); break;
        case AiErrorKind::InvalidResponse: message = QT_TR_NOOP("AI returned an invalid or unsafe generation response."); break;
        case AiErrorKind::ProviderUnavailable: message = QT_TR_NOOP("AI provider is unavailable. Try again later."); break;
        case AiErrorKind::Unknown: break;
        }
        finish(State::Failed, message);
    });
    m_state = State::Generating;
    m_error = nullptr;
    const QPointer<GenerationController> guard(this);
    emit stateChanged(m_state);
    if (!guard || m_token != token || m_state != State::Generating) return true;
    if (!contextStillValid(token, contextGuard)) return false;
    if (!ReviewStore::canRegenerate(capturedWorkspace, frozen))
        return fail(QT_TR_NOOP("The review session changed. Reload the latest submitted review before regenerating."));
    if (!baselineMatches(capturedWorkspace, frozen.versions.last().files))
        return fail(QT_TR_NOOP("A reviewed file changed on disk since the review was submitted."));
    service->generate(*prompt, nodeId, QDir(capturedWorkspace).filePath("candidates/" + generationId + '/' + nodeId));
    return true;
}

void GenerationController::finish(State state, const char *safeError, const QString &localDetail)
{
    m_token = QUuid();
    m_regenerationLock.reset();
    if (m_session) m_session->deleteLater();
    m_session.clear();
    m_state = state;
    m_error = safeError;
    m_errorDetail = localDetail;
    emit stateChanged(state);
}

void GenerationController::cancel()
{
    if (m_state == State::Generating) finish(State::Cancelled);
}

void GenerationController::resetContext()
{
    m_batch.reset();
    m_diagnostics.clear();
    m_document = {};
    m_workspace.clear();
    finish(State::Idle);
}

void GenerationController::invalidateContext(const BlueprintDocument &document, const QString &workspace)
{
    if (document == m_document && normalized(workspace) == m_workspace) return;
    // A new edit retires a completed result. Only an in-flight request is cancelled.
    if (m_state == State::Success) {
        resetContext();
        return;
    }
    // Clear stale candidates before signalling. A handler may immediately start a new request.
    m_batch.reset();
    cancel();
}
