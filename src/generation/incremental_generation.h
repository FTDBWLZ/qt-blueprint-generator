#pragma once

#include "generation/project_scaffolder.h"

#include <memory>

// An immutable update describes a transition from one verified runtime scaffold
// to another. It is never an authorization to copy, remove or rewrite user files.
namespace IncrementalGeneration {

struct Impact {
    QStringList fields;
    QStringList consumers;
    bool affected() const { return !fields.isEmpty(); }
};

using Fingerprints = QMap<QString, QJsonObject>;
Fingerprints fingerprints(const BlueprintDocument &document);
QMap<QString, Impact> compare(const BlueprintDocument &document, const Fingerprints &baseline);

// A closed review belongs to its original blueprint. A recorded transition only
// allows starting a fresh lineage; it cannot reactivate the old review.
std::optional<QJsonObject> previousFields(const QString &workspace, const QJsonObject &manifest,
                                          const QString &nodeId, const QString &reviewDigest,
                                          const QString &generationId);

class Update final
{
public:
    const QJsonObject &previewManifest() const { return m_preview; }
    const ProjectScaffolder::Scaffold &target() const { return m_target; }
    const Fingerprints &baseline() const { return m_baseline; }
    QStringList changedPaths() const { return m_delta.keys(); }
    struct Ports { QVector<PortSpec> inputs, outputs; };
    Ports previousPorts(const QString &id) const { return m_ports.value(id); }
    bool contractsOnlyAvailable() const { return m_contractsOnly; }
    bool verify(const QString &workspace, QString *error) const;
    bool applyContracts(const QString &workspace, QString *error) const;
    // Caller holds the manifest lock. Write the delta and the first candidate
    // in one transaction so a cancelled or failed request changes no files.
    bool stage(const QString &workspace, QJsonObject &manifest, QMap<QString, QByteArray> &writes,
               QMap<QString, QString> &expected, QString *error) const;

private:
    friend std::shared_ptr<const Update> plan(const QString &, const BlueprintDocument &, QString *, QStringList *);
    Update() = default;
    bool verifyFiles(const QString &workspace, QString *error) const;
    QString m_workspace;
    QJsonObject m_original, m_preview;
    ProjectScaffolder::Scaffold m_target;
    Fingerprints m_baseline;
    QMap<QString, Ports> m_ports;
    bool m_contractsOnly = false;
    QMap<QString, QByteArray> m_delta;
    QMap<QString, QString> m_expected;
    QByteArray m_receipt;
};

using PlannedUpdate = std::shared_ptr<const Update>;
PlannedUpdate plan(const QString &workspace, const BlueprintDocument &document, QString *error,
                   QStringList *removedIds = nullptr);
}
