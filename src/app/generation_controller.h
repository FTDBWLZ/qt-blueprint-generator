#pragma once

#include "ai/ai_provider_settings.h"
#include "blueprint/blueprint_document.h"
#include "blueprint/blueprint_validator.h"
#include "generation/generation_service.h"
#include "generation/incremental_generation.h"
#include "generation/project_scaffolder.h"
#include <QLockFile>
#include <functional>
#include <memory>

struct CandidateBatch
{
    QString generationId;
    QString workspace;
    GenerationResult result;
    ProjectScaffolder::Mode mode = ProjectScaffolder::Mode::ModulesOnly;
};
Q_DECLARE_METATYPE(CandidateBatch)
struct ReviewSession;

// A single GUI-thread generation session. The editor must call invalidateContext
// after semantic document or workspace changes (layout/selection changes are not semantic).
class GenerationController final : public QObject
{
    Q_OBJECT
public:
    enum class State { Idle, Generating, Success, Failed, Cancelled };
    Q_ENUM(State)
    // The returned client is owned by the controller, even if the factory omits its parent.
    using ClientFactory = std::function<IAiClient *(const AiProviderSettings &, QObject *)>;
    // Runtime generation rechecks this guard before scaffolding, dispatch and persistence.
    using ContextGuard = std::function<bool(QString *error)>;
    explicit GenerationController(QObject *parent = nullptr);
    explicit GenerationController(ClientFactory factory, QObject *parent = nullptr);
    // Take snapshots before any factory or signal callback can modify caller state.
    bool start(BlueprintDocument document, QString nodeId,
               QString absoluteWorkspace, AiProviderSettings provider);
    bool startRuntime(BlueprintDocument document, QString nodeId,
                      QString absoluteWorkspace, AiProviderSettings provider,
                      ContextGuard contextGuard = {}, IncrementalGeneration::PlannedUpdate update = {},
                      QString reviewIdentity = {});
    bool regenerate(BlueprintDocument document, QString absoluteWorkspace,
                    AiProviderSettings provider, ProjectScaffolder::Mode mode,
                    ReviewSession submitted, ContextGuard contextGuard = {});
    void cancel();
    // A project identity switch ends the session even if its semantic content is equal.
    void resetContext();
    void invalidateContext(const BlueprintDocument &document, const QString &workspace);
    State state() const { return m_state; }
    QString errorMessage() const {
        if (!m_error) return {};
        return m_errorDetail.isEmpty() ? tr(m_error) : tr(m_error).arg(m_errorDetail);
    }
    // Blueprint validation diagnostics of the last failed start(); empty for every
    // other failure (provider, workspace, selection) and for a successful session.
    QVector<BlueprintDiagnostic> diagnostics() const { return m_diagnostics; }
    std::optional<CandidateBatch> candidateBatch() const { return m_batch; }
signals:
    void stateChanged(GenerationController::State state);
    void candidateReady(const CandidateBatch &batch);
    void candidateRegenerated(const CandidateBatch &batch);
private:
    bool startInMode(BlueprintDocument document, QString nodeId, QString workspace,
                     AiProviderSettings provider, ProjectScaffolder::Mode mode,
                     ContextGuard contextGuard = {}, IncrementalGeneration::PlannedUpdate update = {},
                     QString reviewIdentity = {});
    bool contextStillValid(const QUuid &token, const ContextGuard &contextGuard);
    void finish(State state, const char *safeError = nullptr, const QString &localDetail = {});
    ClientFactory m_factory;
    State m_state = State::Idle;
    const char *m_error = nullptr;
    QString m_errorDetail;
    QPointer<QObject> m_session;
    std::unique_ptr<QLockFile> m_regenerationLock;
    QUuid m_token;
    BlueprintDocument m_document;
    QString m_workspace;
    QVector<BlueprintDiagnostic> m_diagnostics;
    std::optional<CandidateBatch> m_batch;
};
