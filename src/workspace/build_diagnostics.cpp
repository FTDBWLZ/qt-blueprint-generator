#include "workspace/build_repair.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace BuildRepair {
namespace {
using Kind = Issue::Kind;
using Cause = Issue::Cause;
constexpr int MaxIssues = 32;
constexpr int MaxSources = 8;
constexpr int MaxLogChars = 1024 * 1024;

bool contains(const QString &line, const char *text)
{
    return line.contains(QLatin1String(text), Qt::CaseInsensitive);
}

Cause causeFor(const QString &message)
{
    if (contains(message, "No such file or directory") || contains(message, "file not found")
        || contains(message, "cannot open include") || contains(message, "C1083"))
        return Cause::MissingHeader;
    if (contains(message, "undeclared") || contains(message, "not declared")
        || contains(message, "not a member") || contains(message, "no member")
        || contains(message, "C2065") || contains(message, "C2039")) return Cause::Name;
    if (contains(message, "cannot convert") || contains(message, "incompatible")
        || contains(message, "no matching") || contains(message, "C2440")
        || contains(message, "C2664")) return Cause::Type;
    if (contains(message, "expected") || contains(message, "syntax") || contains(message, "C2143"))
        return Cause::Syntax;
    return Cause::Source;
}

// A diagnostic may name a file outside the project. Keep its location visible
// locally but never search by basename or trust a suffix from a different root.
void locate(Issue &issue, QString file, const QString &root, const QString &build)
{
    file = file.trimmed().replace('\\', '/');
    issue.file = file;
    QString relative = file;
    if (QDir::isAbsolutePath(file)) {
        relative = QDir(root).relativeFilePath(file);
    } else if (file.startsWith("../") && QDir::isAbsolutePath(build)) {
        relative = QDir(root).relativeFilePath(QDir(build).absoluteFilePath(file));
    } else {
        if (relative.startsWith("./")) relative.remove(0, 2);
        if (!WorkspaceIo::safeRelative(relative)) return;
        // A compiler may name either a source or a build artifact relative
        // to its working directory. Never guess between two existing files.
        if (QDir::isAbsolutePath(build) && QFileInfo::exists(QDir(build).filePath(relative))) return;
        if (relative.startsWith("generated-project/")) {
            if (QFileInfo::exists(QDir(root).filePath(relative))) return;
            relative.remove(0, QStringLiteral("generated-project/").size());
        }
    }
    if (!WorkspaceIo::safeRelative(relative)) return;
    issue.file = relative;
    const auto parts = relative.split('/');
    if (relative.startsWith("src/modules/") && parts.size() >= 4)
        issue.node = parts.at(2);
    else if (relative.startsWith("tests/") && parts.size() >= 3)
        issue.node = parts.at(1);
    if (!WorkspaceIo::safeId(issue.node)) issue.node.clear();
}

std::optional<Issue> parseSource(const QString &line, const QString &root, const QString &build)
{
    static const QRegularExpression compiler(QStringLiteral(
        R"(^\s*(?:\d+>)?(.+?)(?::(\d+)(?::(\d+))?|\((\d+)(?:,\s*(\d+))?\))\s*:\s*(?:(?:fatal\s+)?error|(?:致命)?错误)\s*([A-Z]+\d+)?\s*[:：]\s*(.*)$)"),
        QRegularExpression::CaseInsensitiveOption);
    auto m = compiler.match(line);
    if (!m.hasMatch()) return {};
    Issue issue;
    issue.kind = Kind::Source;
    issue.line = m.captured(m.capturedStart(2) >= 0 ? 2 : 4).toInt();
    issue.column = m.captured(m.capturedStart(2) >= 0 ? 3 : 5).toInt();
    issue.diagnostic = (m.captured(6) + ' ' + m.captured(7)).trimmed().left(350);
    issue.cause = causeFor(issue.diagnostic);
    locate(issue, m.captured(1), root, build);
    return issue;
}

Cause environmentOrConfig(const QString &text)
{
    if (contains(text, "CMake 3.22 or higher") || contains(text, "or higher is required"))
        return Cause::CMake;
    if (contains(text, "CMAKE_MAKE_PROGRAM") || contains(text, "unable to find a build program"))
        return Cause::BuildTool;
    if (contains(text, "Qt6Config.cmake") || contains(text, "qt6-config.cmake") || contains(text, "Qt6_FOUND")
        || contains(text, "Qt6WidgetsConfig.cmake") || contains(text, "Qt6TestConfig.cmake"))
        return Cause::QtKit;
    if (contains(text, "CMAKE_CXX_COMPILER") || contains(text, "compiler identification is unknown")
        || contains(text, "no C++ compiler")) return Cause::Compiler;
    if (contains(text, "No space left") || contains(text, "Permission denied")
        || contains(text, "Access is denied") || contains(text, "disk full"))
        return Cause::Storage;
    if (contains(text, "does not match the generator") || contains(text, "does not match the source")
        || contains(text, "where CMakeCache.txt was created")) return Cause::Cache;
    if (contains(text, "could not create named generator")) return Cause::Generator;
    return Cause::Unknown;
}

Kind kindFor(Cause cause)
{
    switch (cause) {
    case Cause::CMake: case Cause::BuildTool: case Cause::Compiler: case Cause::QtKit:
    case Cause::Storage: return Kind::Environment;
    default: return Kind::Configuration;
    }
}
} // namespace

