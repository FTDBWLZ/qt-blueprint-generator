#pragma once

#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"
#include <QDialog>
#include <functional>
#include <memory>

struct CandidateBatch;

class CandidateReviewDialog final : public QDialog
{
    Q_OBJECT
public:
    // Optional guard rechecked before writing Accept/Reject/Cancel or refreshing previews.
    // Legacy callers omit it and preserve existing behavior untouched.
    using ContextGuard = std::function<bool(QString *error)>;
    using RegenerateHandler = std::function<bool(const ReviewSession &submitted, QString *error)>;
    using CancelRegenerateHandler = std::function<void()>;

    struct ReviewIntegration {
        ReviewSession session;
        RegenerateHandler regenerate;
        CancelRegenerateHandler cancelRegenerate;
        bool allowComments = true;
        QString providerModel;
        QString providerOrigin;
        bool requireProviderConfirmation = false;
        ContextGuard beforeApply;
    };

    // Legacy constructor: optional review integration disabled; preserves all existing behavior.
    CandidateReviewDialog(const BlueprintDocument &snapshot, const QString &workspace,
                          const QString &generationId, const GenerationResult &result,
                          QWidget *parent = nullptr,
                          ProjectScaffolder::Mode mode = ProjectScaffolder::Mode::ModulesOnly,
                          ContextGuard contextGuard = {});

    // P2C review-enabled constructor: initial or resumed ReviewSession.
    CandidateReviewDialog(const BlueprintDocument &snapshot, const QString &workspace,
                          ReviewIntegration review,
                          QWidget *parent = nullptr,
                          ProjectScaffolder::Mode mode = ProjectScaffolder::Mode::ModulesOnly,
                          ContextGuard contextGuard = {});

    void invalidateContext();
    void setFollowingGenerationPending(bool pending);
    void handleRegenerationSucceeded(const CandidateBatch &batch);
    void handleRegenerationFailed(const QString &errorMessage);
    void handleRegenerationCancelled();
    bool isRegenerating() const;
    // Local review state only. The queue must also verify the workspace on disk.
    bool canContinueGeneration() const;
    QString reviewNodeId() const;
    QString reviewWorkspace() const;

    ~CandidateReviewDialog() override;
    void reject() override;
signals:
    void stopFollowingGenerationRequested();
protected:
    void changeEvent(QEvent *event) override;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
