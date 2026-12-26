#pragma once
#include "blueprint/blueprint_document.h"

#include <QJsonObject>
#include <QMap>
#include <optional>

class ProjectScaffolder final
{
public:
    enum class Mode { ModulesOnly, LinearRuntime };
    struct Scaffold {
        QMap<QString, QByteArray> files;
        QJsonObject manifest;
    };
    // Build the exact same protected files for read-only planning and generation.
    static std::optional<Scaffold> renderRuntime(const BlueprintDocument &document,
                                                  QString *errorMessage = nullptr);
    static bool create(const BlueprintDocument &document, const QString &absoluteWorkspace,
                       QString *errorMessage = nullptr);
    static bool createRuntime(const BlueprintDocument &document, const QString &absoluteWorkspace,
                              QString *errorMessage = nullptr);
private:
    static bool render(const BlueprintDocument &document, Mode mode, Scaffold &output, QString *error);
    static bool createInMode(const BlueprintDocument &document, const QString &absoluteWorkspace,
                             Mode mode, QString *errorMessage);
};