QString Issue::title() const
{
    QString title = kind == Kind::Environment ? tr("Environment")
                    : kind == Kind::Source ? tr("Source code") : tr("Configuration");
    if (!node.isEmpty()) title += tr(" · Node %1").arg(node);
    if (!file.isEmpty()) title += QStringLiteral(" · ") + file;
    if (line > 0) title += ':' + QString::number(line);
    if (column > 0) title += ':' + QString::number(column);
    return title;
}

QString Issue::advice() const
{
    switch (cause) {
    case Cause::CMake: return tr("CMake could not start or is out of date. Select the full path to CMake 3.22 or later in Advanced settings.");
    case Cause::BuildTool: return tr("The build tool is missing. Install the tool for your generator, put it on PATH and restart the editor.");
    case Cause::Compiler: return tr("CMake could not find a usable C++ compiler. Install the compiler matching your Qt kit and check PATH.");
    case Cause::QtKit: return tr("Qt is incomplete or was not found. Set the Qt prefix to the matching kit with Qt Widgets and Qt Test.");
    case Cause::Storage: return tr("The build could not write a file. Check free space and permissions, and close programs using the build output.");
    case Cause::Cache: return tr("The build folder belongs to another source or generator. Choose a new empty build folder.");
    case Cause::Generator: return tr("CMake does not recognize the generator. Check cmake --help and use an installed generator such as Ninja.");
    case Cause::Configure: return tr("CMake could not configure this project. Check the reported CMake location, dependencies and Advanced settings.");
    case Cause::Link: return tr("The linker could not assemble the program. Check that each declaration has one matching definition and all libraries are linked.");
    case Cause::MissingHeader: return tr("An included file was not found. Check the header name and include path, and install missing dependencies.");
    case Cause::Syntax: return tr("The compiler expected different syntax. Check brackets, quotes and semicolons on this line and the one above.");
    case Cause::Name: return tr("The compiler could not resolve a name. Check its spelling, scope, declaration and required includes.");
    case Cause::Type: return tr("The supplied value or arguments do not match the declaration. Check types and the order of arguments.");
    case Cause::Source: return tr("Compilation failed at this location. Compare the code with the module's declared interface.");
    case Cause::Unknown: return tr("No source location could be verified. Check the first error in the build output and the selected build tools.");
    }
    return {};
}

