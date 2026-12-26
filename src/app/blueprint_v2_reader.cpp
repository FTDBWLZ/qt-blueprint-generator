#include "app/blueprint_v2_reader.h"
#include "ai/ai_credential_store.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>
#include <QUuid>

namespace {
constexpr qsizetype MessageLimit = 32 * 1024 * 1024;
bool stringFields(const QJsonObject &object, std::initializer_list<const char *> fields) {
    for (auto field : fields) if (!object[field].isString()) return false;
    return true;
}
bool endpointShape(const QJsonValue &value, bool channel) {
    if (!value.isObject()) return false;
    const auto endpoint = value.toObject();
    return stringFields(endpoint, {"nodeId", "portId"}) && (!channel || endpoint["unitId"].isString());
}
bool isSha256Hex(const QJsonValue &value) {
    if (!value.isString()) return false;
    const QString hash = value.toString();
    if (hash.size() != 64) return false;
    for (const auto c : hash) if (!QStringLiteral("0123456789abcdef").contains(c)) return false;
    return true;
}
bool validDiagnosticsArray(const QJsonValue &value) {
    if (!value.isArray()) return false;
    for (const auto &entry : value.toArray()) {
        if (!entry.isObject()) return false;
        const auto diagnostic = entry.toObject();
        if (!stringFields(diagnostic, {"code", "severity", "message", "path"}) || diagnostic["severity"] != "error")
            return false;
    }
    return true;
}
bool validReply(const QJsonObject &reply, const QString &id) {
    if (reply["protocolVersion"] != 1 || reply["requestId"] != id || reply["canGenerate"] != false ||
        !validDiagnosticsArray(reply["diagnostics"])) return false;
    const auto status = reply["status"].toString();
    if (status == "error" || status == "rejected") return true;
    if (status != "read" || !reply["semanticValid"].isBool() || !reply["document"].isObject() || !reply["nodes"].isArray()) return false;
    const auto document = reply["document"].toObject();
    for (auto key : {"nodes", "edges", "channels"}) if (!document[key].isArray()) return false;
    for (auto key : {"edges", "channels"}) for (const auto value : document[key].toArray()) {
        if (!value.isObject()) return false;
        const auto relation = value.toObject();
        const bool channel = QString::fromLatin1(key) == "channels";
        if (!relation["id"].isString() || !endpointShape(relation["source"], channel) || !endpointShape(relation["target"], channel)) return false;
        if (channel ? (!relation["wireSchema"].isObject() || !relation["bridge"].isObject()) : !relation["kind"].isString()) return false;
    }
    const auto nodes = reply["nodes"].toArray();
    if (nodes.size() != document["nodes"].toArray().size()) return false;
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        if (!nodes[i].isObject()) return false;
        const auto node = nodes[i].toObject();
        if (node["sourceIndex"] != i || !node["data"].isObject()) return false;
        if (!stringFields(node, {"nodeId", "unitId", "typeId", "nodeDefinitionVersion"})) return false;
        const auto data = node["data"].toObject();
        if (data != document["nodes"].toArray()[i].toObject() || !data["ports"].isArray() || !data.contains("properties")) return false;
        for (const auto value : data["ports"].toArray())
            if (!value.isObject() || !stringFields(value.toObject(), {"id", "name", "direction", "kind", "typeId"})) return false;
        if (node["kind"] == "known") { if (!node["title"].isString()) return false; }
        else if (node["kind"] == "unknown") {
            if (!node["reasonCodes"].isArray()) return false;
            for (auto reason : node["reasonCodes"].toArray()) if (!reason.isString()) return false;
        } else return false;
    }
    return true;
}
bool validDocumentReply(const QJsonObject &reply, const QString &id, const QString &operation, bool preflight) {
    if (reply["protocolVersion"] != 2 || reply["requestId"] != id || reply["operation"] != operation ||
        !reply["result"].isObject()) return false;
    const auto result = reply["result"].toObject();
    const auto status = result["status"].toString();
    if (operation == "suggest") {
        if (reply["canGenerate"] != false || result["canGenerate"] != false) return false;
        if (status == "failed")
            return result["writeState"] == "not-written" && stringFields(result, {"code", "message"})
                && !result.contains("edits");
        if (preflight)
            return status == "eligible" && result["writeState"] == "not-written" && result.size() == 3;
        if (status != "suggested" || !result["edits"].isArray() || !result["changes"].isArray()
            || result["edits"].toArray().isEmpty() || result["changes"].toArray().isEmpty())
            return false;
        auto strings = [](const QJsonValue &value) {
            if (!value.isArray()) return false;
            for (const auto item : value.toArray()) if (!item.isString()) return false;
            return true;
        };
        for (const auto item : result["edits"].toArray())
            if (!item.toObject()["kind"].isString()) return false;
        for (const auto item : result["changes"].toArray()) {
            const auto change = item.toObject();
            if (!stringFields(change, {"kind", "summary", "reason"}) ||
                !strings(change["nodeIds"]) || !strings(change["edgeIds"])) return false;
        }
        return strings(result["affectedNodeIds"]) && strings(result["affectedEdgeIds"]);
    }
    if (operation == "compile") {
        if (!reply["canGenerate"].isBool()) return false;
        if (status == "compiled") {
            if (reply["canGenerate"] != true) return false;
            if (result.contains("canGenerate") && result["canGenerate"] != true) return false;
            return isSha256Hex(result["documentSha256"]) && isSha256Hex(result["coreIrSha256"])
                && isSha256Hex(result["unitIrSha256"]) && stringFields(result, {"projectId", "projectName"})
                && result["targetIR"].isObject();
        }
        if (status == "failed") {
            if (reply["canGenerate"] != false) return false;
            if (result.contains("canGenerate") && result["canGenerate"] != false) return false;
            if (!stringFields(result, {"code", "message"})) return false;
            if (result.contains("writeState") && result["writeState"] != "not-written") return false;
            if (result.contains("diagnostics") && !validDiagnosticsArray(result["diagnostics"])) return false;
            return true;
        }
        return false;
    }
    if (operation == "catalog") {
        if (reply["canGenerate"] != false || !reply["result"].isObject()) return false;
        const auto result = reply["result"].toObject();
        const auto status = result["status"].toString();
        if (status == "failed") {
            if (result.contains("canGenerate") && result["canGenerate"] != false) return false;
            if (!stringFields(result, {"code", "message"})) return false;
            if (result.contains("writeState") && result["writeState"] != "not-written") return false;
            if (result.contains("diagnostics") && !validDiagnosticsArray(result["diagnostics"])) return false;
            return true;
        }
        if (status != "catalog" || !result["targets"].isArray() || !result["nodes"].isArray()) return false;
        for (const auto &value : result["targets"].toArray()) {
            if (!value.isObject() || !stringFields(value.toObject(), {"targetId", "pluginId"})) return false;
        }
        for (const auto &value : result["nodes"].toArray()) {
            if (!value.isObject()) return false;
            const auto node = value.toObject();
            if (!stringFields(node, {"typeId", "displayName", "category", "pluginId"}) || !node["supportedTargets"].isArray()) return false;
            for (const auto &target : node["supportedTargets"].toArray()) if (!target.isString()) return false;
        }
        return true;
    }
    if (operation != "load" && operation != "preview" && operation != "save" && operation != "create" && operation != "save-as") return false;
    if (reply["canGenerate"] != false) return false;
    const bool success = status != "failed";
    if (result["canGenerate"] != false) return false;
    if (!success) {
        if (!result["code"].isString()) return false;
        if ((operation == "save" || operation == "create" || operation == "save-as") &&
            result["writeState"] != "not-written" && result["writeState"] != "committed-unverified") return false;
    } else if (status != ((operation == "load" || operation == "create" || operation == "save-as") ? "loaded" : operation == "preview" ? "prepared" : "saved")) return false;
    if (status == "loaded" || status == "saved") {
        if (!isSha256Hex(result["sha256"])) return false;
        if (status == "saved" && result["writeState"] != "verified") return false;
        if (status == "loaded" && reply["writable"] != true) return false;
    }
    // Accept the fixed reference or the legacy identical copy, never both.
    // A missing or unrecognized reference cannot certify a successful write.
    if (success && (!reply["readResult"].isObject() || reply["readResult"].toObject()["status"] != "read")) return false;
    if (result.contains("readResultRef")) {
        if (result["readResultRef"] != "/readResult" || !reply["readResult"].isObject() ||
            result.contains("readResult")) return false;
    } else if (success || result.contains("readResult")) {
        if (!result["readResult"].isObject() || result["readResult"] != reply["readResult"]) return false;
    }
    if (reply.contains("readResult")) {
        auto read = reply["readResult"].toObject();
        read["protocolVersion"] = 1;
        read["requestId"] = id;
        if (!read["sourceText"].isString() || !validReply(read, id)) return false;
        if (status == "prepared" && (!result["sourceText"].isString() ||
            result["sourceText"] != read["sourceText"] || result["diagnostics"] != read["diagnostics"])) return false;
        if (read["status"] == "read") {
            if (!reply["editTargets"].isObject()) return false;
            const auto targets = reply["editTargets"].toObject();
            if (!targets["projectName"].isString() || !targets["nodes"].isArray()) return false;
            for (const auto value : targets["nodes"].toArray()) {
                const auto node = value.toObject();
                if (!node["sourceIndex"].isDouble() || !node["properties"].isArray() || !node["ports"].isArray()) return false;
                for (const auto p : node["properties"].toArray())
                    if (!stringFields(p.toObject(), {"property", "valueLiteral"})) return false;
                for (const auto p : node["ports"].toArray())
                    if (!p.toObject()["portIndex"].isDouble() || !stringFields(p.toObject(), {"portId", "value"})) return false;
            }
        }
    }
    return true;
}
}
BlueprintV2Reader::BlueprintV2Reader(QObject *parent) : QObject(parent) {
    qRegisterMetaType<BlueprintV2TransportOutcome>();
    m_node = QStandardPaths::findExecutable(QStringLiteral("node"));
    m_entry = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("v2-reader/tools/schema-contracts/blueprint-reader-cli.js"));
}
BlueprintV2Reader::~BlueprintV2Reader() { stopProcess(); }
void BlueprintV2Reader::setConfiguration(const QString &node, const QString &entry, int timeoutMs) {
    if (isSaving()) return;
    cancel(); m_node = node; m_entry = entry; m_timeout = qBound(1, timeoutMs, 15000);
}
void BlueprintV2Reader::cancel() {
    if (isSaving()) { fail(tr("Save outcome unknown. Inspect the file and explicitly reload before saving again.")); return; }
    stopProcess();
}
void BlueprintV2Reader::stopProcess() {
    m_requestId.clear();
    m_operation.clear();
    if (!m_process) return;
    auto *process = m_process.data(); m_process = nullptr;
    disconnect(process, nullptr, this, nullptr);
    process->setParent(nullptr);
    process->kill();
    // QProcess deletes the native process resources after termination; no GUI wait.
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), process, &QObject::deleteLater);
    if (process->state() == QProcess::NotRunning) process->deleteLater();
}
void BlueprintV2Reader::fail(const QString &error) {
    if (m_failing) return;
    const bool uncertain = isSaving() && m_dispatched;
    const auto outcome = m_dispatched ? BlueprintV2TransportOutcome::Unknown : BlueprintV2TransportOutcome::NotDispatched;
    if (uncertain && m_process && m_process->state() != QProcess::NotRunning) {
        // Do not release the single-flight gate until the writer has actually exited.
        m_failing = true;
        auto *process = m_process.data();
        disconnect(process, nullptr, this, nullptr);
        connect(process, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this,process,error,outcome] {
            if (m_process != process) return;
            m_process = nullptr;
            m_requestId.clear();
            m_operation.clear();
            m_failing = false;
            process->deleteLater();
            emit finished({}, tr("Save outcome unknown. Inspect the file and explicitly reload before saving again.") + "\n" + error, outcome);
        });
        process->kill();
        return;
    }
    stopProcess();
    emit finished({}, uncertain ? tr("Save outcome unknown. Inspect the file and explicitly reload before saving again.") + "\n" + error : error, outcome);
}
void BlueprintV2Reader::read(const QString &sourceText, const QJsonObject &registry) {
    dispatch({{"protocolVersion",1},{"sourceText",sourceText},{"registry",registry}});
}
void BlueprintV2Reader::load(const QString &directory,const QJsonObject &registry) { dispatch({{"protocolVersion",2},{"operation","load"},{"directory",directory},{"registry",registry}}); }
void BlueprintV2Reader::preview(const QString &source,const QJsonArray &edits,const QJsonObject &registry) { dispatch({{"protocolVersion",2},{"operation","preview"},{"sourceText",source},{"edits",edits},{"registry",registry}}); }
void BlueprintV2Reader::save(const QString &directory,const QString &source,const QString &sha,const QJsonArray &edits,const QJsonObject &registry) { dispatch({{"protocolVersion",2},{"operation","save"},{"directory",directory},{"sourceText",source},{"expectedSha256",sha},{"edits",edits},{"registry",registry}}); }
void BlueprintV2Reader::suggest(const QString &sourceText, const QJsonObject &registry, const QString &mode,
                                const QString &prompt, const QString &language, const QJsonValue &edits, bool preflight)
{
    QJsonObject request{{"protocolVersion", 2}, {"operation", "suggest"}, {"sourceText", sourceText},
                        {"registry", registry}, {"mode", mode}, {"prompt", prompt}, {"language", language}};
    if (!edits.isUndefined()) request.insert("edits", edits);
    if (preflight) request.insert("preflight", true);
    dispatch(request);
}
void BlueprintV2Reader::catalog(const QJsonObject &registry) {
    dispatch({{"protocolVersion",2},{"operation","catalog"},{"registry",registry}});
}
void BlueprintV2Reader::createProject(const QString &directory, const QString &projectId, const QString &projectName, const QString &targetId, const QJsonObject &registry) {
    dispatch({{"protocolVersion",2},{"operation","create"},{"directory",directory},{"projectId",projectId},{"projectName",projectName},{"targetId",targetId},{"registry",registry}});
}
void BlueprintV2Reader::saveAs(const QString &directory, const QString &sourceText, const QJsonObject &registry) {
    dispatch({{"protocolVersion",2},{"operation","save-as"},{"directory",directory},{"sourceText",sourceText},{"registry",registry}});
}
void BlueprintV2Reader::compile(const QString &sourceText, const QString &expectedSha256, const QJsonObject &registry) {
    dispatch({{"protocolVersion",2},{"operation","compile"},{"sourceText",sourceText},{"expectedSha256",expectedSha256},{"registry",registry}});
}
void BlueprintV2Reader::dispatch(QJsonObject request) {
    if (isSaving()) return;
    cancel(); m_output.clear(); m_stderrBytes = 0; m_dispatched=false;m_failing=false;
    m_operation=request["operation"].toString();
    m_requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (m_node.isEmpty() || !QFileInfo::exists(m_entry)) {
        const auto id = m_requestId;
        QTimer::singleShot(0, this, [this, id] { if (id == m_requestId) fail(tr("Reader unavailable. Install Node.js 24.18.1 or later in the 24.x series on PATH. From the repository root run npm --prefix tools/schema-contracts ci --include=dev and cmake --build build --target BlueprintEditor.")); });
        return;
    }
    request["requestId"]=m_requestId;
    if (m_operation == "load" || m_operation == "preview" || isSaving())
        request["readResultRef"] = "/readResult";
    const auto input = QJsonDocument(request).toJson(QJsonDocument::Compact);
    if (request["sourceText"].toString().toUtf8().size() > 8 * 1024 * 1024 || input.size() > MessageLimit) {
        const auto id = m_requestId;
        QTimer::singleShot(0, this, [this, id] { if (id == m_requestId) fail(tr("Reader request exceeds the size limit.")); }); return;
    }
    auto *process = new QProcess(this); m_process = process;
    QProcessEnvironment environment;
    const auto system = AiCredentialStore::childEnvironment(QProcessEnvironment::systemEnvironment());
    for (auto key : {"PATH", "SystemRoot", "WINDIR", "TEMP", "TMP", "LANG", "LC_ALL"})
        if (system.contains(key)) environment.insert(key, system.value(key));
    process->setProcessEnvironment(environment);
    process->setProgram(m_node); process->setArguments({m_entry});
    connect(process, &QProcess::started, this, [this,process,input] {
        // FailedToStart cannot reach this callback. Once stdin delivery is attempted,
        // even an immediate write error is conservatively an unknown dispatched outcome.
        m_dispatched = true;
        process->write(input);
        process->closeWriteChannel();
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        m_output += process->readAllStandardOutput();
        if (m_output.size() > MessageLimit) fail(tr("Reader reply exceeds the size limit."));
    });
    connect(process, &QProcess::readyReadStandardError, this, [this, process] {
        m_stderrBytes += process->readAllStandardError().size();
        if (m_stderrBytes > 64 * 1024) fail(tr("Reader exceeded its diagnostic output limit."));
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError) {
        if (m_process == process) fail(tr("Reader process could not run. Check the configured Node runtime and entry point."));
    });
    const bool preflight = request.value("preflight") == true;
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this, process, preflight](int code, QProcess::ExitStatus status) {
        if (m_process != process) return;
        m_output += process->readAllStandardOutput();
        m_stderrBytes += process->readAllStandardError().size();
        if (m_stderrBytes > 64 * 1024) { fail(tr("Reader exceeded its diagnostic output limit.")); return; }
        if (code || status != QProcess::NormalExit) { fail(tr("Reader process failed.")); return; }
        QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
        const QString decoded = decoder.decode(m_output);
        QJsonParseError parse;
        const auto json = QJsonDocument::fromJson(decoded.toUtf8(), &parse);
        if (m_output.size() > MessageLimit || decoder.hasError() || parse.error != QJsonParseError::NoError || !json.isObject() || !(m_operation.isEmpty()?validReply(json.object(), m_requestId):validDocumentReply(json.object(),m_requestId,m_operation,preflight))) {
            fail(tr("Reader returned an invalid or uncorrelated reply.")); return;
        }
        m_process = nullptr;
        m_requestId.clear();
        m_operation.clear();
        process->deleteLater();
        emit finished(json.object(), {}, BlueprintV2TransportOutcome::Reply);
    });
    auto *timer = new QTimer(process); timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, process] { if (m_process == process) fail(tr("Reader timed out.")); });
    timer->start(m_timeout); process->start();
}
