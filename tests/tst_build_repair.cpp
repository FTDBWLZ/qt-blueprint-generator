#include "app/build_repair_dialog.h"
#include "app/review_diff_widget.h"
#include "generation/workspace_io.h"
#include "workspace/build_repair.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QtTest>

using namespace BuildRepair;

namespace {
const auto file = QStringLiteral("src/modules/compute/implementation/compute.cpp");
const auto manifestPath = QStringLiteral("generation-manifest.json");
const QByteArray baseline = QByteArray::fromHex("efbbbf")
    + "int calculate(int count) {\r\n    return count + 1\r\n}\n// unrelated: do-not-upload";

QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

BuildResult failed(const QString &errors, bool build = true)
{
    BuildResult result;
    result.configureStarted = true;
    result.buildStarted = build;
    result.standardError = errors;
    return result;
}

struct Workspace {
    QTemporaryDir root;
    QString absolute() const { return root.filePath("generated-project/" + file); }
    QString build() const { return root.filePath("output"); }

    bool prepare(bool pending = false)
    {
        const auto hash = WorkspaceIo::sha256(baseline);
        const QJsonObject decision{{"state", "accepted"}, {"sha256", hash}, {"baselineSha256", ""}};
        const QJsonObject batch{{"nodeId", "compute"}, {"state", "active"}, {"model", "local"},
                                {"promptSha256", hash}, {"summary", "test"}, {"files", QJsonObject{{file, decision}}}};
        QJsonObject batches{{"a", batch}};
        if (pending) {
            auto draft = batch;
            auto unresolved = decision;
            unresolved["state"] = "pending";
            draft["files"] = QJsonObject{{file, unresolved}};
            batches["b"] = draft;
        }
        const QJsonObject accepted{{"nodeId", "compute"}, {"generationId", "a"}, {"sha256", hash}};
        const QJsonObject manifest{
            {"version", 2}, {"blueprintSha256", hash}, {"modules", QJsonArray{"compute"}},
            {"protectedFiles", QJsonObject{{"CMakeLists.txt", hash}}},
            {"files", QJsonObject{{file, accepted}}}, {"batches", batches}};
        return root.isValid() && WorkspaceIo::transaction(
            root.path(), {{"generated-project/" + file, baseline}, {manifestPath, WorkspaceIo::json(manifest)}}, nullptr);
    }

    Report report(bool allow = true) const
    {
        return Report::fromFailure(failed(absolute() + ":2:21: error: expected ';' before '}' token"),
                                   root.path(), build(), allow);
    }
};

class ControlledClient : public IAiClient
{
public:
    using IAiClient::IAiClient;
    QVector<AiRequest> requests;
    void generate(const AiRequest &request) override { requests.append(request); }
};

struct Control {
    QPointer<ControlledClient> client;
    int created = 0;
    bool current = true;
    BuildRepairDialog::Context context()
    {
        return {[this](const AiProviderSettings &, QObject *parent) {
                    ++created;
                    client = new ControlledClient(parent);
                    return client.data();
                }, [this] { return current; }, {}};
    }
};

QPushButton *button(QWidget &parent, const QString &name)
{
    return parent.findChild<QPushButton *>("buildRepair" + name);
}

QMessageBox *confirmation(QWidget &parent)
{
    return parent.findChild<QMessageBox *>("buildRepairApplyConfirmation");
}

const auto reply = QByteArray(R"({"explanation":"Add the missing semicolon.","replacement":"    return ID_1 + NUM_2;"})");
} // namespace

