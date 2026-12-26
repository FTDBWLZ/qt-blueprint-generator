#pragma once

#include "generation/review_store.h"
#include "generation/incremental_generation.h"

#include <QDialog>
#include <QVector>

struct AiProviderSettings;
struct BlueprintDocument;
class QListWidget;

// A preview only. The window rechecks the selected work before each request.
class GenerationPlanDialog final : public QDialog
{
    Q_OBJECT
public:
    // A retry is authorized only for the review shown in the preview. A new
    // module has no review yet, even after another module creates the scaffold.
    struct Request {
        QString nodeId;
        ReviewStore::InitialRevision initialRevision;
        QMap<QString, QString> files;
        IncrementalGeneration::PlannedUpdate update;
    };

    GenerationPlanDialog(const BlueprintDocument &document, const QString &workspace,
                         const QString &sourceIdentity, const AiProviderSettings &provider,
                         QWidget *parent = nullptr, IncrementalGeneration::PlannedUpdate update = {});
    QVector<Request> selectedNodes() const;
    QString resumeNode() const { return m_resumeNode; }
    bool contractsOnly() const { return m_contractsOnly; }
    void selectOnly(const QString &nodeId);

    static QString initialRequestError(ReviewStore::InitialStatus status);
    static bool canRequest(const QString &workspace, const Request &expected, const QString &identity);
    static bool accepted(const QString &workspace, const QString &nodeId, const QString &identity,
                         const QString &sessionId);

private:
    QListWidget *m_nodes;
    QString m_resumeNode;
    bool m_contractsOnly = false;
    IncrementalGeneration::PlannedUpdate m_update;
};
