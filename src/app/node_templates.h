#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSet>

// Templates are data. Reconstruct edits from the current project's trusted
// declarations and let the regular Reader preview reauthorize the whole batch.
class NodeTemplates final
{
    Q_DECLARE_TR_FUNCTIONS(NodeTemplates)
public:
    struct Context {
        QJsonObject readResult;
        QJsonObject registry;
        QSet<QString> catalog;
        // Undo may restore a deleted node by ID together with its saved position.
        QSet<QString> layoutNodeIds = {};
    };
    struct Plan {
        QJsonArray edits;
        QHash<QString, QPointF> offsets;
    };
    static QJsonObject capture(const Context &context, const QVector<int> &selection,
                               const QHash<QString, QPointF> &positions, QString &error);
    static bool validate(const QJsonObject &entry, QString &error);
    static Plan prepare(const Context &context, const QJsonObject &entry, QString &error);
};

// One bounded, atomically replaced local catalog. Each (category, name,
// version) is immutable. Reopening is required after a concurrent change.
class NodeTemplateLibrary final
{
    Q_DECLARE_TR_FUNCTIONS(NodeTemplateLibrary)
public:
    explicit NodeTemplateLibrary(const QString &directory = {});
    bool open(QString &error);
    QJsonArray entries() const { return m_entries; }
    bool add(const QJsonObject &entry, QString &error);
    bool remove(int index, QString &error);
    static QJsonObject readTemplate(const QString &file, QString &error);
    static bool exportTemplate(const QJsonObject &entry, const QString &file, QString &error);

private:
    bool commit(const QJsonArray &next, QString &error);
    QString m_directory;
    QByteArray m_baseline;
    QJsonArray m_entries;
    bool m_open = false;
};