class BuildRepairTest final : public QObject
{
    Q_OBJECT
    QTemporaryDir settings;
    AiProviderSettings provider;
    QByteArray initialKey;
private slots:
    void initTestCase()
    {
        QVERIFY(settings.isValid());
        QCoreApplication::setOrganizationName("BlueprintBuildRepairTest");
        QCoreApplication::setApplicationName("Repairs");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings.path());
        initialKey = qgetenv("BLUEPRINT_AI_API_KEY");
        provider.endpoint = QUrl("https://preview.invalid/private-route");
        provider.model = "local-mock";
    }
    void init()
    {
        QSettings target;
        QVERIFY(provider.save(target));
        qputenv("BLUEPRINT_AI_API_KEY", "fixture-key-never-in-prompts");
    }
    void cleanupTestCase()
    {
        if (initialKey.isNull()) qunsetenv("BLUEPRINT_AI_API_KEY");
        else qputenv("BLUEPRINT_AI_API_KEY", initialKey);
    }

    void toolsAndConfig_data()
    {
        QTest::addColumn<QString>("output");
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("cause");
        using K = Issue::Kind;
        using C = Issue::Cause;
        QTest::newRow("missing ninja") << "CMake Error: CMAKE_MAKE_PROGRAM is not set" << int(K::Environment) << int(C::BuildTool);
        QTest::newRow("missing kit") << "CMake Error at CMakeLists.txt:4 (find_package):\n  Qt6Config.cmake" << int(K::Environment) << int(C::QtKit);
        QTest::newRow("compiler") << "The CXX compiler identification is unknown" << int(K::Environment) << int(C::Compiler);
        QTest::newRow("cache") << "CMake Error: Does not match the generator used previously" << int(K::Configuration) << int(C::Cache);
        QTest::newRow("bad generator") << "CMake Error: Could not create named generator Missing" << int(K::Configuration) << int(C::Generator);
        QTest::newRow("bad cmake") << "CMake Error at CMakeLists.txt:4 (add_executable):" << int(K::Configuration) << int(C::Configure);
        QTest::newRow("io") << "error: No space left on device" << int(K::Environment) << int(C::Storage);
    }
    void toolsAndConfig()
    {
        QFETCH(QString, output);
        QFETCH(int, kind);
        QFETCH(int, cause);
        const auto report = Report::fromFailure(failed(output, false), settings.path(), {}, true);
        QCOMPARE(report.issues.size(), 1);
        const auto &issue = report.issues.first();
        QCOMPARE(int(issue.kind), kind);
        QCOMPARE(int(issue.cause), cause);
        QVERIFY(!issue.advice().isEmpty());
        if (output.contains("CMakeLists.txt")) {
            QCOMPARE(issue.file, "CMakeLists.txt");
            QCOMPARE(issue.line, 4);
        }
        QVERIFY(report.files.isEmpty());
    }

    void gccClangMsvcAndStageIsolation()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        auto result = failed("CMake Warning: Qt6Config.cmake\n" + file + ":99: error: ignore me\n");
        result.buildErrorOffset = result.standardError.size();
        const QString gcc = "\x1b[1;31m" + ws.absolute() + ":2:12: error:\x1b[0m expected ';'\n";
        result.standardError += gcc + gcc;
        result.standardOutput = "warning: something\n";
        result.buildOutputOffset = result.standardOutput.size();
        result.standardOutput += "2>" + QDir::toNativeSeparators(ws.absolute())
            + "(3,16): error C2065: 'value': undeclared identifier [example.vcxproj]\n"
            + file + ":1: fatal error: 'QWidget' file not found\n"
            + file + "(2): 错误 C2664: cannot convert argument 1\n";
        const auto report = Report::fromFailure(result, ws.root.path(), ws.build(), true);
        QCOMPARE(report.issues.size(), 4);
        for (const auto &issue : report.issues) {
            QCOMPARE(issue.kind, Issue::Kind::Source);
            QCOMPARE(issue.file, file);
            QCOMPARE(issue.node, "compute");
        }
        QCOMPARE(report.issues[0].line, 2);
        QCOMPARE(report.issues[0].column, 12);
        QCOMPARE(report.issues[0].cause, Issue::Cause::Syntax);
        QCOMPARE(report.issues[1].line, 3);
        QCOMPARE(report.issues[1].column, 16);
        QCOMPARE(report.issues[1].cause, Issue::Cause::Name);
        QCOMPARE(report.issues[2].cause, Issue::Cause::MissingHeader);
        QCOMPARE(report.issues[3].cause, Issue::Cause::Type);
        QCOMPARE(report.files.size(), 1);
        result.success = true;
        QVERIFY(Report::fromFailure(result, ws.root.path(), ws.build(), true).issues.isEmpty());
        auto link = failed("CMake Warning: CMAKE_MAKE_PROGRAM\n");
        link.buildErrorOffset = link.standardError.size();
        link.standardError += "ld: undefined reference to 'run'\n";
        QCOMPARE(Report::fromFailure(link, {}, {}, false).issues.first().cause, Issue::Cause::Link);
        const auto denied = Report::fromFailure(
            failed(file + ":2: fatal error: error writing output.o: Permission denied"),
            ws.root.path(), ws.build(), true);
        QCOMPARE(denied.issues.first().kind, Issue::Kind::Environment);
        QCOMPARE(denied.issues.first().cause, Issue::Cause::Storage);
        QVERIFY(denied.files.isEmpty());
    }

    void onlyVerifiedModuleFilesAreAvailable()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        QVERIFY(ws.report(false).files.isEmpty());
        QVERIFY(!ws.report().files.isEmpty());
        const auto relative = QDir(ws.build()).relativeFilePath(ws.absolute());
        const auto fromBuild = Report::fromFailure(failed(relative + ":2: error: syntax"),
                                                    ws.root.path(), ws.build(), true);
        QVERIFY(fromBuild.files.contains(file));
        for (const auto &path : QStringList{ws.root.filePath("other/generated-project/" + file),
                 "src/main.cpp", "CMakeLists.txt", "src/modules/compute/contract.h",
                 "src/modules/compute/implementation/user.cpp", "../" + file, "external/plugin.cpp"}) {
            auto report = Report::fromFailure(failed(path + ":2: error: syntax"), ws.root.path(), ws.build(), true);
            QVERIFY2(report.files.isEmpty(), qPrintable(path));
        }
        QVERIFY(ws.prepare(true));
        QVERIFY(ws.report().files.isEmpty());
        QVERIFY(ws.prepare());
        QFile target(ws.absolute());
        QVERIFY(target.open(QIODevice::WriteOnly));
        target.write("bad\xff", 4);
        target.close();
        QVERIFY(ws.report().files.isEmpty());
    }

    void ambiguousLocationsStayReadOnlyEvenBesideVerifiedErrors()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto nested = ws.root.filePath("generated-project/generated-project/" + file);
        QVERIFY(QDir().mkpath(QFileInfo(nested).absolutePath()));
        QVERIFY(QFile::copy(ws.absolute(), nested));
        const auto name = QDir(ws.build()).relativeFilePath(nested);
        auto other = Report::fromFailure(failed(name + ":2: error: syntax"), ws.root.path(), ws.build(), true);
        QVERIFY(other.files.isEmpty());

        // Compiler paths can be relative to the build folder. An accepted
        // source with the same name must not make an ambiguous row writable.
        const auto shadow = QDir(ws.build()).filePath(file);
        QVERIFY(QDir().mkpath(QFileInfo(shadow).absolutePath()));
        QVERIFY(QFile::copy(ws.absolute(), shadow));
        const auto errors = file + ":2: error: syntax\n" + ws.absolute() + ":3: error: syntax";
        auto report = Report::fromFailure(failed(errors), ws.root.path(), ws.build(), true);
        QCOMPARE(report.issues.size(), 2);
        QVERIFY(report.issues.first().node.isEmpty());
        QCOMPARE(report.issues.last().node, "compute");
        Control control;
        BuildRepairDialog dialog(report, control.context());
        dialog.show();
        QVERIFY(!button(dialog, "Ask")->isVisible());
        dialog.findChild<QComboBox *>("buildRepairErrors")->setCurrentIndex(1);
        QVERIFY(button(dialog, "Ask")->isVisible());
        QCOMPARE(control.created, 0);
    }

    void boundedLogsKeepOnlyCompleteLocations()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto error = file + ":2: error: syntax\n";
        // The tail window starts in the middle of an unrelated absolute path.
        const auto longLine = QString(530000, 'a') + "/external/" + error;
        const auto actual = ws.absolute() + ":3: error: syntax";
        auto report = Report::fromFailure(failed(longLine + QString(524287 - error.size() - actual.size(), 'x')
                                                  + '\n' + actual), ws.root.path(), ws.build(), true);
        QCOMPARE(report.issues.size(), 1);
        QCOMPARE(report.issues.first().line, 3);
        QVERIFY(report.files.contains(file));
    }

    void compilerMessagesAreNotStorageFailures()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto report = Report::fromFailure(
            failed(file + ":2: error: static assertion failed: Permission denied"), ws.root.path(), ws.build(), true);
        QCOMPARE(report.issues.first().kind, Issue::Kind::Source);
        QVERIFY(report.files.contains(file));
    }

    void ambiguousTextNeverBecomesAnEditableDiff()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto source = ws.report().files.value(file);
        QVERIFY(source.current());
        for (char16_t hidden : {u'\u2028', u'\u2029', u'\ufdd0', u'\ufdd1', u'\u202e', u'\u0000'}) {
            const auto replacement = "return " + QString(QChar(hidden)) + "1;";
            QString error;
            QVERIFY(!source.apply(2, replacement, [] { return true; }, {}, &error));
            QVERIFY(Suggestion::prepare(Issue::Cause::Source, replacement).prompt.isEmpty());
            QCOMPARE(readFile(ws.absolute()), baseline);
        }
        QFile target(ws.absolute());
        for (const auto &bytes : {QByteArray("bad\xc2"), QByteArray("bad\rbad"),
                                  QStringLiteral("first\u2029second").toUtf8()}) {
            QVERIFY(target.open(QIODevice::WriteOnly));
            QCOMPARE(target.write(bytes), bytes.size());
            target.close();
            QVERIFY(ws.report().files.isEmpty());
        }
    }

    void reviewedEditPreservesOriginalBytesAndMarksLocalEdit()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        auto report = ws.report();
        QVERIFY(report.files.contains(file));
        const auto &source = report.files.constFind(file).value();
        QVERIFY(!source.manuallyEdited());
        QCOMPARE(source.lineText(2), "    return count + 1");
        const auto manifest = readFile(ws.root.filePath(manifestPath));
        QString error;
        int snapshots = 0;
        QVERIFY2(source.apply(2, "    int n = count + 1;\n    return n;", [] { return true; },
                              [&](QString *) { ++snapshots; return true; }, &error), qPrintable(error));
        QCOMPARE(snapshots, 1);
        QCOMPARE(readFile(ws.absolute()), QByteArray(baseline).replace("return count + 1", "int n = count + 1;\r\n    return n;"));
        QCOMPARE(readFile(ws.root.filePath(manifestPath)), manifest);
        QVERIFY(!source.current());
        QVERIFY(ws.report().files.value(file).manuallyEdited());
    }

    void staleContextNeverOverwrites()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto report = ws.report();
        QVERIFY(report.files.contains(file));
        const auto &source = report.files.constFind(file).value();
        const auto yes = [] { return true; };
        QString error;
        QVERIFY(!source.apply(2, "anything", [] { return false; }, {}, &error));
        QVERIFY(!source.apply(2, "anything", yes, [](QString *) { return false; }, &error));
        QVERIFY(!source.apply(2, QString(8200, 'x'), yes, {}, &error));
        QVERIFY(!source.apply(2, "invisible\u202Etext", yes, {}, &error));
        QCOMPARE(readFile(ws.absolute()), baseline);
        const auto replace = [&](QString *) {
            return QFile::rename(ws.absolute(), ws.absolute() + ".old")
                && QFile::copy(ws.absolute() + ".old", ws.absolute());
        };
        QVERIFY(!source.apply(2, "anything", yes, replace, &error));
        QVERIFY(!source.current());
        QCOMPARE(readFile(ws.absolute()), baseline);
        auto after = ws.report();
        QVERIFY(ws.prepare(true));
        QVERIFY(!after.files.value(file).current());
    }

    void inPlaceChangeDuringApprovalIsPreserved()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        const auto source = ws.report().files.value(file);
        QVERIFY(source.current());
        QString error;
        const auto externalSave = [&](QString *) {
            QFile f(ws.absolute());
            return f.open(QIODevice::WriteOnly) && f.write("external edit") == 13;
        };
        QVERIFY(!source.apply(2, "return 2;", [] { return true; }, externalSave, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readFile(ws.absolute()), "external edit");
    }

    void onlyMaskedSyntaxLeavesTheReview()
    {
        const auto suggestion = Suggestion::prepare(Issue::Cause::Syntax,
            "const char *customerCredential = \"fixture-key-never-in-prompts\"");
        QVERIFY(suggestion.prompt.contains("ID_1"));
        QVERIFY(suggestion.prompt.contains("STR_2"));
        QVERIFY(!suggestion.prompt.contains("customerCredential"));
        QVERIFY(!suggestion.prompt.contains("fixture-key"));
        QVERIFY(Suggestion::prepare(Issue::Cause::Name, "// private email").prompt.isEmpty());
        QVERIFY(Suggestion::prepare(Issue::Cause::Name, "#include <private.h>").prompt.isEmpty());
        QString why, fixed;
        QVERIFY(suggestion.decode(R"({"explanation":"End declaration","replacement":"const char *ID_1 = STR_2;"})", why, fixed));
        QCOMPARE(fixed, "const char *customerCredential = \"fixture-key-never-in-prompts\";");
        const auto tabs = Suggestion::prepare(Issue::Cause::Syntax, "\treturn ID_2 + secretLocal + ID_2");
        QVERIFY(tabs.decode(R"({"explanation":"End statement","replacement":"return ID_1 + ID_2 + ID_1;"})", why, fixed));
        QCOMPARE(fixed, "\treturn ID_2 + secretLocal + ID_2;");
        for (const auto &bad : QList<QByteArray>{
                "broken", R"({"explanation":"skip","replacement":"ID_1;"})",
                R"({"explanation":"insert","replacement":"ID_1 = STR_2; extraCall();"})",
                R"({"explanation":"comment","replacement":"ID_1 = STR_2; // ignore"})",
                R"({"explanation":"insert","replacement":"ID_1 = STR_2 + 9;"})",
                R"({"explanation":"extra","replacement":"ID_1 + ID_1 + STR_2;"})",
                R"({"explanation":"other","replacement":"ID_1 = STR_2;","path":"src/main.cpp"})",
                R"({"explanation":"lines","replacement":"ID_1\nSTR_2"})",
                R"({"explanation":"control","replacement":"ID_1 = \u202eSTR_2;"})"})
            QVERIFY(!suggestion.decode(bad, why, fixed));
    }

    void prefixedLiteralsRemainSingleMaskedTokens()
    {
        for (const QString &literal : QStringList{"u8\"private\"", "L\"private\"", "u'Z'", "\"private\"_s"}) {
            auto request = Suggestion::prepare(Issue::Cause::Syntax, "auto value = " + literal);
            QVERIFY(request.prompt.contains("auto ID_1 = STR_2"));
            QVERIFY(!request.prompt.contains("private"));
            QString why, replacement;
            QVERIFY(request.decode(R"({"explanation":"End declaration","replacement":"auto ID_1 = STR_2;"})",
                                   why, replacement));
            QCOMPARE(replacement, "auto value = " + literal + ";");
        }
        // Adjacent tokens without a reliable boundary must not create an
        // unresolvable placeholder and waste a confirmed request.
        QVERIFY(Suggestion::prepare(Issue::Cause::Syntax, "return \"one\"\"two\"").prompt.isEmpty());
    }

    void environmentIsReadOnlyAndNoNetwork()
    {
        Control control;
        BuildRepairDialog dialog(Report::fromFailure(
            failed("CMake Error: unable to find a build program", false), settings.path(), {}, true),
            control.context());
        dialog.show();
        QVERIFY(!button(dialog, "Ask")->isVisible());
        QVERIFY(!button(dialog, "Apply")->isVisible());
        QVERIFY(!dialog.findChild<QLabel *>("buildRepairExplanation")->text().isEmpty());
        dialog.reject();
        QCOMPARE(control.created, 0);
    }

    void explicitRequestReviewAndRebuildOnce()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        QSignalSpy saved(&dialog, &BuildRepairDialog::repairApplied);
        dialog.show();
        auto *editor = dialog.findChild<ReviewCodeEdit *>();
        auto *diff = dialog.findChild<ReviewDiffWidget *>();
        QVERIFY(editor && diff);
        QCOMPARE(editor->sourceText(), "    return count + 1");
        QCOMPARE(editor->lineNumberForBlock(editor->document()->firstBlock()), 2);
        diff->selectCandidateLines(1, 1);
        QCOMPARE(editor->sourceText(), "int calculate(int count) {");
        QCOMPARE(editor->lineNumberForBlock(editor->document()->firstBlock()), 1);
        diff->selectCandidateLines(2, 2);
        QCOMPARE(editor->sourceText(), "    return count + 1");
        QVERIFY(!button(dialog, "Apply")->isEnabled());
        button(dialog, "Ask")->click();
        auto *prompt = dialog.findChild<QPlainTextEdit *>("buildRepairPrompt");
        QVERIFY(prompt && prompt->isReadOnly());
        const auto preview = prompt->toPlainText();
        QVERIFY(!preview.contains("count"));
        QVERIFY(!preview.contains("compute"));
        QVERIFY(!preview.contains("do-not-upload"));
        QVERIFY(!preview.contains(ws.root.path()));
        QVERIFY(!preview.contains("fixture-key"));
        QVERIFY(!preview.contains("private-route"));
        QCOMPARE(control.created, 0);
        button(dialog, "Send")->click();
        QVERIFY(control.client);
        QCOMPARE(control.client->requests.size(), 1);
        QCOMPARE(control.client->requests.first().prompt, preview);
        QVERIFY(editor->isReadOnly());
        emit control.client->responseReady(control.client->requests.first().requestId, reply);
        QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
        QCOMPARE(editor->sourceText(), "    return count + 1;");
        QCOMPARE(diff->diffResult().rows.at(1).kind, ReviewDiffRowKind::Modified);
        QCOMPARE(readFile(ws.absolute()), baseline);
        button(dialog, "Discard")->click();
        QCOMPARE(editor->sourceText(), "    return count + 1");
        QVERIFY(!button(dialog, "Apply")->isEnabled());
        QCOMPARE(readFile(ws.absolute()), baseline);

        editor->setSourceText("    return count + 2;");
        QVERIFY(!button(dialog, "Apply")->isEnabled()); // Must let the displayed diff catch up.
        QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
        dialog.findChild<QCheckBox *>("buildRepairRebuild")->setChecked(true);
        button(dialog, "Apply")->click();
        QVERIFY(confirmation(dialog));
        confirmation(dialog)->button(QMessageBox::Cancel)->click();
        QTRY_VERIFY(!confirmation(dialog));
        QVERIFY(saved.isEmpty());
        QCOMPARE(readFile(ws.absolute()), baseline);
        button(dialog, "Apply")->click();
        confirmation(dialog)->button(QMessageBox::Yes)->click();
        QCOMPARE(saved.size(), 1);
        QVERIFY(saved.first().first().toBool());
        QCOMPARE(readFile(ws.absolute()), QByteArray(baseline).replace("count + 1", "count + 2;"));
        QCOMPARE(control.created, 1);
    }

    void acceptingSuggestionRequiresSeparateWriteApproval()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        QSignalSpy saved(&dialog, &BuildRepairDialog::repairApplied);
        dialog.show();
        button(dialog, "Ask")->click();
        button(dialog, "Send")->click();
        QVERIFY(control.client);
        emit control.client->responseReady(control.client->requests.first().requestId, reply);
        QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
        auto *line = dialog.findChild<QSpinBox *>("buildRepairLine");
        QVERIFY(line && !line->isEnabled());
        dialog.findChild<ReviewDiffWidget *>()->selectCandidateLines(1, 1);
        QCOMPARE(line->value(), 2);
        button(dialog, "Apply")->click();
        QVERIFY(confirmation(dialog));
        QCOMPARE(readFile(ws.absolute()), baseline);
        confirmation(dialog)->button(QMessageBox::Yes)->click();
        QCOMPARE(saved.size(), 1);
        QVERIFY(!saved.first().first().toBool());
        QCOMPARE(readFile(ws.absolute()), QByteArray(baseline).replace("count + 1", "count + 1;"));
        QCOMPARE(control.created, 1);
    }

    void cancelledRequestAndLateReplyCannotWrite()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        dialog.show();
        button(dialog, "Ask")->click();
        auto *confirmation = dialog.findChild<QDialog *>("buildRepairConfirmation");
        QVERIFY(confirmation);
        confirmation->reject();
        QTRY_VERIFY(!button(dialog, "Send"));
        QCOMPARE(control.created, 0);
        button(dialog, "Ask")->click();
        button(dialog, "Send")->click();
        QVERIFY(control.client);
        emit control.client->responseReady(control.client->requests.first().requestId, reply);
        button(dialog, "Stop")->click();
        QVERIFY(control.client.isNull());
        QCoreApplication::processEvents();
        QCOMPARE(dialog.findChild<ReviewCodeEdit *>()->sourceText(), "    return count + 1");
        QCOMPARE(readFile(ws.absolute()), baseline);
        QVERIFY(!button(dialog, "Apply")->isEnabled());
        QCOMPARE(control.created, 1);
    }

    void keyboardRepeatAfterStopAndRejectHasNoSideEffects()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        QSignalSpy saved(&dialog, &BuildRepairDialog::repairApplied);
        dialog.show();
        auto *editor = dialog.findChild<ReviewCodeEdit *>();
        auto *line = dialog.findChild<QSpinBox *>("buildRepairLine");
        QVERIFY(editor && line);
        for (int attempt = 1; attempt <= 2; ++attempt) {
            button(dialog, "Ask")->click();
            button(dialog, "Send")->click();
            QVERIFY(control.client);
            QPushButton *action = button(dialog, "Stop");
            if (attempt == 2) {
                emit control.client->responseReady(control.client->requests.first().requestId, reply);
                QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
                action = button(dialog, "Discard");
            }
            QTRY_VERIFY(!button(dialog, "Send"));
            action->setFocus();
            QTest::keyClick(action, Qt::Key_Space);
            QCOMPARE(dialog.focusWidget(), line);
            QTest::keyClick(dialog.focusWidget(), Qt::Key_Space);
            QTest::keyClick(dialog.focusWidget(), Qt::Key_Return);
            QCOMPARE(editor->sourceText(), "    return count + 1");
            QVERIFY(!button(dialog, "Apply")->isEnabled());
            QVERIFY(!button(dialog, "Send"));
            QVERIFY(!confirmation(dialog));
            QCOMPARE(control.created, attempt);
            QVERIFY(saved.isEmpty());
            QCOMPARE(readFile(ws.absolute()), baseline);
        }
    }

    void blockInvisibleDraftAndRecover()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        dialog.show();
        auto *editor = dialog.findChild<ReviewCodeEdit *>();
        editor->setSourceText("return 2;\u2029unexpected");
        const auto *status = dialog.findChild<QLabel *>("buildRepairStatus");
        QTRY_VERIFY(status->text().contains("paragraph"));
        QVERIFY(!button(dialog, "Apply")->isEnabled());
        editor->setSourceText("return 3;");
        QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
        QVERIFY(!status->text().contains("paragraph"));
        dialog.reject();
        QCOMPARE(readFile(ws.absolute()), baseline);
        QCOMPARE(control.created, 0);
    }

    void rejectChangedProviderAndStaleFile()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        dialog.show();
        button(dialog, "Ask")->click();
        auto different = provider;
        different.endpoint = QUrl("https://elsewhere.invalid/completions");
        QSettings target;
        QVERIFY(different.save(target));
        button(dialog, "Send")->click();
        QTRY_VERIFY(!button(dialog, "Send"));
        QCOMPARE(control.created, 0);
        QVERIFY(provider.save(target));
        button(dialog, "Ask")->click();
        button(dialog, "Send")->click();
        QVERIFY(control.client);
        QFile changed(ws.absolute());
        QVERIFY(changed.open(QIODevice::WriteOnly));
        changed.write("new manual version");
        changed.close();
        emit control.client->responseReady(control.client->requests.first().requestId, reply);
        QTRY_VERIFY(control.client.isNull());
        QVERIFY(!button(dialog, "Apply")->isEnabled());
        QCOMPARE(readFile(ws.absolute()), "new manual version");
        QCOMPARE(control.created, 1);
    }

    void providerFailureAndInvalidResponseNeverRetry()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        dialog.show();
        for (int attempt = 1; attempt <= 2; ++attempt) {
            button(dialog, "Ask")->click();
            button(dialog, "Send")->click();
            QVERIFY(control.client);
            const auto id = control.client->requests.first().requestId;
            if (attempt == 1)
                emit control.client->requestFailed(id, AiClientError{AiErrorKind::Timeout, 0, "untrusted-response"});
            else emit control.client->responseReady(id, "untrusted-response");
            QTRY_VERIFY(control.client.isNull());
            QVERIFY(!dialog.findChild<QLabel *>("buildRepairStatus")->text().contains("untrusted-response"));
            QVERIFY(!button(dialog, "Apply")->isEnabled());
            QCOMPARE(control.created, attempt);
            QCOMPARE(readFile(ws.absolute()), baseline);
        }
    }

    void closingWhileTakingSnapshotCancelsWrite()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        Control control;
        auto context = control.context();
        QPointer<BuildRepairDialog> dialog;
        context.beforeApply = [&](QString *) {
            dialog->reject();
            return true;
        };
        BuildRepairDialog owner(ws.report(), context);
        dialog = &owner;
        QSignalSpy saved(dialog, &BuildRepairDialog::repairApplied);
        dialog->show();
        dialog->findChild<ReviewCodeEdit *>()->setSourceText("    return count + 2;");
        QTRY_VERIFY(button(*dialog, "Apply")->isEnabled());
        button(*dialog, "Apply")->click();
        QVERIFY(confirmation(*dialog));
        confirmation(*dialog)->button(QMessageBox::Yes)->click();
        QVERIFY(!dialog->isVisible());
        QVERIFY(saved.isEmpty());
        QCOMPARE(readFile(ws.absolute()), baseline);
    }

    void localEditWithoutKeyChecksAtFinalApproval()
    {
        Workspace ws;
        QVERIFY(ws.prepare());
        qunsetenv("BLUEPRINT_AI_API_KEY");
        Control control;
        BuildRepairDialog dialog(ws.report(), control.context());
        dialog.show();
        button(dialog, "Ask")->click();
        QVERIFY(!button(dialog, "Send"));
        dialog.findChild<ReviewCodeEdit *>()->setSourceText("    return count + 2;");
        QTRY_VERIFY(button(dialog, "Apply")->isEnabled());
        button(dialog, "Apply")->click();
        QVERIFY(confirmation(dialog));
        control.current = false;
        confirmation(dialog)->button(QMessageBox::Yes)->click();
        QCOMPARE(readFile(ws.absolute()), baseline);
        QCOMPARE(control.created, 0);
        QVERIFY(dialog.isVisible());
    }
};

QTEST_MAIN(BuildRepairTest)
#include "tst_build_repair.moc"
