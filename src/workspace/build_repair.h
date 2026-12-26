#pragma once

#include "workspace/build_service.h"
#include <QCoreApplication>
#include <QJsonObject>
#include <QMap>
#include <QVector>
#include <functional>
#include <optional>

namespace BuildRepair {

struct Issue {
    Q_DECLARE_TR_FUNCTIONS(BuildRepair::Issue)
public:
    enum class Kind { Environment, Configuration, Source };
    enum class Cause {
        CMake, Compiler, QtKit, BuildTool, Storage, Cache, Generator, Configure,
        Link, MissingHeader, Syntax, Name, Type, Source, Unknown
    };
    Kind kind = Kind::Configuration;
    Cause cause = Cause::Unknown;
    QString diagnostic; // Local display only. Never include build output in AI requests.
    QString file;
    QString node;
    int line = 0;
    int column = 0;

    QString title() const;
    QString advice() const;
};

// The preview and the applied bytes share the same immutable starting point.
// Only one selected line is replaceable. Unrelated bytes, BOM and EOLs survive.
class Source {
    Q_DECLARE_TR_FUNCTIONS(BuildRepair::Source)
public:
    QString text() const;
    int lineCount() const;
    static bool displayable(const QString &text);
    QString lineText(int line) const;
    bool manuallyEdited() const { return m_edited; }
    bool current() const;
    bool apply(int line, const QString &replacement, const std::function<bool()> &contextCurrent,
               const std::function<bool(QString *)> &beforeApply, QString *error) const;

private:
    friend struct Report;
    static std::optional<Source> capture(const QString &workspace, const Issue &issue,
                                         const QJsonObject &manifest);
    bool matchesDisk() const;
    QByteArray patched(int line, const QString &replacement) const;

    QString m_workspace, m_file, m_node;
    QString m_rootIdentity, m_fileIdentity, m_manifestIdentity, m_manifestHash;
    QByteArray m_bytes;
    bool m_edited = false;
};

struct Report {
    QVector<Issue> issues;
    QMap<QString, Source> files;
    static Report fromFailure(const BuildResult &result, const QString &workspace,
                              const QString &buildDirectory, bool allowRepair);
};

// A model may suggest text for this selection only. Local values never leave
// the machine; placeholders are expanded only when reviewing the reply.
struct Suggestion {
    QString prompt;
    static Suggestion prepare(Issue::Cause cause, const QString &line);
    bool decode(const QByteArray &response, QString &explanation, QString &replacement) const;

private:
    QString indentation;
    QMap<QString, QString> symbols;
    QMap<QString, int> occurrences;
};
} // namespace BuildRepair
