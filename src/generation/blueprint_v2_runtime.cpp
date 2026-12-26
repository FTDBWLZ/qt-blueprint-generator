#include "generation/blueprint_v2_runtime.h"
#include "blueprint/qt_pipeline_nodes.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonValue>
#include <QPair>
#include <QSet>
#include <QStringList>

namespace {
bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool isSha256(const QString &value)
{
    if (value.size() != 64) return false;
    for (const QChar character : value) {
        if (!QStringLiteral("0123456789abcdef").contains(character)) return false;
    }
    return true;
}

bool nonemptyString(const QJsonObject &object, const char *key, QString &result)
{
    if (!object.value(QLatin1String(key)).isString()) return false;
    result = object.value(QLatin1String(key)).toString();
    return !result.isEmpty();
}

QString moduleHash16(const QString &nodeId)
{
    return QString::fromLatin1(QCryptographicHash::hash(nodeId.toUtf8(),
                                                        QCryptographicHash::Sha256).toHex()).left(16);
}

const QSet<QString> &runtimeTypes()
{
    static const QSet<QString> types{
        QStringLiteral("bool"), QStringLiteral("int"), QStringLiteral("double"),
        QStringLiteral("QString"), QStringLiteral("QByteArray"), QStringLiteral("QStringList"),
        QStringLiteral("QVariantList"), QStringLiteral("QVariantMap"), QStringLiteral("QVariant")};
    return types;
}

// Mirrors RuntimeAssembler::portTypes(): the exact QMetaType the generated runtime
// checks at startup for each declared runtime type.
QString qtMetaTypeConstant(const QString &type)
{
    static const QHash<QString, QString> constants{
        {QStringLiteral("bool"), QStringLiteral("QMetaType::Bool")},
        {QStringLiteral("int"), QStringLiteral("QMetaType::Int")},
        {QStringLiteral("double"), QStringLiteral("QMetaType::Double")},
        {QStringLiteral("QString"), QStringLiteral("QMetaType::QString")},
        {QStringLiteral("QByteArray"), QStringLiteral("QMetaType::QByteArray")},
        {QStringLiteral("QStringList"), QStringLiteral("QMetaType::QStringList")},
        {QStringLiteral("QVariantList"), QStringLiteral("QMetaType::QVariantList")},
        {QStringLiteral("QVariantMap"), QStringLiteral("QMetaType::QVariantMap")},
        {QStringLiteral("QVariant"), QStringLiteral("QMetaType::UnknownType")},
    };
    return constants.value(type);
}

// Qt TargetIR data ports carry org.blueprint.qt/<Type>@1, the matching C++
// runtime type, and the exact QMetaType the generated runtime checks at startup.
bool runtimePortType(const QJsonObject &port, QString &type, QString &name, QString &portId)
{
    if (!nonemptyString(port, "portId", portId) || !nonemptyString(port, "name", name)) return false;
    if (!port.value(QStringLiteral("qtType")).isString()) return false;
    type = port.value(QStringLiteral("qtType")).toString();
    if (!runtimeTypes().contains(type)) return false;
    if (port.value(QStringLiteral("sourceTypeId")).toString()
        != QStringLiteral("org.blueprint.qt/") + type + QStringLiteral("@1")) return false;
    return port.value(QStringLiteral("qtMetaType")).isString()
        && port.value(QStringLiteral("qtMetaType")).toString() == qtMetaTypeConstant(type);
}

struct StepData
{
    BlueprintNode node;
    QHash<QString, QPair<QString, QString>> inputTypes; // portId -> (name, type)
    QHash<QString, QPair<QString, QString>> outputTypes;
};

bool parseStep(const QJsonObject &step, qsizetype expectedOrder,
               const QString &expectedNodeId, StepData &result, QString *error)
{
    if (!nonemptyString(step, "nodeId", result.node.id) || result.node.id != expectedNodeId)
        return fail(error, QStringLiteral("Compile reply execution step node ID is invalid or out of order"));
    if (!step.value(QStringLiteral("order")).isDouble()
        || step.value(QStringLiteral("order")).toDouble() != double(expectedOrder))
        return fail(error, QStringLiteral("Compile reply execution step order is invalid: %1").arg(result.node.id));
    const QString kind = step.value(QStringLiteral("kind")).toString();
    const QString sourceTypeId = step.value(QStringLiteral("sourceTypeId")).toString();
    if (kind == QStringLiteral("LogicModule")) {
        result.node.type = NodeType::LogicModule;
        if (!QtPipeline::logic(sourceTypeId)
            || step.value(QStringLiteral("baseClass")).toString() != QStringLiteral("QObject"))
            return fail(error, QStringLiteral("Compile reply LogicModule identity is inconsistent: %1").arg(result.node.id));
    } else if (kind == QStringLiteral("UiPage")) {
        result.node.type = NodeType::UiPage;
        if (!QtPipeline::page(sourceTypeId)
            || step.value(QStringLiteral("baseClass")).toString() != QStringLiteral("QWidget"))
            return fail(error, QStringLiteral("Compile reply UiPage identity is inconsistent: %1").arg(result.node.id));
    } else {
        return fail(error, QStringLiteral("Compile reply contains an unsupported execution kind: %1").arg(kind));
    }
    const QString hash = moduleHash16(result.node.id);
    if (step.value(QStringLiteral("className")).toString() != QStringLiteral("Module_") + hash
        || step.value(QStringLiteral("factoryName")).toString() != QStringLiteral("createModule_") + hash
        || step.value(QStringLiteral("contractHeaderPath")).toString()
               != QStringLiteral("src/modules/") + result.node.id + QStringLiteral("/contract.h"))
        return fail(error, QStringLiteral("Compile reply factory contract does not match RuntimeAssembler: %1").arg(result.node.id));
    QString nodeDefinitionVersion;
    if (!nonemptyString(step, "nodeDefinitionVersion", nodeDefinitionVersion))
        return fail(error, QStringLiteral("Compile reply node definition version is missing: %1").arg(result.node.id));
    result.node.name = step.value(QStringLiteral("name")).toString();
    result.node.description = step.value(QStringLiteral("description")).toString();
    const QJsonValue constraintsValue = step.value(QStringLiteral("constraints"));
    if (!constraintsValue.isArray())
        return fail(error, QStringLiteral("Compile reply constraints must be an array: %1").arg(result.node.id));
    for (const QJsonValue &value : constraintsValue.toArray()) {
        if (!value.isString()) return fail(error, QStringLiteral("Compile reply constraints must be strings: %1").arg(result.node.id));
        result.node.constraints.append(value.toString());
    }
    const QJsonValue criteriaValue = step.value(QStringLiteral("acceptanceCriteria"));
    if (!criteriaValue.isArray())
        return fail(error, QStringLiteral("Compile reply acceptance criteria must be an array: %1").arg(result.node.id));
    for (const QJsonValue &value : criteriaValue.toArray()) {
        if (!value.isString()) return fail(error, QStringLiteral("Compile reply acceptance criteria must be strings: %1").arg(result.node.id));
        result.node.acceptanceCriteria.append(value.toString());
    }

    const auto parsePorts = [&](const char *key, bool input) {
        const QJsonValue portsValue = step.value(QLatin1String(key));
        if (!portsValue.isArray())
            return fail(error, QStringLiteral("Compile reply %1 must be an array: %2").arg(QString::fromLatin1(key), result.node.id));
        QSet<QString> ids;
        QSet<QString> names;
        for (const QJsonValue &value : portsValue.toArray()) {
            if (!value.isObject()) return fail(error, QStringLiteral("Compile reply port must be an object: %1").arg(result.node.id));
            const QJsonObject port = value.toObject();
            QString type, name, portId;
            if (!runtimePortType(port, type, name, portId))
                return fail(error, QStringLiteral("Compile reply port type is unsupported: %1").arg(result.node.id));
            if (ids.contains(portId) || names.contains(name))
                return fail(error, QStringLiteral("Compile reply port IDs and names must be unique: %1").arg(result.node.id));
            ids.insert(portId);
            names.insert(name);
            (input ? result.inputTypes : result.outputTypes).insert(portId, {name, type});
            PortSpec spec;
            spec.name = name;
            spec.type = type;
            (input ? result.node.inputs : result.node.outputs).append(spec);
        }
        return true;
    };
    if (!parsePorts("inputs", true) || !parsePorts("outputs", false)) return false;
    if (const auto *family = QtPipeline::typedFamily(sourceTypeId)) {
        const auto matches = [family](const auto &ports, const QString &suffix) {
            return ports.size() == 2 && ports.value("message" + suffix).second == "QString"
                && ports.value(family->field + suffix).second == family->type;
        };
        const bool inputs = sourceTypeId == family->source ? result.inputTypes.isEmpty()
                                                           : matches(result.inputTypes, "-in");
        const bool outputs = sourceTypeId == family->page ? result.outputTypes.isEmpty()
                                                          : matches(result.outputTypes, "-out");
        if (!inputs || !outputs)
            return fail(error, QStringLiteral("Compile reply workflow ports do not match the module type: %1").arg(result.node.id));
    }
    return true;
}

bool parsePortRef(const QJsonObject &object, const char *idKey, const char *nameKey,
                  QString &id, QString &name, QString &type)
{
    if (!nonemptyString(object, idKey, id) || !nonemptyString(object, nameKey, name)) return false;
    const QString sourceTypeId = object.value(QStringLiteral("sourceTypeId")).toString();
    if (!sourceTypeId.startsWith(QStringLiteral("org.blueprint.qt/"))
        || !sourceTypeId.endsWith(QStringLiteral("@1"))) return false;
    type = sourceTypeId.mid(QStringLiteral("org.blueprint.qt/").size(),
                            sourceTypeId.size() - QStringLiteral("org.blueprint.qt/").size() - 2);
    return runtimeTypes().contains(type)
        && object.value(QStringLiteral("qtType")).isString()
        && object.value(QStringLiteral("qtType")).toString() == type
        && object.value(QStringLiteral("qtMetaType")).isString()
        && object.value(QStringLiteral("qtMetaType")).toString() == qtMetaTypeConstant(type);
}
}