Report Report::fromFailure(const BuildResult &result, const QString &workspace,
                           const QString &buildDirectory, bool allowRepair)
{
    Report report;
    if (result.success) return report;
    const auto stageOutput = [&](const QString &text, qsizetype offset) {
        const auto stage = QStringView(text).mid(result.buildStarted ? offset : 0);
        if (stage.size() <= MaxLogChars) return stage.toString();
        // Cutting into a path can turn an external file into what looks
        // like a relative module path. Retain complete diagnostic lines.
        const auto head = stage.left(MaxLogChars / 2);
        const auto tail = stage.right(MaxLogChars / 2 + 1);
        const auto split = tail.indexOf('\n');
        return head.left(head.lastIndexOf('\n') + 1).toString()
            + (split < 0 ? QString() : tail.mid(split + 1).toString());
    };
    QString text = stageOutput(result.standardError, result.buildErrorOffset)
                   + '\n' + stageOutput(result.standardOutput, result.buildOutputOffset);
    static const QRegularExpression color(QStringLiteral(R"(\x1b\[[0-9;]*[mK])"));
    text.remove(color);
    const QString root = QDir(workspace).absoluteFilePath("generated-project");
    Issue fallback;
    fallback.cause = result.cmakeFailedToStart ? Cause::CMake : environmentOrConfig(text);
    if (!result.buildStarted && fallback.cause == Cause::Unknown) fallback.cause = Cause::Configure;
    fallback.kind = kindFor(fallback.cause);
    fallback.diagnostic = result.error.left(350);
    static const QRegularExpression cmakeAt(QStringLiteral(R"(^CMake Error at (.+?):(\d+)[ (:)])"));
    static const QRegularExpression errorLine(QStringLiteral(
        R"((?:^CMake Error|^ninja: error|(?:\berror|错误)\s*(?:[A-Z]+\d+)?\s*[:：]|undefined reference))"),
        QRegularExpression::CaseInsensitiveOption);
    QSet<QString> seen;
    bool detailFound = false;
    for (const auto &raw : text.split('\n', Qt::SkipEmptyParts)) {
        const auto line = raw.left(4096).trimmed();
        if (!errorLine.match(line).hasMatch()) continue;
        if (result.buildStarted) {
            const auto source = parseSource(line, root, buildDirectory);
            // A write error can carry a source location, but a file name
            // or a static_assert message can also mention "Permission denied".
            static const QRegularExpression ioFailure(QStringLiteral(
                R"(^(?:[A-Z]+\d+\s+)?(?:no space left|permission denied|access is denied|disk full|cannot |can't |could not |unable to |error |failed to ))"),
                QRegularExpression::CaseInsensitiveOption);
            if (environmentOrConfig(source ? source->diagnostic : line) == Cause::Storage
                && (!source || contains(line, "fatal error") || line.contains(QStringLiteral("致命错误"))
                    || ioFailure.match(source->diagnostic).hasMatch())) {
                fallback.kind = Kind::Environment;
                fallback.cause = Cause::Storage;
                fallback.diagnostic = line.left(350);
                report.issues = {fallback};
                return report;
            }
            if (source) {
                const auto key = source->title() + source->diagnostic;
                if (!seen.contains(key)) report.issues.append(*source);
                seen.insert(key);
                if (report.issues.size() >= MaxIssues) break;
                continue;
            }
        }
        if (detailFound) continue;
        fallback.diagnostic = line.left(350);
        detailFound = true;
        const auto location = cmakeAt.match(line);
        if (location.hasMatch()) {
            locate(fallback, location.captured(1), root, buildDirectory);
            fallback.line = location.captured(2).toInt();
        }
        if (contains(line, "LNK") || contains(line, "undefined reference") || contains(line, "ld returned")) {
            fallback.cause = Cause::Link;
            fallback.kind = Kind::Configuration;
        }
    }
    if (report.issues.isEmpty()) report.issues.append(fallback);
    if (!allowRepair || report.issues.first().kind != Kind::Source) return report;

    QJsonObject manifest;
    if (!WorkspaceIo::loadManifestSnapshot(workspace, manifest, nullptr)) return report;
    QSet<QString> attempted;
    for (const auto &issue : std::as_const(report.issues)) {
        if (attempted.contains(issue.file) || issue.node.isEmpty()) continue;
        attempted.insert(issue.file);
        auto source = Source::capture(workspace, issue, manifest);
        if (source) report.files.insert(issue.file, *source);
        if (report.files.size() >= MaxSources) break;
    }
    return report;
}
} // namespace BuildRepair
