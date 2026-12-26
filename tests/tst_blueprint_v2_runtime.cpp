#include "generation/blueprint_v2_runtime.h"
#include "app/blueprint_v2_project_dialog.h"
#include "blueprint/blueprint_validator.h"
#include "generation/project_scaffolder.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <QDirIterator>

namespace {
QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString fixture(const QString &name)
{
    return QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(name);
}

QString sourceText()
{
    return QString::fromUtf8(readFile(fixture(QStringLiteral("blueprint.json"))));
}

QJsonObject trustedBundle()
{
    return QJsonDocument::fromJson(readFile(fixture(QStringLiteral("trust.json")))).object();
}

QString sha256(const QString &value)
{
    return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QJsonObject askReader(const QJsonObject &request, QString *error = nullptr)
{
    if (error) error->clear();
    QProcess process;
    process.setProgram(QStringLiteral(V2_NODE_EXECUTABLE));
    process.setArguments({QStringLiteral(V2_READER_ENTRY)});
    process.start();
    if (!process.waitForStarted(10000)) {
        if (error) *error = process.errorString();
        return {};
    }
    process.write(QJsonDocument(request).toJson(QJsonDocument::Compact));
    process.closeWriteChannel();
    if (!process.waitForFinished(30000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error) *error = process.errorString() + QString::fromUtf8(process.readAllStandardError());
        return {};
    }
    QJsonParseError parse;
    const QJsonDocument reply = QJsonDocument::fromJson(process.readAllStandardOutput(), &parse);
    if (parse.error != QJsonParseError::NoError || !reply.isObject()) {
        if (error) *error = QStringLiteral("Invalid compile reply JSON");
        return {};
    }
    return reply.object();
}

QJsonObject compile(const QString &source, const QJsonObject &bundle,
                    const QString &expectedSha256 = {}, QString *error = nullptr)
{
    const QJsonObject request{
        {QStringLiteral("protocolVersion"), 2},
        {QStringLiteral("requestId"), QStringLiteral("runtime-bridge")},
        {QStringLiteral("operation"), QStringLiteral("compile")},
        {QStringLiteral("sourceText"), source},
        {QStringLiteral("expectedSha256"), expectedSha256.isEmpty() ? sha256(source) : expectedSha256},
        {QStringLiteral("registry"), bundle},
    };
    return askReader(request, error);
}

QStringList treeSnapshot(const QString &root)
{
    QStringList entries;
    QDirIterator iterator(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const QString path = iterator.next();
        entries.append(QDir(root).relativeFilePath(path) + QLatin1Char(':')
                       + QString::fromLatin1(QCryptographicHash::hash(readFile(path), QCryptographicHash::Sha256).toHex()));
    }
    entries.sort();
    return entries;
}
}

class BlueprintV2RuntimeTest final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        if (!QFileInfo::exists(QStringLiteral(V2_NODE_EXECUTABLE))
            || !QFileInfo::exists(QStringLiteral(V2_READER_ENTRY)))
            QSKIP("Optional Node reader runtime is not built; Schema 1 remains available.");
    }

    void compilesIntoExistingRuntimeInputWithoutDiskWrites()
    {
        const auto before = treeSnapshot(QStringLiteral(V2_GENERATION_FIXTURE_DIR));
        const QJsonObject reply = compile(sourceText(), trustedBundle());
        QString error;
        const auto plan = BlueprintV2Runtime::parseCompileReply(reply, sha256(sourceText()), &error);
        QVERIFY2(plan.has_value(), qPrintable(error));
        QCOMPARE(plan->documentSha256, sha256(sourceText()));
        QCOMPARE(plan->document.schemaVersion, 1);
        QCOMPARE(plan->document.projectId, QStringLiteral("p2b-qt-generation"));
        QCOMPARE(plan->document.projectName, QStringLiteral("P2B Qt Runtime"));
        QCOMPARE(plan->document.target, QStringLiteral("qt6-widgets-cpp17-cmake"));
        QCOMPARE(plan->document.nodes.size(), 4);
        // Schema 1 runtime edges are control-only; data bindings remain the declared
        // same-name same-type input/output ports that RuntimeAssembler revalidates.
        QCOMPARE(plan->document.edges.size(), 3);
        const auto node = [&](const QString &id) -> BlueprintNode {
            for (const auto &candidate : plan->document.nodes)
                if (candidate.id == id) return candidate;
            return {};
        };
        QCOMPARE(node(QStringLiteral("start")).type, NodeType::Start);
        QCOMPARE(node(QStringLiteral("compute")).type, NodeType::LogicModule);
        QCOMPARE(node(QStringLiteral("result")).type, NodeType::UiPage);
        QCOMPARE(node(QStringLiteral("end")).type, NodeType::End);
        QCOMPARE(node(QStringLiteral("compute")).outputs.size(), 2);
        bool hasMessage = false;
        for (const auto &port : node(QStringLiteral("compute")).outputs)
            if (port.name == QStringLiteral("message")) { hasMessage = port.type == QStringLiteral("QString"); }
        QVERIFY(hasMessage);
        QCOMPARE(node(QStringLiteral("result")).inputs.size(), 2);
        for (const auto &input : node(QStringLiteral("result")).inputs) {
            bool matched = false;
            for (const auto &output : node(QStringLiteral("compute")).outputs)
                if (output.name == input.name) matched = output.type == input.type;
            QVERIFY2(matched, qPrintable(input.name));
        }
        QVERIFY(BlueprintValidator::validate(plan->document).isEmpty());

        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        QString scaffoldError;
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, workspace.path(), &scaffoldError),
                 qPrintable(scaffoldError));
        const QByteArray controller = readFile(workspace.filePath(QStringLiteral("generated-project/src/runtime/workflow_controller.cpp")));
        QVERIFY(controller.contains("createModule_b04a12f6483ea24a"));
        QVERIFY(controller.contains("createModule_f6a214f7a5fcda0c"));
        QVERIFY(controller.contains("\"modules/compute/contract.h\""));
        QVERIFY(controller.contains("\"modules/result/contract.h\""));
        QCOMPARE(treeSnapshot(QStringLiteral(V2_GENERATION_FIXTURE_DIR)), before);
    }

    void workflowReachesRuntimeContracts_data()
    {
        QTest::addColumn<QString>("prompt");
        QTest::addColumn<QByteArray>("metaType");
        QTest::newRow("text") << QString("Read text, replace dates, display it") << QByteArray("QMetaType::Int");
        QTest::newRow("numbers") << QString("Read a price, calculate VAT, display it") << QByteArray("QMetaType::Double");
        QTest::newRow("bytes") << QString("Read a binary stream, verify frames, display it") << QByteArray("QMetaType::QByteArray");
        QTest::newRow("list") << QString("Scan a directory, sort files, show them") << QByteArray("QMetaType::QStringList");
        QTest::newRow("record") << QString("Collect pressure and weight, check fields, show the result") << QByteArray("QMetaType::QVariantMap");
    }

    void workflowReachesRuntimeContracts()
    {
        QFETCH(QString, prompt);
        QFETCH(QByteArray, metaType);
        const auto registry = QJsonDocument::fromJson(readFile(BlueprintV2ProjectDialog::pipelineBundlePath())).object();
        const QJsonObject unit{{"id", "desk"}, {"pluginId", "org.blueprint.qt"},
                               {"targetId", "org.blueprint.qt/widgets"}, {"settings", QJsonObject()}};
        const QJsonObject empty{{"schemaVersion", 2}, {"projectId", "weather"}, {"projectName", "Weather"},
                                {"units", QJsonArray{unit}}, {"pluginLocks", registry["trustedLocks"]},
                                {"nodes", QJsonArray()}, {"edges", QJsonArray()}, {"channels", QJsonArray()},
                                {"driverBindings", QJsonArray()}, {"extensions", QJsonObject()}};
        QJsonObject request{{"protocolVersion", 2}, {"requestId", "integration"}, {"operation", "suggest"},
                            {"sourceText", QString::fromUtf8(QJsonDocument(empty).toJson())},
                            {"registry", registry}, {"language", "en"}, {"mode", "draft"}, {"prompt", prompt}};
        const auto suggestion = askReader(request)["result"].toObject();
        QCOMPARE(suggestion["status"].toString(), QString("suggested"));
        request.remove("mode");
        request.remove("prompt");
        request.remove("language");
        request["operation"] = "preview";
        request["edits"] = suggestion["edits"];
        const auto prepared = askReader(request)["result"].toObject();
        QCOMPARE(prepared["status"].toString(), QString("prepared"));
        const auto source = prepared["sourceText"].toString();
        QString error;
        const auto plan = BlueprintV2Runtime::parseCompileReply(compile(source, registry), sha256(source), &error);
        QVERIFY2(plan.has_value(), qPrintable(error));
        QCOMPARE(plan->document.nodes.size(), 5);
        QVERIFY(BlueprintValidator::validate(plan->document).isEmpty());

        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, workspace.path(), &error), qPrintable(error));
        const auto controller = readFile(workspace.filePath("generated-project/src/runtime/workflow_controller.cpp"));
        QVERIFY(controller.contains("modules/input/contract.h"));
        QVERIFY(controller.contains("modules/stage-1/contract.h"));
        QVERIFY(controller.contains("modules/page/contract.h"));
        QCOMPARE(controller.count(metaType), 2);
    }

    void rejectsForgedOrMismatchedReplies_data()
    {
        QTest::addColumn<QString>("mutation");
        for (const QString &mutation : {
                 QStringLiteral("not-generatable"), QStringLiteral("wrong-status"),
                 QStringLiteral("empty-request-id"), QStringLiteral("wrong-protocol"),
                 QStringLiteral("document-digest"), QStringLiteral("core-digest"),
                 QStringLiteral("unit-digest-binding"), QStringLiteral("target-identity"),
                 QStringLiteral("runtime-model"), QStringLiteral("chain-entry"),
                 QStringLiteral("control-edge"), QStringLiteral("factory-name"), QStringLiteral("typed-shape"),
                 QStringLiteral("missing-binding"), QStringLiteral("duplicate-port-name"),
                 QStringLiteral("wrong-binding-source"), QStringLiteral("ui-page-not-terminal"),
                 QStringLiteral("project-name")})
            QTest::newRow(qPrintable(mutation)) << mutation;
    }

    void rejectsForgedOrMismatchedReplies()
    {
        QFETCH(QString, mutation);
        const QJsonObject reply = compile(sourceText(), trustedBundle());
        QVERIFY(!reply.isEmpty());
        QVERIFY2(reply.value(QStringLiteral("canGenerate")).toBool(), "fixture must compile before mutation");
        QJsonObject forged = reply;
        if (mutation == QStringLiteral("not-generatable")) {
            forged[QStringLiteral("canGenerate")] = false;
        } else if (mutation == QStringLiteral("empty-request-id")) {
            forged[QStringLiteral("requestId")] = QString();
        } else if (mutation == QStringLiteral("wrong-protocol")) {
            forged[QStringLiteral("protocolVersion")] = 1;
        } else {
            auto result = forged[QStringLiteral("result")].toObject();
            if (mutation == QStringLiteral("wrong-status")) {
                result[QStringLiteral("status")] = QStringLiteral("failed");
            } else if (mutation == QStringLiteral("document-digest")) {
                result[QStringLiteral("documentSha256")] = QString(64, QLatin1Char('0'));
            } else if (mutation == QStringLiteral("core-digest")) {
                result[QStringLiteral("coreIrSha256")] = QStringLiteral("xyz");
            } else if (mutation == QStringLiteral("unit-digest-binding")) {
                result[QStringLiteral("unitIrSha256")] = QString(64, QLatin1Char('1'));
            } else if (mutation == QStringLiteral("project-name")) {
                result[QStringLiteral("projectName")] = 7;
            } else {
                auto target = result[QStringLiteral("targetIR")].toObject();
                auto body = target[QStringLiteral("body")].toObject();
                if (mutation == QStringLiteral("target-identity")) {
                    target[QStringLiteral("targetId")] = QStringLiteral("org.example/other");
                } else if (mutation == QStringLiteral("runtime-model")) {
                    body[QStringLiteral("runtimeModel")] = QStringLiteral("other");
                } else if (mutation == QStringLiteral("chain-entry")) {
                    auto chain = body[QStringLiteral("controlChain")].toArray();
                    if (!chain.isEmpty()) chain.removeAt(0);
                    body[QStringLiteral("controlChain")] = chain;
                } else if (mutation == QStringLiteral("control-edge")) {
                    auto edges = body[QStringLiteral("controlEdges")].toArray();
                    auto edge = edges[0].toObject();
                    edge[QStringLiteral("targetNodeId")] = QStringLiteral("end");
                    edges[0] = edge;
                    body[QStringLiteral("controlEdges")] = edges;
                } else {
                    auto steps = body[QStringLiteral("executionSteps")].toArray();
                    if (mutation == QStringLiteral("typed-shape")) {
                        auto step = steps[0].toObject();
                        step[QStringLiteral("sourceTypeId")] = QStringLiteral("org.blueprint.qt/list-source");
                        steps[0] = step;
                    } else if (mutation == QStringLiteral("factory-name")) {
                        auto step = steps[0].toObject();
                        step[QStringLiteral("factoryName")] = QStringLiteral("createModule_0000000000000000");
                        steps[0] = step;
                    } else if (mutation == QStringLiteral("missing-binding")) {
                        auto step = steps[1].toObject();
                        auto bindings = step[QStringLiteral("inputBindings")].toArray();
                        if (!bindings.isEmpty()) bindings.removeAt(bindings.size() - 1);
                        step[QStringLiteral("inputBindings")] = bindings;
                        steps[1] = step;
                    } else if (mutation == QStringLiteral("duplicate-port-name")) {
                        auto step = steps[0].toObject();
                        auto outputs = step[QStringLiteral("outputs")].toArray();
                        auto second = outputs[1].toObject();
                        second[QStringLiteral("name")] = outputs[0].toObject().value(QStringLiteral("name")).toString();
                        outputs[1] = second;
                        step[QStringLiteral("outputs")] = outputs;
                        steps[0] = step;
                    } else if (mutation == QStringLiteral("wrong-binding-source")) {
                        auto step = steps[1].toObject();
                        auto bindings = step[QStringLiteral("inputBindings")].toArray();
                        auto binding = bindings[0].toObject();
                        binding[QStringLiteral("sourceNodeId")] = QStringLiteral("start");
                        bindings[0] = binding;
                        step[QStringLiteral("inputBindings")] = bindings;
                        steps[1] = step;
                    } else if (mutation == QStringLiteral("ui-page-not-terminal")) {
                        auto first = steps[0].toObject();
                        auto second = steps[1].toObject();
                        first[QStringLiteral("order")] = 0;
                        second[QStringLiteral("order")] = 1;
                        steps[0] = second;
                        steps[1] = first;
                    }
                    body[QStringLiteral("executionSteps")] = steps;
                }
                target[QStringLiteral("body")] = body;
                result[QStringLiteral("targetIR")] = target;
            }
            forged[QStringLiteral("result")] = result;
        }

        QString error;
        const auto plan = BlueprintV2Runtime::parseCompileReply(forged, sha256(sourceText()), &error);
        QVERIFY2(!plan.has_value(), "a forged or mismatched compile reply must be rejected");
        QVERIFY(!error.isEmpty());
    }

    void rejectsSourceDigestAndRegistryConflictsAtTheTransportBoundary()
    {
        const QJsonObject digestReply = compile(sourceText(), trustedBundle(), QString(64, QLatin1Char('0')));
        QVERIFY(!digestReply.isEmpty());
        QCOMPARE(digestReply.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(),
                 QStringLiteral("SOURCE_DIGEST_MISMATCH"));
        QCOMPARE(digestReply.value(QStringLiteral("result")).toObject().value(QStringLiteral("writeState")).toString(),
                 QStringLiteral("not-written"));
        QString error;
        QVERIFY(!BlueprintV2Runtime::parseCompileReply(digestReply, sha256(sourceText()), &error).has_value());

        QJsonObject bundle = trustedBundle();
        auto locks = bundle.value(QStringLiteral("trustedLocks")).toArray();
        auto lock = locks[0].toObject();
        lock[QStringLiteral("version")] = QStringLiteral("9.9.9");
        locks[0] = lock;
        bundle[QStringLiteral("trustedLocks")] = locks;
        const QJsonObject lockReply = compile(sourceText(), bundle);
        QCOMPARE(lockReply.value(QStringLiteral("canGenerate")).toBool(true), false);
        QCOMPARE(lockReply.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(),
                 QStringLiteral("REGISTRY_INVALID"));
        QVERIFY(!BlueprintV2Runtime::parseCompileReply(lockReply, sha256(sourceText()), &error).has_value());
    }

    void refusesMultipleUnitsBeforeLowering()
    {
        QJsonObject document = QJsonDocument::fromJson(sourceText().toUtf8()).object();
        auto units = document.value(QStringLiteral("units")).toArray();
        auto second = units[0].toObject();
        second[QStringLiteral("id")] = QStringLiteral("peer");
        units.append(second);
        document[QStringLiteral("units")] = units;
        const QJsonObject reply = compile(QString::fromUtf8(QJsonDocument(document).toJson()), trustedBundle());
        QCOMPARE(reply.value(QStringLiteral("canGenerate")).toBool(true), false);
        QCOMPARE(reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(),
                 QStringLiteral("UNIT_SELECTION_UNSUPPORTED"));
        QString error;
        QVERIFY(!BlueprintV2Runtime::parseCompileReply(reply, sha256(QString::fromUtf8(QJsonDocument(document).toJson())), &error).has_value());
    }
};

QTEST_GUILESS_MAIN(BlueprintV2RuntimeTest)
#include "tst_blueprint_v2_runtime.moc"