std::optional<BlueprintV2Runtime::Plan> BlueprintV2Runtime::parseCompileReply(
    const QJsonObject &reply, const QString &expectedSha256, QString *error)
{
    if (error) error->clear();
    if (!reply.value(QStringLiteral("protocolVersion")).isDouble()
        || reply.value(QStringLiteral("protocolVersion")).toDouble() != 2.0
        || reply.value(QStringLiteral("operation")).toString() != QStringLiteral("compile")
        || !reply.value(QStringLiteral("requestId")).isString()
        || reply.value(QStringLiteral("requestId")).toString().isEmpty())
        return (fail(error, QStringLiteral("Compile reply envelope is invalid")), std::nullopt);
    if (reply.value(QStringLiteral("canGenerate")).toBool(false) != true
        || !reply.value(QStringLiteral("result")).isObject())
        return (fail(error, QStringLiteral("Compile reply does not authorize generation")), std::nullopt);
    const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
    if (result.value(QStringLiteral("status")).toString() != QStringLiteral("compiled"))
        return (fail(error, QStringLiteral("Compile reply is not a compiled result")), std::nullopt);

    Plan plan;
    if (!nonemptyString(result, "documentSha256", plan.documentSha256)
        || !nonemptyString(result, "coreIrSha256", plan.coreIrSha256)
        || !nonemptyString(result, "unitIrSha256", plan.unitIrSha256)
        || !isSha256(plan.documentSha256) || !isSha256(plan.coreIrSha256) || !isSha256(plan.unitIrSha256))
        return (fail(error, QStringLiteral("Compile reply hashes are invalid")), std::nullopt);
    if (plan.documentSha256 != expectedSha256)
        return (fail(error, QStringLiteral("Compile reply document digest does not match the accepted source")), std::nullopt);
    if (!nonemptyString(result, "projectId", plan.document.projectId)
        || !result.value(QStringLiteral("projectName")).isString())
        return (fail(error, QStringLiteral("Compile reply project identity is invalid")), std::nullopt);
    plan.document.projectName = result.value(QStringLiteral("projectName")).toString();

    if (!result.value(QStringLiteral("targetIR")).isObject())
        return (fail(error, QStringLiteral("Compile reply target IR is missing")), std::nullopt);
    const QJsonObject target = result.value(QStringLiteral("targetIR")).toObject();
    QString unitId;
    if (target.value(QStringLiteral("targetId")).toString() != QStringLiteral("org.blueprint.qt/widgets")
        || target.value(QStringLiteral("targetIrVersion")).toString() != QStringLiteral("1.0-draft")
        || !nonemptyString(target, "unitId", unitId)
        || target.value(QStringLiteral("sourceUnitIrSha256")).toString() != plan.unitIrSha256)
        return (fail(error, QStringLiteral("Compile reply target identity or Unit digest is invalid")), std::nullopt);
    if (!target.value(QStringLiteral("body")).isObject())
        return (fail(error, QStringLiteral("Compile reply target body is missing")), std::nullopt);
    const QJsonObject body = target.value(QStringLiteral("body")).toObject();
    if (body.value(QStringLiteral("runtimeModel")).toString() != QStringLiteral("linear-widgets-v1")
        || body.value(QStringLiteral("framework")).toString() != QStringLiteral("Qt 6 Widgets")
        || body.value(QStringLiteral("languageStandard")).toString() != QStringLiteral("C++17")
        || body.value(QStringLiteral("buildSystem")).toString() != QStringLiteral("CMake"))
        return (fail(error, QStringLiteral("Compile reply target body does not match the Qt runtime ABI")), std::nullopt);

    QString entryId, exitId, terminalPageId;
    if (!nonemptyString(body, "entryNodeId", entryId) || !nonemptyString(body, "exitNodeId", exitId))
        return (fail(error, QStringLiteral("Compile reply control entry or exit is invalid")), std::nullopt);
    const QJsonValue terminal = body.value(QStringLiteral("terminalPageNodeId"));
    const QJsonValue hasUiPageValue = body.value(QStringLiteral("hasUiPage"));
    if (!hasUiPageValue.isBool())
        return (fail(error, QStringLiteral("Compile reply hasUiPage flag must be a boolean")), std::nullopt);
    const bool hasUiPage = hasUiPageValue.toBool();
    if (!(terminal.isNull() || terminal.isString())
        || (terminal.isString() && terminal.toString().isEmpty()))
        return (fail(error, QStringLiteral("Compile reply terminal page identity is invalid")), std::nullopt);
    if (terminal.isString()) terminalPageId = terminal.toString();
    if (hasUiPage != terminal.isString())
        return (fail(error, QStringLiteral("Compile reply UiPage flag is inconsistent")), std::nullopt);

    const QJsonValue chainValue = body.value(QStringLiteral("controlChain"));
    if (!chainValue.isArray())
        return (fail(error, QStringLiteral("Compile reply control chain must be an array")), std::nullopt);
    QVector<QString> chain;
    QSet<QString> chainIds;
    for (const QJsonValue &value : chainValue.toArray()) {
        if (!value.isString() || value.toString().isEmpty() || chainIds.contains(value.toString()))
            return (fail(error, QStringLiteral("Compile reply control chain is invalid")), std::nullopt);
        chain.append(value.toString());
        chainIds.insert(value.toString());
    }
    if (chain.size() < 2 || chain.first() != entryId || chain.last() != exitId)
        return (fail(error, QStringLiteral("Compile reply control chain is not a Start-to-End path")), std::nullopt);

    const QJsonValue controlEdgesValue = body.value(QStringLiteral("controlEdges"));
    if (!controlEdgesValue.isArray())
        return (fail(error, QStringLiteral("Compile reply control edges must be an array")), std::nullopt);
    const QJsonArray controlEdges = controlEdgesValue.toArray();
    if (controlEdges.size() != chain.size() - 1)
        return (fail(error, QStringLiteral("Compile reply control edges do not match the control chain")), std::nullopt);
    QSet<QString> edgeIds;
    QVector<BlueprintEdge> edges;
    for (qsizetype index = 0; index < controlEdges.size(); ++index) {
        if (!controlEdges.at(index).isObject())
            return (fail(error, QStringLiteral("Compile reply control edge is invalid")), std::nullopt);
        const QJsonObject edge = controlEdges.at(index).toObject();
        QString edgeId, sourceNode, sourcePort, targetNode, targetPort, typeId;
        if (!nonemptyString(edge, "edgeId", edgeId) || !nonemptyString(edge, "sourceNodeId", sourceNode)
            || !nonemptyString(edge, "sourcePortId", sourcePort) || !nonemptyString(edge, "targetNodeId", targetNode)
            || !nonemptyString(edge, "targetPortId", targetPort) || !nonemptyString(edge, "typeId", typeId))
            return (fail(error, QStringLiteral("Compile reply control edge is incomplete")), std::nullopt);
        if (edgeIds.contains(edgeId) || sourceNode != chain.at(index) || targetNode != chain.at(index + 1)
            || typeId != QStringLiteral("org.blueprint.core/control-flow@1"))
            return (fail(error, QStringLiteral("Compile reply control edge is forged or out of order")), std::nullopt);
        edgeIds.insert(edgeId);
        edges.append({edgeId, sourceNode, targetNode, {}});
    }

    const QJsonValue stepsValue = body.value(QStringLiteral("executionSteps"));
    if (!stepsValue.isArray())
        return (fail(error, QStringLiteral("Compile reply execution steps must be an array")), std::nullopt);
    const QJsonArray steps = stepsValue.toArray();
    if (steps.size() != chain.size() - 2)
        return (fail(error, QStringLiteral("Compile reply execution steps do not match the control chain")), std::nullopt);
    QVector<StepData> parsedSteps;
    parsedSteps.reserve(steps.size());
    int uiPages = 0;
    for (qsizetype index = 0; index < steps.size(); ++index) {
        if (!steps.at(index).isObject())
            return (fail(error, QStringLiteral("Compile reply execution step is invalid")), std::nullopt);
        StepData step;
        if (!parseStep(steps.at(index).toObject(), index, chain.at(index + 1), step, error))
            return std::nullopt;
        if (step.node.type == NodeType::UiPage) {
            ++uiPages;
            if (index != steps.size() - 1)
                return (fail(error, QStringLiteral("Compile reply UiPage is not terminal")), std::nullopt);
        }
        parsedSteps.append(std::move(step));
    }
    if (uiPages > 1 || (uiPages == 1) != hasUiPage
        || (uiPages == 1 && terminalPageId != parsedSteps.last().node.id))
        return (fail(error, QStringLiteral("Compile reply terminal page does not match execution steps")), std::nullopt);

    // Validate input bindings against the typed port tables. Native edges stay
    // control-only; RuntimeAssembler re-derives data flow from port name/type.
    QSet<QString> bindingTargets;
    for (qsizetype index = 0; index < parsedSteps.size(); ++index) {
        const StepData &step = parsedSteps.at(index);
        const QJsonValue bindingsValue = steps.at(index).toObject().value(QStringLiteral("inputBindings"));
        if (!bindingsValue.isArray())
            return (fail(error, QStringLiteral("Compile reply input bindings must be an array: %1").arg(step.node.id)), std::nullopt);
        const QJsonArray bindings = bindingsValue.toArray();
        if (bindings.size() != step.node.inputs.size())
            return (fail(error, QStringLiteral("Compile reply does not bind every input exactly once: %1").arg(step.node.id)), std::nullopt);
        if (index == 0 && !bindings.isEmpty())
            return (fail(error, QStringLiteral("Compile reply binds inputs on the first module: %1").arg(step.node.id)), std::nullopt);
        for (const QJsonValue &value : bindings) {
            if (!value.isObject())
                return (fail(error, QStringLiteral("Compile reply input binding is invalid")), std::nullopt);
            const QJsonObject binding = value.toObject();
            QString edgeId, targetPortId, sourceNodeId, sourcePortId, name, type;
            if (!nonemptyString(binding, "edgeId", edgeId)
                || !nonemptyString(binding, "targetPortId", targetPortId)
                || !nonemptyString(binding, "sourceNodeId", sourceNodeId)
                || !nonemptyString(binding, "sourcePortId", sourcePortId)
                || !parsePortRef(binding, "targetPortId", "name", targetPortId, name, type))
                return (fail(error, QStringLiteral("Compile reply input binding is incomplete")), std::nullopt);
            const auto target = step.inputTypes.constFind(targetPortId);
            if (target == step.inputTypes.cend() || target->first != name || target->second != type
                || bindingTargets.contains(step.node.id + QLatin1Char('/') + targetPortId))
                return (fail(error, QStringLiteral("Compile reply input binding does not match a declared input: %1").arg(step.node.id)), std::nullopt);
            if (edgeIds.contains(edgeId))
                return (fail(error, QStringLiteral("Compile reply edge ID is duplicated: %1").arg(edgeId)), std::nullopt);
            const QString predecessor = chain.at(index);
            const auto &previousOutputs = parsedSteps.at(index - 1).outputTypes;
            const auto source = previousOutputs.constFind(sourcePortId);
            if (source == previousOutputs.cend() || source->first != name || source->second != type
                || sourceNodeId != predecessor)
                return (fail(error, QStringLiteral("Compile reply binding is not from the direct predecessor: %1").arg(step.node.id)), std::nullopt);
            bindingTargets.insert(step.node.id + QLatin1Char('/') + targetPortId);
            edgeIds.insert(edgeId);
        }
    }

    plan.document.target = QStringLiteral("qt6-widgets-cpp17-cmake");
    BlueprintNode startNode;
    startNode.id = entryId;
    startNode.type = NodeType::Start;
    startNode.name = QStringLiteral("Start");
    plan.document.nodes.append(startNode);
    for (const StepData &step : parsedSteps) plan.document.nodes.append(step.node);
    BlueprintNode endNode;
    endNode.id = exitId;
    endNode.type = NodeType::End;
    endNode.name = QStringLiteral("End");
    plan.document.nodes.append(endNode);
    plan.document.edges = edges;
    return plan;
}
